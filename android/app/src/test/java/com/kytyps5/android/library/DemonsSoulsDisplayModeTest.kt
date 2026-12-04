package com.kytyps5.android.library

import java.io.File
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test

class DemonsSoulsDisplayModeTest {
    @Test fun visualPassesApplyIndependentlyAndRestoreExistingProfiles() {
        val root = Files.createTempDirectory("ds-visual-passes").toFile()
        try {
            val image = java.nio.ByteBuffer.allocate(0x2000).order(java.nio.ByteOrder.LITTLE_ENDIAN)
            image.put(byteArrayOf(0x7f, 0x45, 0x4c, 0x46, 2, 1))
            image.putLong(0x20, 64L)
            image.putShort(0x36, 56)
            val sites = listOf(
                Triple(0x97421d, "488d058312a801", "r_projectedDecalEnable"),
                Triple(0x95d37d, "488d05615ab201", "r_windSimEnable"),
                Triple(0x960536, "488d0566bcb801", "r_waterEnableSim"),
                Triple(0x95f52d, "488d05f35ea901", "fog_enable"),
                Triple(0x95f7b2, "488d05136ab301", "fog_apply"),
                Triple(0x945e62, "488d05c0b2af01", "r_enableAmbientShadowing"),
                Triple(0x92111c, "488d05e3adbc01", "r_bloomEnable"),
            )
            // Each class of probes must occupy one PT_LOAD. Use sparse file segments.
            image.putShort(0x38, 2)
            val codeVa = 0x920000
            val dataVa = 0x23c0000
            val codeOffset = 0x1000
            val dataOffset = 0x70000
            val data = ByteArray(0x1b0000)
            for ((index, segment) in listOf(Triple(codeVa, codeOffset, 0x60000), Triple(dataVa, dataOffset, 0x140000)).withIndex()) {
                val header = 64 + index * 56
                image.putInt(header, 1)
                image.putInt(header + 4, if (index == 0) 5 else 4)
                image.putLong(header + 8, segment.second.toLong())
                image.putLong(header + 16, segment.first.toLong())
                image.putLong(header + 32, segment.third.toLong())
            }
            image.array().copyInto(data, endIndex = 176)
            for ((va, hex, key) in sites) {
                val signature = hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
                signature.copyInto(data, codeOffset + va - codeVa)
                val disp = java.nio.ByteBuffer.wrap(signature).order(java.nio.ByteOrder.LITTLE_ENDIAN).getInt(3)
                key.toByteArray().copyInto(data, dataOffset + va + 7 + disp - dataVa)
            }
            File(root, "eboot.bin").writeBytes(data)
            val misc = File(root, "misc").apply { mkdirs() }
            val profile = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+fog_enable = true\n+keep=1\n"
            profile.writeText(original)
            for (mask in listOf(1, 7, 8, 16, 32, 63, 2, 4, 0)) {
                val result = DemonsSoulsDisplayMode.configure(root, false,
                    fog = mask and 1 != 0, ambient = mask and 2 != 0, bloom = mask and 4 != 0,
                    decals = mask and 8 != 0, wind = mask and 16 != 0, water = mask and 32 != 0)
                assertTrue(result.message, result.ok)
                for ((index, site) in sites.withIndex()) {
                    val bit = listOf(8, 16, 32, 1, 1, 2, 4)[index]
                    assertEquals(mask and bit != 0, profile.readText().contains("+" + site.third + " = false"))
                }
            }
            assertEquals(original, profile.readText())
            // A real upgrade from an older fog patch must restore the original
            // atmospheric setting without keeping fog disabled.
            assertTrue(DemonsSoulsDisplayMode.configure(root, true, fog = true).ok)
            assertTrue(profile.readText().contains("+fog_enable = false"))
            val restored = DemonsSoulsDisplayMode.configure(root, true, fog = false)
            assertTrue(restored.message, restored.ok)
            assertTrue(profile.readText().contains("+fog_enable = true"))
            assertFalse(profile.readText().contains("+fog_apply = false"))
        } finally { root.deleteRecursively() }
    }

    @Test fun replacesAllKnownModesAndRestoresOriginals() {
        val root = Files.createTempDirectory("ds-1080").toFile()
        try {
            val misc = File(root, "misc").apply { mkdirs() }
            val configs = listOf(
                "renderconfig_ps5_high.txt" to "+r_Wants4K = WantsSuperHigh\r\n+keep=1\r\n",
                "renderconfig_ps5_perf.txt" to "+r_Wants4K=WantsHigh\n+keep=2\n",
                "renderconfig_ps5_charactercreator.txt" to "+r_Wants4K = WantsSuperHigh\n"
            )
            configs.forEach { (name, content) -> File(misc, name).writeText(content) }
            val enabled = DemonsSoulsDisplayMode.configure(root, true)
            assertTrue(enabled.message, enabled.ok)
            assertTrue(enabled.changed)
            configs.forEach { (name, content) ->
                val config = File(misc, name)
                assertTrue(config.readText().contains("WantsPerf"))
                assertFalse(config.readText().contains("WantsSuperHigh"))
                assertEquals(content, File(misc, name + ".kytyps5-original").readText())
            }
            assertFalse(DemonsSoulsDisplayMode.configure(root, true).changed)
            val disabled = DemonsSoulsDisplayMode.configure(root, false)
            assertTrue(disabled.message, disabled.ok)
            configs.forEach { (name, content) -> assertEquals(content, File(misc, name).readText()) }
            assertFalse(DemonsSoulsDisplayMode.configure(root, false).changed)
            assertTrue(DemonsSoulsDisplayMode.configure(root, true).ok)
        } finally { root.deleteRecursively() }
    }

    @Test fun neverOverwritesExternallyChangedFile() {
        val root = Files.createTempDirectory("ds-display-safety").toFile()
        try {
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_high.txt").apply {
                writeText("+r_Wants4K=WantsHigh\n")
            }
            assertTrue(DemonsSoulsDisplayMode.configure(root, true).ok)
            config.writeText("+r_Wants4K = WantsOff\n+userEdited=true")
            val refusal = DemonsSoulsDisplayMode.configure(root, false)
            assertFalse(refusal.ok)
            assertTrue(config.readText().contains("userEdited=true"))
            assertEquals("+r_Wants4K=WantsHigh\n",
                File(misc, config.name + ".kytyps5-original").readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun explicit720pRequiresRenderConfigs() {
        val root = Files.createTempDirectory("ds-720-missing").toFile()
        try {
            assertFalse(DemonsSoulsDisplayMode.configure(root, true, requirePerfFiles = true).ok)
        } finally { root.deleteRecursively() }
    }

    @Test fun graphicsOptionsRefuseUnverifiedExecutable() {
        val root = Files.createTempDirectory("ds-lite-unknown").toFile()
        try {
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_perf.txt").apply { writeText("+r_Wants4K=WantsPerf\n") }
            assertFalse(DemonsSoulsDisplayMode.configure(root, true, liteGeometry = true).ok)
            assertEquals("+r_Wants4K=WantsPerf\n", config.readText())
            assertFalse(File(misc, config.name + ".kytyps5-original").exists())
        } finally { root.deleteRecursively() }
    }

    @Test fun missingAndUnrelatedFilesAreLeftUntouched() {
        val root = Files.createTempDirectory("ds-display-other").toFile()
        try {
            assertTrue(DemonsSoulsDisplayMode.configure(root, true).ok)
            val misc = File(root, "misc").apply { mkdirs() }
            val other = File(misc, "renderconfig_ps4_base.txt").apply {
                writeText("+r_Wants4K = WantsSuperHigh\n")
            }
            assertTrue(DemonsSoulsDisplayMode.configure(root, true).ok)
            assertEquals("+r_Wants4K = WantsSuperHigh\n", other.readText())
        } finally { root.deleteRecursively() }
    }
}
