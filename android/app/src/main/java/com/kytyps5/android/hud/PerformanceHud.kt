package com.kytyps5.android.hud

import android.content.Context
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
        addView(measurements)
        contentDescription = "HUD de desempenho. Arraste para mover."
        isClickable = true
        isFocusable = true
    }

    private fun render(sample: HudSample, activeMode: HudMode) {
        val compact = activeMode == HudMode.COMPACT
        compactRow.visibility = if (compact) View.VISIBLE else View.GONE
        measurements.visibility = if (compact) View.GONE else View.VISIBLE
        if (compact) {
            HudFormatter.compactValues(sample).forEachIndexed { i, value ->
                if (compactValues[i].text.toString() != value) compactValues[i].text = value
            }
        } else {
            val lines = HudFormatter.lines(sample, activeMode)
            val formatted = if (activeMode == HudMode.FULL)
                lines.chunked(3).joinToString("\n") { it.joinToString("  ·  ") }
                else lines.single()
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
            handler.post { Log.i(TAG, "HUD sensors: ${sensors.describe()}") }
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
        return HudSample(
            // The title stops updating while the emulator is paused or stalled: show "FPS --" then.
            frames = frame,
            gpuLoadPercent = sensors.gpuLoadPercent(),
            cpuLoadPercent = if (activeMode == HudMode.FULL) cpuLoadPercent() else null,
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
        val total = values.sum()
        val idle = values[3] + (values.getOrNull(4) ?: 0L)
        val previous = previousCpu
        previousCpu = total to idle
        if (previous == null) return null
        val delta = total - previous.first
        return if (delta > 0L) (((delta - (idle - previous.second)) * 100) / delta).toInt().coerceIn(0, 100)
            else null
    }

    private companion object {
        const val TAG = "KytyHud"
        const val INTERVAL_MS = 1000L
        const val STALE_FPS_MS = 3000L
        val PROC_STATUS = File("/proc/self/status").path
        val PROC_MEMINFO = File("/proc/meminfo").path
    }
}
