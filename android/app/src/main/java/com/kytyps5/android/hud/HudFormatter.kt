package com.kytyps5.android.hud

import java.util.Locale

/** Layout density of the in-game performance panel. Persisted as a stable string. */
enum class HudMode(val label: String, val storageValue: String) {
    FULL("Full", "full"),
    COMPACT("Compact", "compact"),
    MINIMAL("Minimal", "minimal");

    companion object {
        fun fromStorage(value: String?): HudMode =
            entries.firstOrNull { it.storageValue == value } ?: COMPACT
    }
}

/** One HUD refresh; null fields are unknown on this device and are left out. */
data class HudSample(
    val frames: FrameStats? = null,
    val cpuTempC: Float? = null,
    val gpuTempC: Float? = null,
    val gpuLoadPercent: Int? = null,
    val cpuLoadPercent: Int? = null,
    val memory: MemInfo? = null,
    val appRssMiB: Int? = null,
    val batteryPercent: Int? = null,
    val batteryTempC: Float? = null,
    val batteryCharging: Boolean? = null,
    // Normalized process CPU load, only used when Android hides /proc/stat.
    val appCpuLoadPercent: Int? = null,
)

/** Formats a [HudSample] into compact lines (GameNative/Winlator-style HUD, own implementation). */
object HudFormatter {
    data class Metric(val label: String, val value: String)

    /** Fixed, independent cells: no changing rows when a sensor is missing. */
    fun fullMetrics(s: HudSample): List<Metric> = listOf(
        Metric("FPS", s.frames?.let { String.format(Locale.US, "%.0f", it.fps) } ?: "--"),
        Metric("FRAME MS", s.frames?.frameTimeMs?.let { String.format(Locale.US, "%.1f", it) } ?: "--"),
        Metric(if (s.cpuLoadPercent == null && s.appCpuLoadPercent != null) "CPU APP" else "CPU",
            (s.cpuLoadPercent ?: s.appCpuLoadPercent)?.let { "$it%" } ?: "--"),
        Metric("GPU", s.gpuLoadPercent?.let { "$it%" } ?: "--"),
        Metric("TEMP BAT", s.batteryTempC?.let(::deg) ?: "--"),
        Metric("RAM GB", s.memory?.let { "${gib(it.usedKb)}/${gib(it.totalKb)}" } ?: "--"),
        Metric("APP MB", s.appRssMiB?.toString() ?: "--"),
        Metric("SWAP GB", s.memory?.takeIf { it.swapTotalKb > 0 }?.let { "${gib(it.swapUsedKb)}/${gib(it.swapTotalKb)}" } ?: "--"),
        Metric("BATERIA", s.batteryPercent?.let { "$it%" + if (s.batteryCharging == true) "⚡" else "" } ?: "--"),
    )

    /** Percentage of all available logical-core capacity, not one-core percentage. */
    fun appCpuPercent(cpuDeltaMs: Long, elapsedMs: Long, cores: Int): Int? =
        if (cpuDeltaMs < 0 || elapsedMs <= 0 || cores <= 0) null
        else (100.0 * cpuDeltaMs / elapsedMs / cores).toInt().coerceIn(0, 100)


    fun lines(sample: HudSample, mode: HudMode = HudMode.FULL): List<String> = when (mode) {
        HudMode.MINIMAL -> listOf(fps(sample))
        HudMode.COMPACT -> listOf(
            fps(sample),
            "GPU  " + (sample.gpuLoadPercent?.let { "$it%" } ?: "--"),
            "TEMP " + (sample.batteryTempC?.let { deg(it) } ?: "--"),
            "RAM  " + (sample.memory?.let { "${gib(it.usedKb)}/${gib(it.totalKb)} GB" }
                ?: sample.appRssMiB?.let { "$it MB" } ?: "--"),
        )
        HudMode.FULL -> fullLines(sample)
    }

    /** Fixed-width compact cards, no repeated labels or padding in the values. */
    fun compactValues(sample: HudSample): List<String> = listOf(
        sample.frames?.let { String.format(Locale.US, "%.0f", it.fps) } ?: "--",
        sample.gpuLoadPercent?.let { "$it%" } ?: "--",
        sample.batteryTempC?.let { deg(it) } ?: "--",
        sample.memory?.let { "${gib(it.usedKb)}/${gib(it.totalKb)}" }
            ?: sample.appRssMiB?.let { "${it}M" } ?: "--",
    )

    private fun fps(sample: HudSample): String =
        sample.frames?.let { String.format(Locale.US, "FPS  %.0f", it.fps) } ?: "FPS  --"

    private fun fullLines(sample: HudSample): List<String> = listOfNotNull(
        sample.frames?.let { f ->
            val ms = f.frameTimeMs?.let { String.format(Locale.US, " %.1f ms", it) } ?: ""
            String.format(Locale.US, "FPS %.0f%s", f.fps, ms)
        } ?: "FPS --",
        sample.cpuLoadPercent?.let { "CPU $it%" },
        sample.gpuLoadPercent?.let { "GPU $it%" },
        sample.batteryTempC?.let { "TEMP ${deg(it)}" },
        ram(sample),
        swap(sample.memory),
        battery(sample),
    )

    private fun ram(sample: HudSample): String? {
        val system = sample.memory?.let { "RAM ${gib(it.usedKb)}/${gib(it.totalKb)} GB" }
        val app = sample.appRssMiB?.let { "app ${it} MB" }
        return listOfNotNull(system, app).joinToString(" · ").ifEmpty { null }
    }

    private fun swap(memory: MemInfo?): String? =
        memory?.takeIf { it.swapTotalKb > 0 }?.let { "SWAP ${gib(it.swapUsedKb)}/${gib(it.swapTotalKb)} GB" }

    /** kB -> GiB with one decimal; RAM and swap use the same unit as their totals. */
    private fun gib(kb: Long): String = String.format(Locale.US, "%.1f", kb / 1_048_576.0)

    private fun battery(sample: HudSample): String? {
        val percent = sample.batteryPercent ?: return null
        val charging = if (sample.batteryCharging == true) "⚡" else ""
        return "BAT $percent%$charging"
    }

    private fun deg(celsius: Float): String = String.format(Locale.US, "%.0f°C", celsius)
}
