package com.kytyps5.android.presets

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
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
        assertEquals(44, writes.length())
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

    private fun decode(value: String): ByteBuffer =
        ByteBuffer.wrap(value.chunked(2).map { it.toInt(16).toByte() }.toByteArray()).order(ByteOrder.LITTLE_ENDIAN)

    @Test fun correctedSceneConsumersAndExactHistoricalReference() {
        val base = File(root, "astro_resolution_cap/launch/astro_resolution_cap.json")
        val legacy = File(root, "astro_resolution_cap_1009/launch/astro_resolution_cap_1009.json")
        val digest = MessageDigest.getInstance("SHA-256").digest(legacy.readBytes())
            .joinToString("") { "%02x".format(it.toInt() and 255) }
        assertEquals("98437e7388a0c7f9b884d2cd6b160df2384f1f1d853524086a057e6f70af8d3d", digest)
        fun writes(file: File) = JSONObject(file.readText()).getJSONArray("mods")
            .getJSONObject(0).getJSONArray("memory")
        val all = writes(base)
        val historical = writes(legacy)
        assertEquals(28, historical.length())
        assertEquals(44, all.length())
        repeat(28) { i -> assertEquals(historical.getJSONObject(i).toString(), all.getJSONObject(i).toString()) }
        val byAddress = (0 until all.length()).associate {
            val w = all.getJSONObject(it)
            w.getString("offset").removePrefix("0x").toLong(16) to w
        }
        val widths = listOf(1280, 1664, 1664, 1920, 1920)
        val heights = listOf(720, 936, 936, 1080, 1080)
        val originalWidths = listOf(1920, 2432, 2432, 3328, 3840)
        val originalHeights = listOf(1080, 1368, 1368, 1872, 2160)
        fun data(address: Long, side: String) = decode(byAddress.getValue(address).getString(side))
        fun u16(address: Long, side: String) = data(address, side).let { b -> List(5) { b.short.toInt() and 65535 } }
        fun u32(address: Long, side: String) = data(address, side).let { b -> List(5) { b.int } }
        assertEquals(originalWidths, u16(0x8718f48, "off"))
        assertEquals(originalHeights, u16(0x8718f52, "off"))
        assertEquals(widths, u16(0x8718f48, "on"))
        assertEquals(heights, u16(0x8718f52, "on"))
        assertEquals(originalWidths.map { (it+15)/16 }, u32(0x87e9860, "off"))
        assertEquals(originalHeights.map { (it+15)/16 }, u32(0x87e984c, "off"))
        assertEquals(widths.map { (it+15)/16 }, u32(0x87e9860, "on"))
        assertEquals(heights.map { (it+15)/16 }, u32(0x87e984c, "on"))
        assertEquals(widths, u32(0x8488dd4, "on"))
        assertEquals(heights, u32(0x8488dc0, "on"))
        val table = data(0x87edb60, "on").let { b -> List(5) { b.float } }
        assertEquals(widths.map { it.toFloat() }, table)
        val denominatorSites = listOf(0x73d6232L, 0x73d61e9L, 0x73d61e9L, 0x73d623cL, 0x73d6246L)
        val sceneSites = listOf(0x70d006cL, 0x70cff59L, 0x70cff59L, 0x70d00b2L, 0x70d00f5L)
        val originalConstants = listOf(0x834fc1cL, 0x834f7c8L, 0x834f7c8L, 0x834f7c4L, 0x834f194L)
        val sceneConstants = listOf(0x87e9ac8L, 0x87e9accL, 0x87e9accL, 0x834fc1cL, 0x834fc1cL)
        val denominator = denominatorSites.mapIndexed { i, address ->
            val w = byAddress.getValue(address)
            assertTrue(w.getString("off").startsWith("c5fa101d"))
            assertTrue(w.getString("on").startsWith("c5fa101d"))
            assertEquals(originalConstants[i], address + 8 + data(address, "off").getInt(4))
            val dest = address + 8 + data(address, "on").getInt(4)
            assertEquals(0x87edb60L + 4 * (if (i==2) 1 else i), dest)
            table[((dest - 0x87edb60L)/4).toInt()]
        }
        assertEquals(widths.map { it.toFloat() }, denominator)
        sceneSites.forEachIndexed { i, address ->
            assertEquals(sceneConstants[i], address + 8 + data(address,"on").getInt(4))
            val dim = data(address+8,"on")
            assertEquals(widths[i], dim.getInt(2))
            assertEquals(heights[i], dim.getInt(6))
        }
        for (i in 0..4) for (j in 0..4) {
            assertEquals(widths[j].toFloat()/widths[i], table[j]/denominator[i], 0f)
            if (i==j) {
                assertEquals(1f, table[j]/denominator[i], 0f)
                assertTrue(table[j]/originalWidths[i] != 1f)
            }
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
