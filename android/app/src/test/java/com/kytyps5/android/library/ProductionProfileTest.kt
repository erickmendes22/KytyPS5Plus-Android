package com.kytyps5.android.library

import com.kytyps5.android.*
import org.junit.Assert.*
import org.junit.Test

class ProductionProfileTest {
    @Test fun legacySwitchesCannotOverrideApprovedDemonsProfile() {
        val old = GameSettings(reservePm4 = false, projectSrt = false, scalarReadback = true,
            readbackLead = false, deferCounterGate = false, omitEmptyCompute = false,
            srtBatchCompare = false, demonsSoulsIdleBackoff = true, dsNoFog = true,
            demonsSoulsMatrix = 8, demonsSoulsDemoFlow = true,
            dsNoAmbient = true, dsNoBloom = true, envVars = listOf(
                EnvVar("KYTY_DS_SCALAR_READBACK", "1"), EnvVar("TU_DEBUG", "sysmem")))
        val ds = old.forTitle("PPSA01341")
        assertTrue(ds.reservePm4 && ds.projectSrt && ds.readbackLead && ds.deferCounterGate &&
            ds.omitEmptyCompute && ds.srtBatchCompare)
        assertFalse(ds.scalarReadback || ds.demonsSoulsIdleBackoff || ds.dsNoFog || ds.demonsSoulsDemoFlow)
        assertEquals(0, ds.demonsSoulsMatrix)
        assertTrue(ds.dsNoAmbient && ds.demonsSoulsLiteLighting && ds.dsNoBloom && ds.demonsSoulsLitePostFx)
        assertEquals(listOf(EnvVar("TU_DEBUG", "sysmem")), ds.envVars)
        assertEquals(old, old.forTitle("PPSA23566"))
        assertEquals(old, old.forTitle(null))
        val flags = LaunchArgs.forGame("/g", Resolution.HD_720, titleId = "PPSA01341")
        for (key in listOf("KYTY_DS_RESERVE_PM4=1", "KYTY_DS_SRT_PROJECT_USER_DATA=1",
            "KYTY_DS_SCALAR_READBACK=0", "KYTY_DS_READBACK_LEAD=1", "KYTY_DS_DEFER_COUNTER=1",
            "KYTY_DS_OMIT_EMPTY_COMPUTE=1", "KYTY_DS_SRT_BATCH_COMPARE=1")) {
            assertEquals(1, flags.count { it == key })
            assertFalse(LaunchArgs.forGame("/g", Resolution.HD_720, titleId = "PPSA23566").contains(key))
        }
    }

    @Test fun guestResolutionNeverStacksWithHostScale() {
        val saved = GameSettings(resolution = Resolution.FULL_HD_1080, renderScale = RenderScale.HALF)
        for (title in listOf("PPSA01341", "PPSA23566")) {
            val actual = LaunchOptions.resolve(Resolution.HD_720, true, true, saved,
                globalRenderScale = RenderScale.THIRD, titleId = title)
            assertEquals(Resolution.HD_720, actual.resolution)
            assertEquals(RenderScale.NATIVE, actual.renderScale)
        }
        val other = LaunchOptions.resolve(Resolution.HD_720, true, true, saved, titleId = "PPSA10112")
        assertEquals(Resolution.FULL_HD_1080, other.resolution)
        assertEquals(RenderScale.HALF, other.renderScale)
    }
}
