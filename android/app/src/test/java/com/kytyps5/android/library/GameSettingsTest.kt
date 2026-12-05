package com.kytyps5.android.library

import com.kytyps5.android.Resolution
import com.kytyps5.android.PresentationOptions
import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class GameSettingsTest {
    @Test
    fun perGamePresentationInheritsOverridesAndRestores() {
        val global: (String,String)->String={key, fallback -> if(key=="upscaler")"gsr" else fallback}
        val original=GameSettings.fromJson("{}")
        assertTrue(original.presentationOverrides.isEmpty())
        assertTrue("KYTY_UPSCALER=gsr" in PresentationOptions.env(global,original.presentationOverrides))
        val game=original.copy(presentationOverrides=mapOf("upscaler" to "fsr1","framegen" to "3","mesh_merge" to "0"))
        assertEquals(game,GameSettings.fromJson(game.toJson()))
        assertEquals(game.presentationOverrides,game.forTitle("PPSA01341").presentationOverrides)
        val env=PresentationOptions.env(global,game.presentationOverrides)
        assertTrue("KYTY_UPSCALER=fsr1" in env)
        assertTrue("KYTY_FRAMEGEN=1" in env)
        assertTrue("KYTY_FRAMEGEN_MAX=3" in env)
        assertTrue("KYTY_MESH_MERGE=0" in env)
        assertTrue("KYTY_UPSCALER=gsr" in PresentationOptions.env(global,GameSettings.DEFAULT.presentationOverrides))
        assertTrue(GameSettings.fromJson("""{"presentation":{"upscaler":"invalid","unknown":"1"}}""").presentationOverrides.isEmpty())
        val preset=arrayOf("--env","KYTY_UPSCALER=nearest","--game-patch","patch.json","--env","CUSTOM=1")
        val args=PresentationOptions.applyToArgs(preset,(env+"KYTY_UPSCALER=bilinear").toTypedArray())
        assertFalse("KYTY_UPSCALER=nearest" in args)
        assertTrue("KYTY_UPSCALER=bilinear" in args)
        assertTrue("CUSTOM=1" in args)
        assertTrue("patch.json" in args)
        assertEquals(preset.toList(),PresentationOptions.applyToArgs(preset,null).toList())
    }

    @Test
    fun retiredExperimentSettingsAreIgnoredOnUpgrade() {
        val legacy = """{"srtDirectBatch":true,"srtExactBufferRebase":true,"srtRootReplay":true,"srtObservedUserData":true,"pm4EmptyOwner":true,"pm4ExactWriterTicks":true,"srtLocalDirtyEpoch":true,"guestWriteWait":true,"demonsSoulsMatrix":0}"""
        val settings = GameSettings.fromJson(legacy)
        assertEquals(GameSettings.fromJson("{}"), settings)
        assertEquals(GameSettings.fromJson("{}").toJson(), settings.toJson())
    }

    @Test
    fun matrixModeRoundTripsAndDefaultsToControl() {
        assertEquals(0, GameSettings.DEFAULT.demonsSoulsMatrix)
        for (mode in 0..8) {
            val s = GameSettings(demonsSoulsMatrix = mode)
            assertEquals(s, GameSettings.fromJson(s.toJson()))
        }
        assertEquals(0, GameSettings.fromJson("""{"demonsSoulsMatrix":8}""").demonsSoulsMatrix)
        assertEquals(8, GameSettings.fromJson("""{"demonsSoulsCaptureModeV4":999}""").demonsSoulsMatrix)
    }
    @Test
    fun nexusRouteIsOffByDefaultAndCanBeRestored() {
        assertFalse(GameSettings.DEFAULT.demonsSoulsNexusRoute)
        val enabled = GameSettings(demonsSoulsNexusRoute = true)
        assertEquals(enabled, GameSettings.fromJson(enabled.toJson()))
        assertFalse(GameSettings.fromJson(null).demonsSoulsNexusRoute)
    }

    @Test
    fun demonsSoulsDemoFlowIsOptInAndRoundTrips() {
        assertFalse(GameSettings.DEFAULT.demonsSoulsDemoFlow)
        assertFalse(GameSettings.DEFAULT.demonsSoulsSkipPrompts)
        assertFalse(GameSettings.DEFAULT.demonsSoulsPcFrameSync)
        assertTrue(GameSettings.DEFAULT.demonsSoulsIdleBackoff)
        // Migrate Action #242, where the experimental frame fence was saved as true by default.
        assertFalse(GameSettings.fromJson("""{"demonsSoulsPcFrameSync":true}""").demonsSoulsPcFrameSync)
        val enabled = GameSettings(demonsSoulsDemoFlow = true)
        assertEquals(enabled, GameSettings.fromJson(enabled.toJson()))
        assertFalse(GameSettings.fromJson(null).demonsSoulsDemoFlow)
        val skip = GameSettings(demonsSoulsDemoFlow = true, demonsSoulsSkipPrompts = true)
        assertEquals(skip, GameSettings.fromJson(skip.toJson()))
        val relaxed = GameSettings(demonsSoulsPcFrameSync = false)
        assertEquals(relaxed, GameSettings.fromJson(relaxed.toJson()))
        val backoffOff = GameSettings(demonsSoulsIdleBackoff = false)
        assertEquals(backoffOff, GameSettings.fromJson(backoffOff.toJson()))
    }


    @Test
    fun parsesEnvLinesSkippingCommentsAndKeepingLastDuplicate() {
        val parsed = EnvVars.parse(
            """
            # Turnip debug
            TU_DEBUG=sysmem,noubwc
            MESA_VK_WSI_PRESENT_MODE = mailbox

            TU_DEBUG=sysmem
            EMPTY=
            """.trimIndent(),
        )
        assertTrue(parsed.errors.isEmpty())
        assertEquals(
            listOf(EnvVar("MESA_VK_WSI_PRESENT_MODE", "mailbox"), EnvVar("TU_DEBUG", "sysmem"), EnvVar("EMPTY", "")),
            parsed.vars,
        )
    }

    @Test
    fun reportsBadLinesAndBlocksLinkerVariables() {
        val parsed = EnvVars.parse("JUSTAKEY\n1BAD=x\nLD_PRELOAD=/sdcard/x.so\nOK=1\nLD_AUDIT=x\nVK_ICD_FILENAMES=/x.json")
        assertEquals(listOf(EnvVar("OK", "1")), parsed.vars)
        assertEquals(5, parsed.errors.size)
        assertTrue(parsed.errors[2].contains("LD_PRELOAD"))
    }

    @Test
    fun valuesMayContainEquals() {
        assertEquals(EnvVar("A", "b=c"), EnvVars.parse("A=b=c").vars.single())
    }

    @Test
    fun planUnsetsKeysFromThePreviousGame() {
        val (unset, set) = EnvVars.plan(setOf("TU_DEBUG", "FD_MESA_DEBUG"), listOf(EnvVar("TU_DEBUG", "gmem")))
        assertEquals(setOf("FD_MESA_DEBUG"), unset)
        assertEquals(listOf(EnvVar("TU_DEBUG", "gmem")), set)
    }

    @Test
    fun settingsRoundTripThroughJson() {
        val settings = GameSettings(
            resolution = Resolution.FULL_HD_1080,
            envVars = listOf(EnvVar("TU_DEBUG", "sysmem")),
            hud = true,
            touchControls = false,
        )
        assertEquals(settings, GameSettings.fromJson(settings.toJson()))
        assertEquals(GameSettings.DEFAULT, GameSettings.fromJson(GameSettings.DEFAULT.toJson()))
    }

    @Test
    fun badJsonFallsBackToDefaults() {
        assertEquals(GameSettings.DEFAULT, GameSettings.fromJson("{{"))
        assertEquals(GameSettings.DEFAULT, GameSettings.fromJson(null))
        assertNull(GameSettings.fromJson("""{"resolution":"4k"}""").resolution)
    }
}
