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
        val presets = catalog.forTitle("PPSA23566")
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
        assertEquals(setOf("nocrowdprep"), GamePresets.selectedUfcGroups(both))
        assertEquals(setOf("nocrowdprep"), GamePresets.selectedUfcGroups(setOf("nocrowdprep")))
        assertEquals(setOf("nocrowdprep"), GamePresets.selectedUfcGroups(setOf("nocrowd")))
        assertEquals(emptySet<String>(), GamePresets.selectedUfcGroups(emptySet()))
        assertEquals(setOf("nocrowdprep"), GamePresets.effectivePresetIds("PPSA23566", both))
        assertEquals(setOf("nocrowdprep"), GamePresets.effectivePresetIds("PPSA23566", setOf("nocrowd")))
        assertEquals(emptySet<String>(), GamePresets.effectivePresetIds("PPSA23566", emptySet()))
        assertEquals("UFC 6 — sem plateia (mais FPS)", old.name)
    }

    @Test fun fourVisibleGroupsAndFixedIdleNoRetiredEffects() {
        val title = "PPSA23566"
        val shipped = catalog.forTitle(title)
        val visible = GamePresets.activePerformancePresets(title, shipped)
        assertEquals(listOf("nocrowdprep","noreferee","noshadowmaps","noplanarlod"),visible.map { it.id })
        assertEquals(setOf("nocrowdprep","noreferee","noslc","noshadowmaps","noplanarlod"),
            GamePresets.launchPerformancePresets(title,shipped).map { it.id }.toSet())
        assertEquals(setOf("nocrowdprep"),GamePresets.selectedUfcGroups(setOf("nocrowdanim","nofgflare")))
        assertEquals(setOf("noreferee"),GamePresets.selectedUfcGroups(setOf("noslc")))
        assertEquals(emptySet<String>(),GamePresets.effectivePresetIds(title,setOf("nofgflare","noemitspots","timeline","idle64")))
        assertEquals(emptySet<String>(),GamePresets.effectivePresetIds(title,emptySet()))
        val args=com.kytyps5.android.LaunchArgs.forGame("/g",com.kytyps5.android.Resolution.HD_720,titleId=title)
        assertEquals(listOf("KYTY_DS_IDLE_MIN=64"),args.filter { it.startsWith("KYTY_DS_IDLE_MIN=") })
    }

    @Test fun all16GroupsResolveAndCombineOriginalByteGuardedFiles() {
        val title="PPSA23566"
        val shipped=catalog.forTitle(title)
        val active=GamePresets.activePerformancePresets(title,shipped)
        val launch=GamePresets.launchPerformancePresets(title,shipped)
        val dir=kotlin.io.path.createTempDirectory("ufc-group-test").toFile()
        try {
            val installer=PresetInstaller(dir)
            val combiner=PresetGamePatchCombiner(dir)
            for(mask in (0..15).reversed()) {
                val ids=active.filterIndexed { i,_ -> mask and (1 shl i) != 0 }.map { it.id }.toSet()
                val selected=GamePresets.effectivePresetIds(title,ids)
                assertEquals(if("noreferee" in ids) ids+"noslc" else ids,selected)
                val report=installer.reconcile(title,launch,selected,
                    launchBytes={ preset,path -> catalog.launchFileBytes(preset,path) },
                    bytes={ preset,path -> catalog.fileBytes(preset,path) })
                assertTrue(report.errors.toString(),report.errors.isEmpty())
                assertEquals(selected,report.applied.toSet())
                val resolved=launch.filter { it.id in report.applied }.map { preset ->
                    PresetLaunchArgs.Resolved(preset.id,preset.launch,preset.launch.gamePatch?.let {
                        installer.launchFile(title,preset.id,it).absolutePath
                    })
                }
                val files=resolved.filter { it.gamePatchPath!=null }
                val merged=if(files.size>=2)combiner.combine(title,files.map { it.presetId to File(it.gamePatchPath!!) }) else
                    files.singleOrNull()?.gamePatchPath?.let { File(it) }
                val expectedWrites=(if("nocrowdprep" in ids)6 else 0)+(if("noreferee" in ids)4 else 0)
                if(expectedWrites==0)assertNull(merged) else {
                    val json=JSONObject(merged!!.readText())
                    val mods=json.getJSONArray("mods")
                    assertEquals(files.size,mods.length())
                    var writes=0
                    val offsets=mutableSetOf<String>()
                    for(i in 0 until mods.length()) {
                        val memory=mods.getJSONObject(i).getJSONArray("memory")
                        writes+=memory.length()
                        for(j in 0 until memory.length())assertTrue(offsets.add(memory.getJSONObject(j).getString("offset")))
                    }
                    assertEquals(expectedWrites,writes)
                    if(files.size>=2)assertEquals("@ufc6-effects-combined-v3",json.getString("version"))
                    // Repeated launches must never count the merged output as an orphaned preset.
                    assertEquals(selected,installer.appliedPresetIds(title).toSet())
                }
                val plan=PresetLaunchArgs.plan(resolved.map { item ->
                    item.copy(gamePatchPath=if(item.presetId==files.firstOrNull()?.presetId)merged?.absolutePath else null)
                })
                assertTrue(plan.conflicts.isEmpty())
                val env=mutableSetOf<String>()
                if("noreferee" in ids)env.addAll(listOf("KYTY_UFC_HIDE_REFEREE=1","KYTY_UFC_HIDE_SLC=1"))
                if("noshadowmaps" in ids)env.add("KYTY_UFC_REDUCE_SHADOWS=1")
                if("noplanarlod" in ids)env.add("KYTY_UFC_PLANAR_LOD=1")
                assertEquals(env,plan.args.indices.filter { plan.args[it]=="--env" }.map { plan.args[it+1] }.toSet())
                assertEquals(if(expectedWrites>0)1 else 0,plan.args.count { it=="--game-patch" })
            }
            val cleared=installer.reconcile(title,launch,emptySet(),
                launchBytes={ preset,path -> catalog.launchFileBytes(preset,path) },
                bytes={ preset,path -> catalog.fileBytes(preset,path) })
            assertTrue(cleared.errors.toString(),cleared.errors.isEmpty())
            assertTrue(cleared.applied.isEmpty())
            assertTrue(installer.appliedPresetIds(title).isEmpty())
        } finally { dir.deleteRecursively() }
    }

    private val root = File("src/main/assets/presets")
    private val catalog = PresetCatalog(DirectoryPresetSource(root))

    @Test fun crowdPatchIsOptInAndHasFourCompleteVersionGuardedInstructions() {
        val preset = catalog.forTitle("PPSA23566").single { it.id == "nocrowd" }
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
