package com.kytyps5.android.library

import com.kytyps5.android.PresentationOptions
import com.kytyps5.android.RenderScale
import com.kytyps5.android.ShadowScale
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.Resolution
import com.kytyps5.android.stringAt
import com.kytyps5.android.stringOr
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject

/** One environment variable set for the emulator process before its libraries load. */
data class EnvVar(val key: String, val value: String) {
    override fun toString(): String = "$key=$value"
}

/**
 * Per-game launcher overrides. Null means "follow the global setting". Env vars cover Mesa/Turnip
 * debugging knobs such as TU_DEBUG=sysmem or MESA_VK_WSI_PRESENT_MODE=mailbox (Eden-style editor).
 */
data class GameSettings(
    val resolution: Resolution? = null,
    val envVars: List<EnvVar> = emptyList(),
    val hud: Boolean? = null,
    val hudMode: HudMode? = null,
    val touchControls: Boolean? = null,
    val renderScale: RenderScale? = null,
    val shadowScale: ShadowScale? = null,
    val gpuTurbo: Boolean? = null,
    val demonsSoulsDemoFlow: Boolean = false,
    val demonsSoulsNexusRoute: Boolean = false,
    val demonsSoulsSkipPrompts: Boolean = false,
    val demonsSoulsPcFrameSync: Boolean = false,
    val demonsSoulsIdleBackoff: Boolean = true,
    val demonsSouls1080p: Boolean = true,
    val reservePm4: Boolean = true,
    val projectSrt: Boolean = false,
    val scalarReadback: Boolean = false,
    val demonsSoulsPixelTrace: Boolean = false,
    val demonsSoulsPerFaceBias: Boolean = false,
    val demonsSoulsPcDpp: Boolean = false,
    val demonsSoulsPcMrt: Boolean = false,
    val demonsSoulsIsolateDepthOccluders: Boolean = false,
    val demonsSoulsMatrix: Int = 0, // A/B1/B2/C1/C2/D1/D2/E/F
    val demonsSoulsDepthEqualRelax: Int = 0, // 0=guest, 1=LE (optional), 2=GE (optional), 3=guest
    val dsNoSpotShadows: Boolean = false,
    val dsNoLocalLightShadows: Boolean = false,
    val dsNoParticles: Boolean = false,
    val dsCameraDown: Boolean = false,
    val dsNoBloom: Boolean = false,
    val dsNoDecals: Boolean = false,
    val dsNoWind: Boolean = false,
    val dsNoWater: Boolean = false,
    val dsStaticWater: Boolean = false,
    val dsSsr16: Boolean = false,
    val dsNoSsr: Boolean = false,
    val dsNoRemainingShadows: Boolean = false,
    val dsTessellationDistance: Boolean = false,
    val dsSkipHotVolume: Boolean = false,
    val dsNoAmbient: Boolean = false,
    val dsNoFog: Boolean = false,
    val demonsSouls720p: Boolean = false,
    val readbackLead: Boolean = false,
    val deferCounterGate: Boolean = true,
    val omitEmptyCompute: Boolean = false,
    val srtBatchCompare: Boolean = true,
    val demonsSoulsLitePostFx: Boolean = false,
    val demonsSoulsLiteLighting: Boolean = false,
    val demonsSoulsLiteGeometry: Boolean = false,
    val presentationOverrides: Map<String,String> = emptyMap(),
) {
    /** Four user-facing groups. Retain legacy fields for reversible migration. */
    fun withDsPatchGroups(shadows: Boolean, reflectionsWater: Boolean, details: Boolean, camera: Boolean): GameSettings =
        copy(dsNoSpotShadows = shadows, dsNoRemainingShadows = shadows, dsNoLocalLightShadows = false,
            dsNoSsr = reflectionsWater, dsStaticWater = false, dsNoWater = reflectionsWater, dsSsr16 = reflectionsWater,
            dsNoParticles = details, dsTessellationDistance = details, dsCameraDown = camera,
            dsSkipHotVolume = false)

    private fun groupedDsPatches(): GameSettings = withDsPatchGroups(
        dsNoSpotShadows || dsNoLocalLightShadows || dsNoRemainingShadows,
        dsNoSsr || dsSsr16 || dsStaticWater || dsNoWater,
        dsNoParticles || dsTessellationDistance, dsCameraDown)

    /** Fixed production profiles, independent of retired launcher switches. */
    fun forTitle(titleId: String?): GameSettings {
        val cleanEnv = envVars.filterNot { it.key.uppercase() in RETIRED_PERF_KEYS ||
            (titleId.equals("PPSA23566", ignoreCase = true) && it.key.uppercase() in FIXED_UFC_KEYS) }
        if (!titleId.equals("PPSA01341", ignoreCase = true)) return copy(envVars = cleanEnv)
        return groupedDsPatches().copy(
            resolution = Resolution.HD_720, renderScale = null, shadowScale = null,
            gpuTurbo = gpuTurbo ?: false,
            // Screenshot 1320452: FullGame/Skip Journey ON; the two
            // incompatible boot alternatives OFF.
            demonsSoulsDemoFlow = false, demonsSoulsNexusRoute = true,
            demonsSoulsSkipPrompts = false, demonsSoulsPcFrameSync = false,
            // The old UI switch was OFF and FullGame suppressed its override.
            // The ARM64 core installs the adaptive default when no env is set.
            demonsSoulsIdleBackoff = false, reservePm4 = true, projectSrt = true,
            scalarReadback = false, readbackLead = true, deferCounterGate = true,
            omitEmptyCompute = true, srtBatchCompare = true,
            demonsSoulsPixelTrace = false, demonsSoulsPerFaceBias = false,
            demonsSoulsPcDpp = false, demonsSoulsPcMrt = false,
            demonsSoulsIsolateDepthOccluders = false, demonsSoulsMatrix = 0,
            demonsSoulsDepthEqualRelax = 0, dsNoFog = false,
            // Preserve the current explicitly selected gameplay patches.
            // Legacy optional effects are restored, never applied invisibly.
            dsNoDecals = false, dsNoWind = false, dsNoAmbient = false, dsNoBloom = false,
            demonsSoulsLitePostFx = false, demonsSoulsLiteLighting = false,
            demonsSoulsLiteGeometry = false,
            // Only replace keys whose values are actually owned by this fixed
            // profile. Never erase unrelated per-game environment settings.
            envVars = cleanEnv.filterNot { it.key.uppercase() in FIXED_DS_KEYS },
        )
    }

    fun toJson(): String = JSONObject()
        .put("resolution", resolution?.storageValue ?: JSONObject.NULL)
        .put("renderScale", renderScale?.storageValue ?: JSONObject.NULL)
        .put("shadowScale", shadowScale?.storageValue ?: JSONObject.NULL)
        .put("env", JSONArray(envVars.map { it.toString() }))
        .put("presentation", JSONObject(PresentationOptions.normalize(presentationOverrides)))
        .put("hud", hud ?: JSONObject.NULL)
        .put("hudMode", hudMode?.storageValue ?: JSONObject.NULL)
        .put("touchControls", touchControls ?: JSONObject.NULL)
        .put("gpuTurbo", gpuTurbo ?: JSONObject.NULL)
        .put("demonsSoulsDemoFlow", demonsSoulsDemoFlow)
        .put("demonsSoulsNexusRoute", demonsSoulsNexusRoute)
        .put("demonsSoulsSkipPrompts", demonsSoulsSkipPrompts)
        // V2 resets the previous unproven frame-fence experiment to OFF on upgrade.
        .put("demonsSoulsPcFrameSyncV2", demonsSoulsPcFrameSync)
        .put("demonsSoulsIdleBackoff", demonsSoulsIdleBackoff)
        .put("reservePm4", reservePm4)
        .put("projectSrt", projectSrt)
        .put("scalarReadback", scalarReadback)
        .put("demonsSouls1080p", demonsSouls1080p)
        .put("dsNoSpotShadows", dsNoSpotShadows)
        .put("post1010DsNoLocalLightShadows", dsNoLocalLightShadows)
        .put("dsNoParticles", dsNoParticles)
        .put("dsCameraDown", dsCameraDown)
        .put("dsNoBloom", dsNoBloom)
        .put("dsNoDecals", dsNoDecals)
        .put("dsNoWind", dsNoWind)
        .put("dsNoWater", dsNoWater)
        .put("dsStaticWater", dsStaticWater)
        .put("dsSsr16", dsSsr16)
        .put("dsNoSsr", dsNoSsr)
        .put("dsNoRemainingShadows", dsNoRemainingShadows)
        .put("dsTessellationDistance", dsTessellationDistance)
        .put("dsSkipHotVolume", dsSkipHotVolume)
        .put("dsNoAmbient", dsNoAmbient)
        .put("dsNoFog", dsNoFog)
        .put("demonsSouls720p", demonsSouls720p)
        .put("readbackLead", readbackLead)
        .put("deferCounterGate", deferCounterGate)
        .put("omitEmptyCompute", omitEmptyCompute)
        .put("srtBatchCompare", srtBatchCompare)
        .put("demonsSoulsLitePostFx", demonsSoulsLitePostFx)
        .put("demonsSoulsLiteLighting", demonsSoulsLiteLighting)
        .put("demonsSoulsLiteGeometry", demonsSoulsLiteGeometry)
        .put("demonsSoulsPixelTrace", demonsSoulsPixelTrace)
        .put("demonsSoulsPerFaceBias", demonsSoulsPerFaceBias)
        .put("demonsSoulsPcDpp", demonsSoulsPcDpp)
        .put("demonsSoulsPcMrt", demonsSoulsPcMrt)
        .put("demonsSoulsIsolateDepthOccluders", demonsSoulsIsolateDepthOccluders)
        .put("demonsSoulsCaptureModeV4", demonsSoulsMatrix.coerceIn(0, 8))
        .put("demonsSoulsDepthEqualRelax", demonsSoulsDepthEqualRelax.coerceIn(0, 3))
        .toString()

    companion object {
        val DEFAULT = GameSettings()
        internal val RETIRED_PERF_KEYS = setOf(
            "KYTY_POST1010_DS16", "KYTY_POST1010_DS_PREFILTER", "KYTY_POST1010_UFC63",
            "KYTY_POST1010_LAZY_SRT", "KYTY_POST1010_LAZY_DRAW", "KYTY_POST1010_COLD_MEMO")
        internal val FIXED_UFC_KEYS = setOf("KYTY_DS_IDLE_MIN", "KYTY_DS_IDLE_MIN32")
        // Exact environment keys from the six matching last-launch captures.
        // Do not erase arbitrary unrelated custom driver variables.
        private val FIXED_DS_KEYS = setOf(
            "KYTY_PACKED_INTERP", "KYTY_DS_SKIP_HOT_VOLUME",
            "KYTY_DS_GPU_ZERO_INDIRECT",
            "KYTY_DS_PC_RENDER_PARITY",
            "KYTY_DS_LDS64_STORAGE",
            "KYTY_DS_NATIVE_TSC",
            "KYTY_REBIND_AFTER_JOIN",
            "KYTY_PRESENT_COMPACT",
            "KYTY_DS_GPU_LAYER_KEEP",
            "KYTY_DS_GUEST_COLOR_TARGETS",
            "KYTY_DS_START_INSTANCE_SGPR",
            "KYTY_STAGING_MIB",
            "KYTY_DS_PERF",
            "KYTY_SRT_MEMO",
            "KYTY_DS_RESERVE_PM4",
            "KYTY_DS_SRT_PROJECT_USER_DATA",
            "KYTY_DS_SCALAR_READBACK",
            "KYTY_DS_READBACK_LEAD",
            "KYTY_DS_DEFER_COUNTER",
            "KYTY_DS_OMIT_EMPTY_COMPUTE",
            "KYTY_DS_SRT_BATCH_COMPARE",
            "KYTY_DS_SRT_EXACT",
            "KYTY_DS_NATIVE_SRT_SNAPSHOT",
            "KYTY_DS_PIPE_STATE",
            "KYTY_GPU_FAN",
            "KYTY_GPU_PIPELINE",
            "KYTY_DS_MEMORY_PRESSURE",
            "KYTY_DS_LOOKUP_FAST",
            "KYTY_BIND_MEMO",
            "KYTY_DS_IDLE_MIN32",
            "KYTY_DS_IDLE_MIN",
            "KYTY_DS_SRT_ORDERED_FLAT",
            "KYTY_DS_SUBMIT_BATCH",
            "KYTY_DS_INLINE_WAIT_SUBMIT",
            "KYTY_CPU_PLACE",
            "KYTY_DS_CB_MASK_PREPARE",
            "KYTY_DS_STABLE_IMAGE_BINDINGS",
            "KYTY_DS_VIEW_PLACEMENT",
            "KYTY_DS_SHADER_BUFFER_IMAGE_ALIAS",
            "KYTY_DS_GPU_WRITE_PRESERVE",
            "KYTY_DS_BVH_SRT_COHERENCE",
            "KYTY_DS_SRT_COHERENT",
            "KYTY_DS_NULL_SHADOW_LIT",
            "KYTY_DS_MAP_INVALIDATE",
            "KYTY_SRT_VARIANT_READS",
            "KYTY_DS_DPP_SKIP_INACTIVE",
            "KYTY_DS_DMA_PREFAULT_KB",
            "KYTY_DS_SHADER_WRITE_RETICK",
            "KYTY_GPU_CLEAN_BUFFER_FIRST",
            "KYTY_DS_GPU_DRAW_ARGS",
            "KYTY_DS_GPU_LDS_GROUPS",
            "KYTY_DS_PER_FACE_BIAS",
            "KYTY_DS_FRAME_TRACE",
            "KYTY_DS_COLOR_PROBE_TARGETED",
            "KYTY_DS_COLOR_PROBE",
            "KYTY_RECENT_HLE_RING",
            "KYTY_DS_MATRIX",
            "KYTY_DS_DEPTH_EQUAL_RELAX",
            "KYTY_DS_PC_DPP",
            "KYTY_DS_ISOLATE_DEPTH_OCCLUDERS",
            "KYTY_DS_HTILE_FILL_SEMANTICS",
            "KYTY_DS_RAY_SOURCE_HISTORY",
            "KYTY_DS_IDLE_BACKOFF",
        )

        fun fromJson(json: String?): GameSettings {
            if (json.isNullOrBlank()) return DEFAULT
            return try {
                val obj = JSONObject(json)
                val env = obj.optJSONArray("env") ?: JSONArray()
                val presentation=obj.optJSONObject("presentation")
                val overrides=PresentationOptions.entries.mapNotNull { e ->
                    e.valid(presentation?.optString(e.key,null))?.let { e.key to it }
                }.toMap()
                GameSettings(
                    resolution = Resolution.entries.firstOrNull { it.storageValue == obj.stringOr("resolution") },
                    envVars = EnvVars.parse((0 until env.length()).joinToString("\n") { env.stringAt(it) }).vars,
                    presentationOverrides = overrides,
                    hud = obj.optionalBoolean("hud"),
                    hudMode = HudMode.entries.firstOrNull { it.storageValue == obj.stringOr("hudMode") },
                    touchControls = obj.optionalBoolean("touchControls"),
                    renderScale = RenderScale.entries.firstOrNull { it.storageValue == obj.stringOr("renderScale") },
                    shadowScale = ShadowScale.entries.firstOrNull { it.storageValue == obj.stringOr("shadowScale") }
                        ?: if (obj.stringOr("shadowScale") == "0.5") ShadowScale.MATCH_RENDER else null,
                    gpuTurbo = obj.optionalBoolean("gpuTurbo"),
                    demonsSoulsDemoFlow = obj.optBoolean("demonsSoulsDemoFlow", false),
                    demonsSoulsNexusRoute = obj.optBoolean("demonsSoulsNexusRoute", false),
                    demonsSoulsSkipPrompts = obj.optBoolean("demonsSoulsSkipPrompts", false),
                    // Ignore V1 saved default=true (Action #242); do not carry it into the new CPU-poll test.
                    demonsSoulsPcFrameSync = obj.optBoolean("demonsSoulsPcFrameSyncV2", false),
                    demonsSoulsIdleBackoff = obj.optBoolean("demonsSoulsIdleBackoff", true),
                    reservePm4 = obj.optBoolean("reservePm4", true),
                    projectSrt = obj.optBoolean("projectSrt", false),
                    scalarReadback = obj.optBoolean("scalarReadback", false),
                    demonsSouls1080p = obj.optBoolean("demonsSouls1080p", true),
                    dsNoSpotShadows = obj.optBoolean("dsNoSpotShadows", false),
                    dsNoLocalLightShadows = obj.optBoolean("post1010DsNoLocalLightShadows", false),
                    dsNoParticles = obj.optBoolean("dsNoParticles", false),
                    dsCameraDown = obj.optBoolean("dsCameraDown", false),
                    dsNoBloom = obj.optBoolean("dsNoBloom", false),
                    dsNoDecals = obj.optBoolean("dsNoDecals", false),
                    dsNoWind = obj.optBoolean("dsNoWind", false),
                    dsNoWater = obj.optBoolean("dsNoWater", false),
                    dsStaticWater = obj.optBoolean("dsStaticWater", false),
                    dsSsr16 = obj.optBoolean("dsSsr16", false),
                    dsNoSsr = obj.optBoolean("dsNoSsr", false),
                    dsNoRemainingShadows = obj.optBoolean("dsNoRemainingShadows", false),
                    dsTessellationDistance = obj.optBoolean("dsTessellationDistance", false),
                    dsSkipHotVolume = obj.optBoolean("dsSkipHotVolume", false),
                    dsNoAmbient = obj.optBoolean("dsNoAmbient", false),
                    dsNoFog = obj.optBoolean("dsNoFog", false),
                    demonsSouls720p = obj.optBoolean("demonsSouls720p", false),
                    readbackLead = obj.optBoolean("readbackLead", false),
                    deferCounterGate = obj.optBoolean("deferCounterGate", true),
                    omitEmptyCompute = obj.optBoolean("omitEmptyCompute", false),
                    srtBatchCompare = obj.optBoolean("srtBatchCompare", true),
                    demonsSoulsLitePostFx = obj.optBoolean("demonsSoulsLitePostFx", false),
                    demonsSoulsLiteLighting = obj.optBoolean("demonsSoulsLiteLighting", false),
                    demonsSoulsLiteGeometry = obj.optBoolean("demonsSoulsLiteGeometry", false),
                    demonsSoulsPixelTrace = obj.optBoolean("demonsSoulsPixelTrace", false),
                    demonsSoulsPerFaceBias = obj.optBoolean("demonsSoulsPerFaceBias", false),
                    demonsSoulsPcDpp = obj.optBoolean("demonsSoulsPcDpp", false),
                    demonsSoulsPcMrt = obj.optBoolean("demonsSoulsPcMrt", false),
                    demonsSoulsIsolateDepthOccluders = obj.optBoolean("demonsSoulsIsolateDepthOccluders", false),
                    // Reset persisted experimental modes on upgrade. Selecting a mode again
                    // is explicit opt-in; never carry the old 7/8 heavy capture into gameplay.
                    demonsSoulsMatrix = obj.optInt("demonsSoulsCaptureModeV4", 0).coerceIn(0, 8),
                    demonsSoulsDepthEqualRelax = obj.optInt("demonsSoulsDepthEqualRelax", 0).coerceIn(0, 3),
                )
            } catch (e: JSONException) {
                DEFAULT
            }
        }
    }
}

private fun JSONObject.optionalBoolean(key: String): Boolean? =
    if (isNull(key) || !has(key)) null else optBoolean(key)

object EnvVars {
    private val KEY = Regex("^[A-Za-z_][A-Za-z0-9_]*$")

    /** Variables that would let a typo hijack the dynamic linker or the shell environment. */
    private val BLOCKED = setOf(
        "PATH", "HOME", "TMPDIR", "ANDROID_ROOT", "ANDROID_DATA", "CLASSPATH",
        "VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH", "VK_ADD_LAYER_PATH",
    )
    private const val BLOCKED_PREFIX = "LD_"

    data class Parsed(val vars: List<EnvVar>, val errors: List<String>)

    /** One KEY=VALUE per line; blank lines and #comments are skipped; later duplicates win. */
    fun parse(text: String): Parsed {
        val vars = LinkedHashMap<String, EnvVar>()
        val errors = mutableListOf<String>()
        text.lines().forEachIndexed { index, raw ->
            val line = raw.trim()
            if (line.isEmpty() || line.startsWith("#")) return@forEachIndexed
            val eq = line.indexOf('=')
            val key = if (eq > 0) line.substring(0, eq).trim() else line
            val value = if (eq > 0) line.substring(eq + 1).trim() else ""
            when {
                eq <= 0 -> errors += "Line ${index + 1}: expected KEY=VALUE"
                !KEY.matches(key) -> errors += "Line ${index + 1}: invalid name \"$key\""
                key.uppercase() in BLOCKED || key.uppercase().startsWith(BLOCKED_PREFIX) -> errors += "Line ${index + 1}: $key cannot be changed"
                else -> {
                    vars.remove(key)
                    vars[key] = EnvVar(key, value)
                }
            }
        }
        return Parsed(vars.values.toList(), errors)
    }

    fun format(vars: List<EnvVar>): String = vars.joinToString("\n")

    /**
     * What to change in the (process-wide, long-lived) environment for the next launch: unset keys a
     * previous game set that this one does not, then set this game's values.
     */
    fun plan(previousKeys: Set<String>, next: List<EnvVar>): Pair<Set<String>, List<EnvVar>> =
        (previousKeys - next.map { it.key }.toSet()) to next
}
