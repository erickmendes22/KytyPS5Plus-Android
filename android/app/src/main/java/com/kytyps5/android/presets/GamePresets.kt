package com.kytyps5.android.presets

import android.content.Context
import android.util.Log
import com.kytyps5.android.GameEntry
import com.kytyps5.android.GameLibrary
import com.kytyps5.android.LauncherSettings
import java.io.File

/**
 * Per-game config presets shipped in the APK (assets/presets/<TITLE_ID>/...), opt-in per title in
 * [LauncherSettings]. Every launch reconciles the title's folders with the stored choice before the
 * emulator starts, so the files are in place when enabled and gone when disabled.
 */
class GamePresets(context: Context, private val settings: LauncherSettings) {
    private val catalog = PresetCatalog(AssetPresetSource(context.assets))
    private val installer = PresetInstaller(context.filesDir)
    private val patchCombiner = PresetGamePatchCombiner(context.filesDir)

    fun titleIdFor(game: GameEntry): String? = TitleIds.resolve(game.titleId, game.folder)

    /**
     * Use host render scale instead of executable/UE configuration resolution patches.
     * Keep the old manifests in assets for provenance, but never install, expose or launch
     * them. The installer will also restore older preset-managed config files on next boot.
     * Astro's half-rate lighting is a separate optimization and remains available without
     * its executable resolution rewrite.
     */
    fun available(titleId: String): List<GamePreset> =
        activePerformancePresets(titleId, catalog.forTitle(titleId))

    companion object {
        private const val TAG = "KytyPresets"
        // PPSA01341's two former launch-only presets are now mandatory in
        // LaunchArgs, not user-selected game patches. Retain manifests only
        // as historical evidence; never expose or reconcile them as enabled.
        private val fixedDsPresets = setOf("exterior64", "srtordered")
        // Never migrate the rejected combined setting into either new switch.
        private val retiredAstroPresets = setOf("nonrt", "particle_screen_cull", "dof_optional")
        private val astroCapVariants = setOf("astro_resolution_cap", "astro_resolution_cap_1009")

        // The historical reference and corrected cap share 28 writes. Never
        // merge them; prefer the newly selected one, defaulting to corrected.
        internal fun normalizedAstroChoice(
            titleId: String,
            selected: Set<String>,
            previous: Set<String> = emptySet(),
        ): Set<String> {
            if (!titleId.equals("PPSA21564", ignoreCase = true)) return selected
            val active = selected - retiredAstroPresets
            val variants = active.intersect(astroCapVariants)
            if (variants.size <= 1) return active
            val keep = (variants - previous).singleOrNull() ?: "astro_resolution_cap"
            return active - (variants - keep)
        }

        /** One CSM size at a time; prefer the newly selected choice. */
        internal fun normalizedShadowChoice(
            titleId: String,
            selected: Set<String>,
            previous: Set<String> = emptySet(),
        ): Set<String> {
            if (!titleId.equals("PPSA02721", ignoreCase = true)) return selected
            val variants = selected.intersect(setOf("shadow50", "shadow25"))
            if (variants.size <= 1) return selected
            val newlyEnabled = variants - previous
            val keep = newlyEnabled.singleOrNull() ?: "shadow50"
            return selected - (variants - keep)
        }

        private val ufcGroups = listOf("nocrowdprep", "noreferee", "noshadowmaps", "noplanarlod")

        /** Old saved members are migrated to their visible group. */
        internal fun selectedUfcGroups(ids: Set<String>): Set<String> = buildSet {
            if (ids.any { it in setOf("nocrowd", "nocrowdprep", "nocrowdanim") }) add("nocrowdprep")
            if ("noreferee" in ids || "noslc" in ids) add("noreferee")
            if ("noshadowmaps" in ids) add("noshadowmaps")
            if ("noplanarlod" in ids) add("noplanarlod")
        }

        /** The extended crowd file already contains the four original sites;
         * the two rig files remain separately byte-checked under one switch. */
        internal fun effectivePresetIds(titleId: String, ids: Set<String>): Set<String> {
            if (titleId.equals("PPSA01341", ignoreCase = true)) return ids - fixedDsPresets
            if (titleId.equals("PPSA21564", ignoreCase = true)) return normalizedAstroChoice(titleId, ids)
            if (!titleId.equals("PPSA23566", ignoreCase = true)) return normalizedShadowChoice(titleId, ids)
            val groups = selectedUfcGroups(ids)
            return if ("noreferee" in groups) groups + "noslc" else groups
        }

        internal fun launchPerformancePresets(titleId: String, shipped: List<GamePreset>): List<GamePreset> =
            if (titleId.equals("PPSA23566", ignoreCase = true))
                shipped.filter { it.id in ufcGroups || it.id == "noslc" }
            else activePerformancePresets(titleId, shipped)

        internal fun activePerformancePresets(titleId: String, shipped: List<GamePreset>): List<GamePreset> {
            if (titleId.equals("PPSA23566", ignoreCase = true)) {
                val byId = shipped.associateBy { it.id }
                return ufcGroups.mapNotNull { id -> byId[id]?.let { preset ->
                    when(id) {
                        "nocrowdprep" -> preset.copy(name = "Desativar plateia",
                            description = "Remove a plateia e reduz seu processamento.")
                        "noreferee" -> preset.copy(name = "Desativar árbitro e personagens laterais",
                            description = "Remove esses personagens e reduz seu processamento de animação.")
                        "noshadowmaps" -> preset.copy(name = "Reduzir qualidade das sombras",
                            description = "Diminui a resolução das sombras sem desligar a iluminação.")
                        else -> preset.copy(name = "Reduzir distância de detalhes (LOD)",
                            description = "Utiliza modelos mais simples a uma distância menor.")
                    }
                } }
            }
            return shipped.asSequence()
                .filterNot { it.id.startsWith("res") ||
                    (titleId.equals("PPSA01341", ignoreCase = true) && it.id in fixedDsPresets) ||
                    (titleId.equals("PPSA21564", ignoreCase = true) && it.id in retiredAstroPresets) ||
                    (titleId.equals("PPSA24156", ignoreCase = true) && it.id == "native720") }
                .map { preset ->
                    if (titleId.equals("PPSA21567", ignoreCase = true) && preset.id == "perf720") {
                        preset.copy(
                            name = "Half-rate ray-traced lighting (no resolution patch)",
                            description = "Reduces ray-traced lighting work without modifying the game executable. " +
                                "Set the desired internal resolution using Render scale above.",
                            launch = preset.launch.copy(gamePatch = null, renderScale = null),
                        )
                    } else preset
                }.toList()
        }
    }

    /** Keep the two alternative shadow sizes exclusive, including old saved choices. */
    fun isEnabled(preset: GamePreset): Boolean =
        preset.id in if (preset.titleId.equals("PPSA23566", ignoreCase = true))
            selectedUfcGroups(settings.enabledPresets(preset.titleId))
        else effectivePresetIds(preset.titleId, settings.enabledPresets(preset.titleId))

    /** Stores the choice for [titleId] and brings its folders in line right away. */
    fun setEnabled(titleId: String, enabledIds: Set<String>) {
        val previous = settings.enabledPresets(titleId)
        val stored = if (titleId.equals("PPSA23566", ignoreCase = true))
            selectedUfcGroups(enabledIds) else if (titleId.equals("PPSA21564", ignoreCase = true))
            normalizedAstroChoice(titleId, enabledIds, previous) else if (titleId.equals("PPSA01341", ignoreCase = true))
            effectivePresetIds(titleId, enabledIds) else normalizedShadowChoice(titleId, enabledIds, previous)
        settings.setEnabledPresets(titleId, stored)
        reconcile(titleId)
    }

    /**
     * Called by GameActivity before the emulator loads: [gamePath] is the --game argument. Brings the
     * title's folders in line and returns the launch options of its presets that are on and applied
     * cleanly (empty when there are none, or on any error: a broken preset never blocks a launch).
     */
    fun prepareLaunch(gamePath: String?): PresetLaunchArgs.Plan {
        val none = PresetLaunchArgs.Plan(emptyList(), emptyList())
        if (gamePath.isNullOrEmpty()) return none
        val game = File(gamePath)
        val paramTitleId = if (game.isDirectory) GameLibrary.readEntry(game).titleId else null
        val titleId = TitleIds.resolve(paramTitleId, game) ?: return none
        val available = launchPerformancePresets(titleId, catalog.forTitle(titleId))
        val applied = reconcile(titleId, available)?.applied?.toSet() ?: return none
        val resolved = available.filter { it.id in applied && !it.launch.isEmpty }.map { preset ->
            PresetLaunchArgs.Resolved(
                presetId = preset.id,
                launch = preset.launch,
                gamePatchPath = preset.launch.gamePatch?.let {
                    installer.launchFile(titleId, preset.id, it).absolutePath
                },
            )
        }
        // The emulator accepts only ONE --game-patch file. Merge independent
        // shadow/DoF mods into one validated GoldHEN JSON before launch.
        val patched = resolved.filter { it.gamePatchPath != null }
        val effective = if (patched.size >= 2) {
            val merged = try {
                patchCombiner.combine(titleId, patched.map {
                    it.presetId to File(requireNotNull(it.gamePatchPath))
                }).absolutePath
            } catch (e: Exception) {
                Log.e(TAG, "$titleId: unsafe combined game patch rejected; applying none", e)
                null
            }
            val owner = patched.first().presetId
            resolved.map { item ->
                item.copy(gamePatchPath = if (item.presetId == owner) merged else null)
            }
        } else resolved
        val plan = PresetLaunchArgs.plan(effective)
        plan.conflicts.forEach { Log.w(TAG, "$titleId: $it") }
        if (!plan.isEmpty) Log.i(TAG, "$titleId: launch options ${plan.args}")
        return plan
    }

    private fun reconcile(titleId: String, available: List<GamePreset> =
        launchPerformancePresets(titleId, catalog.forTitle(titleId))): PresetInstaller.Report? =
        try {
            installer.reconcile(
                titleId,
                available,
                effectivePresetIds(titleId, settings.enabledPresets(titleId)),
                bytes = { preset, path -> catalog.fileBytes(preset, path) },
                launchBytes = { preset, path -> catalog.launchFileBytes(preset, path) },
            ).also { report ->
                if (report.applied.isNotEmpty()) Log.i(TAG, "$titleId: applied ${report.applied}")
                if (report.removed.isNotEmpty()) Log.i(TAG, "$titleId: removed ${report.removed}")
                report.errors.forEach { Log.e(TAG, "$titleId: $it") }
            }
        } catch (e: RuntimeException) {
            // A broken preset must never keep the game from starting.
            Log.e(TAG, "$titleId: presets not reconciled", e)
            null
        }

}
