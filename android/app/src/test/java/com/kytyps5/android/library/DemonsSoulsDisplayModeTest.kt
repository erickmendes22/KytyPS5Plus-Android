package com.kytyps5.android.library

import java.io.File
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test

class DemonsSoulsDisplayModeTest {
    // Sparse ELF with the exact 1.07 CVar registrations, string addresses
    // and consuming machine-code witnesses. This fixture also reproduces
    // the old config so migration never overwrites unknown user edits.
    private fun productionFixture(root: File): File {
        val codeVa = 0x920000
        val codeOffset = 0x1000
        val codeSize = 0x300000
        val dataVa = 0x23c0000
        val dataOffset = 0x301000
        val dataSize = 0x140000
        val image = ByteArray(dataOffset + dataSize)
        val elf = java.nio.ByteBuffer.wrap(image).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        elf.put(byteArrayOf(0x7f, 0x45, 0x4c, 0x46, 2, 1))
        elf.putLong(0x20, 64L)
        elf.putShort(0x36, 56)
        elf.putShort(0x38, 2)
        for ((i, seg) in listOf(Triple(codeVa, codeOffset, codeSize),
                Triple(dataVa, dataOffset, dataSize)).withIndex()) {
            val pos = 64 + i * 56
            elf.putInt(pos, 1)
            elf.putInt(pos + 4, if (i == 0) 5 else 4)
            elf.putLong(pos + 8, seg.second.toLong())
            elf.putLong(pos + 16, seg.first.toLong())
            elf.putLong(pos + 32, seg.third.toLong())
        }
        fun bytes(hex: String) = hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
        for ((va, hex, name) in listOf(
            Triple(0x945cc3, "488d05d4a1a801", "r_enableSpotShadows"),
            Triple(0x9476eb, "488d05d842aa01", "r_enableCascadeShadows"),
            Triple(0x947101, "488d05a124b601", "r_contactShadowsEnabled"),
            Triple(0x945e62, "488d05c0b2af01", "r_enableAmbientShadowing"),
            Triple(0x945fe5, "488d057b35b601", "r_enableAmbientShadowingLocalLightSource"),
            Triple(0x945f64, "488d050c8aab01", "r_enableAmbientShadowingReflectionOcclusion"),
            Triple(0x94d2fe, "488d0506abab01", "r_ssrMaxIterations"),
            Triple(0x94ce97, "488d05271bab01", "r_ssrMethod"),
            Triple(0x94cc9c, "488d055132a801", "r_enableIBL"),
            Triple(0x94d5d7, "488d053029a801", "r_enableIBLOcclusion"),
            Triple(0x95d971, "488d051ebfa701", "showParticle"),
            Triple(0x95d9f2, "488d05f8b4b701", "showParticleModels"),
            Triple(0x960536, "488d0566bcb801", "r_waterEnableSim"),
            Triple(0x9604b5, "488d055609b101", "r_waterEnableGeo"),
            Triple(0x97421d, "488d058312a801", "r_projectedDecalEnable"),
            Triple(0x95d37d, "488d05615ab201", "r_windSimEnable"),
            Triple(0x961da7, "488d059be1a601", "r_tessellationFadeOutStart"),
            Triple(0x961e44, "488d055960aa01", "r_tessellationFadeOutRange"),
        )) {
            val sig = bytes(hex)
            sig.copyInto(image, codeOffset + va - codeVa)
            val disp = java.nio.ByteBuffer.wrap(sig).order(java.nio.ByteOrder.LITTLE_ENDIAN).getInt(3)
            (name + '\u0000').toByteArray().copyInto(image, dataOffset + va + 7 + disp - dataVa)
        }
        for ((va, sig) in listOf(
            0x94cebb to "c745bc00000000c745b802000000",
            0x9d5143 to "448ba0880700004585e40f8433010000",
            0x9d6052 to "83b888070000010f8584000000488d5d",
            0x9d6941 to "0fb683680700008b8b880700000fb6b37207000083f001",
            0x9d6748 to "84c0755141837f0c00754a488d05ae45",
            0xa07a0d to "488d0df2b6a701",
            0xa07a55 to "e876ecfcff",
            0x9cf314 to "4180bd0c010000010f85d8030000488b",
            0x9d15af to "410fb68d0c0100000fb6d28d0c510fb6",
            0x9cff26 to "80b80f010000010f853dfdffff488b43",
            0x9d1579 to "410fb6b50e010000410fb6bd34010000",
            0x9e005e to "4180bf9100000001488b80d80a000048",
            0x9e0521 to "4180bf9100000001488b80d80a000048",
            0x9e3d1b to "80b891000000017529c5f857c0c5f82e",
            0xa0b15f to "80b8cd000000010f857d010000488b85",
            0xa0bd6d to "80b8cd00000001759a488d358b865502",
            0xa11300 to "80b8cd000000017514488b85d8fdffff",
            0xab1b1f to "80b9cd000000010f8544fcffffc5fc10",
            0x9d5fb6 to "4180be710700000175494c8d7dc0488d",
            0x94d314 to "c78550ffffff01000000c745bc00010000",
            0xbfb2f1 to "8b8a9c07000041898e14020000",
            0xa6a3e9 to "80b829090000000f84c3000000",
            0xa0f67f to "4180bd28090000010f850c010000",
            0xa0b2e9 to "80b8f0000000014c89ad80feffff0f85",
            0xa0c1ed to "80b8f00000000175aa496387201a0000",
            0xa10e46 to "80b8f0000000010f85a00300004889bd",
            0xaafb75 to "80b8f0000000017538c4c17a10873002",
            0xaafe48 to "80b8f0000000010f85a8000000c4c17a",
        )) bytes(sig).copyInto(image, codeOffset + va - codeVa)
        "SpotShadows\u0000".toByteArray().copyInto(image, dataOffset + 0x24c621b - dataVa)
        "RenderSpecularIBL\u0000".toByteArray().copyInto(image, dataOffset + 0x2483106 - dataVa)
        return File(root, "eboot.bin").apply { writeBytes(image) }
    }

    @Test fun exactSsrAndRemainingShadowPatchesAreIndependentAndReversible() {
        val root = Files.createTempDirectory("ds-988-patches").toFile()
        try {
            val eboot = productionFixture(root)
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+r_ssrMethod = 1\n+r_ssrMaxIterations = 128\n+GIEnableSky = true\n+keep=1\n"
            config.writeText(original)
            val expected = listOf(
            Triple(0x9d5143L, "448ba0880700004585e40f8433010000", "41bc0000000090"),
            Triple(0x9d6052L, "83b888070000010f8584000000488d5d", "803dcd01af0101"),
            Triple(0x9d6941L, "0fb683680700008b8b880700000fb6b37207000083f001", "b8000000009090b90000000090"),
            Triple(0x9d6748L, "84c0755141837f0c00754a488d05ae45", "84c0755141837f0c009090"),
            Triple(0x9cf314L, "4180bd0c010000010f85d8030000488b", "803d0b6faf010190"),
            Triple(0x9d15afL, "410fb68d0c0100000fb6d28d0c510fb6", "b900000000909090"),
            Triple(0x9cff26L, "80b80f010000010f853dfdffff488b43", "803df962af0101"),
            Triple(0x9d1579L, "410fb6b50e010000410fb6bd34010000", "be00000000909090"),
            Triple(0x9e005eL, "4180bf9100000001488b80d80a000048", "803dc161ae010190"),
            Triple(0x9e0521L, "4180bf9100000001488b80d80a000048", "803dfe5cae010190"),
            Triple(0x9e3d1bL, "80b891000000017529c5f857c0c5f82e", "803d0425ae0101"),
            Triple(0x9d5fb6L, "4180be710700000175494c8d7dc0488d", "803d6902af010190"),
            Triple(0xa0b15fL, "80b8cd000000010f857d010000488b85", "803dc0b0ab0101"),
            Triple(0xa0bd6dL, "80b8cd00000001759a488d358b865502", "803db2a4ab0101"),
            Triple(0xa11300L, "80b8cd000000017514488b85d8fdffff", "803d1f4fab0101"),
            Triple(0xab1b1fL, "80b9cd000000010f8544fcffffc5fc10", "803d0047a10101"),
            )
            for (mask in listOf(1,3,2,0)) {
                val noSsr = mask and 1 != 0
                val noShadows = mask and 2 != 0
                val result = DemonsSoulsDisplayMode.configureGamePatches(root, false,
                    noSsr = noSsr, noRemainingShadows = noShadows)
                assertTrue(result.message, result.ok)
                val text = config.readText()
                assertEquals(noSsr, text.contains("+r_ssrMethod = 0"))
                assertEquals(noShadows, text.contains("+r_contactShadowsEnabled = false"))
                assertEquals(noShadows, text.contains("+r_enableAmbientShadowing = false"))
                assertEquals(noShadows, text.contains("+r_enableAmbientShadowingLocalLightSource = false"))
                assertEquals(noShadows, text.contains("+r_enableAmbientShadowingReflectionOcclusion = false"))
                assertFalse(text.contains("r_enableAmbientShadowingOcclusionCull"))
                assertTrue(text.contains("+GIEnableSky = true") && text.contains("+r_ssrMaxIterations = 128"))
                if (mask == 0) { assertEquals(original, text); continue }
                val prepared = DemonsSoulsFirstBootPatch.prepare(root, root, firstBoot = false,
                    noSsr = noSsr, noRemainingShadows = noShadows)
                assertNotNull(prepared.error, prepared.path)
                val mods = org.json.JSONObject(prepared.path!!.readText()).getJSONArray("mods")
                val chosen = expected.filterIndexed { i, _ -> if (i < 4) noSsr else noShadows }
                assertEquals(chosen.size, mods.length())
                for ((i, entry) in chosen.withIndex()) {
                    val (va, sig, replacement) = entry
                    val write = mods.getJSONObject(i).getJSONArray("memory").getJSONObject(0)
                    assertEquals(va.toString(16), write.getString("offset"))
                    assertEquals(sig, write.getString("off"))
                    assertEquals(replacement + sig.substring(replacement.length), write.getString("on"))
                }
            }
            // Both toggles can coexist. Each byte range must have one writer.
            val both = DemonsSoulsFirstBootPatch.prepare(root, root, firstBoot = false,
                noSpotShadows = true, noRemainingShadows = true, noSsr = true)
            assertNotNull(both.error, both.path)
            val all = org.json.JSONObject(both.path!!.readText()).getJSONArray("mods")
            val spans = (0 until all.length()).map { i ->
                val write = all.getJSONObject(i).getJSONArray("memory").getJSONObject(0)
                val address = write.getString("offset").toLong(16)
                address to (address + write.getString("off").length / 2)
            }.sortedBy { it.first }
            assertTrue(spans.zipWithNext().all { (a, b) -> a.second <= b.first })
            for (address in listOf(0xa0b15fL, 0xa0bd6dL, 0xa11300L, 0xab1b1fL))
                assertEquals(1, spans.count { it.first == address })
            // Upgrade the prior managed profile without changing the original backup.
            assertTrue(DemonsSoulsDisplayMode.configureGamePatches(root, false, noRemainingShadows = true).ok)
            config.writeText(config.readText().replace("+r_enableAmbientShadowingLocalLightSource = false\n", "")
                .replace("+r_enableAmbientShadowingReflectionOcclusion = false\n", ""))
            assertTrue(DemonsSoulsDisplayMode.configureGamePatches(root, false, noRemainingShadows = true).ok)
            assertTrue(config.readText().contains("+r_enableAmbientShadowingLocalLightSource = false"))
            assertTrue(DemonsSoulsDisplayMode.configureGamePatches(root, false).ok)
            assertEquals(original, config.readText())
            java.io.RandomAccessFile(eboot, "rw").use {
                it.seek(0x1000L + 0x9d6948L - 0x920000L); it.writeByte(0)
            }
            assertNull(DemonsSoulsFirstBootPatch.prepare(root, root, firstBoot = false, noSsr = true).path)
            assertFalse(DemonsSoulsDisplayMode.configureGamePatches(root, false, noSsr = true).ok)
            assertEquals(original, config.readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun productionProfilesCutOnlySelectedGroupsAndRestoreLegacyConfigs() {
        val root = Files.createTempDirectory("ds-four-game-patches").toFile()
        try {
            val eboot = productionFixture(root)
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+r_Wants4K = WantsHigh\n+r_ssrMaxIterations = 128\n+fog_enable = true\n+keep=1\n"
            config.writeText(original)
            val old = DemonsSoulsDisplayMode.configure(root, true, shadows = true,
                particles = true, decals = true, wind = true, water = true)
            assertTrue(old.message, old.ok)
            for (mask in (0 until 16).reversed()) {
                val perf = mask and 1 != 0
                val shadows = mask and 2 != 0
                val particles = mask and 4 != 0
                val water = mask and 8 != 0
                val result = DemonsSoulsDisplayMode.configureGamePatches(root, perf,
                    shadows = shadows, particles = particles, water = water)
                assertTrue(result.message, result.ok)
                val text = config.readText()
                assertEquals(shadows, text.contains("+r_enableAmbientShadowing = false"))
                assertEquals(shadows, text.contains("+r_enableSpotShadows = false"))
                assertEquals(shadows, text.contains("+r_enableCascadeShadows = false"))
                assertEquals(shadows, text.contains("+r_contactShadowsEnabled = false"))
                assertTrue(text.contains("+r_ssrMaxIterations = " + if (shadows) "32" else "128"))
                assertEquals(particles, text.contains("+showParticle = false"))
                assertEquals(particles, text.contains("+showParticleModels = false"))
                assertEquals(water, text.contains("+r_waterEnableSim = false"))
                assertEquals(water, text.contains("+r_waterEnableGeo = false"))
                assertFalse(text.contains("r_projectedDecalEnable") || text.contains("r_windSimEnable"))
                assertTrue(text.contains("+fog_enable = true") && text.contains("+keep=1"))
                assertEquals(perf, text.contains("WantsPerf"))
                assertFalse(DemonsSoulsDisplayMode.configureGamePatches(root, perf,
                    shadows = shadows, particles = particles, water = water).changed)
            }
            assertEquals(original, config.readText())
            // Reject a different consuming instruction even if its name and registration match.
            java.io.RandomAccessFile(eboot, "rw").use { raf ->
                raf.seek(0x1000L + 0xa0f67fL - 0x920000L)
                raf.writeByte(0)
            }
            val refused = DemonsSoulsDisplayMode.configureGamePatches(root, true, water = true)
            assertFalse(refused.ok)
            assertEquals(original, config.readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun newIndependentProfilesKeepWaterGeometryAndRestoreOriginal() {
        val root = Files.createTempDirectory("ds-independent-cuts").toFile()
        try {
            productionFixture(root)
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+r_waterEnableGeo = true\n+r_ssrMaxIterations = 128\n+r_tessellationFadeOutStart = 100\n+r_tessellationFadeOutRange = 40\n"
            config.writeText(original)
            for (mask in (0 until 32).reversed()) {
                val water = mask and 1 != 0
                val staticWater = mask and 2 != 0
                val shadows = mask and 4 != 0
                val ssr = mask and 8 != 0
                val tess = mask and 16 != 0
                val result = DemonsSoulsDisplayMode.configureGamePatches(root, false, shadows = shadows,
                    water = water, staticWater = staticWater, ssr16 = ssr, tessellationDistance = tess)
                assertTrue(result.message, result.ok)
                val actual = config.readText()
                assertEquals(water, actual.contains("+r_waterEnableGeo = false"))
                assertEquals(water || staticWater, actual.contains("+r_waterEnableSim = false"))
                assertTrue(actual.contains("+r_ssrMaxIterations = " + if (ssr) "16" else if (shadows) "32" else "128"))
                assertTrue(actual.contains("+r_tessellationFadeOutStart = " + if (tess) "60" else "100"))
                assertTrue(actual.contains("+r_tessellationFadeOutRange = 40"))
                assertFalse(DemonsSoulsDisplayMode.configureGamePatches(root, false, shadows = shadows,
                    water = water, staticWater = staticWater, ssr16 = ssr, tessellationDistance = tess).changed)
            }
            assertEquals(original, config.readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun groupedMenuRestoresFullWaterCutAndSsr16WithLegacyMigration() {
        val root = Files.createTempDirectory("ds-grouped-patches").toFile()
        try {
            productionFixture(root)
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+r_waterEnableGeo = true\n+r_ssrMethod = 1\n+r_ssrMaxIterations = 128\n+GIEnableSky = true\n+fog_enable = true\n+r_tessellationFadeOutStart = 100\n"
            config.writeText(original)
            // Recreate #1018's exact installed all-on graphical profile.
            // The fixture's original SSR key exists, so restoring 128 removes
            // the historical shadow cap without changing its key/order.
            assertTrue(DemonsSoulsDisplayMode.configureGamePatches(root,false,shadows=true,
                particles=true,staticWater=true,tessellationDistance=true,noSsr=true,noRemainingShadows=true).ok)
            assertTrue(config.readText().contains("+r_ssrMaxIterations = 32"))
            config.writeText(config.readText().replace("+r_ssrMaxIterations = 32", "+r_ssrMaxIterations = 128"))
            for(mask in (0 until 16).reversed()) {
                val perf=mask and 1 != 0; val shadows=mask and 2 != 0
                val reflections=mask and 4 != 0; val details=mask and 8 != 0
                val r=DemonsSoulsDisplayMode.configureGroupedGamePatches(root,perf,
                    shadows=shadows,reflectionsWater=reflections,details=details)
                assertTrue(r.message,r.ok)
                val text=config.readText()
                assertEquals(shadows,text.contains("+r_enableSpotShadows = false"))
                assertEquals(shadows,text.contains("+r_enableAmbientShadowingLocalLightSource = false"))
                assertEquals(reflections,text.contains("+r_waterEnableSim = false"))
                assertEquals(reflections,text.contains("+r_ssrMethod = 0"))
                assertEquals(details,text.contains("+showParticle = false"))
                assertTrue(text.contains("+r_tessellationFadeOutStart = "+if(details) "60" else "100"))
                assertTrue(text.contains("+r_waterEnableGeo = "+if(reflections) "false" else "true"))
                assertTrue(text.contains("+r_ssrMaxIterations = "+if(reflections) "16" else "128"))
                assertTrue(text.contains("+GIEnableSky = true") && text.contains("+fog_enable = true"))
                assertFalse(DemonsSoulsDisplayMode.configureGroupedGamePatches(root,perf,
                    shadows=shadows,reflectionsWater=reflections,details=details).changed)
            }
            assertEquals(original,config.readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun existingLowerSsrLimitNeverIncreasesAndUnknownEditsAreRefused() {
        val root = Files.createTempDirectory("ds-ssr-cap").toFile()
        try {
            productionFixture(root)
            val misc = File(root, "misc").apply { mkdirs() }
            val config = File(misc, "renderconfig_ps5_perf.txt")
            val original = "+r_ssrMaxIterations = 16\n+keep=1\n"
            config.writeText(original)
            val result = DemonsSoulsDisplayMode.configureGamePatches(root, false, shadows = true)
            assertTrue(result.message, result.ok)
            assertTrue(config.readText().contains("+r_ssrMaxIterations = 16"))
            config.appendText("+user_change = true\n")
            val modified = config.readText()
            assertFalse(DemonsSoulsDisplayMode.configureGamePatches(root, false).ok)
            assertEquals(modified, config.readText())
        } finally { root.deleteRecursively() }
    }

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
