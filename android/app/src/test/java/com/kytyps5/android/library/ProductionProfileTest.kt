package com.kytyps5.android.library

import com.kytyps5.android.*
import java.io.File
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test

/** Reference: 1320452/1320453/1320454 screenshots and six last-launch.txt captures
 * (20261202-135307, 144138; 20261203-120808, 174441, 185348, 202849).
 */
class ProductionProfileTest {
    private val expectedEnv = """
        KYTY_DS_GPU_ZERO_INDIRECT=1
        KYTY_PACKED_INTERP=0
        KYTY_DS_PC_RENDER_PARITY=1
        KYTY_DS_LDS64_STORAGE=1
        KYTY_DS_NATIVE_TSC=1
        KYTY_REBIND_AFTER_JOIN=1
        KYTY_PRESENT_COMPACT=1
        KYTY_DS_GPU_LAYER_KEEP=1
        KYTY_DS_GUEST_COLOR_TARGETS=1
        KYTY_DS_START_INSTANCE_SGPR=1
        KYTY_STAGING_MIB=64
        KYTY_DS_PERF=1
        KYTY_SRT_MEMO=1
        KYTY_DS_RESERVE_PM4=1
        KYTY_DS_SRT_PROJECT_USER_DATA=1
        KYTY_DS_SCALAR_READBACK=0
        KYTY_DS_READBACK_LEAD=1
        KYTY_DS_DEFER_COUNTER=1
        KYTY_DS_OMIT_EMPTY_COMPUTE=1
        KYTY_DS_SRT_BATCH_COMPARE=1
        KYTY_DS_SRT_EXACT=1
        KYTY_DS_NATIVE_SRT_SNAPSHOT=1
        KYTY_DS_PIPE_STATE=1
        KYTY_GPU_FAN=0
        KYTY_GPU_PIPELINE=0
        KYTY_DS_MEMORY_PRESSURE=1
        KYTY_DS_LOOKUP_FAST=1
        KYTY_BIND_MEMO=11
        KYTY_DS_IDLE_MIN32=1
        KYTY_DS_IDLE_MIN=64
        KYTY_DS_SRT_ORDERED_FLAT=1
        KYTY_DS_SUBMIT_BATCH=1
        KYTY_DS_INLINE_WAIT_SUBMIT=1
        KYTY_CPU_PLACE=17
        KYTY_DS_CB_MASK_PREPARE=1
        KYTY_DS_STABLE_IMAGE_BINDINGS=1
        KYTY_DS_VIEW_PLACEMENT=1
        KYTY_DS_SHADER_BUFFER_IMAGE_ALIAS=1
        KYTY_DS_GPU_WRITE_PRESERVE=1
        KYTY_DS_BVH_SRT_COHERENCE=1
        KYTY_DS_SRT_COHERENT=1
        KYTY_DS_NULL_SHADOW_LIT=1
        KYTY_DS_MAP_INVALIDATE=1
        KYTY_SRT_VARIANT_READS=1
        KYTY_DS_DPP_SKIP_INACTIVE=1
        KYTY_DS_DMA_PREFAULT_KB=4
        KYTY_DS_SHADER_WRITE_RETICK=1
        KYTY_GPU_CLEAN_BUFFER_FIRST=1
        KYTY_DS_GPU_DRAW_ARGS=1
        KYTY_DS_GPU_LDS_GROUPS=1
        KYTY_DS_PER_FACE_BIAS=0
        KYTY_DS_FRAME_TRACE=0
        KYTY_DS_COLOR_PROBE_TARGETED=0
        KYTY_DS_COLOR_PROBE=0
        KYTY_RECENT_HLE_RING=0
        KYTY_DS_MATRIX=0
        KYTY_DS_DEPTH_EQUAL_RELAX=0
        KYTY_DS_PC_DPP=0
        KYTY_DS_ISOLATE_DEPTH_OCCLUDERS=0
        KYTY_DS_HTILE_FILL_SEMANTICS=1
        KYTY_DS_RAY_SOURCE_HISTORY=0
        KYTY_DS_SKIP_HOT_VOLUME=0
    """.trimIndent().lines()

    @Test fun completeActualLaunchMatchesAll62ProductionEnvironmentValues() {
        val saved = GameSettings(resolution = Resolution.HD_720, gpuTurbo = false,
            demonsSouls720p = true, demonsSouls1080p = true, demonsSoulsNexusRoute = true,
            reservePm4 = true, projectSrt = true, scalarReadback = false, readbackLead = true,
            deferCounterGate = true, omitEmptyCompute = true, srtBatchCompare = true)
        // Also exercise stale #925 preferences, without resetting any graphic patch selection.
        val broken = saved.copy(demonsSoulsNexusRoute = false, demonsSoulsDemoFlow = true,
            demonsSoulsSkipPrompts = true, demonsSoulsIdleBackoff = true,
            reservePm4 = false, projectSrt = false, scalarReadback = true,
            readbackLead = false, deferCounterGate = false, omitEmptyCompute = false,
            srtBatchCompare = false, demonsSoulsMatrix = 8, dsNoFog = true,
            dsNoAmbient = true, dsNoBloom = true, demonsSoulsLiteLighting = true,
            demonsSoulsLitePostFx = true, demonsSoulsLiteGeometry = true, dsNoDecals = true, dsNoWind = true,
            dsNoSpotShadows = true, dsNoParticles = true, dsNoWater = true, dsCameraDown = true,
            envVars = listOf(EnvVar("KYTY_DS_IDLE_BACKOFF","0"),
                EnvVar("KYTY_DS_SCALAR_READBACK","1"), EnvVar("KYTY_DS_SUBMIT_BATCH","0"),
                EnvVar("KYTY_BIND_MEMO","0"), EnvVar("KYTY_DS_IDLE_MIN32","0"),
                EnvVar("KYTY_DS_IDLE_MIN","1"), EnvVar("KYTY_DS_SRT_ORDERED_FLAT","0"),
                EnvVar("KYTY_DS_LOOKUP_FAST","0"), EnvVar("KYTY_SRT_MEMO","0"),
                EnvVar("KYTY_DS_CUSTOM_OPTION","1"),
                EnvVar("TU_DEBUG","sysmem")))
        for (old in listOf(saved, broken, GameSettings.DEFAULT)) {
            val ds = old.forTitle("PPSA01341")
            val options = LaunchOptions.resolve(Resolution.FULL_HD_1080, true, true, old,
                globalRenderScale = RenderScale.THIRD, globalShadowScale = ShadowScale.MATCH_RENDER,
                globalGpuTurbo = true, titleId = "PPSA01341")
            assertFalse(options.env.any { it.key in setOf("KYTY_DS_IDLE_MIN", "KYTY_DS_SRT_ORDERED_FLAT") })
            val args = LaunchArgs.forSettings("/g", "PPSA01341", options, old, "/driver").toList()
            val env = args.indices.filter { args[it] == "--env" }.map { args[it+1] }
            assertEquals(62, expectedEnv.size)
            assertEquals(listOf(EnvVar("KYTY_PACKED_INTERP","0")), options.env.filter { it.key == "KYTY_PACKED_INTERP" })
            assertEquals(expectedEnv, env)
            assertEquals(env.size, env.map { it.substringBefore('=') }.toSet().size)
            val other = args.filterIndexed { i,v -> v != "--env" && (i == 0 || args[i-1] != "--env") }
            assertEquals(listOf("--game","/g","--screen-width","1280","--screen-height","720",
                "--gpu-driver","/driver","--tessellation","--readback-linear-images","true",
                "--sync-raw-image-buffers","true","--async-shaders","0","--vma-block-size","32"), other)
            assertTrue(ds.demonsSoulsNexusRoute)
            assertFalse(ds.demonsSoulsDemoFlow || ds.demonsSoulsSkipPrompts ||
                ds.demonsSoulsIdleBackoff || ds.demonsSoulsPcFrameSync || ds.dsNoFog)
            assertEquals(old.demonsSouls720p, ds.demonsSouls720p)
            assertEquals(old.demonsSouls1080p, ds.demonsSouls1080p)
            assertFalse(ds.dsNoAmbient || ds.dsNoBloom || ds.demonsSoulsLiteLighting ||
                ds.demonsSoulsLitePostFx || ds.demonsSoulsLiteGeometry || ds.dsNoDecals || ds.dsNoWind)
            val shadows = old.dsNoSpotShadows || old.dsNoLocalLightShadows || old.dsNoRemainingShadows
            val reflections = old.dsNoSsr || old.dsSsr16 || old.dsNoWater || old.dsStaticWater
            val details = old.dsNoParticles || old.dsTessellationDistance
            assertEquals(shadows, ds.dsNoSpotShadows)
            assertEquals(shadows, ds.dsNoRemainingShadows)
            assertEquals(details, ds.dsNoParticles)
            assertEquals(reflections, ds.dsNoWater)
            assertEquals(reflections, ds.dsSsr16)
            assertFalse(ds.dsStaticWater)
            assertEquals(reflections, ds.dsNoSsr)
            assertFalse(ds.dsSkipHotVolume)
            assertEquals(old.dsCameraDown, ds.dsCameraDown)
            assertEquals(old.copy(envVars=old.envVars.filterNot { it.key.uppercase() in GameSettings.FIXED_UFC_KEYS }), old.forTitle("PPSA23566"))
            assertEquals(old, old.forTitle(null))
        }
        assertEquals(listOf(EnvVar("KYTY_DS_CUSTOM_OPTION","1"),EnvVar("TU_DEBUG","sysmem")),
            broken.forTitle("PPSA01341").envVars)
    }

    @Test fun restoresTheFullGameRouteFromTheScreenshotNotTheOtherBootPatches() {
        val root = Files.createTempDirectory("ds-restore-fullgame").toFile()
        try {
            val config = File(root, "PackageCmdLineArgs.txt")
            val original = "+unrelated=keep\n"
            config.writeText(original)
            assertTrue(DemonsSoulsDemoFlow.configure(root,true).ok)
            val ds = GameSettings(demonsSoulsDemoFlow = true, demonsSoulsSkipPrompts = true)
                .forTitle("PPSA01341")
            assertTrue(DemonsSoulsDemoFlow.configure(root,ds.demonsSoulsDemoFlow && !ds.demonsSoulsNexusRoute).ok)
            assertTrue(DemonsSoulsNexusFlow.configure(root,ds.demonsSoulsNexusRoute).ok)
            val expected = original + "\n" + DemonsSoulsNexusFlow.BEGIN + "\n" +
                "+cp11_debug_skipSplashScreens=true\n+cp11_gameflowtype=FullGame\n" +
                "+cp11_debug_forceOptionToSkipTutorial=true\n" + DemonsSoulsNexusFlow.END + "\n"
            assertEquals(expected,config.readText())
            assertFalse(DemonsSoulsNexusFlow.configure(root,true).changed)
            assertTrue(DemonsSoulsNexusFlow.configure(root,false).ok)
            assertEquals(original,config.readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun guestResolutionPolicyPreservesDsAndRequiresExplicitUfcScale() {
        val titles = listOf("PPSA01341", "ppsa01341", "PPSA23566", "ppsa23566",
            "PPSA10112", "PPSA21564", null)
        for (title in titles)
            for (globalResolution in Resolution.entries)
                for (savedResolution in listOf<Resolution?>(null) + Resolution.entries)
                    for (globalScale in RenderScale.entries)
                        for (savedScale in listOf<RenderScale?>(null) + RenderScale.entries) {
                            val saved = GameSettings(resolution = savedResolution, renderScale = savedScale)
                            val actual = LaunchOptions.resolve(globalResolution, true, true, saved,
                                globalRenderScale = globalScale, titleId = title)
                            val ds = title.equals("PPSA01341", ignoreCase = true)
                            val ufc = title.equals("PPSA23566", ignoreCase = true)
                            val expectedResolution = if (ds) Resolution.HD_720 else savedResolution ?: globalResolution
                            val expectedScale = when {
                                ds -> RenderScale.NATIVE
                                ufc -> savedScale ?: RenderScale.NATIVE
                                else -> savedScale ?: globalScale
                            }
                            val context = "title=$title global=$globalResolution/$globalScale saved=$savedResolution/$savedScale"
                            assertEquals(context, expectedResolution, actual.resolution)
                            assertEquals(context, expectedScale, actual.renderScale)
                        }
    }
}
