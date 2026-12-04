package com.kytyps5.android.library

import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

class DemonsSoulsFirstBootPatchTest {
    private val sites = listOf(
        0x7c0a4fL to "498b3fb8011f0afa488d3532e16d02488d55d0",
        0x7c9254L to "c7430c2d000000498b07483b45d8",
        0x7c930cL to "488d35e520b402b8011f0afa488d55cc488945cce8ab946100",
    )
    private val cameraSites = listOf(
        0x18c802L to "c7803001000000000000c5fa108034010000",
        0x18c888L to "c7806c02000000000000c5fa108070020000",
        0x18d49cL to "488d5d904889dfe8489bfeff",
    )
    private val cameraWitnesses = listOf(
        0x196dd4L to "c5fb108030010000c5fb118310010000",
        0x196e4dL to "c5f8108090000000c5f8118360020000",
        0x18b4b6L to "c5fa7fa890000000",
        0x18c4daL to "c5f8108090000000c5f85c8360020000c4e279189b9000",
        0x18bef5L to "44888318010000899320010000898b24010000",
        0x18d0d3L to "c5f2598b20010000c5fa598324010000",
        0x18c8f8L to "4c89f7c5fa118030010000c5fa108034010000",
    )
    private val codeLength = 0x7cb000L

    private fun le64(number: Long): ByteArray =
        ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putLong(number).array()
    private fun le16(number: Int): ByteArray =
        ByteBuffer.allocate(2).order(ByteOrder.LITTLE_ENDIAN).putShort(number.toShort()).array()
    private fun le32(number: Int): ByteArray =
        ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(number).array()

    /**
     * Synthetic, sparse PS5 SELF with the same segment geometry as the supplied
     * 43.6 MiB file: embedded ELF at 0x60 (two SELF entries), ELF p_offset=0x4000,
     * actual executable bytes at SELF physical offset 0xfe50.
     */
    private fun createExecutable(file: File, self: Boolean, valid: Boolean = true) {
        val elfStart = if (self) 0x60L else 0L
        val dataStart = if (self) 0xfe50L else 0x4000L
        RandomAccessFile(file, "rw").use { raf ->
            raf.setLength(dataStart + codeLength)
            if (self) {
                raf.seek(0)
                raf.write(byteArrayOf(0x4f, 0x15, 0x3d, 0x1d))
                raf.seek(0x18)
                raf.write(le16(2))
                raf.seek(0x40 + 8)
                raf.write(le64(dataStart))
                raf.write(le64(codeLength))
            }
            raf.seek(elfStart)
            raf.write(byteArrayOf(0x7f, 0x45, 0x4c, 0x46, 2, 1))
            raf.seek(elfStart + 0x20)
            raf.write(le64(0x40L)) // e_phoff
            raf.seek(elfStart + 0x36)
            raf.write(le16(56))
            raf.write(le16(1))
            raf.seek(elfStart + 0x40)
            raf.write(le32(1)) // PT_LOAD
            raf.write(le32(1)) // PF_X
            raf.write(le64(0x4000L)) // ELF p_offset is NOT physical SELF offset
            raf.write(le64(0)) // p_vaddr
            raf.write(le64(0)) // p_paddr
            raf.write(le64(codeLength)) // p_filesz
            raf.write(le64(codeLength)) // p_memsz
            raf.write(le64(0x4000))
            if (valid) {
                for ((va, signature) in sites + cameraSites + cameraWitnesses) {
                    raf.seek(dataStart + va)
                    raf.write(signature.chunked(2).map { it.toInt(16).toByte() }.toByteArray())
                }
            }
        }
    }

    private fun verifyPatch(file: File, out: File, expectedFormat: String, expectedBase: String) {
        val result = DemonsSoulsFirstBootPatch.prepare(file.parentFile!!, out)
        assertNull(result.error)
        assertTrue(result.verifiedMapping!!.contains(expectedFormat))
        assertTrue(result.verifiedMapping!!.contains(expectedBase))
        val json = JSONObject(requireNotNull(result.path).readText())
        assertEquals("PPSA01341", json.getString("id"))
        assertEquals("01.007.000", json.getString("version"))
        assertEquals("eboot.bin", json.getString("process"))
        val patches = json.getJSONArray("mods")
        assertEquals(3, patches.length())
        assertEquals("9090909090",
            patches.getJSONObject(0).getJSONArray("memory").getJSONObject(0).getString("on").substring(46,56))
        assertTrue(patches.getJSONObject(1).getJSONArray("memory").getJSONObject(0)
            .getString("on").startsWith("c7430c1b000000"))
        assertEquals("9090909090",
            patches.getJSONObject(2).getJSONArray("memory").getJSONObject(0).getString("on").substring(40,50))
    }

    @Test
    fun ps5SelfUsesPhysicalOffsetNotElfPOffset() {
        val folder = Files.createTempDirectory("kyty-self-patch").toFile()
        try {
            val eboot = File(folder, "eboot.bin")
            createExecutable(eboot, self = true)
            verifyPatch(eboot, File(folder, "patches"), "PS5 SELF", "0xfe50")
        } finally { folder.deleteRecursively() }
    }

    @Test
    fun decryptedElfUsesProgramHeaderPOffset() {
        val folder = Files.createTempDirectory("kyty-elf-patch").toFile()
        try {
            val eboot = File(folder, "eboot.bin")
            createExecutable(eboot, self = false)
            verifyPatch(eboot, File(folder, "patches"), "decrypted ELF", "0x4000")
        } finally { folder.deleteRecursively() }
    }

    @Test
    fun cameraOnlyRequiresAllSignaturesAndAllocatesSeparateCave() {
        val folder = Files.createTempDirectory("kyty-ds-camera").toFile()
        try {
            val eboot = File(folder, "eboot.bin")
            createExecutable(eboot, self = true)
            val out = File(folder, "patches")
            val original = eboot.readBytes()
            val result = DemonsSoulsFirstBootPatch.prepare(folder, out, firstBoot = false, cameraDown = true)
            assertNull(result.error)
            val mods = JSONObject(requireNotNull(result.path).readText()).getJSONArray("mods")
            assertEquals(4, mods.length())
            fun write(i: Int) = mods.getJSONObject(i).getJSONArray("memory").getJSONObject(0)
            assertEquals("c78030010000aa611c3fc5fa108034010000", write(0).getString("on"))
            assertEquals("c7806c020000aa611c3fc5fa108070020000", write(1).getString("on"))
            assertEquals("e95f2be7079090e8489bfeff", write(2).getString("on"))
            assertEquals("8000000", write(3).getString("offset"))
            assertEquals(1032, write(3).getString("on").length)
            assertEquals("00".repeat(516), write(3).getString("off"))
            assertTrue(result.verifiedMapping!!.contains("10 verified code signatures"))
            // Refuse when an input producer changes even if patch bytes still match.
            RandomAccessFile(eboot, "rw").use { raf ->
                raf.seek(0xfe50L + 0x196dd4L)
                raf.writeByte(0)
            }
            assertNull(DemonsSoulsFirstBootPatch.prepare(folder, File(folder, "bad-producer"),
                firstBoot = false, cameraDown = true).path)
            createExecutable(eboot, self = true)
            assertTrue(original.contentEquals(eboot.readBytes()))
            // A mismatched hook is not partially applied.
            RandomAccessFile(eboot, "rw").use { raf ->
                raf.seek(0xfe50L + 0x18d49cL)
                raf.writeByte(0)
            }
            assertNull(DemonsSoulsFirstBootPatch.prepare(folder, File(folder, "bad"),
                firstBoot = false, cameraDown = true).path)
            assertNull(DemonsSoulsFirstBootPatch.prepare(folder, File(folder, "off"),
                firstBoot = false, cameraDown = false).path)
        } finally { folder.deleteRecursively() }
    }

    @Test
    fun refusesMismatchedExecutableWithoutWritingPatch() {
        val folder = Files.createTempDirectory("kyty-ds-mismatch").toFile()
        try {
            val eboot = File(folder, "eboot.bin")
            createExecutable(eboot, self = true, valid = false)
            val out = File(folder, "patches")
            val result = DemonsSoulsFirstBootPatch.prepare(folder, out)
            assertNotNull(result.error)
            assertNull(result.path)
            assertFalse(File(out, "demons-souls-first-boot-1.07.json").exists())
        } finally { folder.deleteRecursively() }
    }
}
