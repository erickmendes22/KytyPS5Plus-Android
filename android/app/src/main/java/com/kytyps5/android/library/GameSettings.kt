package com.kytyps5.android.library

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
    val dsNoParticles: Boolean = false,
    val dsNoBloom: Boolean = false,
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
) {
    /** Fixed production profile for PPSA01341, independent of legacy saved switches. */
    fun forTitle(titleId: String?): GameSettings {
        if (!titleId.equals("PPSA01341", ignoreCase = true)) return this
        val lighting = demonsSoulsLiteLighting || dsNoAmbient
        val post = demonsSoulsLitePostFx || dsNoBloom
        return copy(
            resolution = null, renderScale = null, shadowScale = null,
            demonsSoulsDemoFlow = false, demonsSoulsNexusRoute = false,
            demonsSoulsSkipPrompts = false, demonsSoulsPcFrameSync = false,
            demonsSoulsIdleBackoff = false, reservePm4 = true, projectSrt = true,
            scalarReadback = false, readbackLead = true, deferCounterGate = true,
            omitEmptyCompute = true, srtBatchCompare = true,
            demonsSoulsPixelTrace = false, demonsSoulsPerFaceBias = false,
            demonsSoulsPcDpp = false, demonsSoulsPcMrt = false,
            demonsSoulsIsolateDepthOccluders = false, demonsSoulsMatrix = 0,
            demonsSoulsDepthEqualRelax = 0, dsNoFog = false,
            dsNoAmbient = lighting, demonsSoulsLiteLighting = lighting,
            dsNoBloom = post, demonsSoulsLitePostFx = post,
            envVars = envVars.filterNot { it.key.startsWith("KYTY_DS_", ignoreCase = true) },
        )
    }

    fun toJson(): String = JSONObject()
        .put("resolution", resolution?.storageValue ?: JSONObject.NULL)
        .put("renderScale", renderScale?.storageValue ?: JSONObject.NULL)
        .put("shadowScale", shadowScale?.storageValue ?: JSONObject.NULL)
        .put("env", JSONArray(envVars.map { it.toString() }))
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
        .put("dsNoParticles", dsNoParticles)
        .put("dsNoBloom", dsNoBloom)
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

        fun fromJson(json: String?): GameSettings {
            if (json.isNullOrBlank()) return DEFAULT
            return try {
                val obj = JSONObject(json)
                val env = obj.optJSONArray("env") ?: JSONArray()
                GameSettings(
                    resolution = Resolution.entries.firstOrNull { it.storageValue == obj.stringOr("resolution") },
                    envVars = EnvVars.parse((0 until env.length()).joinToString("\n") { env.stringAt(it) }).vars,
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
                    dsNoParticles = obj.optBoolean("dsNoParticles", false),
                    dsNoBloom = obj.optBoolean("dsNoBloom", false),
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
