package com.kytyps5.android.library

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.file.Files
import java.nio.file.StandardCopyOption

/**
 * Opt-in, memory-only first-boot flow patches for Demon's Souls PPSA01341 01.007.000.
 * Ported from Supermedo/KytyPS5-SuperMedo/tools/local/demons-souls-patch.py.
 *
 * Never edits eboot.bin, saves, or game assets. The checked signatures must
 * match *all three* PC reference sites, or no cheat JSON is generated.
 * The native GamePatch loader independently revalidates exact original bytes,
 * TITLE_ID, APP_VER and process before patching guest memory at boot.
 */
object DemonsSoulsFirstBootPatch {
    private const val VERSION = "01.007.000"
    private const val TITLE = "PPSA01341"
    private const val OUT = "demons-souls-first-boot-1.07.json"

    private data class Site(val label: String, val va: Long, val length: Int, val signature: String,
                            val replacementOffset: Int, val replacement: ByteArray)

    private val firstBootSites = listOf(
        Site("skip character-creation transition", 0x7c0a4fL, 32,
             "498b3fb8011f0afa488d3532e16d02488d55d0", 0x17, ByteArray(5) { 0x90.toByte() }),
        Site("skip new-profile language/brightness/settings screens", 0x7c9254L, 16,
             "c7430c2d000000498b07483b45d8", 3, byteArrayOf(0x1b, 0, 0, 0)),
        Site("suppress fallback language transition", 0x7c930cL, 32,
             "488d35e520b402b8011f0afa488d55cc488945cce8ab946100", 0x14,
             ByteArray(5) { 0x90.toByte() }),
    )

    // Mode 1 loads presentation 1920x1080 and internal 1600x900.
    // Redirect only the second RIP-relative load to an existing 1280x720 pair.
    private val internal720Sites = listOf(
        Site("720p mode-1 display setter", 0x90a65bL, 16,
             "c5fb100dadd1be01c5fb1005c5ebbe01", 12, hexBytes("05a5be01")),
        Site("720p mode-1 display constructor", 0x90b1c0L, 16,
             "c5fb100d48c6be01c5fb100560e0be01", 12, hexBytes("a099be01")),
    )
    private val sombrasSites = listOf(
        Site("Desativar sombras de luzes locais 1", 0xa0b2e9L, 16, "80b8f0000000014c89ad80feffff0f85", 0, hexBytes("803d36afab0101")),
        Site("Desativar sombras de luzes locais 2", 0xa0c1edL, 16, "80b8f00000000175aa496387201a0000", 0, hexBytes("803d32a0ab0101")),
        Site("Desativar sombras de luzes locais 3", 0xa10e46L, 16, "80b8f0000000010f85a00300004889bd", 0, hexBytes("803dd953ab0101")),
        Site("Desativar sombras de luzes locais 4", 0xaafb75L, 16, "80b8f0000000017538c4c17a10873002", 0, hexBytes("803daa66a10101")),
        Site("Desativar sombras de luzes locais 5", 0xaafe48L, 16, "80b8f0000000010f85a8000000c4c17a", 0, hexBytes("803dd763a10101")),
        Site("Sombras em cascata a0b15f", 0xa0b15fL, 16, "80b8cd000000010f857d010000488b85", 0, hexBytes("803dc0b0ab0101")),
        Site("Sombras em cascata a0bd6d", 0xa0bd6dL, 16, "80b8cd00000001759a488d358b865502", 0, hexBytes("803db2a4ab0101")),
        Site("Sombras em cascata a11300", 0xa11300L, 16, "80b8cd000000017514488b85d8fdffff", 0, hexBytes("803d1f4fab0101")),
        Site("Sombras em cascata ab1b1f", 0xab1b1fL, 16, "80b9cd000000010f8544fcffffc5fc10", 0, hexBytes("803d0047a10101")),
    )

    private val particulasSites = listOf(
        Site("Desativar passes de partículas 1", 0xa980a7L, 16, "80b870080000010f858c010000488d05", 0, hexBytes("803d2263990101")),
        Site("Desativar passes de partículas 2", 0xa98297L, 16, "80b870080000010f859c010000488d05", 0, hexBytes("803d3261990101")),
        Site("Desativar passes de partículas 3", 0xa9af85L, 16, "80bb70080000010f85820a00004489c0", 0, hexBytes("803d4434990101")),
        Site("Desativar passes de partículas 4", 0xa9c7f5L, 16, "80b870080000010f858501000080b882", 0, hexBytes("803dd41b990101")),
    )

    // Preserve native focus and persistent direction. Cap only the radius
    // operands consumed by the native sphere solver and radial adjustment.
    // Never write e0/c0/d0, context+160 or the source radius fields.
    // The idle poll thunk owns [0x08000000,0x08004000).
    private const val CAMERA_CAVE = 0x08004000L
    private val cameraSites = listOf(
        Site("Camera: inclinacao original 35 graus sem realimentacao", 0x18db5eL, 9,
             "c5f05cd0c5fa104a0c", 0, hexBytes("e99d64e70790909090")),
        Site("Camera: leitura de raio desejado limitada", 0x18dce4L, 8,
             "c5fa10a07c010000", 0, hexBytes("c57829fc90909090")),
        Site("Camera: atualizacao direta com limites preservados", 0x18f106L, 13,
             "80ba2c010000000f8552080000", 0, hexBytes("e93550e7079090909090909090")),
        Site("Camera: leitura radial final limitada", 0x18fa5dL, 9,
             "c4e279188874010000", 0, hexBytes("e91e49e70790909090")),
    )
    // Assembled from tests/manual/ds_camera_pitch_patch.S.
    private val cameraCode = hexBytes("c5f05cd0c57a10b87c010000f64775020f84da000000f64774080f85d0000000f78720010000ffffff7f0f85c000000080b82c010000000f85b300000080b860020000000f85a60000006683b862020000000f8598000000f78004030000ffffff7f0f8588000000c5fa102d90000000c5f82ea8d40100007a767774c5f82ea8d8010000726ac5e8c2ea03c4e2790eed755ec4c37917d0014181e0ffffff7f4181f80000807f7348c4c37917d00341f7c0ffffff7f7539c5e8c6eaaac5ea59f2c4e251b9f5c5f82e353b0000007221c5f82e35350000007717c5ca51f6c5ca59351f000000c4e36921d610e910020000c5fa104a0ce96d9a18f8660f1f440000aa611c3fcd40333fbd37863520bcbe4c90909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909080ba2c010000000f854101000041f64675020f843b01000041f64674080f853001000041f78620010000ffffff7f0f851f01000080ba60020000000f85120100006683ba62020000000f8504010000f78204030000ffffff7f0f85f400000080ba98020000000f85e7000000c5fa100d4cffffffc5f82e8ad40100000f8ad10000000f87cb000000c5f82e8ad80100000f82bd000000c5f85c8ac0000000c5f0c2d103c4e2790ed20f85a5000000c4e37917c803a9ffffff7f0f8594000000c5f0c6d1aac5f259d9c4e269b9dac5f82e1df3feffff727cc5f82e1dedfeffff7772c5fa16d1c5d857e4c5f82ed47664c5ea59d2c5e2592565000000c5f82ed47252c5e259255b000000c5f82ed47744c5fa10aaa4010000c5f82eaaa80100007a32410f97c0c5fa10b2b8010000c5f82eb2bc0100007a1c7608c5fa11b2bc0100004584c07408c5fa11aaa8010000e9d2b618f8e97bae18f80f1f84000000000088d8f13edd3f023f90909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090c5782e3d680100000f86e2fdffffc5782e3d5e0100000f87d4fdffffc5f810bf60010000c5c05cbf80010000c4c37917f80341f7c0ffffff7f0f85b1fdffffc4634140c771c5782e052b0100000f8a9dfdffff0f8797fdffffc57a103d0f010000e98afdffff9090909090909090909090909090909090909090909090909090c5fa10887401000041f64675020f84c500000041f64674080f85ba00000041f78620010000ffffff7f0f85a900000080b82c010000000f859c00000080b860020000000f858f0000006683b862020000000f8581000000f78004030000ffffff7f757580b89802000000756cc5fa103d0cfdffffc5f82eb8d40100007a5a7758c5f82eb8d8010000724ec5f82e0d5e0000007644c5f82e0d58000000773ac4c17810be60010000c4c1405cbe80010000c4e37917f903f7c1ffffff7f751ac4e34140ff71c5f82e3d2c0000007a0a7708c5fa100d18000000c4e27918c9e904b618f866662e0f1f8400000000000f1f0000004040000080420000f240")

    // Witnesses: target producer, collision, native direct branch, look-at,
    // input, transition and unmodified finalizer.
    private val cameraWitnesses = listOf(
        Ps5ExecutableMapping.Probe(0x18c4daL, hexBytes("c5f8108090000000c5f85c8360020000c4e279189b90000000c5f81088e0000000c5f8c6d0e8c5f8c6c0edc5e859d3c5f859c3c5f0c6d9e8c5f0c6c9edc5e014c0c5e814c9c5f858c1c5f81180e0000000")),
        Ps5ExecutableMapping.Probe(0x18db30L, hexBytes("5541574156415453488b07488d150e693802c5")),
        Ps5ExecutableMapping.Probe(0x196f3bL, hexBytes("4889dfe89d64ffff4889dfe8e56bffff4889dfe8cd6effff4889dfe87581ffff")),
        Ps5ExecutableMapping.Probe(0x18db42L, hexBytes("c5f81080c0000000c5f81088e0000000c5fa6f22c5fa7e5a048b4a08")),
        Ps5ExecutableMapping.Probe(0x18de04L, hexBytes("c5f81180f00000005b415c415e415f5d")),
        Ps5ExecutableMapping.Probe(0x18de46L, hexBytes("49c787c8020000000000008b4774a801750d41c687980200")),
        Ps5ExecutableMapping.Probe(0x18e96bL, hexBytes("c68198020000014531f6e995")),
        Ps5ExecutableMapping.Probe(0x18f15aL, hexBytes("c5fa1082a4010000c5f82e82a80100007608c5fa1182a8010000c5fa1082b8010000c5f82e82bc0100007608c5fa1182bc010000")),
        Ps5ExecutableMapping.Probe(0x191e75L, hexBytes("80b8610200000175178b80d402000085c079284d89c64189f7e84df21500eb158b80d002000085c07911")),
        Ps5ExecutableMapping.Probe(0x18f1a2L, hexBytes("c5f81082d0000000c5f8109af0000000")),
        Ps5ExecutableMapping.Probe(0x18f974L, hexBytes("488d7a10a808480f44ce4881c2c0000000c5f81001c5f8114590e86d020000c5")),
        Ps5ExecutableMapping.Probe(0x18fc00L, hexBytes("554889e5415741564154534881eca00000")),
        Ps5ExecutableMapping.Probe(0x196f82L, hexBytes("48837b10007469f643758074634c")),
        Ps5ExecutableMapping.Probe(0x196ffdL, hexBytes("e87e9cffff")),
        Ps5ExecutableMapping.Probe(0x18d0d3L, hexBytes("c5f2598b20010000c5fa598324010000")),
        Ps5ExecutableMapping.Probe(0x18fac9L, hexBytes("c5fa108b04030000c5f82ec80f86f300")),
        Ps5ExecutableMapping.Probe(0x18b65bL, hexBytes("c5f81180b0000000488b03c5f81080b0000000c5f8118380010000c5f81080b0000000")),
        Ps5ExecutableMapping.Probe(0x18c496L, hexBytes("c5f8118360010000c5f8108360010000c5f81180d0000000c5f8108360010000488b03c5f81180c0000000")),
        Ps5ExecutableMapping.Probe(0x19262fL, hexBytes("c5fa108b3c010000c5fb109338010000c5fa11887c010000")),
        Ps5ExecutableMapping.Probe(0x18fa5dL, hexBytes("c4e279188874010000c5f8c6d0e8c5f8c6c0edc5f82e3574ee")),
    )

    private val resolutionData = listOf(
        Ps5ExecutableMapping.Probe(0x24f4b70L, hexBytes("00050000d0020000")),
        Ps5ExecutableMapping.Probe(0x24f9230L, hexBytes("4006000084030000")),
        Ps5ExecutableMapping.Probe(0x24f7810L, hexBytes("8007000038040000")),
        Ps5ExecutableMapping.Probe(0x250eb08L, hexBytes("53bb3ffe")),
        Ps5ExecutableMapping.Probe(0x250eb1cL, hexBytes("a4c63ffe")),
    )

    data class Result(val path: File? = null, val error: String? = null, val verifiedMapping: String? = null)

    fun prepare(gameDir: File, outputDir: File, firstBoot: Boolean = true,
                internal720p: Boolean = false, noSpotShadows: Boolean = false,
                noParticles: Boolean = false, cameraDown: Boolean = false): Result {
        val sites = (if (firstBoot) firstBootSites else emptyList()) +
            (if (internal720p) internal720Sites else emptyList()) +
            (if (noSpotShadows) sombrasSites else emptyList()) +
            (if (noParticles) particulasSites else emptyList()) +
            (if (cameraDown) cameraSites else emptyList())
        if (sites.isEmpty()) return Result(error = "No selected Demon's Souls memory patches")
        val candidates = listOf(File(gameDir, "decrypted/eboot.bin"), File(gameDir, "eboot.bin"))
        val errors = mutableListOf<String>()
        for (eboot in candidates) {
            if (!eboot.isFile || !eboot.canRead()) continue
            try {
                val patches = JSONArray()
                var verifiedMapping = ""
                RandomAccessFile(eboot, "r").use { raf ->
                    val mapping = Ps5ExecutableMapping.locate(
                        raf, sites.map { Ps5ExecutableMapping.Probe(it.va, hexBytes(it.signature)) } +
                            (if (cameraDown) cameraWitnesses else emptyList())
                    )
                    val constants = buildList {
                        if (noSpotShadows) add(Ps5ExecutableMapping.Probe(0x24c621bL, "SpotShadows\u0000".toByteArray()))
                        if (noParticles) add(Ps5ExecutableMapping.Probe(0x242e3c0L, "ParticleLighting\u0000".toByteArray()))
                    }
                    if (constants.isNotEmpty()) Ps5ExecutableMapping.locate(raf, constants, 4L)
                    if (internal720p) Ps5ExecutableMapping.locate(raf, resolutionData, 4L)
                    verifiedMapping = mapping.format + ", executable file base 0x" +
                        mapping.fileBase.toString(16) + " (${sites.size + if (cameraDown) cameraWitnesses.size else 0} verified code signatures" +
                        (if (internal720p) ", five verified resolution/table data signatures)" else ")")
                    for (site in sites) {
                        val offset = mapping.fileOffset(site.va)
                        if (offset + site.length > raf.length()) {
                            throw IllegalArgumentException("short eboot at 0x" + offset.toString(16))
                        }
                        val original = ByteArray(site.length)
                        raf.seek(offset)
                        raf.readFully(original)
                        val expected = hexBytes(site.signature)
                        if (!original.copyOfRange(0, expected.size).contentEquals(expected)) {
                            throw IllegalArgumentException(site.label + ": eboot signature mismatch at VA 0x" +
                                site.va.toString(16))
                        }
                        val modified = original.clone()
                        site.replacement.copyInto(modified, destinationOffset = site.replacementOffset)
                        if (original.contentEquals(modified)) throw IllegalArgumentException("patch has no effect")
                        val write = JSONObject().put("offset", site.va.toString(16))
                            .put("off", toHex(original)).put("on", toHex(modified))
                        patches.put(JSONObject().put("name", site.label).put("enabled", true)
                            .put("memory", JSONArray().put(write)))
                    }
                    if (cameraDown) {
                        require(mapping.virtualBase == 0L) { "Unexpected camera code base" }
                        val write = JSONObject().put("offset", CAMERA_CAVE.toString(16))
                            .put("off", "00".repeat(cameraCode.size)).put("on", toHex(cameraCode))
                        patches.put(JSONObject().put("name", "Camera: orbita nativa e pagina exclusiva")
                            .put("enabled", true).put("memory", JSONArray().put(write)))
                    }
                }
                outputDir.mkdirs()
                if (!outputDir.isDirectory) return Result(error = "Cannot create private patch directory")
                val output = File(outputDir, if (internal720p) "demons-souls-graphics-1.07.json" else OUT)
                val patch = JSONObject().put("id", TITLE).put("version", VERSION)
                    .put("process", "eboot.bin").put("mods", patches).toString(2) + "\n"
                val temp = File.createTempFile(".ds-boot-", ".json", outputDir)
                try {
                    FileOutputStream(temp).use {
                        it.write(patch.toByteArray(Charsets.UTF_8))
                        it.fd.sync()
                    }
                    Files.move(temp.toPath(), output.toPath(), StandardCopyOption.REPLACE_EXISTING)
                } finally { temp.delete() }
                return Result(path = output, verifiedMapping = verifiedMapping)
            } catch (error: Exception) {
                errors.add(eboot.name + ": " + (error.message ?: error.javaClass.simpleName))
            }
        }
        return Result(error = if (errors.isEmpty())
            "No readable decrypted eboot.bin found. This patch needs the PS5 1.07 executable."
            else errors.joinToString("; "))
    }

    private fun hexBytes(s: String): ByteArray {
        require(s.length % 2 == 0)
        return ByteArray(s.length / 2) { i -> s.substring(i * 2, i * 2 + 2).toInt(16).toByte() }
    }

    private fun toHex(bytes: ByteArray): String {
        val hex = "0123456789abcdef"
        return buildString(bytes.size * 2) {
            for (b in bytes) {
                val n = b.toInt() and 255
                append(hex[n ushr 4])
                append(hex[n and 15])
            }
        }
    }
}
