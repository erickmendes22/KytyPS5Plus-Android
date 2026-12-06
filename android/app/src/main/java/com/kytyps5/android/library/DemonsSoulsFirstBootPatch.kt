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
    // #988, exact PPSA01341 1.07 SELF. Use the game's normal disabled-state
    // branches and variant bits; keep diffuse IBL, GI, and the native depth targets.
    // RIP-relative compares target the immutable NUL of SpotShadows at 0x24c6226.
    private val ssrOffSites = listOf(
        Site("SSR dispatch", 0x9d5143L, 16, "448ba0880700004585e40f8433010000", 0, hexBytes("41bc0000000090")),
        Site("SSR preparation", 0x9d6052L, 16, "83b888070000010f8584000000488d5d", 0, hexBytes("803dcd01af0101")),
        // One contiguous checked write: the IBL and SSR selectors are adjacent.
        // This is the SPECULAR pass, not the diffuse IBL/GI producer.
        Site("Specular IBL and SSR disabled variant", 0x9d6941L, 23, "0fb683680700008b8b880700000fb6b37207000083f001", 0, hexBytes("b8000000009090b90000000090")),
        // SSR dispatch returns false in the disabled state. Suppress the
        // candidate-count JNE, keeping the original no-candidate path with
        // resource publication and common epilogue, not an early RET.
        Site("Specular IBL native no-candidate path", 0x9d6748L, 16, "84c0755141837f0c00754a488d05ae45", 0, hexBytes("84c0755141837f0c009090")),
    )
    private val remainingShadowSites = listOf(
        Site("Ambient shadow pass", 0x9cf314L, 16, "4180bd0c010000010f85d8030000488b", 0, hexBytes("803d0b6faf010190")),
        Site("Ambient shadow consumer", 0x9d15afL, 16, "410fb68d0c0100000fb6d28d0c510fb6", 0, hexBytes("b900000000909090")),
        Site("Ambient local light source list", 0x9cff26L, 16, "80b80f010000010f853dfdffff488b43", 0, hexBytes("803df962af0101")),
        Site("Ambient reflection occlusion variant", 0x9d1579L, 16, "410fb6b50e010000410fb6bd34010000", 0, hexBytes("be00000000909090")),
        Site("Contact shadow variant 1", 0x9e005eL, 16, "4180bf9100000001488b80d80a000048", 0, hexBytes("803dc161ae010190")),
        Site("Contact shadow variant 2", 0x9e0521L, 16, "4180bf9100000001488b80d80a000048", 0, hexBytes("803dfe5cae010190")),
        Site("Contact shadow predicate", 0x9e3d1bL, 16, "80b891000000017529c5f857c0c5f82e", 0, hexBytes("803d0425ae0101")),
        Site("IBL occlusion optional preparation", 0x9d5fb6L, 16, "4180be710700000175494c8d7dc0488d", 0, hexBytes("803d6902af010190")),
    )
    // Shared between the two opt-in shadow controls; emit each address once.
    private val cascadeShadowSites = listOf(
        Site("Sombras em cascata a0b15f", 0xa0b15fL, 16, "80b8cd000000010f857d010000488b85", 0, hexBytes("803dc0b0ab0101")),
        Site("Sombras em cascata a0bd6d", 0xa0bd6dL, 16, "80b8cd00000001759a488d358b865502", 0, hexBytes("803db2a4ab0101")),
        Site("Sombras em cascata a11300", 0xa11300L, 16, "80b8cd000000017514488b85d8fdffff", 0, hexBytes("803d1f4fab0101")),
        Site("Sombras em cascata ab1b1f", 0xab1b1fL, 16, "80b9cd000000010f8544fcffffc5fc10", 0, hexBytes("803d0047a10101")),
    )
    private val sombrasSites = listOf(
        Site("Desativar sombras de luzes locais 1", 0xa0b2e9L, 16, "80b8f0000000014c89ad80feffff0f85", 0, hexBytes("803d36afab0101")),
        Site("Desativar sombras de luzes locais 2", 0xa0c1edL, 16, "80b8f00000000175aa496387201a0000", 0, hexBytes("803d32a0ab0101")),
        Site("Desativar sombras de luzes locais 3", 0xa10e46L, 16, "80b8f0000000010f85a00300004889bd", 0, hexBytes("803dd953ab0101")),
        Site("Desativar sombras de luzes locais 4", 0xaafb75L, 16, "80b8f0000000017538c4c17a10873002", 0, hexBytes("803daa66a10101")),
        Site("Desativar sombras de luzes locais 5", 0xaafe48L, 16, "80b8f0000000010f85a8000000c4c17a", 0, hexBytes("803dd763a10101")),
    )

    private val particulasSites = listOf(
        Site("Desativar passes de partículas 1", 0xa980a7L, 16, "80b870080000010f858c010000488d05", 0, hexBytes("803d2263990101")),
        Site("Desativar passes de partículas 2", 0xa98297L, 16, "80b870080000010f859c010000488d05", 0, hexBytes("803d3261990101")),
        Site("Desativar passes de partículas 3", 0xa9af85L, 16, "80bb70080000010f85820a00004489c0", 0, hexBytes("803d4434990101")),
        Site("Desativar passes de partículas 4", 0xa9c7f5L, 16, "80b870080000010f858501000080b882", 0, hexBytes("803dd41b990101")),
    )

    // Construct a fixed 3-unit eye around the native subject pivot before
    // native collision. Use that same pivot only as the look-at argument.
    // Ignore dynamic radial history for a verified fixed pose, but honor
    // shorter native preemptive collision samples. No persistent target writes.
    // A set collision flag alone is not proof of a changed eye: certify f0 first,
    // preserving the original collision fallback if certification fails.
    // The idle poll thunk owns [0x08000000,0x08004000).
    private const val CAMERA_CAVE = 0x08004000L
    private val cameraSites = listOf(
        Site("Camera: orbita fixa 35 graus sem realimentacao", 0x18db5eL, 9,
             "c5f05cd0c5fa104a0c", 0, hexBytes("e99d64e70790909090")),
        Site("Camera: foco e distancia fixos apos colisao", 0x18f106L, 13,
             "80ba2c010000000f8552080000", 0, hexBytes("e93550e7079090909090909090")),
    )
    // Assembled from tests/manual/ds_camera_pitch_patch.S.
    private val cameraCode = hexBytes("c5f05cd0f64775020f84da000000f64774080f85d0000000f78720010000ffffff7f0f85c000000080b82c010000000f85b300000080b860020000000f85a60000006683b862020000000f8598000000f78004030000ffffff7f0f8588000000c5fa102d98000000c5f82ea8d40100007a767774c5f82ea8d8010000726ac5e8c2ea03c4e2790eed755ec4c37917d0014181e0ffffff7f4181f80000807f7348c4c37917d00341f7c0ffffff7f7539c5e8c6eaaac5ea59f2c4e251b9f5c5f82e35430000007221c5f82e353d0000007717e92a040000c5ca51f6c5ca593522000000c4e36921d610c5fa104a0ce9759a18f866662e0f1f8400000000000f1f00aa611c3fcd40333fbd37863520bcbe4c90909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909080ba2c010000000f850b02000041f64675020f840502000041f64674080f85fa01000041f78620010000ffffff7f0f85e901000080ba60020000000f85dc0100006683ba62020000000f85ce010000f78204030000ffffff7f0f85be01000080ba98020000010f87b1010000c5fa100d4cffffffc5f82e8ad40100000f8a9b0100000f8795010000c5f82e8ad80100000f82870100004531c9c5fa10927c010000c5f82e15330400000f82a4000000c5f82e15290400000f8796000000c4c178108e80010000c5f05c92c0000000c4e37917d003a9ffffff7f7578c4e36940d271c5f82e15fb0300007a687766c5f85cc9c5fa1025df03000049837e1000742941f64674207422c5fa10aaf8020000c5c857f6c5f82eee7a3a720ec5f82e2db9030000722ec5da5de5c5da59e4c4e37140d171c5ea5cd4c5e8541581030000c5f82e15a10300007a0a770841b901000000eb08e9e8000000909090c5f0c2d103c4e2790ed20f85b2000000c4e37917c803a9ffffff7f0f85a1000000c5f0c6d1aac5f259d9c4e269b9dac5f82e1d36feffff0f8285000000c5f82e1d2cfeffff777bc5fa16d1c5d857e4c5f82ed4766dc5ea59d2c5e2592574000000c5f82ed4725bc5e259256a000000c5f82ed4774dc5fa10aaa4010000c5f82eaaa80100007a3b410f97c0c5fa10b2b8010000c5f82eb2bc0100007a257608c5fa11b2bc0100004584c07408c5fa11aaa80100004585c90f8577020000e908b618f8e9b1ad18f866662e0f1f8400000000000f1f0088d8f13edd3f023f909090909090909080ba980200000075d4c5f85c8ac0000000e905ffffff9090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090c5fa10b87c010000c5f82e3d0c0100000f82c0fbffffc5f82e3d020100000f87b2fbffffc5f810af80010000c5d05cf8c4c37917f80341f7c0ffffff7f0f8593fbffffc4e34140ff71c5f82e3dd30000000f8a7ffbffff0f8779fbffffc57a100db300000048837f10007432f6477420742cc5fa10b8f8020000c4413857c0c4c1782ef80f8a4cfbffff7212c5f82e3d880000000f823cfbffffc5325dcfc5ca51f6c5b2593d66000000c5c25efec4e27918ffc56859c7c5b2593d55000000c4633921c710c4c15058c0e9359818f8488d7a10488d7590498d9680010000e81db618f8c5f8104590498b06c5f8118000010000e9cab418f80f1f840000000000ffffff7fffffff7fffffff7fffffff7ff3b3513fe8d5123f000040400000803e00008042000080426f12033b")

    // Gameplay uses only the two verified camera hooks and their original code.
    private val cameraPayload = cameraCode

    // Witnesses: target producer, collision, native direct branch, look-at,
    // input, transition and unmodified finalizer.
    private val cameraWitnesses = listOf(
        Ps5ExecutableMapping.Probe(0x18dce4L, hexBytes("c5fa10a07c010000")),
        Ps5ExecutableMapping.Probe(0x18b8caL, hexBytes("c5fa1088f8020000c5f25ddac5dac2c906c4e3614aca10c5f25cc8c4e279998b88000000c5fa1188740100")),
        Ps5ExecutableMapping.Probe(0x190765L, hexBytes("c780f8020000000080bf")),
        Ps5ExecutableMapping.Probe(0x190795L, hexBytes("c5fa1080f8020000c57a10b078010000c5f82ef8760cc57829f0c57a")),
        Ps5ExecutableMapping.Probe(0x190c62L, hexBytes("c5fa1188f8020000")),
        Ps5ExecutableMapping.Probe(0x190d5fL, hexBytes("c5fa118174010000")),
        Ps5ExecutableMapping.Probe(0x18f965L, hexBytes("418b4674488d8af0000000488d7590488d7a10a808480f44ce4881c2c0")),
        Ps5ExecutableMapping.Probe(0x18f993L, hexBytes("c5f8104590498b06c5f811800001000041f64674800f841401")),
        Ps5ExecutableMapping.Probe(0x18fac2L, hexBytes("498b1ec5f857c0c5fa108b04030000c5f82ec80f86f3000000")),
        Ps5ExecutableMapping.Probe(0x196f5bL, hexBytes("4c8b3b488db3800100004889df498d9700010000e87c95ffff48898390010000")),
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
                noParticles: Boolean = false, cameraDown: Boolean = false,
                noSsr: Boolean = false, noRemainingShadows: Boolean = false,
                noLocalLightShadows: Boolean = false): Result {
        val sites = (if (firstBoot) firstBootSites else emptyList()) +
            (if (internal720p) internal720Sites else emptyList()) +
            (if (noSpotShadows || noLocalLightShadows) sombrasSites else emptyList()) +
            (if (noParticles) particulasSites else emptyList()) +
            (if (cameraDown) cameraSites else emptyList()) +
            (if (noSsr) ssrOffSites else emptyList()) +
            (if (noRemainingShadows) remainingShadowSites else emptyList()) +
            (if (noSpotShadows || noRemainingShadows) cascadeShadowSites else emptyList())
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
                            (if (cameraDown) cameraWitnesses else emptyList()) + buildList {
                            if (noSsr) {
                                add(Ps5ExecutableMapping.Probe(0x94ce97L, hexBytes("488d05271bab01")))
                                add(Ps5ExecutableMapping.Probe(0x94cebbL, hexBytes("c745bc00000000c745b802000000")))
                                add(Ps5ExecutableMapping.Probe(0x94cc9cL, hexBytes("488d055132a801")))
                                add(Ps5ExecutableMapping.Probe(0xa07a0dL, hexBytes("488d0df2b6a701")))
                                add(Ps5ExecutableMapping.Probe(0xa07a55L, hexBytes("e876ecfcff")))
                            }
                            if (noRemainingShadows) {
                                add(Ps5ExecutableMapping.Probe(0x945e62L, hexBytes("488d05c0b2af01")))
                                add(Ps5ExecutableMapping.Probe(0x945fe5L, hexBytes("488d057b35b601")))
                                add(Ps5ExecutableMapping.Probe(0x945f64L, hexBytes("488d050c8aab01")))
                                add(Ps5ExecutableMapping.Probe(0x947101L, hexBytes("488d05a124b601")))
                                add(Ps5ExecutableMapping.Probe(0x9476ebL, hexBytes("488d05d842aa01")))
                                add(Ps5ExecutableMapping.Probe(0x94d5d7L, hexBytes("488d053029a801")))
                            }
                        }
                    )
                    val constants = buildList {
                        if (noSpotShadows || noLocalLightShadows || noSsr || noRemainingShadows) add(Ps5ExecutableMapping.Probe(0x24c621bL, "SpotShadows\u0000".toByteArray()))
                        if (noSsr) {
                            add(Ps5ExecutableMapping.Probe(0x23fe9c5L, "r_ssrMethod\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x23cfef4L, "r_enableIBL\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x2483106L, "RenderSpecularIBL\u0000".toByteArray()))
                        }
                        if (noRemainingShadows) {
                            add(Ps5ExecutableMapping.Probe(0x2441129L, "r_enableAmbientShadowing\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x24a9567L, "r_enableAmbientShadowingLocalLightSource\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x23fe977L, "r_enableAmbientShadowingReflectionOcclusion\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x24a95a9L, "r_contactShadowsEnabled\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x23eb9caL, "r_enableCascadeShadows\u0000".toByteArray()))
                            add(Ps5ExecutableMapping.Probe(0x23cff0eL, "r_enableIBLOcclusion\u0000".toByteArray()))
                        }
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
                            .put("off", "00".repeat(cameraPayload.size)).put("on", toHex(cameraPayload))
                        patches.put(JSONObject().put("name", "Camera: distancia fixa")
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
