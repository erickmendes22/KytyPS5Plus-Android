package com.kytyps5.android

import android.os.Bundle
import android.view.MotionEvent
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import com.kytyps5.android.presets.GamePresets
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.presets.PresetLaunchArgs
import org.libsdl.app.SDLActivity

/**
 * Fullscreen, landscape host for the emulator. SDL3 owns the surface, input and the
 * native main thread; this class only supplies the library name and command-line arguments.
 */
class GameActivity : SDLActivity() {
    override fun attachBaseContext(newBase: android.content.Context) {
        super.attachBaseContext(LauncherLocale.wrap(newBase))
    }

    // SDL may request a different orientation after the surface is created.
    // Keep launcher and game in one fixed landscape orientation throughout boot.
    override fun setRequestedOrientation(requestedOrientation: Int) {
        super.setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE)
    }


    private var overlays: GameOverlays? = null
    private var menuSwipeConsumed = false
    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (overlays?.consumeMenuSwipe(event) == true) {
            if (!menuSwipeConsumed) {
                val cancel = MotionEvent.obtain(event)
                cancel.action = MotionEvent.ACTION_CANCEL
                super.dispatchTouchEvent(cancel)
                cancel.recycle()
            }
            menuSwipeConsumed = event.actionMasked != MotionEvent.ACTION_UP && event.actionMasked != MotionEvent.ACTION_CANCEL
            return true
        }
        menuSwipeConsumed = false
        return super.dispatchTouchEvent(event)
    }

    /** Launch options of the title's presets that are on (set in onCreate, before SDL asks for the arguments). */
    private var presetLaunch = PresetLaunchArgs.Plan(emptyList(), emptyList())

    /** SDL loads these in order in onCreate: shared SDL3 first, then the emulator. */
    override fun getLibraries(): Array<String> = arrayOf("SDL3", "main")

    /**
     * Command line for the emulator, placed on the launching Intent by MainActivity. The app's
     * private files directory is passed first as --data-dir so logs, shader dumps and caches land
     * in app storage instead of the (unwritable) process directory. The launch options of the
     * game's presets that are on come last (PresetLaunchArgs).
     */
    override fun getArguments(): Array<String> {
        val launchArgs = intent?.getStringArrayExtra(LaunchArgs.EXTRA_GAME_ARGS) ?: emptyArray()
        // PPSA24156 on the experimental tessellation path: capture the *native*
        // SPIR-V modules and graphics pipeline state before vkCreateGraphicsPipelines
        // enters Turnip. These files are needed to reproduce its null dereference.
        // Other games retain the existing command line and no shader dump overhead.
        val captureGranTurismo = launchArgs.contains(LaunchArgs.FLAG_TESSELLATION) &&
            (intent?.getStringExtra(LaunchArgs.EXTRA_GAME_PATH)
                ?: LaunchArgs.gamePath(launchArgs))?.contains("PPSA24156", ignoreCase = true) == true
        val captureDemonsLighting = DemonsSoulsDiagnosticArgs.shouldDumpShaders(launchArgs)
        val diagnosticArgs = when {
            captureGranTurismo ->
                arrayOf("--dump-shaders", java.io.File(filesDir, "gt-pipeline-dumps").absolutePath)
            captureDemonsLighting ->
                arrayOf("--dump-shaders", java.io.File(filesDir, "ds-lighting-dumps").absolutePath)
            else -> emptyArray()
        }
        // Explicit native flag: the old environment-only profiler request could
        // be absent from launch diagnostics and leave no GPU timings to export.
        val explicitEnv=intent?.getStringArrayExtra(LaunchArgs.EXTRA_ENV).orEmpty()
        fun envValue(key: String) = explicitEnv.lastOrNull { it.startsWith("$key=") }?.substringAfter('=')
        val gpuProfile=envValue("KYTY_GPU_PROFILE")=="1" || envValue("KYTY_DS_READBACK_PROFILE")=="1"
        val profileArgs=if(gpuProfile) arrayOf(
            "--perf-stats", "--env", "KYTY_GPU_TIMER="+(envValue("KYTY_GPU_TIMER") ?: "1"),
            "--env", "KYTY_PERF_GPU_TOP="+(envValue("KYTY_PERF_GPU_TOP") ?: "30"),
            "--env", "KYTY_GPU_PROBE_MS="+(envValue("KYTY_GPU_PROBE_MS") ?: "0")
        ) else emptyArray()
        val merged=PresetLaunchArgs.apply(
            arrayOf(LaunchArgs.FLAG_DATA_DIR, filesDir.absolutePath) + launchArgs + diagnosticArgs + profileArgs,
            presetLaunch,
        )
        return PresentationOptions.applyToArgs(merged,intent?.getStringArrayExtra(LaunchArgs.EXTRA_ENV))
    }

    /**
     * Runs inside SDL's onCreate before any native call. Throwing here makes SDL show its
     * broken-library dialog instead of crashing, and the message is our own.
     */
    override fun loadLibraries() {
        if (!NativeLibrary.isInstalled(this)) {
            throw UnsatisfiedLinkError(this.tr("Core library missing. Reinstall a complete APK."))
        }
        super.loadLibraries()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        // Before super.onCreate: SDL loads the emulator (and Mesa reads TU_DEBUG etc.) from there on.
        GameEnvironment.apply(intent?.getStringArrayExtra(LaunchArgs.EXTRA_ENV))
        // Also before super.onCreate: the game's config presets must be in place when it boots.
        // The path comes from the launch args too, so adb launches (tools/kyrun.sh) get them as well.
        presetLaunch = GamePresets(this, LauncherSettings(this)).prepareLaunch(
            intent?.getStringExtra(LaunchArgs.EXTRA_GAME_PATH)
                ?: intent?.getStringArrayExtra(LaunchArgs.EXTRA_GAME_ARGS)?.let(LaunchArgs::gamePath),
        )
        // Capture the ACTUAL native arguments after preset merging, not the
        // launcher base arguments that omit --render-scale and --game-patch.
        // Must run before SDL starts so even a native crash has this record.
        Diagnostics.saveLaunch(
            this,
            intent?.getStringExtra(LaunchArgs.EXTRA_GAME_PATH) ?: "(unknown)",
            getArguments(),
        )
        super.onCreate(savedInstanceState)
        requestedOrientation = android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        enterImmersiveMode()
        if (!mBrokenLibraries) installOverlays()
    }

    private fun installOverlays() {
        val launch = intent ?: return
        val created = GameOverlays(
            activity = this,
            gamePath = launch.getStringExtra(LaunchArgs.EXTRA_GAME_PATH),
            touchControls = launch.getBooleanExtra(LaunchArgs.EXTRA_TOUCH_CONTROLS, true),
            hud = launch.getBooleanExtra(LaunchArgs.EXTRA_HUD, false),
            hudMode = HudMode.fromStorage(launch.getStringExtra(LaunchArgs.EXTRA_HUD_MODE)),
        )
        addContentView(
            created.root,
            ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT),
        )
        overlays = created
    }

    override fun onResume() {
        CrashDiagnostics.phase("game-resume")
        super.onResume()
        requestedOrientation = android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        overlays?.onResume()
    }

    override fun onPause() {
        CrashDiagnostics.phase("game-pause")
        overlays?.onPause()
        super.onPause()
    }

    /** SDL_SetWindowTitle lands here; the emulator puts its frame counter and FPS in the title. */
    override fun onTitleChanged(title: CharSequence?, color: Int) {
        CrashDiagnostics.title()
        super.onTitleChanged(title, color)
        overlays?.onTitle(title)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) enterImmersiveMode()
    }

    override fun onStop() {
        CrashDiagnostics.phase("game-stop")
        super.onStop()
    }

    override fun onDestroy() {
        CrashDiagnostics.stop()
        super.onDestroy()
    }

    override fun onTrimMemory(level: Int) {
        CrashDiagnostics.phase("trim-memory-$level")
        super.onTrimMemory(level)
    }

    private fun enterImmersiveMode() {
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        window.insetsController?.let { controller ->
            controller.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsets.Type.systemBars())
        }
    }
}
