package com.kytyps5.android.library

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test

class DemonsSoulsFogMigrationTest {
    private fun fixture(root: File) {
        val codeVa = 0x950000
        val codeOffset = 0x1000
        val dataVa = 0x23c0000
        val dataOffset = 0x20000
        val image = ByteArray(dataOffset + 0x130000)
        val elf = ByteBuffer.wrap(image).order(ByteOrder.LITTLE_ENDIAN)
        elf.put(byteArrayOf(0x7f, 0x45, 0x4c, 0x46, 2, 1))
        elf.putLong(0x20, 64L)
        elf.putShort(0x36, 56)
        elf.putShort(0x38, 2)
        for ((index, seg) in listOf(Triple(codeVa, codeOffset, 0x10000),
                Triple(dataVa, dataOffset, 0x130000)).withIndex()) {
            val pos = 64 + index * 56
            elf.putInt(pos, 1)
            elf.putInt(pos + 4, if (index == 0) 5 else 4)
            elf.putLong(pos + 8, seg.second.toLong())
            elf.putLong(pos + 16, seg.first.toLong())
            elf.putLong(pos + 32, seg.third.toLong())
        }
        for ((va, hex, key) in listOf(
            Triple(0x95d971, "488d051ebfa701", "showParticle"),
            Triple(0x95d9f2, "488d05f8b4b701", "showParticleModels"))) {
            val sig = hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
            sig.copyInto(image, codeOffset + va - codeVa)
            val disp = ByteBuffer.wrap(sig).order(ByteOrder.LITTLE_ENDIAN).getInt(3)
            (key + '\u0000').toByteArray().copyInto(image, dataOffset + va + 7 + disp - dataVa)
        }
        File(root, "eboot.bin").writeBytes(image)
    }

    @Test fun oldParticleAndAtmosphericCutsAreRestoredWithParticlesStillEnabled() {
        val root = Files.createTempDirectory("ds-fog-migration").toFile()
        try {
            fixture(root)
            val misc = File(root, "misc").apply { mkdirs() }
            val file = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+r_Wants4K = WantsHigh\n+fog_enable = true\n+fog_enableParticles = true\n+keep=1\n"
            File(misc, file.name + ".kytyps5-original").writeText(original)
            // Exact order emitted by build #922 with perf, particles and fog on.
            file.writeText("+r_Wants4K = WantsPerf\n+fog_enable = false\n+fog_enableParticles = false\n+keep=1\n" +
                "+showParticle = false\n+showParticleModels = false\n+fog_apply = false\n")
            val result = DemonsSoulsDisplayMode.configure(root, enabled = true, particles = true)
            assertTrue(result.message, result.ok)
            val expected = original.replace("WantsHigh", "WantsPerf") +
                "+showParticle = false\n+showParticleModels = false\n"
            assertEquals(expected, file.readText())
            assertFalse(DemonsSoulsDisplayMode.configure(root, enabled = true, particles = true).changed)
            assertTrue(DemonsSoulsDisplayMode.configure(root, enabled = false).ok)
            assertEquals(original, file.readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun refusesUnknownLegacyFogEditsRatherThanDestroyingThem() {
        val root = Files.createTempDirectory("ds-fog-unknown").toFile()
        try {
            val misc = File(root, "misc").apply { mkdirs() }
            val file = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+fog_enable = true\n"
            File(misc, file.name + ".kytyps5-original").writeText(original)
            val unknown = "+fog_enable = false\n+fog_apply = false\n+user_change = true\n"
            file.writeText(unknown)
            val result = DemonsSoulsDisplayMode.configure(root, enabled = false)
            assertFalse(result.ok)
            assertEquals(unknown, file.readText())
            assertEquals(original, File(misc, file.name + ".kytyps5-original").readText())
        } finally { root.deleteRecursively() }
    }
}
