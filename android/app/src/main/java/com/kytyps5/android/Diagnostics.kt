package com.kytyps5.android

import android.app.ActivityManager
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Process
import android.util.Log
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/**
 * Crash diagnostics from the app's own private files and Android's own process exit history.
 * No root, READ_LOGS or broad logcat access is needed.
 */
object Diagnostics {
    private const val TAG = "KytyDiagnostics"
    private const val MAX_LOG_BYTES = 16L * 1024L * 1024L
    private const val MAX_TOMBSTONE_BYTES = 3L * 1024L * 1024L
    private const val MAX_EXITS = 8

    fun saveLaunch(context: Context, path: String, args: Array<String>) {
        val started = System.currentTimeMillis()
        CrashDiagnostics.preserveNativeBeforeLaunch(context)
        CrashDiagnostics.start(context, path)
        try {
            val dir = File(context.filesDir, "logs")
            if (!dir.isDirectory && !dir.mkdirs()) throw IOException("Cannot create ${dir.path}")
            File(dir, "last-launch.txt").writeText(buildString {
                appendLine("KytyPS5 Plus launch diagnostics")
                appendLine("Package: ${context.packageName}")
                appendLine("Version: ${context.packageManager.getPackageInfo(context.packageName, 0).versionName}")
                appendLine("Date: ${Date(started)}")
                appendLine("Started wall ms: $started")
                appendLine("PID: ${Process.myPid()}")
                appendLine("Game: $path")
                appendLine("Arguments:")
                for (argument in args) appendLine(argument)
                appendLine("Device: ${Build.MANUFACTURER} ${Build.MODEL} (API ${Build.VERSION.SDK_INT})")
                appendLine("ABI: ${Build.SUPPORTED_ABIS.joinToString()}")
            })
        } catch (e: Exception) {
            Log.e(TAG, "Failed to save launch metadata", e)
        }
    }

    fun suggestedFileName(): String =
        "KytyPS5-Plus-diagnostics-" +
            SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date()) + ".zip"

    /** May run on a worker thread. Writes directly to a user-selected SAF destination. */
    fun export(context: Context, destination: Uri): String {
        val stream = context.contentResolver.openOutputStream(destination, "w")
            ?: throw IOException("The selected destination could not be opened")
        var count = 0
        ZipOutputStream(stream.buffered()).use { zip ->
            val logs = File(context.filesDir, "logs")
            val launchFile = File(logs, "last-launch.txt")
            val launchTime = launchFile.lastModified()
            val launchReport = runCatching { launchFile.readText() }.getOrNull()
            val launchIdentity = launchReport?.let { CrashEvidence.launchIdentity(it, launchTime) }
            val files = logs.listFiles()
                ?.filter {
                    it.isFile && it.length() > 0 &&
                        (it.extension == "log" || it.extension == "txt" || it.name == "signal-origin.txt.stack") &&
                        it.name != "host-faults.log" && it.name != "fatal-signals.log"
                }
                ?.sortedBy { it.name }
                .orEmpty()
            for (file in files) {
                if (file.length() <= MAX_LOG_BYTES) {
                    zip.putNextEntry(ZipEntry("logs/${file.name}"))
                    if (file == launchFile && launchReport != null)
                        zip.write(launchReport.toByteArray(Charsets.UTF_8))
                    else file.inputStream().use { it.copyTo(zip) }
                    zip.closeEntry()
                    count++
                }
            }

            // GPU timer summaries are written in --data-dir, not logs/.
            // Export only reports from the current launch, not another game.
            // Native Astro mesh witnesses are bounded, atomically published modules.
            for (file in File(logs, "astro-native-indirect").listFiles().orEmpty().filter {
                it.isFile && Regex("(direct|indirect)_[0-3][.]spv").matches(it.name) &&
                    launchTime > 0 && it.lastModified() >= launchTime &&
                    it.length() in 20L..(2L*1024L*1024L) && it.length() % 4L == 0L
            }.sortedBy { it.name }.take(8)) {
                zip.putNextEntry(ZipEntry("astro-native-indirect/${file.name}"))
                file.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
                count++
            }
            for(file in context.filesDir.listFiles().orEmpty().filter {
                it.isFile && Regex("_perf_gpu[0-9]+[.]txt").matches(it.name) &&
                    launchTime>0 && it.lastModified()>=launchTime &&
                    it.length() in 1L..MAX_LOG_BYTES
            }.sortedBy { it.name }) {
                zip.putNextEntry(ZipEntry("gpu-timings/"+file.name))
                file.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
                count++
            }
            val activityManager = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
            val exits = try {
                activityManager.getHistoricalProcessExitReasons(context.packageName, 0, MAX_EXITS)
            } catch (e: SecurityException) {
                Log.w(TAG, "Cannot query process exits", e)
                emptyList()
            }
            zip.putNextEntry(ZipEntry("process-exits.txt"))
            val exitReport = buildString {
                appendLine("Package: ${context.packageName}")
                appendLine("Generated: ${Date()}")
                appendLine("Low-memory kill reporting supported: ${ActivityManager.isLowMemoryKillReportSupported()}")
                appendLine("Exit reports returned: ${exits.size}")
                for ((index, info) in exits.withIndex()) {
                    appendLine("---- Exit $index ----")
                    appendLine("Time: ${Date(info.timestamp)}")
                    appendLine("Process: ${info.processName}")
                    appendLine("PID: ${info.pid} UID: ${info.realUid} packageUID: ${info.packageUid}")
                    appendLine("Importance: ${info.importance}")
                    appendLine("Process state summary: ${info.processStateSummary?.toString(Charsets.UTF_8)}")
                    appendLine("Reason code: ${info.reason}")
                    appendLine("Status/signal: ${info.status}")
                    appendLine("Description: ${info.description}")
                    appendLine("PSS/RSS KB: ${info.pss}/${info.rss}")
                }
            }
            zip.write(exitReport.toByteArray(Charsets.UTF_8))
            zip.closeEntry()
            count++

            // Keep all history in process-exits.txt, but only open the trace
            // for the most recent game launch. Never copy an unrelated old
            // native tombstone into every performance diagnostic.
            val currentExit = CrashEvidence.currentExitIndex(
                exits.map { CrashEvidence.Exit(it.pid, it.timestamp, it.reason, it.status) },
                launchIdentity, System.currentTimeMillis(),
            )
            for ((index, info) in exits.withIndex()) {
                if (index != currentExit) continue
                try {
                    val trace = info.traceInputStream ?: continue
                    trace.use {
                        val name = "process-exit-trace-$index.txt"
                        zip.putNextEntry(ZipEntry(name))
                        copyAtMost(it, zip, MAX_TOMBSTONE_BYTES)
                        zip.closeEntry()
                        count++
                    }
                } catch (e: Exception) {
                    Log.w(TAG, "Could not export exit trace $index", e)
                }
            }

            count += CrashDiagnostics.export(context, zip)
            count += exportGtTessellationCapture(context, zip)
            count += exportDsLightingCapture(context, zip)
            count += exportP8Reference(context, zip)

            if (files.isEmpty()) {
                zip.putNextEntry(ZipEntry("HOW_TO_COLLECT.txt"))
                zip.write(
                    ("No native session log was found. Reproduce the crash using a build " +
                        "with native file logging enabled, then export again. Android process " +
                        "exit metadata is available in process-exits.txt.\n").toByteArray(),
                )
                zip.closeEntry()
                count++
            }
        }
        return context.tr("Exported %1\$s diagnostic file(s)", count)
    }


    // The full GPU stream and raw images must not be silently truncated by
    // the older 128 MiB optional-queue budget. Export current-launch files
    // intact or explicitly reject an oversized capture.
    private fun exportP8Reference(context: Context, zip: ZipOutputStream): Int {
        val dir = File(context.filesDir, "ds-lighting-dumps/p8-reference")
        val launchTime = File(context.filesDir, "logs/last-launch.txt").lastModified()
        val files = dir.listFiles().orEmpty().filter {
            it.isFile && it.lastModified() >= launchTime &&
                (it.extension == "gfxr" || it.extension == "bin" || it.extension == "json" || it.extension == "jsonl")
        }.sortedBy { it.name }
        if (files.isEmpty()) return 0
        val maxBytes = 1536L * 1024 * 1024
        val total = files.sumOf { it.length() }
        val manifest = org.json.JSONObject().put("schema",1).put("total",total)
        val list = org.json.JSONArray()
        var count = 0
        // Do not let an oversized trace suppress small metadata and raw files.
        var remaining = maxBytes
        for (file in files.sortedWith(compareBy<File> { it.extension == "gfxr" }
            .thenBy { it.extension == "bin" }.thenBy { it.name })) {
            val length = file.length()
            val entry = org.json.JSONObject().put("file",file.name).put("bytes",length)
            if (length > remaining) entry.put("status","budget_exceeded")
            else {
                zip.putNextEntry(ZipEntry("p8-reference/"+file.name))
                val digest = java.security.MessageDigest.getInstance("SHA-256")
                var copied = 0L
                file.inputStream().use { input ->
                    val buffer = ByteArray(1024*1024)
                    while (copied < length) {
                        val read = input.read(buffer,0,minOf(buffer.size.toLong(),length-copied).toInt())
                        if (read < 0) break
                        zip.write(buffer,0,read); digest.update(buffer,0,read); copied += read
                    }
                }
                zip.closeEntry()
                entry.put("copied",copied).put("sha256",digest.digest().joinToString("") { "%02x".format(it) })
                entry.put("status",if (copied == length && file.length() == length) "complete" else "changed_during_export")
                remaining -= copied
                count++
            }
            list.put(entry)
        }
        manifest.put("files",list)
        zip.putNextEntry(ZipEntry("p8-reference/export-manifest.json"))
        zip.write(manifest.toString().toByteArray())
        zip.closeEntry()
        return count+1
    }

    /**
     * Prefer the graphics pipeline that returned an error. Fall back to the last
     * ENTERed tessellation call when a driver crash prevents a result record.
     * Export the exact SPIR-V filenames referenced by its pipeline JSON.
     */
    private fun exportGtTessellationCapture(context: Context, zip: ZipOutputStream): Int {
        val logFile = File(context.filesDir, "logs/session.log")
        val dump = File(context.filesDir, "gt-pipeline-dumps")
        if (!logFile.isFile || !dump.isDirectory) return 0
        return try {
            val records = logFile.readLines()
            val entered = records.lastOrNull {
                it.startsWith("GT pipeline END #") &&
                    !it.substringAfter(" result=", "").substringBefore(' ').let { result ->
                        result.isEmpty() || result == "Success"
                    }
            } ?: records.lastOrNull { it.startsWith("GT tess pipeline ENTER #") } ?: return 0
            val serial = Regex("""#(\d+)""").find(entered)
                ?.groupValues?.getOrNull(1) ?: return 0
            val begin = records.lastOrNull { it.startsWith("GT pipeline BEGIN #$serial ") }
                ?: return 0
            val hashRegion = begin.substringAfter(" hashes=", "").substringBefore(" topology=", "")
            val hashes = Regex("""0x([a-fA-F0-9]{16})""").findAll(hashRegion)
                .map { it.groupValues[1].lowercase(Locale.ROOT) }.toList()
            if (hashes.isEmpty()) return 0

            val files = mutableListOf<File>()
            val prefix = "gfx_" + hashes.joinToString("_") + "_"
            val exactName = records.lastOrNull { it.contains("dump record: $prefix") }
                ?.substringAfter("dump record: ")?.trim()
                ?.takeIf { it.startsWith(prefix) && it.endsWith(".json") && '/' !in it && '\\' !in it }
            val exact = exactName?.let { File(dump, "pipelines/$it") }?.takeIf { it.isFile }
            val pipelineFiles = if (exact != null) listOf(exact) else
                File(dump, "pipelines").listFiles().orEmpty()
                    .filter { it.isFile && it.extension == "json" && it.name.startsWith(prefix) }
                    .sortedByDescending { it.lastModified() }.take(3)
            files.addAll(pipelineFiles)
            for (pipelineFile in pipelineFiles) {
                val stages = org.json.JSONObject(pipelineFile.readText()).optJSONArray("stages")
                    ?: continue
                for (i in 0 until stages.length()) {
                    val relative = stages.optJSONObject(i)?.optString("spv").orEmpty()
                    if (!relative.startsWith("spv/") || relative.split('/').contains("..") ||
                        '\\' in relative) continue
                    File(dump, relative).takeIf { it.isFile }?.let(files::add)
                }
            }
            File(dump, "device.json").takeIf { it.isFile }?.let(files::add)

            var budget = 16L * 1024L * 1024L
            var exported = 0
            val note = buildString {
                appendLine("PPSA24156 selected graphics pipeline #$serial")
                appendLine(begin)
                appendLine(entered)
                appendLine("Shaders: ${hashes.joinToString(" ")}")
                appendLine("Includes original shader SPIR-V and Vulkan pipeline JSON, if present.")
            }
            zip.putNextEntry(ZipEntry("gt-pipeline-capture/README.txt"))
            zip.write(note.toByteArray(Charsets.UTF_8))
            zip.closeEntry()
            exported++
            for (file in files.distinctBy { it.absolutePath }.take(18)) {
                if (file.length() <= 0 || file.length() > 4L * 1024L * 1024L ||
                    file.length() > budget) continue
                val folder = if (file.parentFile?.name == "spv") "spv"
                    else if (file.parentFile?.name == "pipelines") "pipelines" else ""
                val relative = if (folder.isEmpty()) file.name else "$folder/${file.name}"
                zip.putNextEntry(ZipEntry("gt-pipeline-capture/$relative"))
                file.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
                budget -= file.length()
                exported++
            }
            exported
        } catch (e: Exception) {
            Log.w(TAG, "Could not export Gran Turismo shader capture", e)
            0
        }
    }

    /**
     * Demon’s Souls GPU light capture. Export the queue shaders, pipeline layouts,
     * resolved inputs and GPU light lists alongside the frame-correlated session log.
     */
    private fun exportDsLightingCapture(context: Context, zip: ZipOutputStream): Int {
        val launch = File(context.filesDir, "logs/last-launch.txt")
        // Use the same opt-in as the recorder before scanning the dump directory.
        if (!launch.isFile || !DemonsSoulsDiagnosticArgs.shouldDumpShaders(launch.readLines().toTypedArray())) return 0
        val dump = File(context.filesDir, "ds-lighting-dumps")
        if (!dump.isDirectory) return 0
        val queueShaders = setOf("f0c482b0b355e9de", "e3daeb1e7426761b", "32c7da582db1795a")
        val producerShaders = setOf("afd9334e8581cda2", "e31a5473e9ee7503", "b631777eb4aee68c",
            "cfc1d9193e7f9e53", "c92deb23fc611b10", "684e797dce67bb8e")
        // Vulkan already records this 360-layer light-atlas storage writer, but
        // older Android exports silently excluded its SPIR-V and pipeline JSON.
        val atlasWriterShaders = setOf("c03afccb96a13c5d")
        val coefficientWriterShaders = setOf("2f493aadc660cf03", "567d21ad45386c8d",
            "bcbcc6ba1e68c974", "acce347eef557bd2")
        val postShaders = setOf("3265b01ed00a5c01", "17defa333d9d1e22", "d1768d02fcf96a58",
            "844e5697cf62ecd7", "a5fc1658592e3cba", "41a57a218d07a778")
        val countProducers = setOf("cb3b9c1ea64fe876", "c387ee3c610ed66b", "b89a7139ba15ee52", "3b7e54e11ee65120", "fb18d110fab8234e", "2454ae3e3a6cbdab",
            "b16650e4c9acfddd", "d45e1b87d6741f63")
        val dominantShaders = countProducers + setOf("f0c140ea8df8f532", "2337192397a30339", "651f53f5932d8794", "aff9c7ef505c6253",
            "c96f3fcde8141266", "552d823dcfcf2dee",
            "34c51585c926a664", "a7208481a1f2b760", "3dce2bd78d58db62", "895c9fe037e704f5",
            "f825a988127faeb4", "74b55dea9562eda1", "cfc1d9193e7f9e53", "c92deb23fc611b10")
        val depthProbeHashes = setOf("552d823dcfcf2dee","651f53f5932d8794","13f07ce83dc1cc67","a9cdf62111c5b448","aff9c7ef505c6253","c96f3fcde8141266","6254880342eb8db4","31e660625354d953","3cc41a5737b15e7f","9da9c10e59d6e38e","e1638ea46c70bc9c","868546d85ce5090a","0a472b34f593b99b","3dce2bd78d58db62","895c9fe037e704f5")
        val watched = depthProbeHashes + dominantShaders + queueShaders + producerShaders + atlasWriterShaders + coefficientWriterShaders + postShaders + setOf(
            "3dfe402653925fbf", "6cbfe18ea2005263", "1ce1a858f62b5a11",
            "c2e01fbe98f5ebab", "23056085c1120461", "fabe0bcb275a3005",
            "e75589aa0bb3ae52", "93b0be7f1a0293d1"
        )
        return try {
            // Queue data belongs to one launch; cached shaders and pipelines
            // can legitimately predate it. Do not silently mix old ray rows
            // with the current session's identical frame numbers.
            val launchTime = File(context.filesDir, "logs/last-launch.txt").lastModified()
            val decisionCapture = launch.takeIf { it.isFile }?.readLines()
                ?.lastOrNull { it.matches(Regex("KYTY_DS_MATRIX=[0-9]+")) } == "KYTY_DS_MATRIX=8"
            // F's explicit dependency closure is independent of the legacy
            // watched-hash lists and per-directory optional file limits below.
            val requiredPlan = if (decisionCapture) DsLightingCaptureExport.discover(dump, launchTime) else null
            val exactDepthFiles = File(dump, "queue-state").listFiles().orEmpty()
                .filter { (it.name.startsWith("ds_geometry_coverage_f") || it.name.startsWith("ds_discard_active_") || it.name.startsWith("ds_vertex_position_") || it.name.startsWith("ds_vertex_producer_") || it.name.startsWith("ds_prelight_witness_")) && it.extension == "json" &&
                    (launchTime == 0L || it.lastModified() >= launchTime) && it.length() <= 8L*1024L*1024L }
                .flatMap { f -> Regex("spv/[a-z]+_[0-9a-f]{16}_[0-9a-f]{16}\\.spv").findAll(f.readText()).map { it.value.substringAfter("/") }.toList() }
                .toSet()
            val witnessHashes = exactDepthFiles.mapNotNull {
                Regex("[a-z]+_([0-9a-f]{16})_").find(it)?.groupValues?.get(1)
            }.toSet()
            val vertexProducerHashes = File(dump, "queue-state").listFiles().orEmpty().filter { it.name.startsWith("ds_vertex_producer_") && (launchTime == 0L || it.lastModified() >= launchTime) }.mapNotNull { Regex("ds_vertex_producer_([0-9a-f]{16})_").find(it.name)?.groupValues?.get(1) }.toSet()
            val candidates = listOf("queue-state", "guest-shaders", "spv", "pipelines", "buffers").flatMap { subdir ->
                val files = File(dump, subdir).listFiles().orEmpty()
                    .filter { file ->
                        file.isFile && file.length() > 0L &&
                            ((subdir != "queue-state" && subdir != "buffers") ||
                                launchTime == 0L || file.lastModified() >= launchTime) &&
                            (subdir == "guest-shaders" ||
                                (subdir == "queue-state" &&
                                    (file.name.matches(Regex("ds_ray_producer_f[0-9]+_s[0-9]+(_t[0-9]+)?(_target)?\\.json")) ||
                                     file.name.matches(Regex("ds_relight_trace_f[0-9]+_s[0-9]+_p[0-9]+\\.(json|bin)")) ||
                                     file.name.matches(Regex("ds_transition_edge_f[0-9]+_s[0-9]+_p[0-9]+\\.json")) ||
                                     file.name.matches(Regex("ds_vertex_position_[0-9a-f]{16}_f[0-9]+_s[0-9]+_p[0-9]+(_pair[0-9]+)?\\.json")) ||
                                     file.name.matches(Regex("ds_geometry_coverage_f[0-9]+(_active)?\\.json")) ||
                                     file.name.matches(Regex("ds_discard_active_[0-9a-f]{16}_n[01]\\.json")) ||
                                     file.name.matches(Regex("ds_albedo_chain_p[0-3]\\.json")) ||
                                     file.name.matches(Regex("ds_prelight_events_[0-9]+\\.jsonl")) ||
                                     file.name.startsWith("ds_vertex_producer_") ||
                                     file.name.startsWith("ds_prelight_anchor") ||
                                     file.name.startsWith("ds_prelight_witness_") ||
                                     file.name == "ds_prelight_recent.jsonl" ||
                                     file.name == "ds_prelight_status.json" ||
                                     file.name.matches(Regex("ds_geometry_writer_[0-9a-f]{16}_f[0-9]+_s[0-9]+_p[0-9]+\\.json")) ||
                                     file.name.matches(Regex("ds_dominant_material_f[0-9]+_s[0-9]+\\.json")) ||
                                     file.name.matches(Regex("ds_depth_prepass_f[0-9]+_s[0-9]+_p[0-9]+(_d[0-9]+)?\\.json")) ||
                                     file.name.matches(Regex("ds_scene_writer_f[0-9]+_p[0-9]+\\.json")) ||
                                     file.name.matches(Regex("ds_light_bridge_(bright|onset|paired_dark|post_transition)_f[0-9]+(_q(0|8|33))?\\.json")) ||
                                     file.name.matches(Regex("ds_gbuffer_material_(bright|onset|dark|post_transition)_f[0-9]+_s[0-9]+(_ps[0-9a-f]{16})?\\.json")))) ||
                                (watched + vertexProducerHashes + witnessHashes).any { hash -> file.name.contains("_${hash}_") }) &&
                            (when (subdir) {
                                "spv" -> file.extension == "spv"
                                "pipelines" -> file.extension == "json"
                                "buffers" -> file.extension == "bin"
                                "queue-state" -> file.extension == "json" || file.extension == "bin" || file.extension == "jsonl"
                                "guest-shaders" -> file.name.matches(Regex("(cs|vs|ps|ms|ls|hs|ds)_[0-9a-f]{16}_probe\\.bin"))
                                else -> false
                            })
                    }
                    .sortedWith(compareByDescending<File> { file ->
                        countProducers.any { hash -> file.name.contains("_${hash}_") }
                    }.thenByDescending { file ->
                        dominantShaders.any { hash -> file.name.contains("_${hash}_") } || file.name.startsWith("ds_dominant_material_f")
                    }.thenByDescending { file ->
                        file.name.startsWith("ds_gbuffer_material_") ||
                            file.name.startsWith("ds_light_bridge_") ||
                            file.name.startsWith("ds_scene_writer_f") ||
                            file.name.startsWith("ds_ray_producer_f")
                    }.thenByDescending { file ->
                        coefficientWriterShaders.any { hash -> file.name.contains("_${hash}_") }
                    }.thenByDescending { file ->
                        (queueShaders + producerShaders + atlasWriterShaders).any { hash -> file.name.contains("_${hash}_") }
                    }.thenByDescending { file ->
                        postShaders.any { hash -> file.name.contains("_${hash}_") }
                    }.thenByDescending { it.lastModified() })
                val selected = if (subdir == "queue-state") {
                    // A busy scene can produce more than 96 small JSON
                    // files. Give the producer captures their own slots so
                    // the ZIP actually contains the data cited by the log.
                    val newest = files.sortedByDescending { it.lastModified() }
                    val geometry = newest.filter { it.name.startsWith("ds_geometry_writer_") }
                    val countTraces = newest.filter { it.name.startsWith("ds_count_producer_") }
                    val upstreamCounts = countTraces.filter { it.name.contains("cb3b9c1ea64fe876") }.let { rows ->
                        val secondary = rows.filter { it.name.contains("_secondary_") }
                        (secondary.filter { it.name.endsWith("_p3.json") }.take(10) +
                            secondary.filter { it.name.endsWith("_p2.json") }.take(8) +
                            secondary.take(12) + secondary.takeLast(8) +
                            rows.filterNot { it.name.contains("_secondary_") }.take(6)).distinct()
                    }
                    val rayTargets = newest.filter { it.name.startsWith("ds_ray_producer_f") && it.name.endsWith("_target.json") }
                    // Retain both the first and last matched updates of the actually consumed probes.
                    val prioritizedRays = (rayTargets.takeLast(10) + rayTargets.take(20)).distinct()
                    val relightTraces = newest.filter { it.name.startsWith("ds_relight_trace_") }.take(18)
                    // These were omitted entirely in 100133 because the old producer list exceeded 96.
                    val bridge = newest.filter { it.name.startsWith("ds_light_bridge_") }.take(18) +
                        newest.filter { it.name.startsWith("ds_gbuffer_material_") }.take(12) +
                        newest.filter { it.name.startsWith("ds_scene_writer_f") }.take(4)
                    val edges = newest.filter { it.name.startsWith("ds_transition_edge_") }.take(8)
                    // Geometry coverage has four distinct causal phases per launch. Keep all before large producer dumps.
                    val coverage = newest.filter { it.name.startsWith("ds_geometry_coverage_f") }
                    val depthOwners = newest.filter { it.name.startsWith("ds_depth_prepass_f") }
                    val positions = newest.filter { it.name.startsWith("ds_vertex_position_") }.take(24)
                    val visibility = countTraces.filter { it.name.contains("fb18d110fab8234e") }
                    val atlas = newest.filter { it.name.startsWith("cs_c03afccb96a13c5d_atlas_inputs_") }
                    val source = newest.filter { it.name.startsWith("cs_bcbcc6ba1e68c974_ray_hits_") ||
                        it.name.startsWith("cs_567d21ad45386c8d_radiance_") }
                    val albedoChain = newest.filter { it.name.startsWith("ds_albedo_chain_p") }.take(4)
                    val activeDiscard = newest.filter { it.name.startsWith("ds_discard_active_") }.take(14)
                    val rootTrace = newest.filter { it.name.startsWith("ds_prelight_") }.sortedBy { when {
                        it.name == "ds_prelight_status.json" -> -8
                        it.name == "ds_prelight_witness_depth.json" -> -7
                        it.name.startsWith("ds_prelight_witness_") && it.extension=="json" -> -6
                        it.name.startsWith("ds_prelight_witness_") -> -5
                        it.name == "ds_prelight_anchor.json" -> -3
                        it.name == "ds_prelight_recent.jsonl" -> -2
                        it.name == "ds_prelight_anchor_before.bin" -> -2
                        it.name == "ds_prelight_anchor_after.bin" -> -1
                        else -> it.name.removePrefix("ds_prelight_events_").substringBefore(".").toIntOrNull() ?: 999
                    } }
                    val vertexProducers = newest.filter { it.name.startsWith("ds_vertex_producer_") }
                        .sortedBy { when {
                            it.name == "ds_vertex_producer_cpu_status.json" -> 0
                            it.name == "ds_vertex_producer_cpu_source.jsonl" -> 1
                            it.name.startsWith("ds_vertex_producer_cpu_edge_") -> 2
                            it.name.startsWith("ds_vertex_producer_22e0328668b00aa3_") -> 3
                            else -> 4
                        } }
                    val producer = (visibility.take(56) + rootTrace + vertexProducers + coverage + positions + albedoChain + depthOwners + activeDiscard + bridge + upstreamCounts + relightTraces + atlas.take(12) + source.take(16) +
                        prioritizedRays.take(8) + coverage + edges + depthOwners + positions +
                        countTraces.filterNot { it.name.contains("cb3b9c1ea64fe876") }
                        .sortedByDescending { it.name.endsWith("_p3.json") }.take(40) + upstreamCounts +
                        geometry.filter { it.name.contains("f0c140ea8df8f532") }.take(4) +
                        geometry.filterNot { it.name.contains("f0c140ea8df8f532") }.take(20) +
                        newest.filter { it.name.startsWith("ds_dominant_material_f") }.take(2) +
                        newest.filter { it.name.startsWith("ds_ray_producer_f") && !it.name.endsWith("_target.json") }.take(16) +
                        newest.filter { it.name.startsWith("cs_c03afccb96a13c5d_atlas_inputs_") }
                        .take(18) +
                        newest.filter { it.name.startsWith("cs_bcbcc6ba1e68c974_ray_hits_") }.take(18) +
                        newest.filter { it.name.startsWith("cs_567d21ad45386c8d_radiance_") }.take(16)).distinct()
                    producer + (files - producer.toSet()).take((96 - producer.size).coerceAtLeast(0))
                } else {
                    val relightModules = if (subdir == "spv" || subdir == "pipelines")
                        files.filter { it.name.contains("_bcbcc6ba1e68c974_") } else emptyList()
                    val sceneModules = if (subdir == "spv" || subdir == "pipelines")
                        files.filter { f -> listOf("34c51585c926a664", "a7208481a1f2b760", "f825a988127faeb4", "74b55dea9562eda1").any { f.name.contains("_${it}_") } } else emptyList()
                    val depthProbeModules = depthProbeHashes.flatMap { hash -> files.filter { it.name.contains("_${hash}_") }.take(8) }.distinct()
                    val firstLightModules = files.filter { f -> listOf("f0c482b0b355e9de","3dfe402653925fbf","e3daeb1e7426761b").any { f.name.contains("_${it}_") } }
                    val causalModules = if (subdir == "spv" || subdir == "pipelines")
                        files.filter { it.name.contains("_fb18d110fab8234e_") || it.name.contains("_cb3b9c1ea64fe876_") } else emptyList()
                    (files.filter { it.name in exactDepthFiles } + files.filter { f ->
                        (subdir == "guest-shaders" && witnessHashes.any { f.name.contains("_${it}_") }) ||
                        vertexProducerHashes.any { f.name.contains("_${it}_") }
                    } + depthProbeModules + firstLightModules + causalModules + sceneModules + relightModules + files).distinct().take(when (subdir) {
                        "guest-shaders" -> 96
                        "spv" -> 48
                        else -> 24
                    })
                }
                selected.map { subdir to it }
            }
            var count = 0
            var budget = 80L * 1024L * 1024L
            val info = "PPSA01341 lighting shaders and GPU buffer capture. " +
                "The session.log entries [DS_GPU_BUFFER_CAPTURE] contain native Vulkan " +
                "buffer summaries; buffers/*.bin contain the actual bytes. " +
                "Join DS_QUEUE_TILES, DS_QUEUE_CAPTURE, DS_QUEUE_IMAGE, DS_QUEUE_EXECUTED and " +
                "DS_QUEUE_DRAW by frame and queue. queue-state contains the most recent " +
                "binding snapshots and GPU tile lists. Join DS_GBUFFER_DRAW, DS_GBUFFER_PIXELS, " +
                "DS_GBUFFER_PIXEL to DS_MATERIAL_LIGHT and DS_MATERIAL_HANDOFF by draw_frame and material shader. " +
                "The material lighting image markers identify the immediately following pixel probe. " +
                "DS_LIGHT_MATH_VARIANT identifies instrumented shader binaries. DS_LIGHT_MATH records the exact " +
                "shader values for the queue 33 pixels. Join DS_LIGHT_TERM by frame, submit and sample. Terms " +
                "report the last active sample and total contribution before/after shadow weighting at each site. " +
                "DS_LIGHT_ATLAS_TEXELS reports the raw RGB16 footprint and DS_LIGHT_ATLAS_WRITER the recent " +
                "overlapping output bindings. DS_LIGHT_ATLAS_INPUT identifies the queue-state JSON with the " +
                "atlas writer's live SRT words, workgroup Z indices, selected coefficient words and raw " +
                "atlas texels copied immediately after that dispatch. " +
                "Use the in-bounds fields to distinguish zero values from reads outside the bound slots. " +
                "The coefficient_writer object compares the same records immediately before and after the " +
                "coefficient dispatch and at the atlas. Its matched_source fields contain slot 3 coefficients " +
                "and slot 2 weight bits for the same probe IDs. DS_COEFFICIENT_PAIRED confirms a matching " +
                "writer and atlas in the same frame. inputs_before.source_writer gives the upstream binding " +
                "provenance. When available, source_dispatch and source_words_after_writer describe the " +
                "dispatch producing the slot 3 values. For 567d21ad45386c8d, probe_indices maps " +
                "workgroup Z to the output record. radiance_file names the bound image in queue-state " +
                "as tightly packed little-endian RGBA16F rows. guest-shaders contains their guest compute code. " +
                "Compare radiance_digest with sampled_compute_writer.radiance_digest and join " +
                "DS_RADIANCE_IMAGE_WRITER, DS_RADIANCE_BUFFER_WRITER and DS_RADIANCE_CACHE by tick and owner. " +
                "The relight_inputs record lists the exact probe indices, ray-hit summaries and light masks " +
                "read by bcbcc6ba1e68c974, with bound-buffer writer candidates. " +
                "selected_lights stores the records used by the two-level light mask; mask_writer stores " +
                "the upstream producer's live bindings, inputs and GPU mask words from the same dispatch. " +
                "probe_positions and probe_bounds are indexed by probe_indices. Full paired snapshots " +
                "and low-radiance snapshots have separate storage from periodic atlas samples. " +
                "A DS_QUEUE_TILES record with radiance_paired=true shares its frame with an atlas or radiance capture. " +
                "Join DS_POST_PASS, DS_POST_BINDING and DS_POST_TARGET by light_frame and pass. " +
                "ds_gbuffer_material_* captures the same 8x8 fixed R32_UINT grid before and " +
                "after a verified material draw in bright/onset/dark/post-transition candidate phases, with color masks, " +
                "depth/stencil, exact D32 depth samples and load state; shader hashes are part of " +
                "the filename so materials sharing a submit cannot overwrite one another. " +
                "ds_light_bridge_* captures the same 8x8 normalized grid of R32_UINT " +
                "G-buffer albedo and R16G16B16A16 HDR immediately after queue 33, " +
                "in observed bright, onset, paired-dark and post-transition candidate phases. " +
                "ds_scene_writer_f*_p*.json captures the 0x17defa... scene writer at " +
                "observed bright, first dark onset and paired dark phases, with fixed " +
                "64-point pre/post grids and shader buffer bindings.\n"
            zip.putNextEntry(ZipEntry("ds-lighting-capture/README.txt"))
            zip.write(info.toByteArray(Charsets.UTF_8))
            zip.closeEntry()
            count++
            File(dump, "device.json").takeIf { requiredPlan == null && it.isFile && it.length() in 1L..65536L }?.let { file ->
                zip.putNextEntry(ZipEntry("ds-lighting-capture/device.json"))
                file.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
                count++
            }
            // Reserve space for matching shader modules and pipeline JSON.
            val inventory = StringBuilder()
            if (requiredPlan != null) {
                var selection = DsLightingCaptureExport.select(requiredPlan, candidates.map { it.second })
                inventory.appendLine("SCHEMA 2 required_dependencies_first total_budget=${DsLightingCaptureExport.TOTAL_BUDGET} queue_budget=${DsLightingCaptureExport.QUEUE_BUDGET}")
                for (entry in selection.entries) {
                    val input = try {
                        entry.file.inputStream()
                    } catch (error: java.io.IOException) {
                        selection = selection.withSkippedEntry(entry, DsLightingCaptureExport.Problem(
                            if (entry.required) "REQUIRED_EXPORT_READ_FAILED" else "OPTIONAL_EXPORT_READ_FAILED",
                            entry.path, error.javaClass.simpleName))
                        continue
                    }
                    zip.putNextEntry(ZipEntry("ds-lighting-capture/${entry.path}"))
                    var copied = 0L
                    var grew = false
                    var readFailure: String? = null
                    val digest = java.security.MessageDigest.getInstance("SHA-256")
                    input.use {
                        val bytes = ByteArray(64 * 1024)
                        while (copied < entry.bytes) {
                            val n = try {
                                input.read(bytes, 0, minOf(bytes.size.toLong(), entry.bytes - copied).toInt())
                            } catch (error: java.io.IOException) {
                                readFailure = error.javaClass.simpleName
                                -1
                            }
                            if (n < 0) break
                            zip.write(bytes, 0, n)
                            digest.update(bytes, 0, n)
                            copied += n
                        }
                        if (readFailure == null) {
                            grew = try { input.read() >= 0 } catch (error: java.io.IOException) {
                                readFailure = error.javaClass.simpleName
                                false
                            }
                        }
                    }
                    zip.closeEntry()
                    if (readFailure != null) {
                        selection = selection.withProblem(DsLightingCaptureExport.Problem(
                            if (entry.required) "REQUIRED_EXPORT_READ_FAILED" else "OPTIONAL_EXPORT_READ_FAILED",
                            entry.path, readFailure!!))
                    }
                    if (copied != entry.bytes || grew) {
                        selection = selection.withProblem(DsLightingCaptureExport.Problem(
                            if (entry.required) "REQUIRED_EXPORT_SIZE_CHANGED" else "OPTIONAL_EXPORT_SIZE_CHANGED",
                            entry.path, "planned=${entry.bytes} copied=$copied grew=$grew"))
                    }
                    val sha = digest.digest().joinToString("") { "%02x".format(it.toInt() and 255) }
                    if (entry.expectedSha256 != null && entry.expectedSha256 != sha) {
                        selection = selection.withProblem(DsLightingCaptureExport.Problem(
                            if (entry.required) "REQUIRED_EXPORT_DIGEST_CHANGED" else "OPTIONAL_EXPORT_DIGEST_CHANGED",
                            entry.path, "exported sha256 differs from manifest"))
                    }
                    inventory.appendLine("INCLUDED ${if (entry.required) "REQUIRED" else "OPTIONAL"} ${entry.path} bytes=$copied sha256=$sha")
                    count++
                }
                selection.problems.forEach {
                    inventory.appendLine("${it.code} ${it.path} ${it.detail}")
                }
                inventory.appendLine("REQUIRED_CLOSURE ${if (selection.requiredComplete) "COMPLETE" else "INCOMPLETE"}; file transport only, no G0/P8 verdict")
                zip.putNextEntry(ZipEntry("ds-lighting-capture/EXPORT-CLOSURE.json"))
                zip.write(DsLightingCaptureExport.summary(requiredPlan, selection).toString(2).toByteArray(Charsets.UTF_8))
                zip.closeEntry()
                count++
            } else {
                var queueBudget = 64L * 1024L * 1024L
                for ((subdir, file) in candidates) {
                    if (file.length() > 8L * 1024L * 1024L || file.length() > budget ||
                        (subdir == "queue-state" && file.length() > queueBudget)) {
                        inventory.appendLine("OMITTED $subdir/${file.name} bytes=${file.length()}")
                        continue
                    }
                    if (subdir == "queue-state") queueBudget -= file.length()
                    inventory.appendLine("INCLUDED $subdir/${file.name} bytes=${file.length()}")
                    zip.putNextEntry(ZipEntry("ds-lighting-capture/${subdir}/${file.name}"))
                    file.inputStream().use { it.copyTo(zip) }
                    zip.closeEntry()
                    budget -= file.length()
                    count++
                }
            }
            zip.putNextEntry(ZipEntry("ds-lighting-capture/EXPORT-INVENTORY.txt"))
            zip.write(inventory.toString().toByteArray(Charsets.UTF_8))
            zip.closeEntry()
            count+1
        } catch (e: Exception) {
            Log.w(TAG, "Could not export Demon's Souls native lighting capture", e)
            0
        }
    }

    private fun copyAtMost(input: InputStream, output: ZipOutputStream, maxBytes: Long) {
        val buffer = ByteArray(8192)
        var remaining = maxBytes
        while (remaining > 0) {
            val read = input.read(buffer, 0, minOf(buffer.size.toLong(), remaining).toInt())
            if (read <= 0) break
            output.write(buffer, 0, read)
            remaining -= read
        }
    }
}
