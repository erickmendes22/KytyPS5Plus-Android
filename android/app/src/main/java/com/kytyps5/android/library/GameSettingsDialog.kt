package com.kytyps5.android.library

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Typeface
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ScrollView
import android.widget.Spinner
import android.widget.Switch
import android.widget.TextView
import com.kytyps5.android.GameEntry
import com.kytyps5.android.GameResolutionPolicy
import com.kytyps5.android.LauncherSettings
import com.kytyps5.android.PresentationOptions
import com.kytyps5.android.PresentationChoiceRow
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
        val isUfc = game.titleId.equals("PPSA23566", ignoreCase = true)
        val nativeResolution = GameResolutionPolicy.usesOwnInternalResolution(game.titleId)
        val current = settings.gameSettings(game.path).forTitle(game.titleId)
        val resolution = spinner(listOf("Global (" + settings.resolution.label + ")") + Resolution.entries.map { it.label })
        resolution.setSelection(current.resolution?.let { Resolution.entries.indexOf(it) + 1 } ?: 0)
        val defaultScaleLabel = if (GameResolutionPolicy.usesGuestDefaultScale(game.titleId))
            "Nativa (gerenciada pelo jogo)" else "Global (" + settings.renderScale.label + ")"
        val renderScale = spinner(listOf(defaultScaleLabel) + RenderScale.entries.map { it.label })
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
        val shadows = patch("Sombras: locais, cascata, contato e AO (limita SSR)", current.dsNoSpotShadows)
        val localShadows = patch("Desativar sombras de luzes locais (mantém sombras solares)", current.dsNoLocalLightShadows)
        val noWater = patch("Água: desativar simulação e passes de superfície", current.dsNoWater)
        val particles = patch("Partículas: reduzir passes e modelos", current.dsNoParticles)
        val cameraDown = patch("Câmera próxima 35°: distância fixa (corrigida)", current.dsCameraDown)
        val staticWater = patch("Água estática: manter a superfície", current.dsStaticWater)
        val ssr16 = patch("Reflexos SSR: até 16 iterações", current.dsSsr16)
        val ssrOff = patch("Desativar reflexos SSR e IBL especular (mantém GI)", current.dsNoSsr)
        val remainingShadows = patch("Desativar sombras restantes (cascata, contato e AO)", current.dsNoRemainingShadows)
        val tessellationDistance = patch("Tesselação: reduzir detalhes distantes (experimental)", current.dsTessellationDistance)
        val skipHotVolume = patch("Experimental: omitir shader 0x15 b358b440", current.dsSkipHotVolume)
        val dsExact16 = patch("SRT 0x16: certificado exato de palavras", current.dsExact16)
        val dsProducerPrefilter = patch("PM4: rejeitar produtores inelegíveis cedo", current.dsProducerPrefilter)
        val ufcClean63 = patch("PM4 0x63: leitura coerente em bloco", current.ufcClean63)
        val post1010LazySrt = patch("SRT: criar avaliador estrito somente quando necessário", current.post1010LazySrt)
        val post1010LazyDraw = patch("PM4: evitar alocações de diagnóstico inativas", current.post1010LazyDraw)
        val ufcColdMemo = patch("SRT: reduzir tentativas de memo sem acertos", current.ufcColdMemo)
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
        val overrides=current.presentationOverrides.toMutableMap()
        val names=listOf("Gráficos","Pós-processamento","Desempenho","Controles","Patches e variáveis")
        val pages=names.map { name ->
            LinearLayout(activity).apply {
                orientation=LinearLayout.VERTICAL
                setPadding(20.dp,8.dp,20.dp,16.dp)
                addView(label(name,bold=true).apply { textSize=21f;setPadding(0,6.dp,0,12.dp) })
            }
        }
        fun presentationRows(index: Int, group: PresentationOptions.Group) {
            PresentationOptions.entries.filter { it.group==group }.forEach { e ->
                val global=e.valid(settings.presentationOption(e.key,e.fallback)) ?: e.fallback
                val choices=listOf<Pair<String?,String>>(null to "Global (${e.label(global)})")+e.choices
                pages[index].addView(PresentationChoiceRow.create(activity,e,choices,e.valid(overrides[e.key])) { value ->
                    if(value==null)overrides.remove(e.key) else overrides[e.key]=value
                })
            }
        }
        with(pages[0]) {
            if(isDs) {
                addView(label("Resolução interna do jogo",bold=true))
                addView(dsResolution)
            } else if(nativeResolution) {
                addView(label("Resolução interna gerenciada pelo próprio jogo.",secondary=true))
            } else {
                addView(label("Resolução de saída",bold=true))
                addView(resolution)
                addView(label("Escala interna (Vulkan)",bold=true))
                addView(renderScale)
            }
            if(!isDs) {
                addView(label("Escala das sombras",bold=true))
                addView(shadowScale)
            }
        }
        presentationRows(0,PresentationOptions.Group.GRAPHICS)
        presentationRows(1,PresentationOptions.Group.POST)
        presentationRows(2,PresentationOptions.Group.PERFORMANCE)
        with(pages[2]) {
            addView(label("Driver Vulkan",bold=true))
            addView(driverButton)
            addView(gpuTurbo.first)
        }
        with(pages[3]) {
            addView(hud.first)
            addView(label("Estilo da HUD",bold=true))
            addView(hudMode)
            addView(touch.first)
            if(layouts.hasGameLayout(game.path)) {
                addView(Button(activity).apply {
                    text="Restaurar controles deste jogo"
                    isAllCaps=false
                    setOnClickListener { layouts.deleteGameLayout(game.path);visibility=View.GONE }
                })
            }
        }
        with(pages[4]) {
            if(isDs) {
                addView(label("Patches do jogo",bold=true))
                listOf(localShadows,shadows,noWater,particles,cameraDown,staticWater,ssr16,ssrOff,remainingShadows,tessellationDistance,skipHotVolume).forEach { addView(it) }
                addView(label("Omitir shader 0x15 pode deixar iluminação volumétrica incorreta ou dados antigos. Desligado por padrão; use apenas para teste.",secondary=true))
                addView(label("A água pode perder detalhes ou superfície visível; Reflexos e sombras restantes têm controles independentes. IBL difusa/GI e névoa atmosférica preservadas.",secondary=true))
            }
            if(isDs || isUfc) {
                addView(label("Patches opcionais de desempenho pós-#1010",bold=true))
                addView(label("Desligados por padrão. Teste um por vez; não são ganhos de FPS comprovados.",secondary=true))
                if(isDs) addView(dsExact16)
                if(isDs) addView(dsProducerPrefilter)
                if(isUfc) addView(ufcClean63)
                if(isDs || isUfc) addView(post1010LazySrt)
                if(isDs || isUfc) addView(post1010LazyDraw)
                if(isUfc) addView(ufcColdMemo)
            }
            if(presetSwitches.isNotEmpty()) {
                addView(label("Patches disponíveis",bold=true))
                presetSwitches.forEach { (preset,toggle) ->
                    addView(toggle)
                    if(preset.description.isNotEmpty())addView(label(preset.description,secondary=true))
                }
            }
            addView(label("Variáveis do driver (KEY=VALUE)",bold=true))
            addView(label("Variáveis explícitas têm prioridade sobre as opções gerenciadas.",secondary=true))
            addView(env)
            addView(presetsRow(env))
            addView(errors)
        }
        val tabs=LinearLayout(activity).apply { orientation=LinearLayout.HORIZONTAL }
        val tabScroll=HorizontalScrollView(activity).apply {
            isHorizontalScrollBarEnabled=false
            isFillViewport=true
            addView(tabs,ViewGroup.LayoutParams(-1,-2))
        }
        val frame=FrameLayout(activity)
        val scrolls=pages.map { page ->
            ScrollView(activity).apply {
                isFillViewport=true
                addView(page,ViewGroup.LayoutParams(-1,-2))
                frame.addView(this,FrameLayout.LayoutParams(-1,-1))
            }
        }
        val buttons=names.map { name ->
            Button(activity).apply {
                text=name;isAllCaps=false;textSize=14f
                minWidth=0;minimumWidth=0
                setPadding(16.dp,4.dp,16.dp,4.dp)
                tabs.addView(this,LinearLayout.LayoutParams(-2,48.dp).apply { marginEnd=4.dp })
            }
        }
        fun select(index: Int) {
            scrolls.forEachIndexed { i,scroll -> scroll.visibility=if(i==index)View.VISIBLE else View.GONE }
            buttons.forEachIndexed { i,button ->
                button.setTextColor(if(i==index) Color.rgb(112,219,255) else Color.rgb(185,202,221))
                button.background=GradientDrawable().apply {
                    cornerRadius=12.dp.toFloat()
                    setColor(if(i==index)Color.rgb(24,67,106) else Color.rgb(19,32,49))
                }
            }
            tabScroll.post { tabScroll.smoothScrollTo(buttons[index].left,0) }
        }
        buttons.forEachIndexed { index,button -> button.setOnClickListener { select(index) } }
        select(0)
        val root=LinearLayout(activity).apply {
            orientation=LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(9,18,33))
            addView(LinearLayout(activity).apply {
                orientation=LinearLayout.VERTICAL
                setPadding(20.dp,10.dp,20.dp,8.dp)
                addView(label(game.title,bold=true).apply { textSize=23f })
                addView(label("As alterações valem apenas para este jogo · "+game.titleId.orEmpty(),secondary=true))
            })
            addView(tabScroll,LinearLayout.LayoutParams(-1,-2))
            addView(frame,LinearLayout.LayoutParams(-1,0,1f))
        }
        val dialog=AlertDialog.Builder(activity)
            .setView(root)
            .setPositiveButton("Aplicar",null)
            .setNeutralButton("Restaurar padrões",null)
            .setNegativeButton("Cancelar",null)
            .create()
        dialog.setOnShowListener {
            dialog.window?.setBackgroundDrawable(ColorDrawable(Color.rgb(9,18,33)))
            dialog.window?.setLayout(ViewGroup.LayoutParams.MATCH_PARENT,ViewGroup.LayoutParams.MATCH_PARENT)
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setTextColor(Color.rgb(112,219,255))
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val parsed = EnvVars.parse(env.text.toString())
                if (parsed.errors.isNotEmpty()) {
                    errors.text = parsed.errors.joinToString("\n")
                    select(4)
                    return@setOnClickListener
                }
                val updated = current.copy(
                    resolution = if (nativeResolution) current.resolution else resolution.selectedItemPosition.takeIf { it > 0 }?.let { Resolution.entries[it - 1] },
                    renderScale = if (nativeResolution) null else renderScale.selectedItemPosition.takeIf { it > 0 }?.let { RenderScale.entries[it - 1] },
                    shadowScale = if (isDs) null else shadowScale.selectedItemPosition.takeIf { it > 0 }?.let { ShadowScale.entries[it - 1] },
                    envVars = parsed.vars,
                    presentationOverrides = PresentationOptions.normalize(overrides),
                    hud = hud.second(),
                    hudMode = hudMode.selectedItemPosition.takeIf { it > 0 }?.let { HudMode.entries[it - 1] },
                    touchControls = touch.second(),
                    gpuTurbo = gpuTurbo.second(),
                    demonsSouls1080p = isDs && dsResolution.selectedItemPosition != 0,
                    demonsSouls720p = isDs && dsResolution.selectedItemPosition == 2,
                    dsNoSpotShadows = isDs && shadows.isChecked,
                    dsNoLocalLightShadows = isDs && localShadows.isChecked,
                    dsNoParticles = isDs && particles.isChecked,
                    dsCameraDown = isDs && cameraDown.isChecked,
                    dsNoWater = isDs && noWater.isChecked,
                    dsStaticWater = isDs && staticWater.isChecked,
                    dsSsr16 = isDs && ssr16.isChecked,
                    dsNoSsr = isDs && ssrOff.isChecked,
                    dsNoRemainingShadows = isDs && remainingShadows.isChecked,
                    dsTessellationDistance = isDs && tessellationDistance.isChecked,
                    dsSkipHotVolume = isDs && skipHotVolume.isChecked,
                    dsExact16 = (isDs) && dsExact16.isChecked,
                    dsProducerPrefilter = (isDs) && dsProducerPrefilter.isChecked,
                    ufcClean63 = (isUfc) && ufcClean63.isChecked,
                    post1010LazySrt = (isDs || isUfc) && post1010LazySrt.isChecked,
                    post1010LazyDraw = (isDs || isUfc) && post1010LazyDraw.isChecked,
                    ufcColdMemo = (isUfc) && ufcColdMemo.isChecked,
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
        setTextColor(if(secondary)Color.rgb(156,177,199) else Color.rgb(233,242,253))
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
