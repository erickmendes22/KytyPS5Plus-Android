package com.kytyps5.android.hud

import android.content.Context
import com.kytyps5.android.tr
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.BatteryManager
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.widget.TextView
import android.widget.LinearLayout
import android.view.Gravity
import android.view.View
import android.text.TextUtils
import java.io.File

/**
 * Toggleable performance overlay. FPS/frame time come from the emulator's window title (pushed by
 * [onTitle]); temperatures, GPU load, RAM and battery are sampled once a second on a background
 * thread and shown only when the device exposes them.
 */
class PerformanceHud(context: Context) {
    private val appContext = context.applicationContext
    private val sensors = SysfsSensors()
    private val main = Handler(Looper.getMainLooper())
    private var thread: HandlerThread? = null
    private var background: Handler? = null

    @Volatile
    private var mode: HudMode = HudMode.COMPACT
    private var previousCpu: Pair<Long, Long>? = null
    private var previousAppCpu: Pair<Long, Long>? = null

    @Volatile
    private var frames: FrameStats? = null

    @Volatile
    private var framesAtMs = 0L

    private val d = context.resources.displayMetrics.density
    private fun dp(value: Int) = (value * d).toInt().coerceAtLeast(1)
    private val compactValues = mutableListOf<TextView>()
    private val compactRow = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        listOf("FPS" to 26, "GPU" to 30, "TEMP" to 31, "RAM GB" to 52).forEachIndexed { index, (name, width) ->
            if (index > 0) addView(View(context).apply {
                setBackgroundColor(Color.argb(85, 123, 158, 184))
            }, LinearLayout.LayoutParams(dp(1), dp(17)))
            val value = TextView(context).apply {
                gravity = Gravity.CENTER
                includeFontPadding = false
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                textSize = if (index == 0) 14f else 11f
                setTextColor(if (index == 0) Color.rgb(102, 222, 241) else Color.rgb(235, 243, 251))
                setSingleLine(true)
                ellipsize = TextUtils.TruncateAt.END
                text = "--"
            }
            compactValues += value
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                addView(TextView(context).apply {
                    text = name
                    textSize = 8f
                    includeFontPadding = false
                    gravity = Gravity.CENTER
                    setTextColor(Color.rgb(160, 185, 205))
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                    letterSpacing = 0.04f
                    setSingleLine(true)
                }, LinearLayout.LayoutParams(-1,-2))
                addView(value, LinearLayout.LayoutParams(-1,-2))
            }, LinearLayout.LayoutParams(dp(width),-2))
        }
    }
    private val fullLabels = mutableListOf<TextView>()
    private val fullValues = mutableListOf<TextView>()
    private val fullPanel = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        visibility = View.GONE
        val widths = listOf(36, 54, 54, 43, 54, 64, 58, 66, 49)
        val metrics = HudFormatter.fullMetrics(HudSample())
        // One unobtrusive strip on wide landscape screens; two fixed rows on
        // narrower displays. All values and their units have their own cells.
        val groups = if (context.resources.configuration.screenWidthDp >= 600)
            listOf(metrics.indices.toList()) else listOf((0..4).toList(), (5..8).toList())
        groups.forEachIndexed { rowIndex, indices ->
            if (rowIndex > 0) addView(View(context).apply {
                setBackgroundColor(Color.argb(75, 123, 158, 184))
            }, LinearLayout.LayoutParams(-1, dp(1)).apply { topMargin = dp(3); bottomMargin = dp(3) })
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                indices.forEachIndexed { indexInRow, index ->
                    if (indexInRow > 0) addView(View(context).apply {
                        setBackgroundColor(Color.argb(75, 123, 158, 184))
                    }, LinearLayout.LayoutParams(dp(1), dp(24)))
                    val label = TextView(context).apply {
                        text = context.tr(metrics[index].label)
                        textSize = 8.5f
                        gravity = Gravity.CENTER
                        includeFontPadding = false
                        setSingleLine(true)
                        setTextColor(Color.rgb(171, 191, 211))
                    }
                    val value = TextView(context).apply {
                        text = metrics[index].value
                        textSize = if (index == 0) 15f else 12f
                        gravity = Gravity.CENTER
                        includeFontPadding = false
                        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                        setSingleLine(true)
                        setTextColor(if (index == 0) Color.rgb(102, 222, 241) else Color.rgb(235, 243, 251))
                    }
                    fullLabels += label
                    fullValues += value
                    addView(LinearLayout(context).apply {
                        orientation = LinearLayout.VERTICAL
                        gravity = Gravity.CENTER
                        minimumWidth = dp(widths[index])
                        setPadding(dp(3), 0, dp(3), 0)
                        addView(label, LinearLayout.LayoutParams(-1, -2))
                        addView(value, LinearLayout.LayoutParams(-1, -2))
                    }, LinearLayout.LayoutParams(dp(widths[index]), -2))
                }
            }, LinearLayout.LayoutParams(-2, -2))
        }
    }
    private val measurements = TextView(context).apply {
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        textSize = 10f
        setTextColor(Color.rgb(235,243,251))
        includeFontPadding = false
        setLineSpacing(0f, 1f)
        maxWidth = dp(235)
        text = "FPS --"
        visibility = View.GONE
    }
    val view: LinearLayout = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        setPadding(dp(4), dp(3), dp(4), dp(3))
        background = GradientDrawable().apply {
            setColor(Color.argb(210, 12, 22, 34))
            cornerRadius = dp(7).toFloat()
            setStroke(dp(1), Color.argb(140, 81, 136, 166))
        }
        addView(compactRow)
        addView(fullPanel)
        addView(measurements)
        contentDescription = context.tr("HUD de desempenho. Arraste para mover.")
        isClickable = true
        isFocusable = true
    }

    private fun render(sample: HudSample, activeMode: HudMode) {
        val compact = activeMode == HudMode.COMPACT
        compactRow.visibility = if (compact) View.VISIBLE else View.GONE
        fullPanel.visibility = if (activeMode == HudMode.FULL) View.VISIBLE else View.GONE
        measurements.visibility = if (activeMode == HudMode.MINIMAL) View.VISIBLE else View.GONE
        if (compact) {
            HudFormatter.compactValues(sample).forEachIndexed { i, value ->
                if (compactValues[i].text.toString() != value) compactValues[i].text = value
            }
        } else if (activeMode == HudMode.FULL) {
            HudFormatter.fullMetrics(sample).forEachIndexed { i, metric ->
                val label = view.context.tr(metric.label)
                if (fullLabels[i].text.toString() != label) fullLabels[i].text = label
                if (fullValues[i].text.toString() != metric.value) fullValues[i].text = metric.value
            }
        } else {
            val formatted = HudFormatter.lines(sample, HudMode.MINIMAL).single()
            if (measurements.text.toString() != formatted) measurements.text = formatted
        }
    }

    /** Changes the visual density without restarting the GPU or the emulator. */
    fun setMode(next: HudMode) {
        mode = next
        main.post {
            measurements.textSize = if (next == HudMode.MINIMAL) 14f else 10f
            render(HudSample(frames = frames), next)
        }
    }

    val isRunning: Boolean get() = thread != null

    fun onTitle(title: CharSequence?) {
        FrameStats.fromTitle(title)?.let {
            frames = it
            framesAtMs = SystemClock.elapsedRealtime()
        }
    }

    fun start() {
        if (thread != null) return
        val t = HandlerThread("KytyHud").apply { start() }
        thread = t
        background = Handler(t.looper).also { handler ->
            handler.post {
                previousCpu = null
                previousAppCpu = null
                Log.i(TAG, "HUD sensors: ${sensors.describe()}")
            }
            handler.post(object : Runnable {
                override fun run() {
                    val activeMode = mode
                    val snapshot = sample(activeMode)
                    main.post { if (mode == activeMode) render(snapshot, activeMode) }
                    handler.postDelayed(this, INTERVAL_MS)
                }
            })
        }
    }

    fun stop() {
        thread?.quitSafely()
        thread = null
        background = null
    }

    private fun sample(activeMode: HudMode): HudSample {
        val frame = frames.takeIf { SystemClock.elapsedRealtime() - framesAtMs < STALE_FPS_MS }
        if (activeMode == HudMode.MINIMAL) return HudSample(frames = frame)
        // Use the platform's battery reading in both temperature-bearing HUD modes.
        // Never substitute a CPU/GPU thermal zone when this reading is unavailable.
        val battery = appContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val level = battery?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = battery?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val temp = battery?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE) ?: Int.MIN_VALUE
        val status = battery?.getIntExtra(BatteryManager.EXTRA_STATUS, -1) ?: -1
        val systemCpu = if (activeMode == HudMode.FULL) cpuLoadPercent() else null
        val appCpu = if (activeMode == HudMode.FULL) appCpuLoadPercent() else null
        return HudSample(
            // The title stops updating while the emulator is paused or stalled: show "FPS --" then.
            frames = frame,
            gpuLoadPercent = sensors.gpuLoadPercent(),
            cpuLoadPercent = systemCpu,
            appCpuLoadPercent = appCpu,
            memory = RealSensorFiles.read(PROC_MEMINFO)?.let(MemInfo::parse),
            appRssMiB = RealSensorFiles.read(PROC_STATUS)?.let(SysfsSensors::parseVmRssMiB),
            batteryPercent = if (level >= 0 && scale > 0) level * 100 / scale else null,
            batteryTempC = SysfsSensors.batteryTemperatureC(temp),
            batteryCharging = status == BatteryManager.BATTERY_STATUS_CHARGING || status == BatteryManager.BATTERY_STATUS_FULL,
        )
    }

    /** Percentage of non-idle CPU time across all cores since the previous refresh. */
    private fun cpuLoadPercent(): Int? {
        val line = RealSensorFiles.read("/proc/stat")?.lineSequence()?.firstOrNull() ?: return null
        val values = line.split(Regex("\\s+")).drop(1).mapNotNull(String::toLongOrNull)
        if (values.size < 4) return null
        // guest/guest_nice are already included in user/nice.
        val total = values.take(8).sum()
        val idle = values[3] + (values.getOrNull(4) ?: 0L)
        val previous = previousCpu
        previousCpu = total to idle
        if (previous == null) return null
        val delta = total - previous.first
        return if (delta > 0L) (((delta - (idle - previous.second)) * 100) / delta).toInt().coerceIn(0, 100)
            else null
    }

    private fun appCpuLoadPercent(): Int? {
        val now = SystemClock.elapsedRealtime()
        val cpu = android.os.Process.getElapsedCpuTime()
        val previous = previousAppCpu
        previousAppCpu = now to cpu
        return previous?.let { HudFormatter.appCpuPercent(cpu - it.second, now - it.first,
            Runtime.getRuntime().availableProcessors()) }
    }

    private companion object {
        const val TAG = "KytyHud"
        const val INTERVAL_MS = 1000L
        const val STALE_FPS_MS = 3000L
        val PROC_STATUS = File("/proc/self/status").path
        val PROC_MEMINFO = File("/proc/meminfo").path
    }
}
