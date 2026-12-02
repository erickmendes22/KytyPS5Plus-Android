package com.kytyps5.android.library

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Typeface
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Spinner
import android.widget.Switch
import android.widget.TextView
import com.kytyps5.android.GameEntry
import com.kytyps5.android.LauncherSettings
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.RenderScale
import com.kytyps5.android.ShadowScale
import com.kytyps5.android.Resolution
import com.kytyps5.android.input.OverlayProfileStore
import com.kytyps5.android.presets.GamePreset
import com.kytyps5.android.presets.GamePresets

/**
 * Per-game settings: resolution, GPU driver, HUD and touch-controller overrides, the title's
 * shipped config presets (opt-in), and environment variables for Mesa/Turnip (the per-game driver
 * + env editor of Eden, reimplemented; Eden is GPL-3.0 and only its design is reused).
 */
class GameSettingsDialog(
    private val activity: Activity,
    private val settings: LauncherSettings,
    private val layouts: OverlayProfileStore,
    private val presets: GamePresets,
    private val driverLabel: (GameEntry) -> String,
    private val chooseDriver: (GameEntry, () -> Unit) -> Unit,
) {
    private val density = activity.resources.displayMetrics.density
    private val Int.dp: Int get() = (this * density).toInt()

    fun show(game: GameEntry) {
        val current = settings.gameSettings(game.path)
        val resolution = spinner(listOf("Global (${settings.resolution.label})") + Resolution.entries.map { it.label })
        resolution.setSelection(current.resolution?.let { Resolution.entries.indexOf(it) + 1 } ?: 0)
        val renderScale = spinner(listOf("Global (${settings.renderScale.label})") + RenderScale.entries.map { it.label })
        renderScale.setSelection(current.renderScale?.let { RenderScale.entries.indexOf(it) + 1 } ?: 0)
        val shadowScale = spinner(listOf("Global (${settings.shadowScale.label})") + ShadowScale.entries.map { it.label })
        shadowScale.setSelection(current.shadowScale?.let { ShadowScale.entries.indexOf(it) + 1 } ?: 0)
        val hud = triState("Performance HUD", current.hud, settings.hudEnabled)
        val hudMode = spinner(listOf("Global (${settings.hudMode.label})") + HudMode.entries.map { it.label })
        hudMode.setSelection(current.hudMode?.let { HudMode.entries.indexOf(it) + 1 } ?: 0)
        val touch = triState("Touch controls", current.touchControls, settings.touchControlsEnabled)
        val gpuTurbo = triState(GPU_TURBO_LABEL, current.gpuTurbo, settings.gpuTurbo)
        val demoFlow = Switch(activity).apply {
            text = "DemoLoopA: skip logos/cinematic and boot tutorial (PC reference)"
            textSize = 14f
            isChecked = current.demonsSoulsDemoFlow
        }
        val nexusRoute = Switch(activity).apply {
            text = "FullGame: offer Skip Journey to Nexus (PC working route)"
            textSize = 14f
            isChecked = current.demonsSoulsNexusRoute
        }
        // FullGame and DemoLoopA cannot both be active on launch.
        val firstBoot = Switch(activity).apply {
            text = "Skip first-boot prompts (PC verified, version 1.07)"
            textSize = 14f
            isChecked = current.demonsSoulsSkipPrompts && !current.demonsSoulsNexusRoute
        }
        nexusRoute.setOnCheckedChangeListener { _, enabled ->
            if (enabled) {
                demoFlow.isChecked = false
                firstBoot.isChecked = false
            }
        }
        demoFlow.setOnCheckedChangeListener { _, enabled ->
            if (enabled) nexusRoute.isChecked = false
        }
        val pcFrameSync = Switch(activity).apply {
            text = "GPU: ordered frame barrier (PC compatibility)"
            textSize = 14f
            isChecked = current.demonsSoulsPcFrameSync
        }
        val idleBackoff = Switch(activity).apply {
            text = "Bluepoint job workers: real idle sleep (50 us, verified EBOOT)"
            textSize = 14f
            isChecked = current.demonsSoulsIdleBackoff
        }
        val reservePm4 = Switch(activity).apply {
            text = "Reservar os núcleos principais para a PM4"
            isChecked = current.reservePm4
        }
        val projectSrt = Switch(activity).apply {
            text = "Reutilizar tabelas SRT com registradores equivalentes"
            isChecked = current.projectSrt
        }
        val scalarReadback = Switch(activity).apply {
            text = "SRT: esperar apenas produtor anterior quando vantajoso"
            isChecked = current.scalarReadback
        }
        val readbackLead = Switch(activity).apply {
            text = "Antecipar produtores de downloads PM4 (experimental)"
            isChecked = current.readbackLead
        }
        val deferCounterGate = Switch(activity).apply {
            text = "Contador de dispatch na GPU (experimental)"
            isChecked = current.deferCounterGate
        }
        val omitEmptyCompute = Switch(activity).apply {
            text = "0x16 · Omitir compute com contador zero confirmado (experimental)"
            isChecked = current.omitEmptyCompute
        }
        val omitPixel = Switch(activity).apply {
            text = "0x2D · Omitir d9a54cb7 após primeiro draw concluído (experimental; pode alterar efeitos visuais)"
            isChecked = current.omitPixel
        }
        val srtBatchCompare = Switch(activity).apply {
            text = "Validar SRT em lotes (experimental)"
            isChecked = current.srtBatchCompare
        }
        val srtDirectBatch = Switch(activity).apply {
            text = "SRT · Leitura direta em lote (experimental)"
            isChecked = current.srtDirectBatch
        }
        val srtExactBufferRebase = Switch(activity).apply {
            text = "SRT · Rebase exato de buffers (experimental)"
            isChecked = current.srtExactBufferRebase
        }
        val srtRootReplay = Switch(activity).apply {
            text = "SRT · Replay exato da raiz (experimental)"
            isChecked = current.srtRootReplay
        }
        val srtObservedUserData = Switch(activity).apply {
            text = "SRT · Chave de SGPRs observados (experimental)"
            isChecked = current.srtObservedUserData
        }
        val pm4EmptyOwner = Switch(activity).apply {
            text = "PM4 · Cache de regiões sem imagem (experimental)"
            isChecked = current.pm4EmptyOwner
        }
        val pm4ExactWriterTicks = Switch(activity).apply {
            text = "PM4 · Ticks exatos de escrita (experimental)"
            isChecked = current.pm4ExactWriterTicks
        }
        val srtLocalDirtyEpoch = Switch(activity).apply {
            text = "SRT · Épocas locais de páginas sujas (experimental)"
            isChecked = current.srtLocalDirtyEpoch
        }
        val guestWriteWait = Switch(activity).apply {
            text = "PM4 · Espera de escrita fora da PM4 (experimental)"
            isChecked = current.guestWriteWait
        }
        val dsResolution = spinner(listOf(
            "Original do jogo",
            "WantsPerf: 900p interno / 1080p apresentação",
            "720p interno experimental (WantsPerf + patch em RAM)",
        )).apply {
            setSelection(if (current.demonsSouls720p) 2 else if (current.demonsSouls1080p) 1 else 0)
        }
        val dsLitePostFx = Switch(activity).apply {
            text = "Reduzir pós-processamento (motion blur, DOF, film grain)"
            isChecked = current.demonsSoulsLitePostFx
        }
        val dsLiteLighting = Switch(activity).apply {
            text = "Sombras de contato OFF, distância de sombras e SSR reduzidas"
            isChecked = current.demonsSoulsLiteLighting
        }
        val dsLiteGeometry = Switch(activity).apply {
            text = "Tesselação: reduzir distância de detalhe (experimental)"
            isChecked = current.demonsSoulsLiteGeometry
        }
        val dsMatrix = spinner(listOf(
            "Normal — Gameplay (sem captura pesada)",
            "B1 — Culling de índices: caminho original sem culling",
            "B2 — Culling de índices de sombra: desligado",
            "C1 — Coerência: leituras CP de argumentos",
            "C2 — Coerência: barreira de argumentos GPU",
            "D1 — Ordenação estrita entre frames",
            "D2 — Ordenação de passes compute selecionados",
            "E — Reprodução de operações capturadas",
            "F — Rastreamento causal disponível",
        )).apply { setSelection(current.demonsSoulsMatrix.coerceIn(0, 8)) }
        val dsDepthEqual = spinner(listOf(
            "AUTO: original game/PC depth comparison",
            "All 5 measured materials: EQUAL -> LESS_OR_EQUAL",
            "All 5 measured materials: EQUAL -> GREATER_OR_EQUAL",
            "OFF: original game/PC EQUAL (A/B comparison)",
        )).apply {
            setSelection(current.demonsSoulsDepthEqualRelax.coerceIn(0, 3))
        }
        val dsIsolateOccluders = Switch(activity).apply {
            text = "Experimental: isolate two unmatched depth draws"
            textSize = 14f
            isChecked = current.demonsSoulsIsolateDepthOccluders
        }
        val dsPcMrt = Switch(activity).apply {
            text = "Experimental: PC shader-selected color attachments"
            textSize = 14f
            isChecked = current.demonsSoulsPcMrt
        }
        val dsPcDpp = Switch(activity).apply {
            text = "Experimental: PC-style lighting DPP (three compute shaders)"
            textSize = 14f
            isChecked = current.demonsSoulsPcDpp
        }
        val dsFaceBias = Switch(activity).apply {
            text = "Experimental: independent front/back shadow depth bias (extra draws)"
            textSize = 14f
            isChecked = current.demonsSoulsPerFaceBias
        }
        val dsPixelTrace = Switch(activity).apply {
            text = "GPU pixel captures (slow, diagnostics only)"
            textSize = 14f
            isChecked = current.demonsSoulsPixelTrace
        }
        val env = EditText(activity).apply {
            setText(EnvVars.format(current.envVars))
            hint = "TU_DEBUG=sysmem"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            minLines = 3
            typeface = Typeface.MONOSPACE
        }
        val errors = label("", secondary = true)
        val titleId = presets.titleIdFor(game)
        val presetSwitches = titleId?.let { presets.available(it) }.orEmpty().map { it to presetSwitch(it) }
        // Each title has only one active eboot rewrite. Avoid silently selecting
        // the alphabetically first resolution when several switches were enabled.
        if (titleId == "PPSA02721") {
            presetSwitches.forEach { (preset, toggle) ->
                if (preset.id.startsWith("res")) {
                    toggle.setOnCheckedChangeListener { _, selected ->
                        if (selected) {
                            presetSwitches.forEach { (other, otherToggle) ->
                                if (other.id.startsWith("res") && otherToggle !== toggle) {
                                    otherToggle.isChecked = false
                                }
                            }
                        }
                    }
                }
            }
        }
        val driverButton = Button(activity).apply {
            text = driverLabel(game)
            isAllCaps = false
            setOnClickListener { chooseDriver(game) { text = driverLabel(game) } }
        }
        val content = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(20.dp, 8.dp, 20.dp, 8.dp)
            addView(label(listOfNotNull(game.titleId, game.path).joinToString("\n"), secondary = true))
            addView(label("Resolution", bold = true))
            addView(resolution)
            addView(label("Render scale (Vulkan internal resolution, not an eboot patch)", bold = true))
            addView(renderScale)
            addView(label("Shadow atlas resolution (experimental, square depth-only passes)", bold = true))
            addView(shadowScale)
            addView(label("GPU driver", bold = true))
            addView(driverButton)
            addView(hud.first)
            addView(label("HUD style", bold = true))
            addView(hudMode)
            addView(touch.first)
            addView(gpuTurbo.first)
            if (titleId.equals("PPSA01341", ignoreCase = true)) {
                addView(label("Demon\'s Souls: experimental game flow bypass", bold = true))
                addView(label("Optional and reversible. Uses PackageCmdLineArgs.txt without changing eboot.bin or saves.", secondary = true))
                addView(demoFlow)
                addView(label("PC issue #1461: the Tutorial fog freezes, but skipping Journey to the Nexus loads the Nexus. This option uses the original FullGame menu. At the Journey prompt choose No; do not enable first-boot prompt skipping.", secondary = true))
                addView(nexusRoute)
                addView(label("Additional code patch skips profile language, brightness and character creation. Requires decrypted eboot.bin signature match; never edits it.", secondary = true))
                addView(firstBoot)
                addView(label("Bluepoint worker fix: preserves the original empty-job poll and sleeps only when no work is available. Reversible; ARM64 FEX HLE host trap.", secondary = true))
                addView(idleBackoff)
                addView(reservePm4)
                addView(projectSrt)
                addView(scalarReadback)
                addView(readbackLead)
                addView(label("Aprende leituras lentas de DISPATCH_INDIRECT e envia o produtor mais cedo; conserva as esperas necessárias. Desligue para comparar.", secondary = true))
                addView(deferCounterGate)
                addView(omitEmptyCompute)
                addView(omitPixel)
                addView(label("Evita a espera CPU do contador quando os recursos e a propriedade da memória são comprovados. Desligue para comparar.", secondary = true))
                addView(srtBatchCompare)
                addView(label("Compara os bytes atuais em lotes, sem reutilizar dados antigos. Desligue para comparar.", secondary = true))
                addView(label("Otimizações PM4/SRT independentes", bold = true))
                addView(label("Desligadas por padrão. Replay de raiz, rebase e SGPRs observados ativam projeção de SGPRs; replay de raiz também ativa comparação em lotes. Teste uma opção por vez.", secondary = true))
                addView(srtDirectBatch)
                addView(srtExactBufferRebase)
                addView(srtRootReplay)
                addView(srtObservedUserData)
                addView(pm4EmptyOwner)
                addView(pm4ExactWriterTicks)
                addView(srtLocalDirtyEpoch)
                addView(guestWriteWait)
                addView(label("Resolução interna do jogo", bold = true))
                addView(dsResolution)
                addView(label("720p experimental altera dois pontos verificados do executável 1.07 apenas em RAM; mantém a apresentação e a interface do WantsPerf. Configs originais preservadas.", secondary = true))
                addView(dsLitePostFx)
                addView(dsLiteLighting)
                addView(dsLiteGeometry)
                addView(label("Cortes opcionais no motor; não desativam iluminação principal, culling nem tesselação inteira. Validação visual e FPS ainda necessários.", secondary = true))
                addView(label("Diagnóstico avançado (opcional)", bold = true))
                addView(dsMatrix)
                addView(label("Use Normal para jogar. E/F ativam capturas GPU pesadas; selecione apenas para um teste solicitado.", secondary = true))
            }
            if (presetSwitches.isNotEmpty()) {
                addView(label("Game presets", bold = true))
                addView(label("Known-good config files for this game, written into its data folder before launch. Off removes them again.", secondary = true))
                presetSwitches.forEach { (preset, switch) ->
                    addView(switch)
                    if (preset.description.isNotEmpty()) addView(label(preset.description, secondary = true))
                }
            }
            addView(label("Environment variables (one KEY=VALUE per line)", bold = true))
            addView(env)
            addView(presetsRow(env))
            addView(errors)
            if (layouts.hasGameLayout(game.path)) {
                addView(Button(activity).apply {
                    text = "Reset this game's controller layout"
                    isAllCaps = false
                    setOnClickListener {
                        layouts.deleteGameLayout(game.path)
                        visibility = View.GONE
                    }
                })
            }
        }
        val dialog = AlertDialog.Builder(activity)
            .setTitle(game.title)
            .setView(ScrollView(activity).apply { addView(content) })
            .setPositiveButton("Save", null)
            .setNeutralButton("Reset all", null)
            .setNegativeButton("Cancel", null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val parsed = EnvVars.parse(env.text.toString())
                if (parsed.errors.isNotEmpty()) {
                    errors.text = parsed.errors.joinToString("\n")
                    return@setOnClickListener
                }
                settings.setGameSettings(
                    game.path,
                    GameSettings(
                        resolution = resolution.selectedItemPosition.takeIf { it > 0 }?.let { Resolution.entries[it - 1] },
                        envVars = parsed.vars,
                        hud = hud.second(),
                        hudMode = hudMode.selectedItemPosition.takeIf { it > 0 }?.let { HudMode.entries[it - 1] },
                        touchControls = touch.second(),
                        gpuTurbo = gpuTurbo.second(),
                        demonsSoulsDemoFlow = titleId.equals("PPSA01341", ignoreCase = true) && demoFlow.isChecked && !nexusRoute.isChecked,
                        demonsSoulsNexusRoute = titleId.equals("PPSA01341", ignoreCase = true) && nexusRoute.isChecked,
                        demonsSoulsSkipPrompts = titleId.equals("PPSA01341", ignoreCase = true) && firstBoot.isChecked && !nexusRoute.isChecked,
                        demonsSoulsPcFrameSync = titleId.equals("PPSA01341", ignoreCase = true) && pcFrameSync.isChecked,
                        demonsSoulsIdleBackoff = titleId.equals("PPSA01341", ignoreCase = true) && idleBackoff.isChecked,
                        reservePm4 = reservePm4.isChecked,
                        projectSrt = projectSrt.isChecked,
                        scalarReadback = scalarReadback.isChecked,
                        readbackLead = readbackLead.isChecked,
                        deferCounterGate = deferCounterGate.isChecked,
                        omitEmptyCompute = omitEmptyCompute.isChecked,
                        omitPixel = omitPixel.isChecked,
                        srtBatchCompare = srtBatchCompare.isChecked,
                        srtDirectBatch = srtDirectBatch.isChecked,
                        srtExactBufferRebase = srtExactBufferRebase.isChecked,
                        srtRootReplay = srtRootReplay.isChecked,
                        srtObservedUserData = srtObservedUserData.isChecked,
                        pm4EmptyOwner = pm4EmptyOwner.isChecked,
                        pm4ExactWriterTicks = pm4ExactWriterTicks.isChecked,
                        srtLocalDirtyEpoch = srtLocalDirtyEpoch.isChecked,
                        guestWriteWait = guestWriteWait.isChecked,
                        demonsSouls1080p = titleId.equals("PPSA01341", ignoreCase = true) && dsResolution.selectedItemPosition != 0,
                        demonsSouls720p = titleId.equals("PPSA01341", ignoreCase = true) && dsResolution.selectedItemPosition == 2,
                        demonsSoulsLitePostFx = titleId.equals("PPSA01341", ignoreCase = true) && dsLitePostFx.isChecked,
                        demonsSoulsLiteLighting = titleId.equals("PPSA01341", ignoreCase = true) && dsLiteLighting.isChecked,
                        demonsSoulsLiteGeometry = titleId.equals("PPSA01341", ignoreCase = true) && dsLiteGeometry.isChecked,
                        demonsSoulsPixelTrace = titleId.equals("PPSA01341", ignoreCase = true) && dsPixelTrace.isChecked,
                        demonsSoulsPerFaceBias = titleId.equals("PPSA01341", ignoreCase = true) && dsFaceBias.isChecked,
                        demonsSoulsPcDpp = titleId.equals("PPSA01341", ignoreCase = true) && dsPcDpp.isChecked,
                        demonsSoulsPcMrt = titleId.equals("PPSA01341", ignoreCase = true) && dsPcMrt.isChecked,
                        demonsSoulsIsolateDepthOccluders = titleId.equals("PPSA01341", ignoreCase = true) && dsIsolateOccluders.isChecked,
                        demonsSoulsMatrix = if (titleId.equals("PPSA01341", ignoreCase = true)) dsMatrix.selectedItemPosition else 0,
                        demonsSoulsDepthEqualRelax = if (titleId.equals("PPSA01341", ignoreCase = true)) dsDepthEqual.selectedItemPosition else 0,
                        renderScale = renderScale.selectedItemPosition.takeIf { it > 0 }?.let { RenderScale.entries[it - 1] },
                        shadowScale = shadowScale.selectedItemPosition.takeIf { it > 0 }?.let { ShadowScale.entries[it - 1] },
                    ),
                )
                if (titleId != null && presetSwitches.isNotEmpty()) {
                    presets.setEnabled(titleId, presetSwitches.filter { it.second.isChecked }.map { it.first.id }.toSet())
                }
                dialog.dismiss()
            }
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                settings.setGameSettings(game.path, GameSettings.DEFAULT)
                settings.setGameGpuDriverOverride(game.path, null)
                if (titleId != null && presetSwitches.isNotEmpty()) presets.setEnabled(titleId, emptySet())
                dialog.dismiss()
            }
        }
        dialog.show()
    }

    /** Global / On / Off selector; the second value reads the choice back (null = global). */
    private fun triState(title: String, value: Boolean?, global: Boolean): Pair<View, () -> Boolean?> {
        val spinner = spinner(listOf("Global (${if (global) "on" else "off"})", "On", "Off"))
        spinner.setSelection(when (value) { null -> 0; true -> 1; false -> 2 })
        val row = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(label(title, bold = true), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            addView(spinner)
        }
        return row to { when (spinner.selectedItemPosition) { 1 -> true; 2 -> false; else -> null } }
    }

    private fun presetSwitch(preset: GamePreset) = Switch(activity).apply {
        text = preset.name
        textSize = 15f
        isChecked = presets.isEnabled(preset)
        setPadding(0, 8.dp, 0, 0)
    }

    private fun presetsRow(env: EditText): View = Button(activity).apply {
        text = "Add preset…"
        isAllCaps = false
        setOnClickListener {
            AlertDialog.Builder(activity)
                .setTitle("Common Turnip / Mesa variables")
                .setItems(ENV_PRESETS.map { "${it.first}\n  ${it.second}" }.toTypedArray()) { _, which ->
                    val line = ENV_PRESETS[which].first
                    val text = env.text.toString().trimEnd()
                    env.setText(if (text.isEmpty()) line else "$text\n$line")
                }
                .show()
        }
    }

    private fun spinner(items: List<String>) = Spinner(activity).apply {
        adapter = ArrayAdapter(activity, android.R.layout.simple_spinner_dropdown_item, items)
    }

    private fun label(text: String, bold: Boolean = false, secondary: Boolean = false) = TextView(activity).apply {
        this.text = text
        textSize = if (bold) 15f else 13f
        if (bold) setTypeface(typeface, Typeface.BOLD)
        if (secondary) alpha = 0.7f
        setPadding(0, 8.dp, 0, 2.dp)
    }

    companion object {
        const val GPU_TURBO_LABEL = "Max GPU clock (faster, runs hotter)"

        private val ENV_PRESETS = listOf(
            "TU_DEBUG=sysmem" to "Force sysmem rendering (fixes GMEM corruption / rainbow textures)",
            "TU_DEBUG=gmem" to "Force GMEM (tile) rendering",
            "TU_DEBUG=noubwc" to "Disable UBWC compression",
            "TU_DEBUG=nolrz" to "Disable low-resolution Z",
            "TU_DEBUG=startup" to "Log Turnip startup info to logcat",
            "MESA_VK_WSI_PRESENT_MODE=mailbox" to "Present without vsync waits",
            "MESA_SHADER_CACHE_DISABLE=true" to "Disable Mesa's on-disk shader cache",
        )
    }
}
