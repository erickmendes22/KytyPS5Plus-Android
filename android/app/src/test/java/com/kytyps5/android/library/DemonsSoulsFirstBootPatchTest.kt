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
        0x18db5eL to "c5f05cd0c5fa104a0c",
        0x18f106L to "80ba2c010000000f8552080000",
        0x191db5L to "e88668ffff",
        0x196f46L to "e8e56bffff",
        0x196f4eL to "e8cd6effff",
        0x196f56L to "e87581ffff",
        0x196ffdL to "e87e9cffff",
        0x191dcdL to "e86e4f0000",
        0x191e2aL to "e821f1ffff",
    )
    private val cameraWitnesses = listOf(
        0x18dce4L to "c5fa10a07c010000",
        0x18b8caL to "c5fa1088f8020000c5f25ddac5dac2c906c4e3614aca10c5f25cc8c4e279998b88000000c5fa1188740100",
        0x190765L to "c780f8020000000080bf",
        0x190795L to "c5fa1080f8020000c57a10b078010000c5f82ef8760cc57829f0c57a",
        0x190c62L to "c5fa1188f8020000",
        0x190d5fL to "c5fa118174010000",
        0x18f965L to "418b4674488d8af0000000488d7590488d7a10a808480f44ce4881c2c0",
        0x18f993L to "c5f8104590498b06c5f811800001000041f64674800f841401",
        0x18fac2L to "498b1ec5f857c0c5fa108b04030000c5f82ec80f86f3000000",
        0x196f5bL to "4c8b3b488db3800100004889df498d9700010000e87c95ffff48898390010000",
        0x18c4daL to "c5f8108090000000c5f85c8360020000c4e279189b90000000c5f81088e0000000c5f8c6d0e8c5f8c6c0edc5e859d3c5f859c3c5f0c6d9e8c5f0c6c9edc5e014c0c5e814c9c5f858c1c5f81180e0000000",
        0x18db30L to "5541574156415453488b07488d150e693802c5",
        0x196f3bL to "4889dfe89d64ffff4889dfe8e56bffff4889dfe8cd6effff4889dfe87581ffff",
        0x18db42L to "c5f81080c0000000c5f81088e0000000c5fa6f22c5fa7e5a048b4a08",
        0x18de04L to "c5f81180f00000005b415c415e415f5d",
        0x18de46L to "49c787c8020000000000008b4774a801750d41c687980200",
        0x18e96bL to "c68198020000014531f6e995",
        0x18f15aL to "c5fa1082a4010000c5f82e82a80100007608c5fa1182a8010000c5fa1082b8010000c5f82e82bc0100007608c5fa1182bc010000",
        0x191e75L to "80b8610200000175178b80d402000085c079284d89c64189f7e84df21500eb158b80d002000085c07911",
        0x18f1a2L to "c5f81082d0000000c5f8109af0000000",
        0x18f974L to "488d7a10a808480f44ce4881c2c0000000c5f81001c5f8114590e86d020000c5",
        0x18fc00L to "554889e5415741564154534881eca00000",
        0x196f82L to "48837b10007469f643758074634c",
        0x196ffdL to "e87e9cffff",
        0x18d0d3L to "c5f2598b20010000c5fa598324010000",
        0x18fac9L to "c5fa108b04030000c5f82ec80f86f300",
        0x18b65bL to "c5f81180b0000000488b03c5f81080b0000000c5f8118380010000c5f81080b0000000",
        0x18c496L to "c5f8118360010000c5f8108360010000c5f81180d0000000c5f8108360010000488b03c5f81180c0000000",
        0x19262fL to "c5fa108b3c010000c5fb109338010000c5fa11887c010000",
        0x18fa5dL to "c4e279188874010000c5f8c6d0e8c5f8c6c0edc5f82e3574ee",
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
            assertEquals(3, mods.length())
            fun write(i: Int) = mods.getJSONObject(i).getJSONArray("memory").getJSONObject(0)
            assertEquals("18db5e", write(0).getString("offset"))
            assertEquals("c5f05cd0c5fa104a0c", write(0).getString("off"))
            assertEquals("e99d64e70790909090", write(0).getString("on"))
            assertEquals("18f106", write(1).getString("offset"))
            assertEquals("80ba2c010000000f8552080000", write(1).getString("off"))
            assertEquals("e93550e7079090909090909090", write(1).getString("on"))
            assertEquals("8004000", write(2).getString("offset"))
            val payload = write(2).getString("on")
            assertEquals(3160, payload.length)
            assertEquals("00".repeat(1580), write(2).getString("off"))
            assertTrue(result.verifiedMapping!!.contains("32 verified code signatures"))
            assertEquals(0x8000000L + 0x4000L, write(2).getString("offset").toLong(16))
            assertFalse((0 until mods.length()).any {
                write(it).getString("offset") in listOf("18dce4", "18fa5d")
            })
            // Refuse when an input producer changes even if patch bytes still match.
            RandomAccessFile(eboot, "rw").use { raf ->
                raf.seek(0xfe50L + 0x18f974L)
                raf.writeByte(0)
            }
            assertNull(DemonsSoulsFirstBootPatch.prepare(folder, File(folder, "bad-producer"),
                firstBoot = false, cameraDown = true).path)
            createExecutable(eboot, self = true)
            assertTrue(original.contentEquals(eboot.readBytes()))
            // A mismatched hook is not partially applied.
            RandomAccessFile(eboot, "rw").use { raf ->
                raf.seek(0xfe50L + 0x18db5eL)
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
    @Test
    fun localShadowOnlyPreservesCascadeAndRejectsChangedSignature() {
        val folder = Files.createTempDirectory("kyty-ds-local-shadow").toFile()
        try {
            val executable = File(folder, "eboot.bin")
            val sites = listOf(
                0xa0b2e9L to "80b8f0000000014c89ad80feffff0f85",
                0xa0c1edL to "80b8f00000000175aa496387201a0000",
                0xa10e46L to "80b8f0000000010f85a00300004889bd",
                0xaafb75L to "80b8f0000000017538c4c17a10873002",
                0xaafe48L to "80b8f0000000010f85a8000000c4c17a",
            )
            // Sparse ELF with independent executable and read-only segments.
            val execBase=0x4000L
            val execSize=0xac0000L
            val roBase=0xad0000L
            val roVa=0x24c6000L
            RandomAccessFile(executable,"rw").use { raf ->
                raf.setLength(roBase+0x1000L)
                raf.write(byteArrayOf(0x7f,0x45,0x4c,0x46,2,1))
                raf.seek(0x20);raf.write(le64(0x40))
                raf.seek(0x36);raf.write(le16(56));raf.write(le16(2))
                fun ph(at:Long,flags:Int,base:Long,va:Long,length:Long) {
                    raf.seek(at);raf.write(le32(1));raf.write(le32(flags))
                    raf.write(le64(base));raf.write(le64(va));raf.write(le64(va))
                    raf.write(le64(length));raf.write(le64(length));raf.write(le64(0x1000))
                }
                ph(0x40,1,execBase,0,execSize)
                ph(0x78,4,roBase,roVa,0x1000)
                for((va,signature) in sites) {
                    raf.seek(execBase+va)
                    raf.write(signature.chunked(2).map { it.toInt(16).toByte() }.toByteArray())
                }
                raf.seek(roBase+0x21b);raf.write("SpotShadows\u0000".toByteArray())
            }
            val result=DemonsSoulsFirstBootPatch.prepare(folder,File(folder,"patches"),
                firstBoot=false,noLocalLightShadows=true)
            assertNull(result.error)
            val mods=JSONObject(requireNotNull(result.path).readText()).getJSONArray("mods")
            assertEquals(5,mods.length())
            val emitted=(0 until mods.length()).map {
                mods.getJSONObject(it).getJSONArray("memory").getJSONObject(0)
                    .getString("offset").toLong(16)
            }
            assertEquals(sites.map { it.first },emitted)
            RandomAccessFile(executable,"rw").use { raf ->
                raf.seek(execBase+sites.first().first);raf.writeByte(0)
            }
            assertNull(DemonsSoulsFirstBootPatch.prepare(folder,File(folder,"bad"),
                firstBoot=false,noLocalLightShadows=true).path)
        } finally { folder.deleteRecursively() }
    }

}
