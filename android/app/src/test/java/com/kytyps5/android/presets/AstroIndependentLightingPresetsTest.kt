package com.kytyps5.android.presets

import java.io.File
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
        assertEquals(setOf(nonTiled, gi, "astro_resolution_cap"), active.map { it.id }.toSet())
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

    @Test fun resolutionCapIndependentAndDisjoint() {
        val cap = "astro_resolution_cap"
        val nonTiled = "astro_nontiled"
        val gi = "astro_disable_gi"
        val active = GamePresets.activePerformancePresets("PPSA21564", catalog.forTitle("PPSA21564"))
        val preset = active.single { it.id == cap }
        assertNull(preset.launch.renderScale)
        assertTrue(preset.launch.env.isEmpty())
        val patch = JSONObject(File(root, "$cap/launch/${preset.launch.gamePatch}").readText())
        assertEquals("PPSA21564", patch.getString("id"))
        assertEquals("01.007.000", patch.getString("version"))
        val mods = patch.getJSONArray("mods")
        assertEquals(1, mods.length())
        val writes = mods.getJSONObject(0).getJSONArray("memory")
        assertEquals(36, writes.length())
        val occupied = mutableSetOf<Long>()
        for (i in 0 until writes.length()) {
            val entry = writes.getJSONObject(i)
            val off = entry.getString("off")
            val on = entry.getString("on")
            assertEquals(off.length, on.length)
            assertTrue(off.isNotEmpty() && off.length % 2 == 0 && off != on)
            assertTrue(off.matches(Regex("[0-9a-f]+")) && on.matches(Regex("[0-9a-f]+")))
            val start = entry.getString("offset").removePrefix("0x").toLong(16)
            for (byte in 0 until off.length / 2) assertTrue(occupied.add(start + byte))
        }
        val sceneWrites = (0 until writes.length()).map { writes.getJSONObject(it) }
            .associateBy { it.getString("offset") }
        val sceneExpected = mapOf(
            "0x70d006c" to "c5f96e05549a7101",
            "0x70cff59" to "c5f96e056b9b7101",
            "0x70d00b2" to "c5f96e0562fb2701",
            "0x70d00f5" to "c5f96e051ffb2701",
            "0x70d0074" to "48b900050000d0020000",
            "0x70cff61" to "48b980060000a8030000",
            "0x70d00ba" to "48b98007000038040000",
            "0x70d00fd" to "48b98007000038040000")
        for ((offset,on) in sceneExpected) assertEquals(on,sceneWrites.getValue(offset).getString("on"))
        assertTrue((0x73eb993L until 0x73eb993L + 22).none { it in occupied })
        assertTrue((0x711d0b3L until 0x711d0b3L + 13).none { it in occupied })
        for (mask in 0..7) {
            val selected = listOf(cap, nonTiled, gi).filterIndexed { i, _ -> mask and (1 shl i) != 0 }.toSet()
            assertEquals(selected, GamePresets.effectivePresetIds("PPSA21564", selected))
        }
    }
}
