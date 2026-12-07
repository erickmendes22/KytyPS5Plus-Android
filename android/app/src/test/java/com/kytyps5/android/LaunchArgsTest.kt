package com.kytyps5.android

import com.kytyps5.android.library.EnvVar
import com.kytyps5.android.library.GameSettings
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Test

class LaunchArgsTest {
    @Test fun fixedUfcOptimizationsAndRetiredKeysNeverLeak() {
        val keys = GameSettings.RETIRED_PERF_KEYS
        val staleJson = """{"dsExact16":true,"dsProducerPrefilter":true,"ufcClean63":true,"post1010LazySrt":false,"post1010LazyDraw":false,"ufcColdMemo":true,"dsSkipHotVolume":true}"""
        for (title in listOf("PPSA01341", "PPSA23566", "ppsa23566", "PPSA21564", "PPSA21567")) {
            val ufc = title.equals("PPSA23566", ignoreCase = true)
            val ds = title == "PPSA01341"
            val stale = GameSettings.fromJson(staleJson).copy(envVars =
                keys.map { EnvVar(it, "1") } + listOf(EnvVar("TU_DEBUG","sysmem"), EnvVar("KYTY_DS_IDLE_MIN","16")))
            for (game in listOf(GameSettings.DEFAULT, stale)) {
                val opts = LaunchOptions.resolve(Resolution.HD_720, false, true, game, titleId = title)
                assertEquals(0, opts.env.count { it.key in keys })
                if (game == stale) assertEquals(1, opts.env.count { it.key == "TU_DEBUG" && it.value == "sysmem" })
                if (ufc || ds) assertEquals(0, opts.env.count { it.key == "KYTY_DS_IDLE_MIN" })
                val args = LaunchArgs.forSettings("/g", title, opts, game)
                for (key in keys) {
                    val approved = ufc && key in setOf("KYTY_POST1010_LAZY_SRT","KYTY_POST1010_LAZY_DRAW")
                    assertEquals(if(approved) 1 else 0, args.count { it.startsWith("$key=") })
                    if(approved) assertEquals(1,args.count { it == "$key=1" })
                }
                if(ufc || ds) assertEquals(listOf("KYTY_DS_IDLE_MIN=64"), args.filter { it.startsWith("KYTY_DS_IDLE_MIN=") })
                if(ds) assertEquals(listOf("KYTY_DS_SKIP_HOT_VOLUME=0"), args.filter { it.startsWith("KYTY_DS_SKIP_HOT_VOLUME=") })
            }
        }
    }

    @Test fun dsFourGroupsMigrateAndRoundTripWithoutRetiredEffects() {
        val title = "PPSA01341"
        for (mask in 0 until 16) {
            val shadows = mask and 1 != 0; val reflections = mask and 2 != 0
            val details = mask and 4 != 0; val camera = mask and 8 != 0
            val grouped = GameSettings.DEFAULT.withDsPatchGroups(shadows,reflections,details,camera).forTitle(title)
            val saved = GameSettings.fromJson(grouped.toJson()).forTitle(title)
            assertEquals(grouped,saved)
            assertEquals(shadows,saved.dsNoSpotShadows)
            assertEquals(shadows,saved.dsNoRemainingShadows)
            assertEquals(reflections,saved.dsNoSsr)
            assertEquals(reflections,saved.dsNoWater)
            assertEquals(reflections,saved.dsSsr16)
            assertEquals(false,saved.dsStaticWater)
            assertEquals(details,saved.dsNoParticles)
            assertEquals(details,saved.dsTessellationDistance)
            assertEquals(camera,saved.dsCameraDown)
            assertEquals(false,saved.dsNoLocalLightShadows || saved.dsSkipHotVolume)
        }
        val old = GameSettings.fromJson("""{"post1010DsNoLocalLightShadows":true,"dsSsr16":true,"dsTessellationDistance":true,"dsCameraDown":true,"dsSkipHotVolume":true}""").forTitle(title)
        assertEquals(GameSettings.DEFAULT.withDsPatchGroups(true,true,true,true).forTitle(title),old)
        val legacyWater = GameSettings(dsNoWater = true).forTitle(title)
        assertEquals(true,legacyWater.dsNoWater && legacyWater.dsNoSsr && legacyWater.dsSsr16 && !legacyWater.dsStaticWater)
        val grouped1018 = GameSettings(dsStaticWater = true, dsNoSsr = true).forTitle(title)
        assertEquals(legacyWater,grouped1018)
        val clear = old.withDsPatchGroups(false,false,false,false).forTitle(title)
        assertEquals(GameSettings.DEFAULT.forTitle(title),clear)
    }

    @Test fun ufcResolutionOverrideIsExplicitAndDoesNotChangeOtherTitles() {
        for (title in listOf("PPSA23566", "ppsa23566")) {
            val defaults = LaunchOptions.resolve(Resolution.HD_720, false, true,
                GameSettings.DEFAULT, globalRenderScale = RenderScale.HALF, titleId = title)
            assertEquals(RenderScale.NATIVE, defaults.renderScale)
            assertEquals(Resolution.HD_720, defaults.resolution)
            assertEquals(-1, LaunchArgs.forSettings("/g", title, defaults, GameSettings.DEFAULT).indexOf("--render-scale"))
            for (resolution in Resolution.entries) for (scale in RenderScale.entries) {
                val game = GameSettings(resolution = resolution, renderScale = scale)
                val opts = LaunchOptions.resolve(Resolution.HD_720, false, true, game,
                    globalRenderScale = RenderScale.HALF, titleId = title)
                assertEquals(resolution, opts.resolution)
                assertEquals(scale, opts.renderScale)
                val args = LaunchArgs.forSettings("/g", title, opts, game)
                assertEquals(resolution.width.toString(), args[args.indexOf("--screen-width") + 1])
                assertEquals(resolution.height.toString(), args[args.indexOf("--screen-height") + 1])
                if (scale == RenderScale.NATIVE) assertEquals(-1, args.indexOf("--render-scale"))
                else assertEquals(scale.factor, args[args.indexOf("--render-scale") + 1])
            }
        }
        assertEquals(RenderScale.NATIVE, GameResolutionPolicy.resolveRenderScale(
            "PPSA01341", RenderScale.HALF, RenderScale.HALF))
        assertEquals(RenderScale.HALF, GameResolutionPolicy.resolveRenderScale(
            "PPSA00000", null, RenderScale.HALF))
    }

    @Test fun demonsPackedDefaultAndRetiredShaderAreTitleScoped() {
        val ds = "PPSA01341"
        val game = GameSettings(envVars = listOf(EnvVar("KYTY_PACKED_INTERP", "1"), EnvVar("KYTY_DS_SKIP_HOT_VOLUME", "1")))
        val opts = LaunchOptions.resolve(Resolution.HD_720, globalHud = false, globalTouch = true, game = game, titleId = ds)
        assertEquals(emptyList<EnvVar>(), game.forTitle(ds).envVars)
        assertEquals(listOf(EnvVar("KYTY_PACKED_INTERP","0")), opts.env)
        val normal = LaunchArgs.forSettings("/g", ds, opts, game)
        assertEquals(1, normal.count { it == "KYTY_PACKED_INTERP=0" })
        assertEquals(1, normal.count { it == "KYTY_DS_SKIP_HOT_VOLUME=0" })
        val selected = game.copy(dsSkipHotVolume = true, dsStaticWater = true, dsSsr16 = true, dsTessellationDistance = true)
        assertEquals(selected, GameSettings.fromJson(selected.toJson()))
        assertEquals(1, LaunchArgs.forSettings("/g", ds, opts, selected).count { it == "KYTY_DS_SKIP_HOT_VOLUME=0" })
        val ufcOptions = LaunchOptions.resolve(Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings.DEFAULT, titleId = "PPSA23566")
        assertEquals(emptyList<EnvVar>(), ufcOptions.env)
        val ufc = LaunchArgs.forSettings("/g", "PPSA23566", ufcOptions, selected)
        assertEquals(0, ufc.count { it.startsWith("KYTY_PACKED_INTERP=") || it.startsWith("KYTY_DS_SKIP_HOT_VOLUME=") })
    }

    @Test
    fun retiredDsExperimentsAreAbsentFromLaunch() {
        val keys = listOf("KYTY_DS_SRT_DIRECT_BATCH", "KYTY_DS_SRT_EXACT_BUFFER_REBASE", "KYTY_DS_SRT_ROOT_REPLAY", "KYTY_DS_SRT_OBSERVED_USER_DATA", "KYTY_DS_PM4_EMPTY_OWNER", "KYTY_DS_PM4_EXACT_WRITER_TICKS", "KYTY_DS_SRT_LOCAL_DIRTY_EPOCH", "KYTY_DS_GUEST_WRITE_WAIT")
        val args = LaunchArgs.forGame("/g", Resolution.HD_720, titleId = "PPSA01341")
        keys.forEach { key -> assertEquals(0, args.count { it.startsWith("$key=") }) }
        assertEquals(0, args.count { it.startsWith("KYTY_DS_OMIT_PIXEL=") })
    }

    @Test
    fun writtenImageCleanupIsScopedToConfirmedTitleMetadata() {
        val silentHill = LaunchArgs.forGame("/games/arbitrary", Resolution.HD_720, titleId = "PPSA10112")
        val index = silentHill.indexOf(LaunchArgs.FLAG_GPU_EVICT_WRITTEN)
        assertEquals("1", silentHill[index + 1])
        val astro = LaunchArgs.forGame("/games/astro", Resolution.HD_720, titleId = "PPSA21564")
        assertEquals(-1, astro.indexOf(LaunchArgs.FLAG_GPU_EVICT_WRITTEN))
        val unknown = LaunchArgs.forGame("/games/PPSA10112", Resolution.HD_720)
        assertEquals(-1, unknown.indexOf(LaunchArgs.FLAG_GPU_EVICT_WRITTEN))
    }

    @Test
    fun smallerAllocatorBlocksAreScopedToSilentHillAndGranTurismoMetadata() {
        for (title in listOf("PPSA10112", "ppsa10112", "PPSA24156", "ppsa24156")) {
            val args = LaunchArgs.forGame("/games/arbitrary", Resolution.HD_720, titleId = title)
            assertEquals(1, args.count { it == LaunchArgs.FLAG_VMA_BLOCK_SIZE })
            assertEquals("32", args[args.indexOf(LaunchArgs.FLAG_VMA_BLOCK_SIZE) + 1])
            assertEquals(1, args.count { it == LaunchArgs.FLAG_GPU_EVICT_WRITTEN })
            assertEquals("1", args[args.indexOf(LaunchArgs.FLAG_GPU_EVICT_WRITTEN) + 1])
        }
        for (title in listOf("PPSA21564", "PPSA01317", null)) {
            val args = LaunchArgs.forGame("/games/PPSA10112", Resolution.HD_720, titleId = title)
            assertEquals(-1, args.indexOf(LaunchArgs.FLAG_VMA_BLOCK_SIZE))
        }
    }

    @Test
    fun hudStyleResolvesGlobalAndPerGame() {
        val global = LaunchOptions.resolve(Resolution.HD_720, globalHud = true,
            globalTouch = true, game = GameSettings.DEFAULT, globalHudMode = com.kytyps5.android.hud.HudMode.MINIMAL)
        assertEquals(com.kytyps5.android.hud.HudMode.MINIMAL, global.hudMode)
        val own = LaunchOptions.resolve(Resolution.HD_720, globalHud = true,
            globalTouch = true, game = GameSettings(hudMode = com.kytyps5.android.hud.HudMode.FULL),
            globalHudMode = com.kytyps5.android.hud.HudMode.COMPACT)
        assertEquals(com.kytyps5.android.hud.HudMode.FULL, own.hudMode)
    }

    @Test
    fun forGameBuildsEmulatorFlagsInOrder() {
        val args = LaunchArgs.forGame("/sdcard/KytyPS5/games/CUSA1", Resolution.FULL_HD_1080)
        assertArrayEquals(
            arrayOf("--game", "/sdcard/KytyPS5/games/CUSA1", "--screen-width", "1920", "--screen-height", "1080"),
            args,
        )
    }

    @Test
    fun renderScaleIsPassedOnlyWhenNotNative() {
        val native = LaunchArgs.forGame("/g", Resolution.HD_720, null, RenderScale.NATIVE)
        assertArrayEquals(arrayOf("--game", "/g", "--screen-width", "1280", "--screen-height", "720"), native)

        val half = LaunchArgs.forGame("/g", Resolution.HD_720, "/drv", RenderScale.HALF)
        assertArrayEquals(
            arrayOf("--game", "/g", "--screen-width", "1280", "--screen-height", "720", "--gpu-driver", "/drv", "--render-scale", "0.5"),
            half,
        )
        assertEquals("0.6666667", RenderScale.TWO_THIRDS.factor)
    }

    @Test
    fun capyScaleOptionsUseNativeRendererAndRemainPerGame() {
        assertEquals("0.25", RenderScale.QUARTER.factor)
        assertEquals("0.33333334", RenderScale.THIRD.factor)
        for (scale in listOf(RenderScale.QUARTER, RenderScale.THIRD)) {
            assertEquals(scale, RenderScale.fromStorage(scale.storageValue))
            val args = LaunchArgs.forGame("/g", Resolution.HD_720, renderScale = scale)
            assertEquals(scale.factor, args[args.indexOf("--render-scale") + 1])
            assertEquals(-1, args.indexOf("--game-patch"))
            assertEquals(GameSettings(renderScale = scale),
                GameSettings.fromJson(GameSettings(renderScale = scale).toJson()))
        }
    }

    @Test
    fun shadowAtlasScaleUsesIndependentOptionalEnvironment() {
        val native = LaunchArgs.forGame("/g", Resolution.HD_720)
        assertEquals(-1, native.indexOf("KYTY_SHADOW_SCALE=0.5"))
        val match = LaunchArgs.forGame("/g", Resolution.HD_720, shadowScale = ShadowScale.MATCH_RENDER)
        assertEquals("KYTY_SHADOW_SCALE=match", match[match.indexOf("--env") + 1])
        assertEquals(ShadowScale.MATCH_RENDER, ShadowScale.fromStorage("match"))
        assertEquals(ShadowScale.MATCH_RENDER, ShadowScale.fromStorage("0.5"))
        assertEquals(ShadowScale.MATCH_RENDER, GameSettings.fromJson("""{"shadowScale":"0.5"}""").shadowScale)
        assertEquals(GameSettings(shadowScale = ShadowScale.MATCH_RENDER),
            GameSettings.fromJson(GameSettings(shadowScale = ShadowScale.MATCH_RENDER).toJson()))
        val game = LaunchOptions.resolve(
            Resolution.HD_720, globalHud = false, globalTouch = true,
            game = GameSettings(shadowScale = ShadowScale.NATIVE),
            globalShadowScale = ShadowScale.MATCH_RENDER,
        )
        assertEquals(ShadowScale.NATIVE, game.shadowScale)
    }

    @Test
    fun demonsSoulsCorrectsGuestGbufferPlacementWithoutChangingUfc6() {
        for (title in listOf("PPSA01341", "ppsa01341")) {
            val flags = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = title)
            assertEquals(1, flags.count { it == "KYTY_DS_VIEW_PLACEMENT=1" })
            assertEquals(1, flags.count { it == "KYTY_DS_STABLE_IMAGE_BINDINGS=1" })
        }
        for (title in listOf("PPSA23566", "PPSA24156", null)) {
            val flags = LaunchArgs.forGame("/games/other", Resolution.HD_720, titleId = title)
            assertEquals(-1, flags.indexOf("KYTY_DS_VIEW_PLACEMENT=1"))
        }
    }

    @Test
    fun ufc6CanCacheRenderTargetDescriptionsWithoutChangingOtherTitles() {
        for (title in listOf("PPSA23566", "ppsa23566")) {
            val args = LaunchArgs.forGame("/games/ufc", Resolution.HD_720, titleId = title)
            assertEquals(1, args.count { it == "KYTY_BIND_MEMO=11" })
            assertEquals(1, args.count { it == "KYTY_UFC6_HD_OUTPUT=1" })
            assertEquals(1, args.count { it == LaunchArgs.FLAG_VMA_BLOCK_SIZE })
            assertEquals("32", args[args.indexOf(LaunchArgs.FLAG_VMA_BLOCK_SIZE) + 1])
            // Never trade UFC6 rendering correctness for cache reclaim.
            assertEquals(-1, args.indexOf(LaunchArgs.FLAG_GPU_EVICT_WRITTEN))
            assertEquals("0", args[args.indexOf("--async-shaders") + 1])
        }
        val ds = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = "PPSA01341")
        assertEquals(1, ds.count { it == "KYTY_BIND_MEMO=11" })
        assertEquals(1, ds.count { it == "KYTY_DS_LOOKUP_FAST=1" })
        assertEquals(-1, ds.indexOf("KYTY_UFC6_HD_OUTPUT=1"))
        for (title in listOf("PPSA24156", null)) {
            val args = LaunchArgs.forGame("/games/other", Resolution.HD_720, titleId = title)
            assertEquals(-1, args.indexOf("KYTY_BIND_MEMO=11"))
            assertEquals(-1, args.indexOf("KYTY_DS_LOOKUP_FAST=1"))
            assertEquals(-1, args.indexOf("KYTY_UFC6_HD_OUTPUT=1"))
        }
    }

    @Test
    fun ufc6ReservesPm4WithoutChangingOtherTitles() {
        // Mode 17 plus the UFC6-specific flag reserves prime for PM4, even
        // when the GPU front runs in serial mode.
        for (title in listOf("PPSA23566", "ppsa23566")) {
            val args = LaunchArgs.forGame("/games/ufc", Resolution.HD_720, titleId = title)
            assertEquals(1, args.count { it == "KYTY_CPU_PLACE=17" })
            assertEquals(1, args.count { it == "KYTY_UFC6_RESERVE_PM4=1" })
            assertEquals(1, args.count { it == "KYTY_DS_SRT_COHERENT=0" })
            assertEquals(1, args.count { it == "KYTY_DS_LOOKUP_FAST=1" })
            assertEquals(false, DemonsSoulsDiagnosticArgs.shouldDumpShaders(args))
            assertEquals("KYTY_RECENT_HLE_RING=0", args.single { it.startsWith("KYTY_RECENT_HLE_RING=") })
            assertEquals(-1, args.indexOf("KYTY_DS_RESERVE_PM4=1"))
            assertEquals(-1, args.indexOf("KYTY_CPU_PLACE=8"))
            assertEquals(-1, args.indexOf("KYTY_CPU_PLACE=1"))
            assertEquals(-1, args.indexOf("KYTY_CPU_PLACE=4"))
            assertEquals(1, args.count { it == "KYTY_BIND_MEMO=11" })
            assertEquals("0", args[args.indexOf("--async-shaders") + 1])
        }
        val ds = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = "PPSA01341")
        assertEquals(1, ds.count { it == "KYTY_CPU_PLACE=17" })
        assertEquals(0, ds.count { it.startsWith("KYTY_UFC6_RESERVE_PM4=") })
        assertEquals(1, ds.count { it == "KYTY_DS_RESERVE_PM4=1" })
        for (title in listOf("PPSA24156", "PPSA21564", null)) {
            val args = LaunchArgs.forGame("/games/other", Resolution.HD_720, titleId = title)
            assertEquals(0, args.count { it.startsWith("KYTY_CPU_PLACE=") })
            assertEquals(0, args.count { it.startsWith("KYTY_UFC6_RESERVE_PM4=") })
        }
    }

    @Test
    fun ufc6DoesNotEnableZeroHitDescriptorCacheAndKeepsPerformanceCounters() {
        for (title in listOf("PPSA23566", "ppsa23566")) {
            val args = LaunchArgs.forGame("/games/ufc6", Resolution.HD_720, titleId = title)
            for (flag in listOf(
                "KYTY_UFC6_PERF=1", "KYTY_UFC6_SUBMIT_BATCH=1",
                "KYTY_UFC6_PURE_SRT=0", "KYTY_UFC6_EXACT_SRT=1",
                "KYTY_FAN_AUTO_ON_US=40", "KYTY_FAN_AUTO_OFF_US=18"
            )) {
                assertEquals(1, args.count { it == flag })
            }
            assertEquals(0, args.count { it.startsWith("KYTY_UFC6_DESCRIPTOR_REUSE=") })
            assertEquals(-1, args.indexOf("--perf-stats")) // heavyweight signal sampler off
            assertEquals(-1, args.indexOf("--gpu-evict-written")) // preserve live UFC6 targets
        }
        for (title in listOf("PPSA01341", "PPSA24156", "PPSA21564", null)) {
            val args = LaunchArgs.forGame("/games/other", Resolution.HD_720, titleId = title)
            assertEquals(0, args.count { it.startsWith("KYTY_UFC6_") })
            assertEquals(0, args.count { it.startsWith("KYTY_FAN_AUTO_") })
        }
    }

    @Test
    fun ufc6NeverDropsUncompiledGraphicsDraws() {
        // A shader that is not compiled yet cannot be silently skipped when
        // later depth/stencil and composite passes consume its output.
        for (title in listOf("PPSA23566", "ppsa23566")) {
            val args = LaunchArgs.forGame("/games/ufc6", Resolution.HD_720, titleId = title)
            assertEquals(1, args.count { it == "--async-shaders" })
            assertEquals("0", args[args.indexOf("--async-shaders") + 1])
        }
        for (title in listOf("PPSA24156", "PPSA21564", null)) {
            val args = LaunchArgs.forGame("/games/ufc6", Resolution.HD_720, titleId = title)
            assertEquals(-1, args.indexOf("--async-shaders"))
        }
    }

    @Test
    fun demonsSoulsReferenceRequiresTessellationAndLinearImageReadback() {
        val demons = LaunchArgs.forGame("/g", Resolution.HD_720, titleId = "PPSA01341")
        assertEquals(1, demons.count { it == "KYTY_DS_START_INSTANCE_SGPR=1" })
        assertEquals(1, demons.count { it == LaunchArgs.FLAG_TESSELLATION })
        val readback = demons.indexOf("--readback-linear-images")
        assertEquals("true", demons.getOrNull(readback + 1))
        assertEquals(1, demons.count { it == "KYTY_DS_GPU_ZERO_INDIRECT=1" })
        assertEquals(1, demons.count { it == "KYTY_DS_LDS64_STORAGE=1" })
        val other = LaunchArgs.forGame("/g", Resolution.HD_720, titleId = "PPSA99999")
        assertEquals(-1, other.indexOf(LaunchArgs.FLAG_TESSELLATION))
        assertEquals(-1, other.indexOf("--readback-linear-images"))
        assertEquals(-1, other.indexOf("KYTY_DS_GPU_ZERO_INDIRECT=1"))
        assertEquals(-1, other.indexOf("KYTY_DS_LDS64_STORAGE=1"))
    }

    @Test
    fun renderScaleRoundTripsThroughStorageAndGameSettingsJson() {
        assertEquals(RenderScale.NATIVE, RenderScale.fromStorage(null))
        assertEquals(RenderScale.NATIVE, RenderScale.fromStorage("bogus"))
        assertEquals(RenderScale.HALF, RenderScale.fromStorage(RenderScale.HALF.storageValue))

        val settings = GameSettings(renderScale = RenderScale.TWO_THIRDS)
        assertEquals(settings, GameSettings.fromJson(settings.toJson()))
        assertEquals(null, GameSettings.fromJson(GameSettings.DEFAULT.toJson()).renderScale)
    }

    @Test
    fun renderScaleFollowsGlobalUnlessTheGameOverrides() {
        val global = LaunchOptions.resolve(
            Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings.DEFAULT,
            globalRenderScale = RenderScale.HALF,
        )
        assertEquals(RenderScale.HALF, global.renderScale)

        val game = GameSettings(renderScale = RenderScale.TWO_THIRDS)
        val overridden = LaunchOptions.resolve(
            Resolution.HD_720, globalHud = false, globalTouch = true, game = game,
            globalRenderScale = RenderScale.HALF,
        )
        assertEquals(RenderScale.TWO_THIRDS, overridden.renderScale)
    }

    @Test
    fun resolutionRoundTripsThroughStorageAndDefaultsTo720p() {
        assertEquals(Resolution.HD_720, Resolution.fromStorage(null))
        assertEquals(Resolution.HD_720, Resolution.fromStorage("bogus"))
        assertEquals(Resolution.FULL_HD_1080, Resolution.fromStorage(Resolution.FULL_HD_1080.storageValue))
    }

    @Test
    fun launchOptionsFollowGlobalUnlessTheGameOverrides() {
        val global = LaunchOptions.resolve(Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings.DEFAULT)
        assertEquals(LaunchOptions(Resolution.HD_720, hud = false, touchControls = true, env = emptyList()), global)

        val game = GameSettings(Resolution.FULL_HD_1080, listOf(EnvVar("TU_DEBUG", "sysmem")), hud = true, touchControls = false)
        assertEquals(
            LaunchOptions(Resolution.FULL_HD_1080, hud = true, touchControls = false, env = listOf(EnvVar("TU_DEBUG", "sysmem"))),
            LaunchOptions.resolve(Resolution.HD_720, globalHud = false, globalTouch = true, game = game),
        )
    }

    @Test
    fun gpuTurboEmitsTheFlagOnlyWhenOn() {
        val off = LaunchArgs.forGame("/g", Resolution.HD_720, null, RenderScale.NATIVE, gpuTurbo = false)
        assertArrayEquals(arrayOf("--game", "/g", "--screen-width", "1280", "--screen-height", "720"), off)

        val on = LaunchArgs.forGame("/g", Resolution.HD_720, "/drv", RenderScale.HALF, gpuTurbo = true)
        assertArrayEquals(
            arrayOf(
                "--game", "/g", "--screen-width", "1280", "--screen-height", "720",
                "--gpu-driver", "/drv", "--render-scale", "0.5", "--gpu-turbo",
            ),
            on,
        )
    }

    @Test
    fun tessellationIsEnabledOnlyForMyFirstGranTurismo() {
        val granTurismo = LaunchArgs.forGame("/games/gt", Resolution.HD_720, titleId = "PPSA24156")
        assertEquals(1, granTurismo.count { it == LaunchArgs.FLAG_TESSELLATION })
        val silentHill = LaunchArgs.forGame("/games/sh", Resolution.HD_720, titleId = "PPSA10112")
        assertEquals(-1, silentHill.indexOf(LaunchArgs.FLAG_TESSELLATION))
        val unknown = LaunchArgs.forGame("/games/unknown", Resolution.HD_720)
        assertEquals(-1, unknown.indexOf(LaunchArgs.FLAG_TESSELLATION))
    }

    @Test
    fun demonsSoulsCanDisableInlineWaitSubmitForComparison() {
        val args = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = "PPSA01341",
            inlineWaitSubmit = false)
        val env = args.indices.filter { args[it] == "--env" }.map { args[it + 1] }
        assertEquals(listOf("KYTY_DS_INLINE_WAIT_SUBMIT=0"),
            env.filter { it.startsWith("KYTY_DS_INLINE_WAIT_SUBMIT=") })
    }

    @Test
    fun nativeSrtSnapshotIsScopedToDemonsSoulsAndCanBeDisabled() {
        val on = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = "PPSA01341")
        assertEquals(1, on.count { it == "KYTY_DS_NATIVE_SRT_SNAPSHOT=1" })
        val off = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = "ppsa01341",
            nativeSrtSnapshot = false)
        assertEquals(1, off.count { it == "KYTY_DS_NATIVE_SRT_SNAPSHOT=0" })
        val other = LaunchArgs.forGame("/games/other", Resolution.HD_720, titleId = "PPSA21564")
        assertEquals(false, other.any { it.startsWith("KYTY_DS_NATIVE_SRT_SNAPSHOT=") })
    }

    @Test
    fun demonsSoulsKeepsActualGuestColorTargetsAndShaderWriteGuards() {
        for (title in listOf("PPSA01341", "ppsa01341")) {
            val args = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = title)
            val env = args.indices.filter { args[it] == "--env" }.map { args[it + 1] }
            assertEquals(1, env.count { it == "KYTY_DS_GUEST_COLOR_TARGETS=1" })
            assertEquals(0, env.count { it == "KYTY_DS_GUEST_COLOR_TARGETS=0" })
            assertEquals(1, env.count { it == "KYTY_DS_COLOR_PROBE=0" })
            assertEquals(1, env.count { it == "KYTY_DS_COLOR_PROBE_TARGETED=0" })
            assertEquals(1, env.count { it == "KYTY_DS_FRAME_TRACE=0" })
            assertEquals(1, env.count { it == "KYTY_RECENT_HLE_RING=0" })
            assertEquals(1, env.count { it == "KYTY_STAGING_MIB=64" })
            assertEquals(1, env.count { it == "KYTY_DS_PERF=1" })
            assertEquals(1, env.count { it == "KYTY_DS_MEMORY_PRESSURE=1" })
            assertEquals(1, env.count { it == "KYTY_DS_LOOKUP_FAST=1" })
            assertEquals(1, env.count { it == "KYTY_BIND_MEMO=11" })
            assertEquals(1, env.count { it == "KYTY_DS_IDLE_MIN32=1" })
            assertEquals(listOf("KYTY_DS_IDLE_MIN=64"), env.filter { it.startsWith("KYTY_DS_IDLE_MIN=") })
            assertEquals(listOf("KYTY_DS_SRT_ORDERED_FLAT=1"), env.filter { it.startsWith("KYTY_DS_SRT_ORDERED_FLAT=") })
            assertEquals(1, env.count { it == "KYTY_DS_SUBMIT_BATCH=1" })
            assertEquals(1, env.count { it == "KYTY_DS_INLINE_WAIT_SUBMIT=1" })
            assertEquals(1, env.count { it == "KYTY_CPU_PLACE=17" })
            assertEquals(1, env.count { it == "KYTY_DS_SHADER_BUFFER_IMAGE_ALIAS=1" })
            assertEquals(1, env.count { it == "KYTY_DS_GPU_LDS_GROUPS=1" })
            assertEquals(1, env.count { it == "KYTY_DS_GPU_DRAW_ARGS=1" })
            assertEquals(1, env.count { it == "KYTY_DS_CB_MASK_PREPARE=1" })
            assertEquals(1, env.count { it == "KYTY_DS_PC_RENDER_PARITY=1" })
            assertEquals(1, env.count { it == "KYTY_DS_STABLE_IMAGE_BINDINGS=1" })
        }
        for (title in listOf("PPSA03671", "PPSA21564", "PPSA24156", null)) {
            val args = LaunchArgs.forGame("/games/other", Resolution.HD_720, titleId = title)
            val env = args.indices.filter { args[it] == "--env" }.map { args[it + 1] }
            assertEquals(0, env.count { it.startsWith("KYTY_DS_GUEST_COLOR_TARGETS=") })
            assertEquals(0, env.count { it.startsWith("KYTY_DS_SHADER_BUFFER_IMAGE_ALIAS=") })
            assertEquals(0, env.count { it.startsWith("KYTY_DS_GPU_LDS_GROUPS=") })
            assertEquals(0, env.count { it.startsWith("KYTY_DS_GPU_DRAW_ARGS=") })
            assertEquals(0, env.count { it.startsWith("KYTY_DS_INLINE_WAIT_SUBMIT=") })
            assertEquals(0, env.count { it.startsWith("KYTY_SRT_MEMO=") })
        }
    }

    @Test
    fun demonsSoulsRequiresExplicitOptInForGpuReadback() {
        val base = LaunchArgs.forGame("/games/demons", Resolution.HD_720, titleId = "PPSA01341")
        val normal = DemonsSoulsDiagnosticArgs.append(base, fullPixelTrace = false, perFaceBias = false)
        assertEquals(1, normal.count { it == "KYTY_SRT_MEMO=1" })
        assertEquals(1, normal.count { it == "KYTY_DS_SRT_EXACT=1" })
        assertEquals(1, normal.count { it == "KYTY_DS_PIPE_STATE=1" })
        assertEquals(false, normal.any { it.startsWith("KYTY_DS_SRT_PARALLEL=") })
        assertEquals(false, normal.any { it.startsWith("KYTY_GPU_FAN_WORKERS=") })
        assertEquals(false, normal.any { it.startsWith("KYTY_DS_PENDING_NOWAIT=") })
        assertEquals(1, normal.count { it == "KYTY_GPU_FAN=0" })
        assertEquals(1, normal.count { it == "KYTY_GPU_PIPELINE=0" })
        assertEquals(1, normal.count { it.startsWith("KYTY_GPU_PIPELINE=") })
        val normalEnv = normal.indices.filter { normal[it] == "--env" }.map { normal[it + 1] }
        assertEquals("KYTY_DS_COLOR_PROBE=0", normalEnv.last { it.startsWith("KYTY_DS_COLOR_PROBE=") })
        assertEquals("KYTY_DS_COLOR_PROBE_TARGETED=0",
            normalEnv.last { it.startsWith("KYTY_DS_COLOR_PROBE_TARGETED=") })
        assertEquals("KYTY_DS_FRAME_TRACE=0", normalEnv.single { it.startsWith("KYTY_DS_FRAME_TRACE=") })
        assertEquals("KYTY_RECENT_HLE_RING=0", normalEnv.single { it.startsWith("KYTY_RECENT_HLE_RING=") })
        assertEquals(false, DemonsSoulsDiagnosticArgs.shouldDumpShaders(base))
        assertEquals(false, DemonsSoulsDiagnosticArgs.shouldDumpShaders(base + arrayOf("--env", "KYTY_DS_MATRIX=0")))
        assertEquals(true, DemonsSoulsDiagnosticArgs.shouldDumpShaders(base + arrayOf("--env", "KYTY_DS_MATRIX=8")))
        val pc = DemonsSoulsDiagnosticArgs.append(base, fullPixelTrace = false, perFaceBias = false, pcMrt = true)
        val pcEnv = pc.indices.filter { pc[it] == "--env" }.map { pc[it + 1] }
        assertEquals(1, normalEnv.count { it == "KYTY_DS_GUEST_COLOR_TARGETS=1" })
        assertEquals(0, pcEnv.count { it == "KYTY_DS_GUEST_COLOR_TARGETS=1" })
        assertEquals(1, pcEnv.count { it == "KYTY_DS_GUEST_COLOR_TARGETS=0" })
        val traced = DemonsSoulsDiagnosticArgs.append(base, fullPixelTrace = true, perFaceBias = true)
        val env = traced.indices.filter { traced[it] == "--env" }.map { traced[it + 1] }
        assertEquals("KYTY_DS_COLOR_PROBE=1", env.last { it.startsWith("KYTY_DS_COLOR_PROBE=") })
        // Full pixel diagnostics capture the real scene compositor at late
        // gameplay; the default launch above must never enable GPU readbacks.
        assertEquals("KYTY_DS_COLOR_PROBE_TARGETED=1",
            env.last { it.startsWith("KYTY_DS_COLOR_PROBE_TARGETED=") })
        assertEquals("KYTY_DS_FRAME_TRACE=1", env.single { it.startsWith("KYTY_DS_FRAME_TRACE=") })
        assertEquals("KYTY_RECENT_HLE_RING=1", env.single { it.startsWith("KYTY_RECENT_HLE_RING=") })
        assertEquals(1, env.count { it.startsWith("KYTY_DS_COLOR_PROBE=") })
        assertEquals(1, env.count { it.startsWith("KYTY_DS_COLOR_PROBE_TARGETED=") })
        assertEquals(1, env.count { it == "KYTY_DS_PER_FACE_BIAS=1" })
    }

    @Test
    fun demonsSoulsUsesNativeCounterUnitsOnlyForConfirmedTitle() {
        for (title in listOf("PPSA01341", "ppsa01341")) {
            val args = LaunchArgs.forGame("/games/arbitrary", Resolution.HD_720, titleId = title)
            assertEquals(1, args.count { it == "KYTY_DS_NATIVE_TSC=1" })
            assertEquals("0", args[args.indexOf("--async-shaders") + 1])
            assertEquals(-1, args.indexOf("--gpu-indirect"))
            assertEquals(-1, args.indexOf("--targeted-readback"))
            assertEquals(1, args.count { it == "KYTY_REBIND_AFTER_JOIN=1" })
            // U59's PPSA01341 reference preset uses GPU-written linear image
            // readback for guest coherency; this is not diagnostic tracing.
            assertEquals("true", args.getOrNull(args.indexOf("--readback-linear-images") + 1))
            assertEquals(1, args.count { it == LaunchArgs.FLAG_TESSELLATION })
            assertEquals(1, args.count { it == "KYTY_DS_GPU_LAYER_KEEP=1" })
            // The experimental frame fence stalled queues 17/49 for 2 s in the device log.
            // Normal GPU ordering remains; do not impose this additional gate by default.
            assertEquals(-1, args.indexOf("KYTY_DS_QUEUE_FRAME_FENCE=1"))
            assertEquals(1, args.count { it == "KYTY_PRESENT_COMPACT=1" })
            assertEquals("32", args[args.indexOf("--vma-block-size") + 1])
        }
        for (title in listOf("PPSA03671", "PPSA21564", "PPSA24156", null)) {
            val args = LaunchArgs.forGame("/games/PPSA01341", Resolution.HD_720, titleId = title)
            assertEquals(-1, args.indexOf("KYTY_DS_NATIVE_TSC=1"))
            assertEquals(-1, args.indexOf("--async-shaders"))
            assertEquals(-1, args.indexOf("--gpu-indirect"))
            assertEquals(-1, args.indexOf("--targeted-readback"))
            if (title == "PPSA03671") {
                assertEquals(1, args.count { it == "KYTY_REBIND_AFTER_JOIN=1" })
            } else {
                assertEquals(-1, args.indexOf("KYTY_REBIND_AFTER_JOIN=1"))
            }
            assertEquals(-1, args.indexOf("--readback-linear-images"))
            assertEquals(-1, args.indexOf("KYTY_DS_GPU_LAYER_KEEP=1"))
            assertEquals(-1, args.indexOf("KYTY_DS_QUEUE_FRAME_FENCE=1"))
        }
    }

    @Test
    fun wolverineUsesVulkanBindlessOnlyWhenTitleIdIsConfirmed() {
        for (title in listOf("PPSA03671", "ppsa03671")) {
            val args = LaunchArgs.forGame("/games/arbitrary", Resolution.HD_720, titleId = title)
            val env = args.indices.filter { args[it] == "--env" }.map { args[it + 1] }
            assertEquals(1, env.count { it == "KYTY_BINDLESS_IMAGES=1" })
            assertEquals(1, env.count { it == "KYTY_MONITORWAITX_CHECK=1" })
            assertEquals(1, env.count { it == "KYTY_GUEST_FRAME_TRACE=1" })
            assertEquals(1, env.count { it == "KYTY_TITLE_WORKAROUNDS=1" })
            assertEquals(1, env.count { it == "KYTY_PRESENT_COMPACT=1" })
            assertEquals(1, env.count { it == "KYTY_WOLVERINE_RT_ALIAS_RECLAIM=1" })
            assertEquals(1, env.count { it == "KYTY_STAGING_MIB=32" })
            assertEquals("auto", args[args.indexOf("--gpu-memory-budget") + 1])
            assertEquals("1", args[args.indexOf("--gpu-evict-written") + 1])
            assertEquals("32", args[args.indexOf("--vma-block-size") + 1])
            assertEquals(-1, args.indexOf("KYTY_DS_NATIVE_TSC=1"))
            assertEquals(-1, args.indexOf("--async-shaders"))
            assertEquals(-1, args.indexOf("--gpu-indirect"))
            assertEquals(-1, args.indexOf("--targeted-readback"))
            assertEquals(1, args.count { it == "KYTY_REBIND_AFTER_JOIN=1" })
            assertEquals(-1, args.indexOf("--readback-linear-images"))
            assertEquals(-1, args.indexOf("KYTY_DS_STRICT_FRAME=1"))
        }
        for (title in listOf("PPSA01341", "PPSA21564", "PPSA24156", null)) {
            val args = LaunchArgs.forGame("/games/PPSA03671", Resolution.HD_720, titleId = title)
            assertEquals(-1, args.indexOf("KYTY_BINDLESS_IMAGES=1"))
            assertEquals(-1, args.indexOf("KYTY_GUEST_FRAME_TRACE=1"))
            assertEquals(-1, args.indexOf("KYTY_STAGING_MIB=32"))
            if (title != "PPSA24156") assertEquals(-1, args.indexOf("--gpu-evict-written"))
        }
    }

    @Test
    fun gpuTurboDefaultsOnAndFollowsGlobalUnlessTheGameOverrides() {
        val byDefault = LaunchOptions.resolve(Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings.DEFAULT)
        assertEquals(true, byDefault.gpuTurbo)

        val globalOff = LaunchOptions.resolve(
            Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings.DEFAULT, globalGpuTurbo = false,
        )
        assertEquals(false, globalOff.gpuTurbo)

        val gameOn = LaunchOptions.resolve(
            Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings(gpuTurbo = true), globalGpuTurbo = false,
        )
        assertEquals(true, gameOn.gpuTurbo)

        val gameOff = LaunchOptions.resolve(
            Resolution.HD_720, globalHud = false, globalTouch = true, game = GameSettings(gpuTurbo = false), globalGpuTurbo = true,
        )
        assertEquals(false, gameOff.gpuTurbo)
    }

    @Test
    fun gpuTurboOverrideRoundTripsThroughGameSettingsJson() {
        for (value in listOf(true, false)) {
            val settings = GameSettings(gpuTurbo = value)
            assertEquals(settings, GameSettings.fromJson(settings.toJson()))
        }
        assertEquals(null, GameSettings.fromJson(GameSettings.DEFAULT.toJson()).gpuTurbo)
        // Settings saved before the option existed follow the global setting.
        assertEquals(null, GameSettings.fromJson("""{"resolution":"1080","hud":true}""").gpuTurbo)
    }

    @Test
    fun gamePathIsTheValueAfterTheGameFlag() {
        val args = LaunchArgs.forGame("/sdcard/g/PPSA14708.exfat", Resolution.HD_720, "/drv")
        assertEquals("/sdcard/g/PPSA14708.exfat", LaunchArgs.gamePath(args))
        assertEquals("/x", LaunchArgs.gamePath(arrayOf("--perf-stats", "--game", "/x", "--printf-direction", "File")))
        assertEquals(null, LaunchArgs.gamePath(arrayOf("--perf-stats")))
        assertEquals(null, LaunchArgs.gamePath(arrayOf("--game")))
        assertEquals(null, LaunchArgs.gamePath(arrayOf("--game", "")))
    }

    @Test
    fun resolutionLabelsMatch1080pReferenceAndMigrateLegacy810p() {
        val expected = listOf(
            Triple("Nativo (1080p)", 1920, 1080),
            Triple("720p", 1280, 720),
            Triple("540p", 960, 540),
            Triple("360p", 640, 360),
            Triple("270p", 480, 270),
        )
        assertEquals(expected.size, RenderScale.entries.size)
        for ((scale, dimensions) in RenderScale.entries.zip(expected)) {
            assertEquals(dimensions.first, scale.label)
            val factor = scale.factor.toFloat()
            // Same nearest-pixel rule as RenderScale::ScaleDimension in the core.
            assertEquals(dimensions.second, (1920 * factor + 0.5f).toInt())
            assertEquals(dimensions.third, (1080 * factor + 0.5f).toInt())
            assertEquals(scale, RenderScale.fromStorage(scale.storageValue))
            val saved = GameSettings(renderScale = scale)
            assertEquals(saved, GameSettings.fromJson(saved.toJson()))
            for (output in Resolution.entries) {
                val args = LaunchArgs.forGame("/g", output, renderScale = scale, titleId = "PPSA21564")
                assertEquals(output.width.toString(), args[args.indexOf("--screen-width") + 1])
                assertEquals(output.height.toString(), args[args.indexOf("--screen-height") + 1])
                if (scale == RenderScale.NATIVE) assertEquals(-1, args.indexOf("--render-scale"))
                else assertEquals(scale.factor, args[args.indexOf("--render-scale") + 1])
            }
        }
        assertEquals(RenderScale.TWO_THIRDS, RenderScale.fromStorage("0.75"))
        assertEquals(RenderScale.TWO_THIRDS, GameSettings.fromJson("""{"renderScale":"0.75"}""").renderScale)
        assertEquals(RenderScale.TWO_THIRDS, GameSettings.fromJson("""{"renderScale":"0.75"}""").let {
            GameSettings.fromJson(it.toJson()).renderScale
        })
        assertEquals(null, GameSettings.fromJson("{}").renderScale)
        assertEquals(null, GameSettings.fromJson("""{"renderScale":"unknown"}""").renderScale)
        assertEquals(null, RenderScale.fromStorageOrNull(null))
        assertEquals(null, RenderScale.fromStorageOrNull("unknown"))
        assertEquals(RenderScale.NATIVE, RenderScale.fromStorage("unknown"))
    }
}
