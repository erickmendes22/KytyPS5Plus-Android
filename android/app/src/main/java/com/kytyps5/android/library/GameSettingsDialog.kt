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
import com.kytyps5.android.GameResolutionPolicy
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
        val titleId = presets.titleIdFor(game)
        val isDs = game.titleId.equals("PPSA01341", ignoreCase = true)
        val nativeResolution = GameResolutionPolicy.usesOwnInternalResolution(game.titleId)
        val current = settings.gameSettings(game.path).forTitle(game.titleId)
        val resolution = spinner(listOf("Global (" + settings.resolution.label + ")") + Resolution.entries.map { it.label })
        resolution.setSelection(current.resolution?.let { Resolution.entries.indexOf(it) + 1 } ?: 0)
        val renderScale = spinner(listOf("Global (" + settings.renderScale.label + ")") + RenderScale.entries.map { it.label })
        renderScale.setSelection(current.renderScale?.let { RenderScale.entries.indexOf(it) + 1 } ?: 0)
        val shadowScale = spinner(listOf("Global (" + settings.shadowScale.label + ")") + ShadowScale.entries.map { it.label })
        shadowScale.setSelection(current.shadowScale?.let { ShadowScale.entries.indexOf(it) + 1 } ?: 0)
        val hud = triState("HUD de desempenho", current.hud, settings.hudEnabled)
        val hudMode = spinner(listOf("Global (" + settings.hudMode.label + ")") + HudMode.entries.map { it.label })
        hudMode.setSelection(current.hudMode?.let { HudMode.entries.indexOf(it) + 1 } ?: 0)
        val touch = triState("Controles virtuais", current.touchControls, settings.touchControlsEnabled)
        val gpuTurbo = triState(GPU_TURBO_LABEL, current.gpuTurbo, settings.gpuTurbo)
        val dsResolution = spinner(listOf(
            "Original do jogo",
            "WantsPerf — 900p interno / 1080p apresentação",
            "720p interno experimental",
        )).apply { setSelection(if (current.demonsSouls720p) 2 else if (current.demonsSouls1080p) 1 else 0) }
        fun patch(title: String, enabled: Boolean) = Switch(activity).apply {
            text = title
            textSize = 14f
            isChecked = enabled
            minHeight = 42.dp
        }
        val shadows = patch("Sombras: locais, cascata e contato", current.dsNoSpotShadows)
        val particles = patch("Partículas: reduzir passes e modelos", current.dsNoParticles)
        val lighting = patch("Iluminação secundária: AO, SSR e distância das sombras",
            current.demonsSoulsLiteLighting || current.dsNoAmbient)
        val post = patch("Pós-processamento: bloom, motion blur, DOF e granulação",
            current.demonsSoulsLitePostFx || current.dsNoBloom)
        var lightingChanged = false
        var postChanged = false
        lighting.setOnCheckedChangeListener { _, _ -> lightingChanged = true }
        post.setOnCheckedChangeListener { _, _ -> postChanged = true }
        val noDecals = patch("Desativar marcas projetadas", current.dsNoDecals)
        val noWind = patch("Desativar simulação visual do vento", current.dsNoWind)
        val noWater = patch("Desativar simulação da superfície da água", current.dsNoWater)
        val geometry = patch("Tesselação: reduzir distância de detalhe", current.demonsSoulsLiteGeometry)
        val cameraDown = patch("Câmera inclinada 35°: órbita do personagem (experimental)", current.dsCameraDown)
        val env = EditText(activity).apply {
            setText(EnvVars.format(current.envVars))
            hint = "TU_DEBUG=sysmem"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            minLines = 2
            typeface = Typeface.MONOSPACE
        }
        val errors = label("", secondary = true)
        val presetSwitches = titleId?.let { presets.available(it) }.orEmpty().map { it to presetSwitch(it) }
        // Preserve the original switch and make preparation an explicit
        // add-on. The installer applies the single six-write file when both
        // are selected, without writing any of the old sites twice.
        if (titleId.equals("PPSA23566", ignoreCase = true)) {
            val original = presetSwitches.firstOrNull { it.first.id == "nocrowd" }?.second
            val extra = presetSwitches.firstOrNull { it.first.id == "nocrowdprep" }?.second
            if (original != null && extra != null) {
                original.setOnCheckedChangeListener { _, enabled ->
                    if (!enabled) extra.isChecked = false
                }
                extra.setOnCheckedChangeListener { _, enabled ->
                    if (enabled) original.isChecked = true
                }
            }
        }
        // Preserve the original independent CSM selection for GT.
        if (titleId.equals("PPSA02721", ignoreCase = true)) {
            val alternatives = presetSwitches.filter { it.first.id in setOf("shadow50", "shadow25") }
            alternatives.forEach { (_, toggle) ->
                toggle.setOnCheckedChangeListener { _, enabled ->
                    if (enabled) alternatives.forEach { (_, other) ->
                        if (other !== toggle) other.isChecked = false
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
            setPadding(16.dp, 6.dp, 16.dp, 12.dp)
            addView(label(game.titleId.orEmpty(), secondary = true))
            if (isDs) {
                addView(label("Resolução interna do jogo", bold = true))
                addView(dsResolution)
                addView(label("Patches gráficos (opcionais)", bold = true))
                addView(shadows)
                addView(noDecals)
                addView(noWind)
                addView(noWater)
                addView(particles)
                addView(lighting)
                addView(post)
                addView(geometry)
                addView(cameraDown)
                addView(label("Névoa atmosférica original preservada. Otimizações de CPU e SRT aplicadas automaticamente.", secondary = true))
            } else if (nativeResolution) {
                addView(label("Resolução interna gerenciada pelo próprio jogo.", secondary = true))
            } else {
                addView(label("Resolução de saída", bold = true))
                addView(resolution)
                addView(label("Escala interna (Vulkan)", bold = true))
                addView(renderScale)
            }
            if (!isDs) {
                addView(label("Escala das sombras", bold = true))
                addView(shadowScale)
            }
            if (presetSwitches.isNotEmpty()) {
                addView(label("Patches do jogo", bold = true))
                presetSwitches.forEach { (preset, toggle) ->
                    addView(toggle)
                    if (preset.description.isNotEmpty()) addView(label(preset.description, secondary = true))
                }
            }
            addView(label("Configurações do emulador", bold = true))
            addView(label("Driver Vulkan", bold = true))
            addView(driverButton)
            addView(hud.first)
            addView(label("Estilo da HUD", bold = true))
            addView(hudMode)
            addView(touch.first)
            addView(gpuTurbo.first)
            addView(label("Variáveis do driver (KEY=VALUE)", bold = true))
            addView(env)
            addView(presetsRow(env))
            addView(errors)
            if (layouts.hasGameLayout(game.path)) {
                addView(Button(activity).apply {
                    text = "Restaurar controles deste jogo"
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
            .setView(ScrollView(activity).apply {
                isFillViewport = false
                clipToPadding = true
                addView(content, ViewGroup.LayoutParams(-1, -2))
            })
            .setPositiveButton("Salvar", null)
            .setNeutralButton("Restaurar", null)
            .setNegativeButton("Cancelar", null)
            .create()
        dialog.setOnShowListener {
            dialog.window?.setLayout(minOf(620.dp, activity.resources.displayMetrics.widthPixels - 24.dp),
                ViewGroup.LayoutParams.WRAP_CONTENT)
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val parsed = EnvVars.parse(env.text.toString())
                if (parsed.errors.isNotEmpty()) {
                    errors.text = parsed.errors.joinToString("\n")
                    return@setOnClickListener
                }
                val updated = current.copy(
                    resolution = if (nativeResolution) current.resolution else resolution.selectedItemPosition.takeIf { it > 0 }?.let { Resolution.entries[it - 1] },
                    renderScale = if (nativeResolution) null else renderScale.selectedItemPosition.takeIf { it > 0 }?.let { RenderScale.entries[it - 1] },
                    shadowScale = if (isDs) null else shadowScale.selectedItemPosition.takeIf { it > 0 }?.let { ShadowScale.entries[it - 1] },
                    envVars = parsed.vars,
                    hud = hud.second(),
                    hudMode = hudMode.selectedItemPosition.takeIf { it > 0 }?.let { HudMode.entries[it - 1] },
                    touchControls = touch.second(),
                    gpuTurbo = gpuTurbo.second(),
                    demonsSouls1080p = isDs && dsResolution.selectedItemPosition != 0,
                    demonsSouls720p = isDs && dsResolution.selectedItemPosition == 2,
                    dsNoSpotShadows = isDs && shadows.isChecked,
                    dsNoParticles = isDs && particles.isChecked,
                    dsCameraDown = isDs && cameraDown.isChecked,
                    dsNoDecals = isDs && noDecals.isChecked,
                    dsNoWind = isDs && noWind.isChecked,
                    dsNoWater = isDs && noWater.isChecked,
                    dsNoFog = false,
                    dsNoAmbient = if (isDs && lightingChanged) lighting.isChecked else current.dsNoAmbient,
                    demonsSoulsLiteLighting = if (isDs && lightingChanged) lighting.isChecked else current.demonsSoulsLiteLighting,
                    dsNoBloom = if (isDs && postChanged) post.isChecked else current.dsNoBloom,
                    demonsSoulsLitePostFx = if (isDs && postChanged) post.isChecked else current.demonsSoulsLitePostFx,
                    demonsSoulsLiteGeometry = isDs && geometry.isChecked,
                ).forTitle(game.titleId)
                settings.setGameSettings(game.path, updated)
                if (titleId != null && presetSwitches.isNotEmpty()) {
                    presets.setEnabled(titleId, presetSwitches.filter { it.second.isChecked }.map { it.first.id }.toSet())
                }
                dialog.dismiss()
            }
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                settings.setGameSettings(game.path, GameSettings.DEFAULT.forTitle(game.titleId))
                settings.setGameGpuDriverOverride(game.path, null)
                if (titleId != null && presetSwitches.isNotEmpty()) presets.setEnabled(titleId, emptySet())
                dialog.dismiss()
            }
        }
        dialog.show()
    }

    /** Global / On / Off selector; the second value reads the choice back (null = global). */
    private fun triState(title: String, value: Boolean?, global: Boolean): Pair<View, () -> Boolean?> {
        val spinner = spinner(listOf("Global (${if (global) "ligado" else "desligado"})", "Ligado", "Desligado"))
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
