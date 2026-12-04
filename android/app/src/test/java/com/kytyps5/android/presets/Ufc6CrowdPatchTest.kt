package com.kytyps5.android.presets

import java.io.File
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class Ufc6CrowdPatchTest {
    @Test fun extendedCrowdPreparationRetainsTheOriginalSwitchAndExactBranches() {
        val presets = GamePresets.activePerformancePresets("PPSA23566", catalog.forTitle("PPSA23566"))
        val old = presets.single { it.id == "nocrowd" }
        val extended = presets.single { it.id == "nocrowdprep" }
        fun patch(preset: GamePreset) = JSONObject(String(catalog.launchFileBytes(
            preset, requireNotNull(preset.launch.gamePatch)), Charsets.UTF_8))
        val legacy = patch(old).getJSONArray("mods").getJSONObject(0).getJSONArray("memory")
        val json = patch(extended)
        assertEquals("@ufc6-crowd-signatures-v2", json.getString("version"))
        assertEquals("PPSA23566", json.getString("id"))
        val writes = json.getJSONArray("mods").getJSONObject(0).getJSONArray("memory")
        assertEquals(6, writes.length())
        for (i in 0 until 4) assertEquals(legacy.getJSONObject(i).toString(), writes.getJSONObject(i).toString())
        assertEquals("0x04a65fde", writes.getJSONObject(4).getString("offset"))
        assertEquals("8b838462000085c00f8491060000", writes.getJSONObject(4).getString("off"))
        assertEquals("8b838462000085c090e991060000", writes.getJSONObject(4).getString("on"))
        assertEquals("0x04a6d4ec", writes.getJSONObject(5).getString("offset"))
        assertEquals("0fb7496a668548507409488b7828e901774900c3", writes.getJSONObject(5).getString("off"))
        assertEquals("0fb7496a66854850eb09488b7828e901774900c3", writes.getJSONObject(5).getString("on"))
        val both = setOf("nocrowd", "nocrowdprep")
        assertEquals(both, GamePresets.selectedUfcCrowd(both))
        assertEquals(both, GamePresets.selectedUfcCrowd(setOf("nocrowdprep")))
        assertEquals(setOf("nocrowd"), GamePresets.selectedUfcCrowd(setOf("nocrowd")))
        assertEquals(emptySet<String>(), GamePresets.selectedUfcCrowd(emptySet()))
        assertEquals(setOf("nocrowdprep"), GamePresets.effectivePresetIds("PPSA23566", both))
        assertEquals(setOf("nocrowd"), GamePresets.effectivePresetIds("PPSA23566", setOf("nocrowd")))
        assertEquals(emptySet<String>(), GamePresets.effectivePresetIds("PPSA23566", emptySet()))
        assertEquals("UFC 6 — sem plateia (mais FPS)", old.name)
    }

    @Test fun animationAndLensFlareAreIndependentAndKeepLegacyProfiles() {
        val presets = GamePresets.activePerformancePresets("PPSA23566", catalog.forTitle("PPSA23566"))
        fun bytes(id: String): JSONObject {
            val p = presets.single { it.id == id }
            return JSONObject(String(catalog.launchFileBytes(p, requireNotNull(p.launch.gamePatch)), Charsets.UTF_8))
        }
        fun writes(j: JSONObject) = j.getJSONArray("mods").getJSONObject(0).getJSONArray("memory")
        val old = writes(bytes("nocrowd"))
        val prep = writes(bytes("nocrowdprep"))
        val anim = writes(bytes("nocrowdanim"))
        val flare = writes(bytes("nofgflare"))
        assertEquals(4,old.length())
        assertEquals(6,prep.length())
        assertEquals(7,anim.length())
        assertEquals(2,flare.length())
        for (i in 0 until 6) assertEquals(prep.getJSONObject(i).toString(),anim.getJSONObject(i).toString())
        assertEquals("0x04a6d430",anim.getJSONObject(6).getString("offset"))
        assertEquals("c38bbf200300008bb680620000488b07488b4038ffe0",anim.getJSONObject(6).getString("on"))
        assertEquals("80b86008000001eb12",flare.getJSONObject(0).getString("on"))
        assertEquals("80b8600800000190e9a0000000",flare.getJSONObject(1).getString("on"))
        val ids = setOf("nocrowdanim","nofgflare")
        assertEquals(ids + "nocrowd" + "nocrowdprep", GamePresets.selectedUfcCrowd(ids))
        assertEquals(ids,GamePresets.effectivePresetIds("PPSA23566",ids))
        assertEquals(setOf("nofgflare"),GamePresets.effectivePresetIds("PPSA23566",setOf("nofgflare")))
        val root = java.nio.file.Files.createTempDirectory("ufc6-effects").toFile()
        try {
            val a = File(root,"anim.json").apply { writeText(bytes("nocrowdanim").toString()) }
            val f = File(root,"flare.json").apply { writeText(bytes("nofgflare").toString()) }
            val merged = JSONObject(PresetGamePatchCombiner(root).combine("PPSA23566",
                listOf("nofgflare" to f, "nocrowdanim" to a)).readText())
            assertEquals("@ufc6-effects-combined-v1",merged.getString("version"))
            assertEquals(2,merged.getJSONArray("mods").length())
            assertEquals(2,merged.getJSONArray("mods").getJSONObject(0).getJSONArray("memory").length())
            assertEquals(7,merged.getJSONArray("mods").getJSONObject(1).getJSONArray("memory").length())
        } finally { root.deleteRecursively() }
    }

    private val root = File("src/main/assets/presets")
    private val catalog = PresetCatalog(DirectoryPresetSource(root))

    @Test fun crowdPatchIsOptInAndHasFourCompleteVersionGuardedInstructions() {
        val presets = GamePresets.activePerformancePresets("PPSA23566",
            catalog.forTitle("PPSA23566"))
        val preset = presets.single { it.id == "nocrowd" }
        assertTrue(preset.launch.gamePatch == "ufc6_crowd_off.json")
        assertTrue(preset.launch.env.isEmpty())
        assertNull(preset.launch.renderScale)

        val json = JSONObject(String(catalog.launchFileBytes(preset, requireNotNull(
            preset.launch.gamePatch)), Charsets.UTF_8))
        assertEquals("PPSA23566", json.getString("id"))
        assertEquals("eboot.bin", json.getString("process"))
        // The special version token is accepted only by the native loader
        // when all four 13-byte signatures have been matched in one image.
        assertEquals("@ufc6-crowd-signatures-v1", json.getString("version"))
        val mods = json.getJSONArray("mods")
        assertEquals(1, mods.length())
        val mod = mods.getJSONObject(0)
        assertTrue(mod.getBoolean("enabled"))
        val memory = mod.getJSONArray("memory")
        assertEquals(4, memory.length())
        val expected = listOf(
            "0x04a634ce" to "47030000",
            "0x04a63e94" to "53010000",
            "0x04a642a5" to "ab010000",
            "0x04a65da5" to "a0010000",
        )
        expected.forEachIndexed { index, (address, displacement) ->
            val patch = memory.getJSONObject(index)
            val off = patch.getString("off").lowercase()
            val on = patch.getString("on").lowercase()
            assertEquals(address, patch.getString("offset"))
            assertEquals("83bf180e0000000f84${displacement}", off)
            assertEquals("83bf180e00000090e9${displacement}", on)
            assertEquals(26, off.length)
            assertEquals(off.length, on.length)
        }
        // No uncontrolled gameplay-time, fighter or animation modifications.
        assertFalse(memory.toString().contains("04a1e9a0", ignoreCase = true))
    }
}
