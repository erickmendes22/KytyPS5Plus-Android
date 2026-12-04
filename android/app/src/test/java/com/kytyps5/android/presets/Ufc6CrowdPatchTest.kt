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

    @Test fun rejectedEffectsAreRetiredAndIdleThresholdIsIndependent() {
        val presets = GamePresets.activePerformancePresets("PPSA23566", catalog.forTitle("PPSA23566"))
        assertEquals(setOf("nocrowd", "nocrowdprep", "idle64", "noshadowmaps", "noslc", "noreferee", "noplanarlod"), presets.map { it.id }.toSet())
        val oldIds = setOf("nocrowdanim", "nofgflare")
        assertEquals(setOf("nocrowd","nocrowdprep"), GamePresets.selectedUfcCrowd(oldIds))
        assertEquals(setOf("nocrowdprep"), GamePresets.effectivePresetIds("PPSA23566",oldIds))
        assertEquals(emptySet<String>(), GamePresets.effectivePresetIds("PPSA23566",setOf("nofgflare")))
        assertEquals(setOf("idle64"), GamePresets.effectivePresetIds("PPSA23566", setOf("idle64", "timeline")))
        val idle = presets.single { it.id == "idle64" }
        assertEquals(mapOf("KYTY_DS_IDLE_MIN" to "64"), idle.launch.env)
        assertNull(idle.launch.gamePatch)
        assertNull(idle.launch.renderScale)
        val ids = oldIds + "idle64"
        assertEquals(setOf("nocrowdprep","idle64"), GamePresets.effectivePresetIds("PPSA23566",ids))
        val plan = PresetLaunchArgs.plan(listOf(
            PresetLaunchArgs.Resolved(idle.id,idle.launch,null),
            PresetLaunchArgs.Resolved("nocrowdprep",presets.single { it.id == "nocrowdprep" }.launch,"/tmp/old.json")))
        assertEquals(listOf("--env","KYTY_DS_IDLE_MIN=64","--game-patch","/tmp/old.json"),plan.args)
        assertTrue(plan.conflicts.isEmpty())
        assertEquals(emptySet<String>(), GamePresets.effectivePresetIds("PPSA23566",emptySet()))
    }

    @Test fun shadowMapsAreIndependentAndCombineWithEitherCrowdPreset() {
        val title = "PPSA23566"
        val presets = GamePresets.activePerformancePresets(title, catalog.forTitle(title))
        val shadows = presets.single { it.id == "noshadowmaps" }
        assertTrue(shadows.launch.env.isEmpty())
        assertNull(shadows.launch.renderScale)
        assertEquals(setOf("noshadowmaps"), GamePresets.effectivePresetIds(title, setOf("noshadowmaps")))
        assertEquals(setOf("nocrowdprep", "noshadowmaps"),
            GamePresets.effectivePresetIds(title, setOf("nocrowd", "nocrowdprep", "noshadowmaps")))
        val directory = java.nio.file.Files.createTempDirectory("ufc-shadow-test").toFile()
        try {
            fun patchFile(preset: GamePreset): File = File(directory, preset.id + ".json").apply {
                writeBytes(catalog.launchFileBytes(preset, requireNotNull(preset.launch.gamePatch)))
            }
            val shadowFile = patchFile(shadows)
            val shadowJson = JSONObject(shadowFile.readText())
            assertEquals("@ufc6-shadowmaps-signatures-v1", shadowJson.getString("version"))
            val writes = shadowJson.getJSONArray("mods").getJSONObject(0).getJSONArray("memory")
            assertEquals(11, writes.length())
            for ((crowdId, expectedWrites) in listOf("nocrowd" to 4, "nocrowdprep" to 6)) {
                val crowdFile = patchFile(presets.single { it.id == crowdId })
                val combiner = PresetGamePatchCombiner(directory)
                for (sources in listOf(listOf(crowdId to crowdFile, shadows.id to shadowFile),
                        listOf(shadows.id to shadowFile, crowdId to crowdFile))) {
                    val combined = JSONObject(combiner.combine(title, sources).readText())
                    assertEquals("@ufc6-effects-combined-v2", combined.getString("version"))
                    val mods = combined.getJSONArray("mods")
                    assertEquals(2, mods.length())
                    assertEquals(expectedWrites + 11, (0 until mods.length()).sumOf {
                        mods.getJSONObject(it).getJSONArray("memory").length()
                    })
                }
                val duplicate = runCatching {
                    combiner.combine(title, listOf(shadows.id to shadowFile, shadows.id to shadowFile))
                }
                assertTrue(duplicate.isFailure)
            }
        } finally {
            directory.deleteRecursively()
        }
    }

    @Test fun visualDataPatchesAreIndependentAndOptIn() {
        val title="PPSA23566"
        val active=GamePresets.activePerformancePresets(title,catalog.forTitle(title))
        val controls=mapOf("noslc" to "KYTY_UFC_HIDE_SLC","noreferee" to "KYTY_UFC_HIDE_REFEREE","noplanarlod" to "KYTY_UFC_PLANAR_LOD")
        for (mask in 0..7) {
            val ids=controls.keys.filterIndexed { i,_ -> mask and (1 shl i) != 0 }.toSet()
            val selected=GamePresets.effectivePresetIds(title,ids+"nocrowdprep")
            assertEquals(ids+"nocrowdprep",selected)
            for((id,key) in controls){
                val preset=active.single { it.id==id }
                assertEquals(mapOf(key to "1"),preset.launch.env)
                assertNull(preset.launch.gamePatch)
                assertNull(preset.launch.renderScale)
            }
            val plan=PresetLaunchArgs.plan(active.filter { it.id in ids }.map {
                PresetLaunchArgs.Resolved(it.id,it.launch,null)
            })
            assertTrue(plan.conflicts.isEmpty())
            assertEquals(ids.map { controls.getValue(it)+"=1" }.toSet(),
                plan.args.filter { it!="--env" }.toSet())
        }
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
