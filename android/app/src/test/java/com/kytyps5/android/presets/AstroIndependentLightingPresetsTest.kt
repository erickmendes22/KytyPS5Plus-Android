package com.kytyps5.android.presets

import java.io.File
import java.security.MessageDigest
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AstroIndependentLightingPresetsTest {
    private val root = File("src/main/assets/presets/PPSA21564")
    private val catalog = PresetCatalog(DirectoryPresetSource(root.parentFile!!))

    @Test fun independentModsAndRetiredSelections() {
        val title = "PPSA21564"
        val active = GamePresets.activePerformancePresets(title, catalog.forTitle(title))
        val nonTiled = "astro_nontiled"
        val gi = "astro_disable_gi"
        assertEquals(setOf(nonTiled, gi, "astro_resolution_cap", "astro_resolution_cap_1009"), active.map { it.id }.toSet())
        val old = setOf("nonrt", "particle_screen_cull", "dof_optional")
        val original = JSONObject(File(root, "nonrt/launch/astro_nonrt.json").readText())
        for (ids in listOf(emptySet(), setOf(nonTiled), setOf(gi), setOf(nonTiled,gi))) {
            val selected = GamePresets.effectivePresetIds(title, ids + old)
            assertEquals(ids, selected)
            val mods = active.filter { it.id in selected }.map { preset ->
                assertNull(preset.launch.renderScale)
                assertTrue(preset.launch.env.isEmpty())
                val patch = JSONObject(File(root, "${preset.id}/launch/${preset.launch.gamePatch}").readText())
                assertEquals("01.007.000", patch.getString("version"))
                assertEquals(1, patch.getJSONArray("mods").length())
                val m = patch.getJSONArray("mods").getJSONObject(0).getJSONArray("memory").getJSONObject(0)
                val offset = m.getString("offset")
                assertEquals(if(preset.id==nonTiled) "0x73eb993" else "0x711d0b3", offset)
                if(preset.id==nonTiled) {
                    assertEquals("4584f60f84ed0800004531f64c8d3dea78a40141b430", m.getString("off"))
                    assertEquals("4584f6e9ee080000904531f64c8d3dea78a40141b430", m.getString("on"))
                } else {
                    assertEquals("0fb682800700008887e4050000",m.getString("off"))
                    assertEquals("b80000000090908887e4050000",m.getString("on"))
                }
                offset
            }
            assertEquals(ids.size, mods.toSet().size)
            assertEquals(nonTiled in ids, "0x73eb993" in mods)
            assertEquals(gi in ids, "0x711d0b3" in mods)
        }
        assertEquals(1,original.getJSONArray("mods").length())
    }

    @Test fun nativeMinimumPreservesHistoricalWritesAndOutputSettings() {
        val cap = "astro_resolution_cap"
        val reference = "astro_resolution_cap_1009"
        val nonTiled = "astro_nontiled"
        val gi = "astro_disable_gi"
        val active = GamePresets.activePerformancePresets("PPSA21564", catalog.forTitle("PPSA21564"))
        fun patchFile(id: String): File {
            val preset = active.single { it.id == id }
            assertNull(preset.launch.renderScale)
            assertTrue(preset.launch.env.isEmpty())
            return File(root, "$id/launch/${preset.launch.gamePatch}")
        }
        val legacy = patchFile(reference)
        val digest = MessageDigest.getInstance("SHA-256").digest(legacy.readBytes())
            .joinToString("") { "%02x".format(it.toInt() and 255) }
        assertEquals("98437e7388a0c7f9b884d2cd6b160df2384f1f1d853524086a057e6f70af8d3d", digest)
        fun mods(file: File): org.json.JSONArray {
            val json = JSONObject(file.readText())
            assertEquals("PPSA21564", json.getString("id"))
            assertEquals("01.007.000", json.getString("version"))
            assertEquals("eboot.bin", json.getString("process"))
            return json.getJSONArray("mods")
        }
        val historical = mods(legacy)
        val current = mods(patchFile(cap))
        assertEquals(1, historical.length())
        assertEquals(2, current.length())
        assertEquals(historical.getJSONObject(0).toString(), current.getJSONObject(0).toString())
        assertEquals(28, historical.getJSONObject(0).getJSONArray("memory").length())
        val selector = current.getJSONObject(1)
        assertTrue(selector.getBoolean("enabled"))
        val writes = selector.getJSONArray("memory")
        assertEquals(1, writes.length())
        val write = writes.getJSONObject(0)
        assertEquals("0xc5361e", write.getString("offset"))
        assertEquals("80b855a52f000074108b8030ae2f00", write.getString("off"))
        assertEquals("31c090909090909090909090909090", write.getString("on"))
        val occupied = mutableSetOf<Long>()
        for (file in listOf(patchFile(cap), patchFile(nonTiled), patchFile(gi))) {
            val mm = mods(file)
            for (j in 0 until mm.length()) {
                val ww = mm.getJSONObject(j).getJSONArray("memory")
                for (i in 0 until ww.length()) {
                    val w = ww.getJSONObject(i)
                    val off = w.getString("off")
                    val on = w.getString("on")
                    assertEquals(off.length, on.length)
                    assertTrue(off.isNotEmpty() && off.length % 2 == 0 && off != on)
                    assertTrue(off.matches(Regex("[0-9a-f]+")) && on.matches(Regex("[0-9a-f]+")))
                    val address = w.getString("offset").removePrefix("0x").toLong(16)
                    for (byte in 0 until off.length / 2) assertTrue(occupied.add(address + byte))
                }
            }
        }
        // The native frame gate, compare, mode transition and scene selector
        // are outside the new replacement. Do not reintroduce #1010/#1029.
        assertTrue((0xc53394L until 0xc533b2L).none { it in occupied })
        assertTrue((0xc5362dL until 0xc53654L).none { it in occupied })
        assertTrue((0x70cff0cL until 0x70d0138L).none { it in occupied })
        assertTrue((0x73d61d9L until 0x73d6262L).none { it in occupied })
        assertTrue((0x8718f48L until 0x8718f5cL).none { it in occupied })
        assertTrue((0x87e984cL until 0x87e9874L).none { it in occupied })

        val dir = java.nio.file.Files.createTempDirectory("astro-cap-merge").toFile()
        try {
            val combiner = PresetGamePatchCombiner(dir)
            val merged = JSONObject(combiner.combine("PPSA21564",
                listOf(cap, nonTiled, gi).map { it to patchFile(it) }).readText()).getJSONArray("mods")
            assertEquals(4, merged.length())
            assertEquals(31, (0 until merged.length()).sumOf {
                merged.getJSONObject(it).getJSONArray("memory").length()
            })
            val historicalMerged = JSONObject(combiner.combine("PPSA21564",
                listOf(reference, nonTiled, gi).map { it to patchFile(it) }).readText()).getJSONArray("mods")
            assertEquals(3, historicalMerged.length())
            assertEquals(30, (0 until historicalMerged.length()).sumOf {
                historicalMerged.getJSONObject(it).getJSONArray("memory").length()
            })
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun exclusiveCapVariantsNeverAlterIndependentLightingOptions() {
        val cap = "astro_resolution_cap"
        val reference = "astro_resolution_cap_1009"
        val variants = setOf(cap, reference)
        val all = listOf(cap, reference, "astro_nontiled", "astro_disable_gi")
        val sets = (0..15).map { mask -> all.filterIndexed { i,_ -> mask and (1 shl i) != 0 }.toSet() }
        val retired = setOf("nonrt", "particle_screen_cull", "dof_optional")
        for (previous in sets) for (selected in sets) {
            val actual = GamePresets.normalizedAstroChoice("PPSA21564", selected + retired, previous)
            assertTrue(actual.intersect(variants).size <= 1)
            assertEquals(selected - variants, actual - variants)
            if (selected.containsAll(variants)) {
                val expected = if (cap in previous && reference !in previous) reference else cap
                assertEquals(setOf(expected), actual.intersect(variants))
            } else assertEquals(selected, actual)
            assertEquals(selected, GamePresets.normalizedAstroChoice("PPSA01341", selected, previous))
        }
        assertEquals(setOf(cap), GamePresets.effectivePresetIds("PPSA21564", variants))
    }
}
