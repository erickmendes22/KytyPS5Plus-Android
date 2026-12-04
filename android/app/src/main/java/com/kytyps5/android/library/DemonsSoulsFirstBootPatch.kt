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

    // Exact PPSA01341 v1.07 free-camera pitch sites. +35° is down in the
    // guest's forward-vector convention. Only replace the two ordinary zero
    // reset targets, and hook the final pitch consumer after original smoothing.
    private const val CAMERA_CAVE = 0x08000000L
    private val cameraSites = listOf(
        Site("Camera: inclinacao inicial 35 graus", 0x18c802L, 18,
             "c7803001000000000000c5fa108034010000", 6, hexBytes("aa611c3f")),
        Site("Camera: alvo de recentralizacao 35 graus", 0x18c888L, 18,
             "c7806c02000000000000c5fa108070020000", 6, hexBytes("aa611c3f")),
        Site("Camera: inclinacao estavel e adaptativa sem entrada vertical", 0x18d49cL, 12,
             "488d5d904889dfe8489bfeff", 0, hexBytes("e95f2be7079090")),
    )
    // x86-64 AVX, relative branches; source and native execution oracle in
    // tests/manual/ds_camera_pitch_patch_test.py. The cave is allocated outside
    // the module, never used as a destination for a blind in-module zero write.
    private val cameraCode = hexBytes("41f64675020f84b701000041f64674080f85ac01000080b860020000000f859f01000080b863020000000f859201000041f78620010000ffffff7f0f8581010000c5fa1088d4010000c5f97ec981e1ffffff7f81f90000807f0f83630100008b88d801000081e1ffffff7f81f90000807f0f834b010000c5f82e88d80100000f8a3d0100000f8237010000c4c17a109610010000c5f97ed181e1ffffff7f81f90000807f0f8318010000c4c17a105e44c5f97ed981e1ffffff7f81f90000807f0f83fc000000c5d857e4c5f82edc0f86ee000000c5fa100d04010000c5f810a090000000c4c1585ca660020000c5fa16ecc5d8c6f4aac5da59e4c4e249b9e6c5f97ee181e1ffffff7f81f90000807f7368c5f97ee981e1ffffff7f81f90000807f7356c5da51e4c5f82e25c90000007748c5d0543597000000c5f82e35b70000007736c5e25935a5000000c5ca5f35a1000000c5f82ee67220c5d25eecc5d2592d87000000c5d25f2d7b000000c5d25d2d6f000000c5f25ccdc5f25d88d4010000c5f25f88d8010000c5e2591d6b000000c5e25d1d67000000c5f25ccac4e26999cbc5f25d80d4010000c5fa5f80d8010000c5fa118030010000c5fa118040010000488d5d904889dfe9d5d218f86690ffffff7fffffff7fffffff7fffffff7faa611c3f920a863ec2b832be3333b33e0000003f0ad7a33b00000040000080400000803f")

    // Read-only probes of the producer/consumer contract. The previous-frame
    // pitch and subject displacement must belong to this exact camera layout.
    private val cameraWitnesses = listOf(
        Ps5ExecutableMapping.Probe(0x196dd4L, hexBytes("c5fb108030010000c5fb118310010000")),
        Ps5ExecutableMapping.Probe(0x196e4dL, hexBytes("c5f8108090000000c5f8118360020000")),
        Ps5ExecutableMapping.Probe(0x18b4b6L, hexBytes("c5fa7fa890000000")),
        Ps5ExecutableMapping.Probe(0x18c4daL, hexBytes("c5f8108090000000c5f85c8360020000c4e279189b9000")),
        Ps5ExecutableMapping.Probe(0x18bef5L, hexBytes("44888318010000899320010000898b24010000")),
        Ps5ExecutableMapping.Probe(0x18d0d3L, hexBytes("c5f2598b20010000c5fa598324010000")),
        Ps5ExecutableMapping.Probe(0x18c8f8L, hexBytes("4c89f7c5fa118030010000c5fa108034010000")),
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
                        patches.put(JSONObject().put("name", "Camera: inclinacao estavel 35 graus com compensacao de desnível")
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
