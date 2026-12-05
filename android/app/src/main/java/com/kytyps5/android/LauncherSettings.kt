package com.kytyps5.android

import android.content.Context
import com.kytyps5.android.library.GameSettings
import com.kytyps5.android.hud.HudMode

/** Launcher preferences persisted in SharedPreferences. Reads fall back to defaults on any failure. */
class LauncherSettings(context: Context) {
    private val prefs = context.applicationContext
        .getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    /** The startup explanation is shown once, including when access is declined. */
    var storageAccessPromptShown: Boolean
        get() = prefs.getBoolean("storage_access_prompt_shown", false)
        set(value) { prefs.edit().putBoolean("storage_access_prompt_shown", value).apply() }

    var gamesRoot: String
        get() = prefs.getString(KEY_GAMES_ROOT, DEFAULT_GAMES_ROOT) ?: DEFAULT_GAMES_ROOT
        set(value) {
            prefs.edit().putString(KEY_GAMES_ROOT, value).apply()
        }

    var resolution: Resolution
        get() = Resolution.fromStorage(prefs.getString(KEY_RESOLUTION, null))
        set(value) {
            prefs.edit().putString(KEY_RESOLUTION, value.storageValue).apply()
        }

    /** Internal render scale unless a game overrides it (see [RenderScale]). */
    var renderScale: RenderScale
        get() = RenderScale.fromStorage(prefs.getString(KEY_RENDER_SCALE, null))
        set(value) {
            prefs.edit().putString(KEY_RENDER_SCALE, value.storageValue).apply()
        }

    /** Optional shadow atlas scale; independent from the normal render scale. */
    var shadowScale: ShadowScale
        get() = ShadowScale.fromStorage(prefs.getString(KEY_SHADOW_SCALE, null))
        set(value) {
            prefs.edit().putString(KEY_SHADOW_SCALE, value.storageValue).apply()
        }

    /** Global GPU driver: an imported driver id from [GpuDriverStore], or "" for the system driver. */
    var gpuDriverId: String
        get() = prefs.getString(KEY_GPU_DRIVER, SYSTEM_DRIVER) ?: SYSTEM_DRIVER
        set(value) {
            prefs.edit().putString(KEY_GPU_DRIVER, value).apply()
        }

    /** Version of the bundled driver whose one-time default setup already ran (0 = never). */
    var bundledDriverVersion: Int
        get() = prefs.getInt(KEY_BUNDLED_DRIVER_VERSION, 0)
        set(value) {
            prefs.edit().putInt(KEY_BUNDLED_DRIVER_VERSION, value).apply()
        }

    /** Show the performance HUD in game unless a game overrides it. */
    var hudEnabled: Boolean
        get() = prefs.getBoolean(KEY_HUD, false)
        set(value) {
            prefs.edit().putBoolean(KEY_HUD, value).apply()
        }

    /** HUD presentation density; compact is the default when the HUD is enabled. */
    var hudMode: HudMode
        get() = HudMode.fromStorage(prefs.getString(KEY_HUD_MODE, null))
        set(value) {
            prefs.edit().putString(KEY_HUD_MODE, value.storageValue).apply()
        }

    /** Show the on-screen controller in game unless a game overrides it (hidden while a gamepad is attached). */
    var touchControlsEnabled: Boolean
        get() = prefs.getBoolean(KEY_TOUCH_CONTROLS, true)
        set(value) {
            prefs.edit().putBoolean(KEY_TOUCH_CONTROLS, value).apply()
        }

    /** Max GPU clock (--gpu-turbo) unless a game overrides it: ~1.85x faster GPU work, runs hotter. */
    var gpuTurbo: Boolean
        get() = prefs.getBoolean(KEY_GPU_TURBO, DEFAULT_GPU_TURBO)
        set(value) {
            prefs.edit().putBoolean(KEY_GPU_TURBO, value).apply()
        }

    fun gameSettings(gamePath: String): GameSettings =
        GameSettings.fromJson(prefs.getString(KEY_GAME_SETTINGS_PREFIX + gamePath, null))

    fun setGameSettings(gamePath: String, settings: GameSettings) {
        val key = KEY_GAME_SETTINGS_PREFIX + gamePath
        prefs.edit().apply { if (settings == GameSettings.DEFAULT) remove(key) else putString(key, settings.toJson()) }.apply()
    }

    /** Per-game GPU driver override (keyed by game path): null follows [gpuDriverId]. */
    fun gameGpuDriverOverride(gamePath: String): String? =
        prefs.getString(KEY_GPU_DRIVER_GAME_PREFIX + gamePath, null)

    fun setGameGpuDriverOverride(gamePath: String, driverId: String?) {
        val key = KEY_GPU_DRIVER_GAME_PREFIX + gamePath
        prefs.edit().apply { if (driverId == null) remove(key) else putString(key, driverId) }.apply()
    }

    /** Ids of the shipped config presets (GamePresets) turned on for a title; none by default (opt-in). */
    fun enabledPresets(titleId: String): Set<String> =
        prefs.getStringSet(KEY_GAME_PRESETS_PREFIX + titleId, null)?.toSet().orEmpty()

    fun setEnabledPresets(titleId: String, presetIds: Set<String>) {
        val key = KEY_GAME_PRESETS_PREFIX + titleId
        prefs.edit().apply { if (presetIds.isEmpty()) remove(key) else putStringSet(key, presetIds.toSet()) }.apply()
    }

    fun presentationOption(key: String, fallback: String): String =
        prefs.getString("presentation_" + key, fallback) ?: fallback

    fun setPresentationOption(key: String, value: String) {
        prefs.edit().putString("presentation_" + key, value).apply()
    }

    fun presentationEnv(): List<String> {
        fun option(key: String, fallback: String, allowed: Set<String>) =
            presentationOption(key, fallback).takeIf { it in allowed } ?: fallback
        val generated = option("framegen", "0", setOf("0", "1", "2", "3"))
        return listOf(
            "KYTY_UPSCALER=" + option("upscaler", "bilinear", setOf("bilinear", "nearest", "fsr1", "gsr")),
            "KYTY_SHARPEN=" + option("sharpen", "0", setOf("0", "0.25", "0.5", "0.75", "1")),
            "KYTY_AA=" + option("aa", "off", setOf("off", "smaa")),
            "KYTY_POSTFX=" + option("postfx", "off", setOf("off", "bloom", "denoise", "filmic", "sharpen", "vignette", "deband", "crt")),
            "KYTY_FRAMEGEN=" + if (generated == "0") "0" else "1",
            "KYTY_FRAMEGEN_MAX=" + if (generated == "0") "1" else generated,
            "KYTY_MESH_PATH=" + option("mesh", "auto", setOf("auto", "emulated", "native")),
            "KYTY_MESH_MERGE=" + option("mesh_merge", "1", setOf("0", "1")),
            "KYTY_STATE_SHADOW=" + option("state_shadow", "7", setOf("0", "7"))
        )
    }

    companion object {
        /** Stored driver id meaning "the device's own Vulkan driver". */
        const val SYSTEM_DRIVER = ""
        const val DEFAULT_GAMES_ROOT = "/sdcard/KytyPS5Plus/games"
        const val DEFAULT_GPU_TURBO = true
        private const val PREFS_NAME = "kytyps5_launcher"
        private const val KEY_GAMES_ROOT = "games_root"
        private const val KEY_RESOLUTION = "resolution"
        private const val KEY_RENDER_SCALE = "render_scale"
        private const val KEY_SHADOW_SCALE = "shadow_scale"
        private const val KEY_GPU_DRIVER = "gpu_driver"
        private const val KEY_GPU_DRIVER_GAME_PREFIX = "gpu_driver_game:"
        private const val KEY_BUNDLED_DRIVER_VERSION = "bundled_driver_version"
        private const val KEY_HUD = "hud_enabled"
        private const val KEY_HUD_MODE = "hud_mode"
        private const val KEY_TOUCH_CONTROLS = "touch_controls_enabled"
        private const val KEY_GPU_TURBO = "gpu_turbo"
        private const val KEY_GAME_SETTINGS_PREFIX = "game_settings:"
        private const val KEY_GAME_PRESETS_PREFIX = "game_presets:"
    }
}
