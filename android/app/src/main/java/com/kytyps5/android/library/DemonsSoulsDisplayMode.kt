package com.kytyps5.android.library

import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption

/**
 * Bluepoint selects 4K from app0/misc/renderconfig_ps5_*.txt after startup.
 * --screen-width/height only changes the host window. The original game's
 * WantsPerf enum requests 1080p on PPSA01341 (AnyPS5 discussion #1283).
 * Preserve each original file for reversible restoration without editing eboot.
 */
object DemonsSoulsDisplayMode {
    private val fileName = Regex("^renderconfig_ps5_.*\\.txt$", RegexOption.IGNORE_CASE)
    private val wants4k = Regex(
        "(?m)^([ \\t]*\\+?r_Wants4K[ \\t]*=[ \\t]*)Wants(?:Off|Base|Perf|High|SuperHigh)(?=[ \\t]*(?:[#;].*)?$)"
    )
    private const val BACKUP_SUFFIX = ".kytyps5-original"
    data class Result(val ok: Boolean, val changed: Boolean = false, val message: String = "")

    private fun performanceConfig(original: String): String {
        val replacement = wants4k.replace(original) { match -> match.groupValues[1] + "WantsPerf" }
        if (replacement != original || wants4k.containsMatchIn(original)) return replacement
        val newline = if (original.contains("\r\n")) "\r\n" else "\n"
        return original + (if (original.endsWith("\n") || original.isEmpty()) "" else newline) +
            "+r_Wants4K = WantsPerf" + newline
    }

    // Verify exact registration-site references AND the read-only CVar strings
    // from PPSA01341 1.07 before applying an optional graphics configuration.
    private data class Control(val key: String, val code: Long, val signature: String, val data: Long,
                               val cap: Double? = null,
                               val witnesses: List<Ps5ExecutableMapping.Probe> = emptyList())
    private val postFx = listOf(
        Control("r_motionBlurEnable", 0x921d66, "488d05495eae01", 0x2407bb6),
        Control("r_dofEnable", 0x9218a5, "488d056e0fac01", 0x23e281a),
        Control("filmGrain_enable", 0x925bd6, "488d0550f6ac01", 0x23f522d),
    )
    private val lighting = listOf(
        Control("r_contactShadowsEnabled", 0x947101, "488d05a124b601", 0x24a95a9),
        Control("r_ssrMaxIterations", 0x94d2fe, "488d0506abab01", 0x2407e0b, 64.0),
        Control("sunShadowMaxDistance", 0x947a8e, "488d05c696af01", 0x244115b, 750.0),
    )
    private val geometry = listOf(
        Control("r_tessellationFadeOutStart", 0x961da7, "488d059be1a601", 0x23cff49, 60.0),
        Control("r_tessellationFadeOutRange", 0x961e44, "488d055960aa01", 0x2407ea4, 60.0),
    )
    private val shadowCuts = listOf(
        Control("r_enableSpotShadows", 0x945cc3, "488d05d4a1a801", 0x23cfe9e),
        Control("r_enableCascadeShadows", 0x9476eb, "488d05d842aa01", 0x23eb9ca),
        Control("r_contactShadowsEnabled", 0x947101, "488d05a124b601", 0x24a95a9),
    )
    private val particleCuts = listOf(
        Control("showParticle", 0x95d971, "488d051ebfa701", 0x23d9896),
        Control("showParticleModels", 0x95d9f2, "488d05f8b4b701", 0x24d8ef1),
    )
    // Recognition only: older versions also disabled fog particles.
    private val legacyParticleFog = Control("fog_enableParticles", 0x95f731, "488d053ef3a901", 0x23fea76)
    private val fogControls = listOf(
        Control("fog_enable", 0x95f52d, "488d05f35ea901", 0x23f5427),
        Control("fog_apply", 0x95f7b2, "488d05136ab301", 0x24961cc),
    )
    private val ambientControls = listOf(
        Control("r_enableAmbientShadowing", 0x945e62, "488d05c0b2af01", 0x2441129),
    )
    private val bloomControls = listOf(
        Control("r_bloomEnable", 0x92111c, "488d05e3adbc01", 0x24ebf06),
    )
    private val decalsControls = listOf(Control("r_projectedDecalEnable", 0x97421d, "488d058312a801", 0x23f54a7))
    private val windControls = listOf(Control("r_windSimEnable", 0x95d37d, "488d05615ab201", 0x2482de5))
    private val waterControls = listOf(Control("r_waterEnableSim", 0x960536, "488d0566bcb801", 0x24ec1a3))
    private fun witness(va: Long, bytes: String) = Ps5ExecutableMapping.Probe(va,
        bytes.chunked(2).map { it.toInt(16).toByte() }.toByteArray())

    // Verified 1.07 native consumers: AO exits the entire pass when +10c
    // is false; water geometry and simulation are independently guarded.
    // SSR has registered integer bounds 1..256; the per-view parameter
    // receives that integer unmodified. Never increase a lower existing limit.
    private val productionShadows = shadowCuts + listOf(
        Control("r_enableAmbientShadowing", 0x945e62, "488d05c0b2af01", 0x2441129,
            witnesses = listOf(witness(0x9cf314, "4180bd0c010000010f85d8030000"))),
        Control("r_ssrMaxIterations", 0x94d2fe, "488d0506abab01", 0x2407e0b, 32.0,
            listOf(witness(0x94d314, "c78550ffffff01000000c745bc00010000"),
                witness(0xbfb2f1, "8b8a9c07000041898e14020000"))),
    )
    // Keep occlusion culling: disabling culling can increase work.
    private val remainingAmbient = listOf(
        Control("r_enableAmbientShadowingLocalLightSource", 0x945fe5, "488d057b35b601", 0x24a9567,
            witnesses = listOf(witness(0x9cff26, "80b80f010000010f853dfdffff488b43"))),
        Control("r_enableAmbientShadowingReflectionOcclusion", 0x945f64, "488d050c8aab01", 0x23fe977,
            witnesses = listOf(witness(0x9d1579, "410fb6b50e010000410fb6bd34010000"))),
    )
    private val ssrOff = Control("r_ssrMethod", 0x94ce97, "488d05271bab01", 0x23fe9c5, 0.0,
        listOf(witness(0x94cebb, "c745bc00000000c745b802000000"),
            witness(0x9d5143, "448ba0880700004585e40f8433010000"),
            witness(0x9d6052, "83b888070000010f8584000000488d5d"),
            witness(0x9d6948, "8b8b880700000fb6b37207000083f001"),
            witness(0x9d6748, "84c0755141837f0c00754a488d05ae45")))
    private val productionWater = listOf(
        Control("r_waterEnableSim", 0x960536, "488d0566bcb801", 0x24ec1a3,
            witnesses = listOf(witness(0xa6a3e9, "80b829090000000f84c3000000"))),
        Control("r_waterEnableGeo", 0x9604b5, "488d055609b101", 0x2470e12,
            witnesses = listOf(witness(0xa0f67f, "4180bd28090000010f850c010000"))),
    )
    private fun gamePatchControls(shadows: Boolean, particles: Boolean, water: Boolean,
                                  staticWater: Boolean = false, ssr16: Boolean = false,
                                  tessellationDistance: Boolean = false,
                                  noSsr: Boolean = false, noRemainingShadows: Boolean = false,
                                  includeResidualAmbient: Boolean = true,
                                  coupleShadowSsr: Boolean = true): List<Control> =
        (if (shadows) productionShadows.filter { coupleShadowSsr || ssr16 || it.key != "r_ssrMaxIterations" }.map {
            if (ssr16 && it.key == "r_ssrMaxIterations") it.copy(cap = 16.0) else it
        } else if (ssr16) listOf(productionShadows.last().copy(cap = 16.0)) else emptyList()) +
        (if (particles) particleCuts else emptyList()) +
        (if (water) productionWater else if (staticWater) productionWater.take(1) else emptyList()) +
        (if (tessellationDistance) geometry else emptyList()) +
        (if (noSsr) listOf(ssrOff) else emptyList()) +
        (if (noRemainingShadows && !shadows) listOf(shadowCuts.last(), productionShadows[3]) else emptyList()) +
        (if (noRemainingShadows && includeResidualAmbient) remainingAmbient else emptyList())

    // Legacy profiles are recognized for reversible migration, not presented in the launcher.
    private fun selectedControls(post: Boolean, light: Boolean, geo: Boolean, shadows: Boolean, particles: Boolean): List<Control> =
        (if (post) postFx else emptyList()) +
        (if (light) lighting else emptyList()) +
        (if (geo) geometry else emptyList()) +
        (if (shadows) shadowCuts else emptyList()) +
        (if (particles) particleCuts else emptyList())

    private fun verifyControls(gameDir: File, controls: List<Control>) {
        if (controls.isEmpty()) return
        val candidates = listOf(File(gameDir, "decrypted/eboot.bin"), File(gameDir, "eboot.bin"))
        val ok = candidates.any { candidate ->
            candidate.isFile && runCatching {
                RandomAccessFile(candidate, "r").use { raf ->
                    Ps5ExecutableMapping.locate(raf, controls.map { c ->
                        Ps5ExecutableMapping.Probe(c.code, c.signature.chunked(2).map { it.toInt(16).toByte() }.toByteArray())
                    } + controls.flatMap { it.witnesses })
                    Ps5ExecutableMapping.locate(raf, controls.map { c ->
                        Ps5ExecutableMapping.Probe(c.data, (c.key + '\u0000').toByteArray(Charsets.UTF_8))
                    }, 4L)
                }
            }.isSuccess
        }
        require(ok) { "Demon's Souls graphics controls: 1.07 executable signatures not verified" }
    }

    private fun applyControl(original: String, control: Control): String {
        val pattern = Regex("(?m)^([ \\t]*\\+?" + Regex.escape(control.key) +
            "[ \\t]*=[ \\t]*)([^#;\\r\\n]*?)([ \\t]*)(?=[#;]|\\r?$)")
        fun value(old: String?): String {
            val cap = control.cap ?: return "false"
            if (control.key == "r_ssrMethod" && cap == 0.0) return "0"
            val next = if (old == null) cap else {
                val n = old.trim().toDoubleOrNull()
                require(n != null && n.isFinite() && n >= 0.0) { "Unknown numeric value for " + control.key }
                if (n <= cap) return old.trim()
                cap
            }
            return next.toInt().toString()
        }
        if (pattern.containsMatchIn(original)) {
            return pattern.replace(original) { match ->
                match.groupValues[1] + value(match.groupValues[2]) + match.groupValues[3]
            }
        }
        val newline = if (original.contains("\r\n")) "\r\n" else "\n"
        return original + (if (original.endsWith("\n") || original.isEmpty()) "" else newline) +
            "+" + control.key + " = " + value(null) + newline
    }

    private fun profileConfig(original: String, perf: Boolean, controls: List<Control>): String =
        controls.fold(if (perf) performanceConfig(original) else original) { config, control ->
            applyControl(config, control)
        }

    private fun groupedControls(shadows: Boolean, reflectionsWater: Boolean, details: Boolean): List<Control> =
        gamePatchControls(shadows, details, reflectionsWater, ssr16 = reflectionsWater,
            tessellationDistance = details, noSsr = reflectionsWater,
            noRemainingShadows = shadows, coupleShadowSsr = false)

    // #1018 installed static-water groups with no SSR cap. Recognize those
    // exact managed files during migration, but never apply that profile anew.
    private fun legacyGroupedControls(shadows: Boolean, reflectionsWater: Boolean, details: Boolean): List<Control> =
        gamePatchControls(shadows, details, false, staticWater = reflectionsWater,
            tessellationDistance = details, noSsr = reflectionsWater,
            noRemainingShadows = shadows, coupleShadowSsr = false)

    private fun knownConfig(original: String, actual: String): Boolean {
        for (mask in 0 until 16) {
            val shadows = mask and 2 != 0
            val reflections = mask and 4 != 0
            val details = mask and 8 != 0
            for (selected in listOf(groupedControls(shadows, reflections, details),
                                    legacyGroupedControls(shadows, reflections, details))) {
                if (runCatching { profileConfig(original, mask and 1 != 0, selected) }.getOrNull() == actual)
                    return true
            }
        }
        // Exact recognition of the current profile (including the new native gates)
        // before testing old layouts: order is significant for appended keys.
        for (mask in 0 until 512) {
            val selected = gamePatchControls(mask and 2 != 0, mask and 4 != 0, mask and 8 != 0,
                mask and 16 != 0, mask and 32 != 0, mask and 64 != 0, mask and 128 != 0, mask and 256 != 0)
            if (runCatching { profileConfig(original, mask and 1 != 0, selected) }.getOrNull() == actual)
                return true
            // Accept the exact earlier profile without the two residual AO keys.
            if (mask and 256 != 0) {
                val previous = gamePatchControls(mask and 2 != 0, mask and 4 != 0, mask and 8 != 0,
                    mask and 16 != 0, mask and 32 != 0, mask and 64 != 0, mask and 128 != 0, true,
                    includeResidualAmbient = false)
                if (runCatching { profileConfig(original, mask and 1 != 0, previous) }.getOrNull() == actual)
                    return true
            }
        }
        // Recognize all deterministic old and new managed profiles, including the
        // removed atmospheric fog and fog-particle cuts. Never overwrite unknown edits.
        val extras = listOf(fogControls, ambientControls, bloomControls, decalsControls, windControls, waterControls).filter {
            // These groups own disjoint keys. A group that changes the original
            // is required exactly when its complete output is present.
            profileConfig(original, false, it) != original && profileConfig(actual, false, it) == actual
        }.flatten()
        for (mask in 0 until 64) {
            val particles = mask and 32 != 0
            val controls = selectedControls(mask and 2 != 0, mask and 4 != 0,
                mask and 8 != 0, mask and 16 != 0, particles)
            val variants = if (particles) listOf(controls, controls + legacyParticleFog)
                else listOf(controls)
            for (variant in variants) {
                if (runCatching { profileConfig(original, mask and 1 != 0, variant + extras) }
                        .getOrNull() == actual) return true
            }
        }
        return false
    }

    private fun writeAtomic(target: File, value: String) {
        val temp = File.createTempFile(".ds-mode-", ".tmp", target.parentFile)
        try {
            FileOutputStream(temp).use { out ->
                out.write(value.toByteArray(Charsets.UTF_8))
                out.fd.sync()
            }
            try {
                Files.move(temp.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING)
            } catch (_: AtomicMoveNotSupportedException) {
                Files.move(temp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
        } finally {
            temp.delete()
        }
    }

    /** Four visible groups; camera is memory-only. The reflection/water
     * group restores full water removal and the 16-iteration SSR cap.
     * Shadows alone never change SSR iterations. */
    fun configureGroupedGamePatches(gameDir: File, enabled: Boolean, requirePerfFiles: Boolean = false,
                                    shadows: Boolean = false, reflectionsWater: Boolean = false,
                                    details: Boolean = false): Result =
        configureControls(gameDir, enabled, requirePerfFiles, groupedControls(shadows, reflectionsWater, details),
            "shadowsOff=$shadows reflectionsWater=$reflectionsWater details=$details")

    /** Historical independent switches, retained for migration/regression. */
    fun configureGamePatches(gameDir: File, enabled: Boolean, requirePerfFiles: Boolean = false,
                             shadows: Boolean = false, particles: Boolean = false,
                             water: Boolean = false, staticWater: Boolean = false,
                             ssr16: Boolean = false, tessellationDistance: Boolean = false,
                             noSsr: Boolean = false, noRemainingShadows: Boolean = false): Result =
        configureControls(gameDir, enabled, requirePerfFiles,
            gamePatchControls(shadows, particles, water, staticWater, ssr16, tessellationDistance, noSsr, noRemainingShadows),
            "shadowsOff=$shadows particlesOff=$particles waterOff=$water staticWater=$staticWater ssr16=$ssr16 tessellationDistance=$tessellationDistance noSsr=$noSsr noRemainingShadows=$noRemainingShadows")

    /** Retained for regression/migration of deterministic historical configs. */
    internal fun configure(gameDir: File, enabled: Boolean, litePostFx: Boolean = false,
                  liteLighting: Boolean = false, liteGeometry: Boolean = false,
                  requirePerfFiles: Boolean = false, shadows: Boolean = false, particles: Boolean = false,
                  fog: Boolean = false, ambient: Boolean = false, bloom: Boolean = false,
                  decals: Boolean = false, wind: Boolean = false, water: Boolean = false): Result {
        val controls = selectedControls(litePostFx, liteLighting, liteGeometry, shadows, particles) +
            (if (fog) fogControls else emptyList()) +
            (if (ambient) ambientControls else emptyList()) +
            (if (bloom) bloomControls else emptyList()) +
            (if (decals) decalsControls else emptyList()) +
            (if (wind) windControls else emptyList()) +
            (if (water) waterControls else emptyList())
        return configureControls(gameDir, enabled, requirePerfFiles, controls,
            "postFxLite=$litePostFx lightingLite=$liteLighting geometryLite=$liteGeometry shadowsOff=$shadows particlesOff=$particles")
    }

    private fun configureControls(gameDir: File, enabled: Boolean, requirePerfFiles: Boolean,
                                  controls: List<Control>, description: String): Result {
        val active = enabled || controls.isNotEmpty()
        val misc = File(gameDir, "misc")
        val configs = misc.listFiles()
            ?.filter { it.isFile && fileName.matches(it.name) }
            ?.sortedBy { it.name.lowercase() }.orEmpty()
        if (configs.isEmpty()) return Result(!requirePerfFiles && controls.isEmpty(),
            message = "No PS5 render config files found")
        data class Update(val file: File, val text: String)
        val backups = mutableListOf<Update>()
        val edits = mutableListOf<Update>()
        try {
            verifyControls(gameDir, controls)
            // Verify all files before modifying any; do not overwrite user edits.
            for (config in configs) {
                val backup = File(config.parentFile, config.name + BACKUP_SUFFIX)
                if (backup.exists() && !backup.isFile) {
                    return Result(false, message = "Invalid resolution backup: " + backup.name)
                }
                val before = config.readText(Charsets.UTF_8)
                val original = if (backup.exists()) backup.readText(Charsets.UTF_8) else before
                val expected = profileConfig(original, enabled, controls)
                if (backup.exists() && before != expected && !knownConfig(original, before)) {
                    return Result(false, message = "Render config changed externally: " + config.name)
                }
                if (active && !backup.exists()) backups += Update(backup, original)
                val wanted = expected
                if (before != wanted) edits += Update(config, wanted)
            }
            backups.forEach { writeAtomic(it.file, it.text) }
            edits.forEach { writeAtomic(it.file, it.text) }
            return Result(true, changed = edits.isNotEmpty(),
                message = "PS5 render config: " + (if (enabled) "WantsPerf" else "original mode") +
                    ", " + description)
        } catch (error: Exception) {
            return Result(false, message = "Resolution config: " +
                (error.message ?: error.javaClass.simpleName))
        }
    }
}
