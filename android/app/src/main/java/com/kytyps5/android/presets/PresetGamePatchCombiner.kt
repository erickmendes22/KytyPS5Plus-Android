package com.kytyps5.android.presets

import java.io.File
import org.json.JSONArray
import org.json.JSONObject

/**
 * The native loader accepts one --game-patch file per game. Combine separately
 * selected (and byte-checked) independent GoldHEN-style mods before launch,
 * keeping the game/APP_VER/process guards and rejecting conflicting writes.
 */
internal class PresetGamePatchCombiner(private val filesDir: File) {
    fun combine(titleId: String, sources: List<Pair<String, File>>): File {
        require(sources.size >= 2) { "At least two independent patches are required" }
        val merged = JSONArray()
        val ranges = mutableListOf<Pair<Long, Long>>()
        var version: String? = null
        var process: String? = null
        val ufcVersions = setOf("@ufc6-crowd-signatures-v1", "@ufc6-crowd-signatures-v2",
            "@ufc6-crowd-signatures-v3", "@ufc6-lensflare-signatures-v1",
            "@ufc6-shadowmaps-signatures-v1", "@ufc6-referee-rig-signatures-v1",
            "@ufc6-sideline-rig-signatures-v1", "@ufc6-emitter-spot-signatures-v1")
        val versions = mutableSetOf<String>()
        sources.forEach { (presetId, sourceFile) ->
            val source = JSONObject(sourceFile.readText())
            val id = source.getString("id")
            require(id.equals(titleId, ignoreCase = true)) {
                "$presetId: patch title ID does not match $titleId"
            }
            val sourceVersion = source.getString("version")
            val sourceProcess = source.getString("process")
            require(sourceVersion.isNotBlank() && sourceProcess.isNotBlank()) {
                "$presetId: missing version or executable"
            }
            if (version == null) {
                version = sourceVersion
                process = sourceProcess
            } else {
                require(process.equals(sourceProcess, true)) { "$presetId: executable differs" }
            }
            versions.add(sourceVersion)
            val mods = source.getJSONArray("mods")
            for (modIndex in 0 until mods.length()) {
                val original = mods.getJSONObject(modIndex)
                val mod = JSONObject(original.toString())
                mod.put("name", "$presetId: ${mod.getString("name")}")
                val enabled = mod.optBoolean("enabled", true)
                if (enabled) {
                    val writes = mod.getJSONArray("memory")
                    for (writeIndex in 0 until writes.length()) {
                        val write = writes.getJSONObject(writeIndex)
                        val originalBytes = write.getString("off")
                        val replacementBytes = write.getString("on")
                        require(validHex(originalBytes) && validHex(replacementBytes) &&
                                originalBytes.length == replacementBytes.length) {
                            "$presetId: invalid original/replacement bytes"
                        }
                        val address = write.getString("offset")
                            .removePrefix("0x").removePrefix("0X").toLong(16)
                        val end = Math.addExact(address, originalBytes.length / 2L)
                        require(address >= 0L && ranges.none { (start, stop) ->
                            address < stop && start < end
                        }) {
                            "$presetId: overlapping executable patch at 0x${address.toString(16)}"
                        }
                        ranges.add(address to end)
                    }
                }
                merged.put(mod)
            }
        }
        if (versions.size > 1) {
            val emitterSpot = "@ufc6-emitter-spot-signatures-v1" in versions
            val shadow = "@ufc6-shadowmaps-signatures-v1" in versions
            val flare = "@ufc6-lensflare-signatures-v1" in versions
            val crowd = versions.count { it.startsWith("@ufc6-crowd-signatures-") }
            val rig = versions.any { it == "@ufc6-referee-rig-signatures-v1" || it == "@ufc6-sideline-rig-signatures-v1" }
            require(titleId.equals("PPSA23566", true) && versions.all { it in ufcVersions } &&
                versions.size == sources.size && crowd <= 1 &&
                ((emitterSpot && "@ufc6-crowd-signatures-v3" !in versions && sources.size in 2..6) || (!emitterSpot && ((rig && sources.size in 2..5) ||
                    (shadow && sources.size in 2..3) ||
                    (!shadow && flare && crowd == 1 && sources.size == 2))))) {
                "Incompatible game patch versions"
            }
            version = if (emitterSpot) "@ufc6-effects-combined-v4" else if (rig) "@ufc6-effects-combined-v3" else if (shadow) "@ufc6-effects-combined-v2" else "@ufc6-effects-combined-v1"
        }
        val target = File(File(File(filesDir, PresetInstaller.STATE_DIR_NAME), titleId),
            "combined-game-patch.json")
        target.parentFile?.mkdirs()
        val output = JSONObject().put("id", titleId).put("version", version)
            .put("process", process).put("mods", merged).toString(2) + "\n"
        val temporary = File(target.parentFile, target.name + ".tmp")
        temporary.writeText(output)
        if (!temporary.renameTo(target)) {
            try {
                temporary.copyTo(target, overwrite = true)
            } finally {
                temporary.delete()
            }
        }
        return target
    }

    private fun validHex(value: String): Boolean =
        value.isNotEmpty() && value.length % 2 == 0 &&
            value.all { it in '0'..'9' || it in 'a'..'f' || it in 'A'..'F' }
}
