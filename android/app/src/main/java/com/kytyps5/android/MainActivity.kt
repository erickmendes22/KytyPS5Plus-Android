package com.kytyps5.android

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Intent
import android.graphics.Typeface
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.DocumentsContract
import android.provider.Settings
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckBox
import android.widget.GridView
import android.widget.FrameLayout
import android.widget.ScrollView
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.input.OverlayProfileStore
import com.kytyps5.android.library.CoverLoader
import com.kytyps5.android.library.GameGridAdapter
import com.kytyps5.android.library.GameSettingsDialog
import com.kytyps5.android.library.DemonsSoulsDemoFlow
import com.kytyps5.android.library.DemonsSoulsNexusFlow
import com.kytyps5.android.library.DemonsSoulsGeometryFlow
import com.kytyps5.android.library.DemonsSoulsDisplayMode
import com.kytyps5.android.library.DemonsSoulsFogFlow
import com.kytyps5.android.library.DemonsSoulsFirstBootPatch
import com.kytyps5.android.library.DemonsSoulsSpawnRecovery
import com.kytyps5.android.presets.GamePresets
import java.io.File
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/** Game picker: checks all-files access, picks and scans the games folder, launches [GameActivity]. */
class MainActivity : Activity() {

    override fun attachBaseContext(newBase: android.content.Context) {
        super.attachBaseContext(LauncherLocale.wrap(newBase))
    }

    private var librarySelected = true
    private var settingsTab = 0

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putBoolean("launcher_library_selected", librarySelected)
        outState.putInt("launcher_settings_tab", settingsTab)
        super.onSaveInstanceState(outState)
    }

    private lateinit var settings: LauncherSettings
    private lateinit var drivers: GpuDriverPanel
    private val worker: ExecutorService = Executors.newSingleThreadExecutor()
    private val mainHandler = Handler(Looper.getMainLooper())
    private var scanRequest = 0
    private var storageDialog: AlertDialog? = null

    private lateinit var nativeStatus: TextView
    private lateinit var storageStatus: TextView
    private lateinit var grantButton: Button
    private lateinit var folderPath: TextView
    private lateinit var resolutionGroup: RadioGroup
    private lateinit var renderScaleGroup: RadioGroup
    private lateinit var shadowScaleGroup: RadioGroup
    private lateinit var message: TextView
    private lateinit var scanStatus: TextView
    private lateinit var covers: CoverLoader
    private lateinit var grid: GameGridAdapter
    private lateinit var gameSettings: GameSettingsDialog
    private var activeGpuLabel: TextView? = null

    private val Int.dp: Int get() = (this * resources.displayMetrics.density).toInt()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        librarySelected = savedInstanceState?.getBoolean("launcher_library_selected", true) ?: true
        settingsTab = savedInstanceState?.getInt("launcher_settings_tab", 0)?.coerceIn(0, 3) ?: 0
        settings = LauncherSettings(this)
        drivers = GpuDriverPanel(
            activity = this,
            settings = settings,
            worker = worker,
            post = { mainHandler.post(it) },
            showMessage = ::showMessage,
            label = { label(it) },
        )
        covers = CoverLoader(targetPx = COVER_DP.dp)
        grid = GameGridAdapter(this, covers, COVER_DP.dp, onPlay = ::launch, onSettings = { gameSettings.show(it) })
        gameSettings = GameSettingsDialog(
            activity = this,
            settings = settings,
            layouts = OverlayProfileStore(File(filesDir, OverlayProfileStore.DIRECTORY_NAME)),
            presets = GamePresets(this, settings),
            driverLabel = { drivers.gameButtonText(it.path) },
            chooseDriver = { game, done -> drivers.chooseForGame(game, done) },
        )
        setContentView(buildUi())
        applyDefaultGpuDriver()
        window.decorView.post { requestInitialStorageAccess() }
    }

    private fun requestInitialStorageAccess() {
        if (isFinishing || isDestroyed || settings.storageAccessPromptShown) return
        // Record the first opening even if access was already granted externally.
        settings.storageAccessPromptShown = true
        if (Environment.isExternalStorageManager()) return
        storageDialog = AlertDialog.Builder(this)
            .setTitle(this@MainActivity.tr("Acesso aos arquivos"))
            .setMessage(this@MainActivity.tr("Permita o acesso a todos os arquivos para localizar e abrir seus jogos. Na próxima tela, ative a permissão para KytyPS5 Plus."))
            .setPositiveButton(this@MainActivity.tr("Permitir")) { _, _ -> openAllFilesAccessSettings() }
            .setNegativeButton(this@MainActivity.tr("Agora não"), null)
            .create().also { it.show() }
    }

    /** Installs the bundled Turnip on Adreno 8xx on first run (off the main thread: EGL probe + unzip). */
    private fun applyDefaultGpuDriver() {
        val setup = DefaultGpuDriverSetup(this, settings, drivers.store)
        worker.execute {
            val changed = setup.apply()
            mainHandler.post {
                drivers.refresh()
                activeGpuLabel?.text = selectedDriverLabel()
                if (changed != null) showMessage(changed)
            }
        }
    }

    override fun onResume() {
        super.onResume()
        refreshStorageState()
        if (Environment.isExternalStorageManager()) {
            ensureDefaultGamesFolder()
            scanGames(settings.gamesRoot)
        } else {
            showMessage(this@MainActivity.tr("Grant all-files access to scan for games."))
        }
    }

    override fun onDestroy() {
        storageDialog?.dismiss()
        storageDialog = null
        worker.shutdownNow()
        covers.shutdown()
        super.onDestroy()
    }


    /** Native Android recreation of the approved landscape HTML prototype. */
    private fun buildUi(): View {
        window.statusBarColor = Color.rgb(10, 21, 37)
        window.navigationBarColor = Color.rgb(10, 21, 37)
        nativeStatus = label(if (NativeLibrary.isInstalled(this)) this@MainActivity.tr("● Core ativo") else
            this@MainActivity.tr("Core ausente: %1\$s", NativeLibrary.FILE_NAME), sizeSp = 12f)
        storageStatus = label("", sizeSp = 12f)
        grantButton = dashboardButton(this@MainActivity.tr("Permitir acesso aos arquivos"), true) { openAllFilesAccessSettings() }
        folderPath = label(settings.gamesRoot, sizeSp = 11f, secondary = true).apply {
            maxLines = 2
            ellipsize = android.text.TextUtils.TruncateAt.MIDDLE
        }
        resolutionGroup = buildResolutionGroup()
        renderScaleGroup = buildRenderScaleGroup()
        shadowScaleGroup = buildShadowScaleGroup()
        message = label("", sizeSp = 11f, secondary = true)
        scanStatus = label(this@MainActivity.tr("Verificando jogos..."), sizeSp = 11f, secondary = true)

        val libraryNav = dashboardButton(this@MainActivity.tr("▦ Biblioteca")) {}
        val settingsNav = dashboardButton(this@MainActivity.tr("⚙ Configurações")) {}
        val topBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(14.dp, 5.dp, 14.dp, 5.dp)
            setBackgroundColor(Color.rgb(12, 25, 44))
            addView(label("✦", sizeSp = 25f, bold = true).apply {
                setTextColor(Color.rgb(64, 188, 255))
            })
            addView(label("KytyPS5 Plus · " + packageManager.getPackageInfo(packageName, 0).versionName, sizeSp = 18f, bold = true).apply {
                setPadding(6.dp, 0, 0, 0)
            }, LinearLayout.LayoutParams(0, -2, 1f))
            addView(libraryNav, LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
            addView(settingsNav, LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 8.dp })
            addView(nativeStatus)
        }

        val gameGrid = GridView(this).apply {
            adapter = grid
            numColumns = GridView.AUTO_FIT
            columnWidth = 220.dp
            stretchMode = GridView.STRETCH_COLUMN_WIDTH
            verticalSpacing = 8.dp
            horizontalSpacing = 8.dp
            addOnLayoutChangeListener { _, _, top, _, bottom, _, oldTop, _, oldBottom ->
                if (bottom - top != oldBottom - oldTop) grid.setAvailableHeight(bottom - top)
            }
            clipToPadding = true
            selector = android.graphics.drawable.ColorDrawable(Color.TRANSPARENT)
        }
        val emptyState = label(this@MainActivity.tr("Nenhum jogo encontrado. Escolha a pasta do jogo."),
            secondary = true).apply {
            gravity = Gravity.CENTER
        }
        activeGpuLabel = label(selectedDriverLabel(), sizeSp = 12f, bold = true)
        val libraryPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(8.dp, 4.dp, 8.dp, 3.dp)
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                addView(label(this@MainActivity.tr("Meus jogos"), sizeSp = 18f, bold = true),
                    LinearLayout.LayoutParams(0, -2, 1f))
                addView(dashboardButton(this@MainActivity.tr("+ Pasta"), true) { openFolderPicker() },
                    LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
                addView(dashboardButton(this@MainActivity.tr("Instalar PKG")) { pickPs5Pkg() }, LinearLayout.LayoutParams(-2, 40.dp))
                addView(dashboardButton(this@MainActivity.tr("↻ Atualizar")) { onScanRequested() },
                    LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
                addView(dashboardButton(this@MainActivity.tr("Exportar logs")) { openLogExport() },
                    LinearLayout.LayoutParams(-2, 40.dp))
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = 5.dp })
            addView(FrameLayout(context).apply {
                addView(gameGrid, FrameLayout.LayoutParams(-1, -1))
                addView(emptyState, FrameLayout.LayoutParams(-1, -2, Gravity.CENTER))
                gameGrid.emptyView = emptyState
            }, LinearLayout.LayoutParams(-1, 0, 1f))
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                scanStatus.maxLines = 1
                scanStatus.ellipsize = android.text.TextUtils.TruncateAt.END
                message.maxLines = 1
                message.ellipsize = android.text.TextUtils.TruncateAt.END
                addView(scanStatus, LinearLayout.LayoutParams(0, -2, 1f))
                addView(message, LinearLayout.LayoutParams(0, -2, 1f))
            })
        }

        val generalPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("Launcher language"), this@MainActivity.tr("Choose the language used in the launcher and game menus."),
                dashboardButton(LauncherLocale.selectedLabel(this@MainActivity)) { chooseLauncherLanguage() },
            ))
            addView(dashboardPanel(this@MainActivity.tr("BIBLIOTECA E ARMAZENAMENTO"), this@MainActivity.tr("Pasta dos jogos e permissões de acesso."),
                label(this@MainActivity.tr("Pasta atual:"), bold = true),
                folderPath, storageStatus, grantButton,
                dashboardButton(this@MainActivity.tr("Escolher pasta")) { openFolderPicker() },
                dashboardButton(this@MainActivity.tr("Exportar diagnósticos")) { openLogExport() },
            ))
            addView(dashboardPanel(this@MainActivity.tr("DESEMPENHO"), this@MainActivity.tr("Ajustes rápidos do sistema."),
                toggle(this@MainActivity.tr(GameSettingsDialog.GPU_TURBO_LABEL), settings.gpuTurbo) { settings.gpuTurbo = it },
            ))
        }

        val videoPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("VÍDEO"), this@MainActivity.tr("Resolução de saída e escala de renderização."),
                label(this@MainActivity.tr("Resolução de saída"), bold = true), resolutionGroup,
                label(this@MainActivity.tr("Resolução interna (Vulkan)"), bold = true), renderScaleGroup,
                label(this@MainActivity.tr("Referência: 1080p nativo. Em jogos com outra resolução interna, os valores são proporcionais. A saída não muda."), sizeSp = 11f, secondary = true),
                label(this@MainActivity.tr("Sombras: acompanhar escala interna (experimental)"), bold = true), shadowScaleGroup,
            ))
            addView(dashboardPanel(this@MainActivity.tr("APRESENTAÇÃO"), this@MainActivity.tr("Ampliação e efeitos da imagem final."),
                *PresentationOptions.entries.filter { it.group==PresentationOptions.Group.GRAPHICS }.map(::presentationChoice).toTypedArray(),
            ))
            addView(dashboardPanel(this@MainActivity.tr("PÓS-PROCESSAMENTO"), this@MainActivity.tr("Padrões globais; cada jogo pode substituí-los."),
                *PresentationOptions.entries.filter { it.group==PresentationOptions.Group.POST }.map(::presentationChoice).toTypedArray(),
            ))
        }

        val gpuPanel = drivers.build(onChanged = { activeGpuLabel?.text = selectedDriverLabel() })
        val gpuPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("TURNIP / VULKAN"), this@MainActivity.tr("Escolha o driver global ou importe um Turnip ZIP."),
                activeGpuLabel!!,
                label(this@MainActivity.tr("Mainline Turnip V32 é o driver padrão para Adreno 8xx."),
                    sizeSp = 12f, secondary = true),
                gpuPanel,
            ))
            addView(dashboardPanel(this@MainActivity.tr("DESEMPENHO"), this@MainActivity.tr("Padrões globais de renderização e apresentação."),
                *PresentationOptions.entries.filter { it.group==PresentationOptions.Group.PERFORMANCE }.map(::presentationChoice).toTypedArray(),
            ))
            addView(dashboardPanel(this@MainActivity.tr("POR JOGO"), this@MainActivity.tr("A engrenagem da capa permite substituir cada opção global.")))
        }

        val modeGroup = RadioGroup(this).apply {
            orientation = RadioGroup.VERTICAL
            HudMode.entries.forEach { hudMode ->
                addView(RadioButton(context).apply {
                    id = View.generateViewId()
                    text = when (hudMode) {
                        HudMode.FULL -> this@MainActivity.tr("Completa  ·  FPS, frame time, GPU, CPU, RAM, swap, bateria")
                        HudMode.COMPACT -> this@MainActivity.tr("Compacta  ·  FPS, GPU, temperatura e RAM")
                        HudMode.MINIMAL -> this@MainActivity.tr("Mínima  ·  apenas FPS")
                    }
                    tag = hudMode
                    textSize = 12f
                    setTextColor(Color.WHITE)
                    isChecked = hudMode == settings.hudMode
                })
            }
            setOnCheckedChangeListener { _, id ->
                (findViewById<View>(id)?.tag as? HudMode)?.let { settings.hudMode = it }
            }
        }
        val controlsPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("HUD DE DESEMPENHO"), this@MainActivity.tr("Faixa discreta, posicionada fora dos controles virtuais."),
                toggle(this@MainActivity.tr("Exibir HUD no jogo"), settings.hudEnabled) { settings.hudEnabled = it },
                modeGroup,
            ))
            addView(dashboardPanel(this@MainActivity.tr("CONTROLES"), this@MainActivity.tr("Controles virtuais e configurações durante o jogo."),
                toggle(this@MainActivity.tr("Controles na tela"), settings.touchControlsEnabled) { settings.touchControlsEnabled = it },
                label(this@MainActivity.tr("O menu ⋯ durante o jogo permite alterar a HUD e sair com segurança."),
                    sizeSp = 12f, secondary = true),
            ))
        }

        val settingsSections = listOf(generalPage, videoPage, gpuPage, controlsPage)
        val settingsTabs = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val settingsPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(12.dp, 7.dp, 12.dp, 7.dp)
             addView(settingsTabs)
            addView(ScrollView(context).apply {
                addView(FrameLayout(context).apply {
                    settingsSections.forEach { section ->
                        addView(section, FrameLayout.LayoutParams(-1, -2))
                    }
                })
            }, LinearLayout.LayoutParams(-1, 0, 1f))
            visibility = View.GONE
        }
        val tabNames = listOf(this@MainActivity.tr("Geral"), this@MainActivity.tr("Vídeo"), this@MainActivity.tr("GPU / Turnip"), this@MainActivity.tr("Controles"))
        val tabButtons = tabNames.mapIndexed { index, name ->
            dashboardButton(name) {}
        }
        fun selectSettings(index: Int) {
            settingsTab = index
            settingsSections.forEachIndexed { position, section ->
                section.visibility = if (index == position) View.VISIBLE else View.GONE
            }
            tabButtons.forEachIndexed { position, button ->
                decorateButton(button, index == position)
            }
        }
        tabButtons.forEachIndexed { idx, button ->
            settingsTabs.addView(button, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = 5.dp })
            button.setOnClickListener { selectSettings(idx) }
        }
        selectSettings(settingsTab)

        val pages = FrameLayout(this).apply {
            addView(libraryPage, FrameLayout.LayoutParams(-1, -1))
            addView(settingsPage, FrameLayout.LayoutParams(-1, -1))
        }
        fun selectMain(library: Boolean) {
            librarySelected = library
            libraryPage.visibility = if (library) View.VISIBLE else View.GONE
            settingsPage.visibility = if (library) View.GONE else View.VISIBLE
            decorateButton(libraryNav, library)
            decorateButton(settingsNav, !library)
        }
        libraryNav.setOnClickListener { selectMain(true) }
        settingsNav.setOnClickListener { selectMain(false); selectSettings(settingsTab) }
        selectMain(librarySelected)

        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(9, 18, 33))
            // Android 15 enforces edge-to-edge; reserve system bars/cutouts explicitly.
            setOnApplyWindowInsetsListener { view, insets ->
                val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
                insets
            }
            addView(topBar, LinearLayout.LayoutParams(-1, -2))
            addView(pages, LinearLayout.LayoutParams(-1, 0, 1f))
        }
    }

    private fun chooseLauncherLanguage() {
        val choices = LauncherLocale.choices
        val selected = choices.indexOfFirst { it.tag == LauncherLocale.current(this) }.coerceAtLeast(0)
        AlertDialog.Builder(this)
            .setTitle(this@MainActivity.tr("Language"))
            .setSingleChoiceItems(choices.map { LauncherLocale.label(this, it) }.toTypedArray(), selected) { dialog, which ->
                val tag = choices[which].tag
                dialog.dismiss()
                if (tag != LauncherLocale.current(this)) {
                    LauncherLocale.select(this, tag)
                    librarySelected = false
                    settingsTab = 0
                    recreate()
                }
            }
            .setNegativeButton(this@MainActivity.tr("Cancelar"), null)
            .show()
    }

    private fun presentationChoice(entry: PresentationOptions.Entry): View =
        PresentationChoiceRow.create(this,entry,entry.choices,
            entry.valid(settings.presentationOption(entry.key,entry.fallback)) ?: entry.fallback) { value ->
            value?.let { settings.setPresentationOption(entry.key,it) }
        }

    private fun selectedDriverLabel(): String =
        drivers.store.find(settings.gpuDriverId)?.label ?: this@MainActivity.tr("Vulkan do sistema")

    private fun dashboardPanel(title: String, subtitle: String, vararg items: View): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(13.dp, 10.dp, 13.dp, 12.dp)
            background = GradientDrawable().apply {
                setColor(Color.rgb(20, 34, 55))
                cornerRadius = 14.dp.toFloat()
                setStroke(1.dp, Color.rgb(41, 67, 95))
            }
            addView(label(title, 14f, bold = true).apply {
                setTextColor(Color.rgb(115, 210, 250))
            })
            addView(label(subtitle, 11f, secondary = true))
            items.forEach { addView(it) }
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = 10.dp }
        }

    private fun decorateButton(button: Button, selected: Boolean) {
        button.isAllCaps = false
        button.setTextColor(if (selected) Color.rgb(120, 219, 255) else Color.rgb(194, 211, 232))
        button.background = GradientDrawable().apply {
            cornerRadius = 12.dp.toFloat()
            setColor(if (selected) Color.rgb(24, 67, 106) else Color.rgb(20, 38, 60))
            setStroke(1.dp, if (selected) Color.rgb(53, 133, 188) else Color.rgb(38, 66, 92))
        }
    }

    private fun dashboardButton(title: String, highlight: Boolean = false, action: () -> Unit): Button =
        Button(this).apply {
            text = title
            textSize = 13f
            minWidth = 0
            minimumWidth = 0
            minHeight = 40.dp
            minimumHeight = 40.dp
            setPadding(8.dp, 0, 8.dp, 0)
            decorateButton(this, highlight)
            setOnClickListener { action() }
        }

    private fun buildResolutionGroup(): RadioGroup {
        val group = RadioGroup(this).apply { orientation = RadioGroup.HORIZONTAL }
        Resolution.entries.forEach { resolution ->
            group.addView(
                RadioButton(this).apply {
                    id = View.generateViewId()
                    text = this@MainActivity.tr(resolution.label)
                    tag = resolution
                    isChecked = resolution == settings.resolution
                },
            )
        }
        group.setOnCheckedChangeListener { _, checkedId ->
            (group.findViewById<View>(checkedId)?.tag as? Resolution)?.let { settings.resolution = it }
        }
        return group
    }

    private fun buildRenderScaleGroup(): RadioGroup {
        val group = RadioGroup(this).apply { orientation = RadioGroup.VERTICAL }
        RenderScale.entries.forEach { scale ->
            group.addView(
                RadioButton(this).apply {
                    id = View.generateViewId()
                    text = this@MainActivity.tr(scale.label)
                    tag = scale
                    isChecked = scale == settings.renderScale
                },
            )
        }
        group.setOnCheckedChangeListener { _, checkedId ->
            (group.findViewById<View>(checkedId)?.tag as? RenderScale)?.let { settings.renderScale = it }
        }
        return group
    }

    private fun buildShadowScaleGroup(): RadioGroup {
        val group = RadioGroup(this).apply { orientation = RadioGroup.HORIZONTAL }
        ShadowScale.entries.forEach { scale ->
            group.addView(RadioButton(this).apply {
                id = View.generateViewId()
                text = this@MainActivity.tr(scale.label)
                tag = scale
                isChecked = scale == settings.shadowScale
            })
        }
        group.setOnCheckedChangeListener { _, checkedId ->
            (group.findViewById<View>(checkedId)?.tag as? ShadowScale)?.let { settings.shadowScale = it }
        }
        return group
    }

    private fun onScanRequested() {
        if (!Environment.isExternalStorageManager()) {
            showMessage(this@MainActivity.tr("Grant all-files access before scanning."))
            return
        }
        scanGames(settings.gamesRoot)
    }

    /** First run: create the default games folder so the picker and the scan start somewhere useful. */
    private fun ensureDefaultGamesFolder() {
        if (settings.gamesRoot != LauncherSettings.DEFAULT_GAMES_ROOT) return
        val folder = File(LauncherSettings.DEFAULT_GAMES_ROOT)
        if (!folder.isDirectory && !folder.mkdirs()) {
            showMessage(this@MainActivity.tr("Could not create %1\$s; choose a games folder instead.", folder.path))
        }
    }

    private fun pickPs5Pkg() {
        if (!Environment.isExternalStorageManager()) {
            openAllFilesAccessSettings()
            return
        }
        browsePkgFolder(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS))
    }

    private fun browsePkgFolder(folder: File) {
        val children = folder.listFiles()?.filter {
            !it.name.startsWith(".") && (it.isDirectory || it.isFile && it.extension.equals("pkg", true))
        }?.sortedWith(compareBy<File> { !it.isDirectory }.thenBy { it.name.lowercase() }).orEmpty()
        val parent = folder.parentFile?.takeIf { it.canRead() }
        val labels = listOfNotNull(parent?.let { this@MainActivity.tr("↑ Pasta acima") }) +
            children.map { if (it.isDirectory) it.name + "/" else it.name }
        AlertDialog.Builder(this).setTitle(folder.path)
            .setItems(labels.toTypedArray()) { _, index ->
                if (parent != null && index == 0) browsePkgFolder(parent)
                else {
                    val file = children[index - if (parent == null) 0 else 1]
                    if (file.isDirectory) browsePkgFolder(file)
                    else installPs5Pkg(android.net.Uri.fromFile(file))
                }
            }
            .setNeutralButton(this@MainActivity.tr("Arquivos do Android")) { _, _ -> openPkgDocument() }
            .setNegativeButton(this@MainActivity.tr("Cancelar"), null).show()
    }

    private fun openPkgDocument() {
        val picker = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        try {
            startActivityForResult(picker, REQUEST_PICK_PKG)
        } catch (e: android.content.ActivityNotFoundException) {
            showMessage(this@MainActivity.tr("Seletor de arquivos indisponível."))
        }
    }

    private fun installPs5Pkg(uri: android.net.Uri) {
        val root = File(settings.gamesRoot)
        showMessage(this@MainActivity.tr("Extraindo o PKG na pasta de jogos…"))
        worker.execute {
            val result = runCatching {
                require(root.isDirectory || root.mkdirs()) { this@MainActivity.tr("Pasta de jogos indisponível") }
                contentResolver.openFileDescriptor(uri, "r")?.use { fd ->
                    val staging = java.nio.file.Files.createTempDirectory(root.toPath(), ".pkg-").toFile()
                    try {
                        val error = com.example.pkgextractor.NativeBridge.extractPs5("/proc/self/fd/${fd.fd}", staging.path)
                        require(error != null && error.isEmpty()) { error ?: this@MainActivity.tr("Falha no extrator PS5") }
                        val app = File(staging, "app0")
                        require(File(app, "eboot.bin").isFile) { this@MainActivity.tr("Pacote sem eboot.bin") }
                        val id = GameLibrary.readEntry(app).titleId
                        require(id != null && Regex("[A-Za-z0-9_-]{1,48}").matches(id)) { this@MainActivity.tr("Identificador de jogo inválido") }
                        val target = File(root, id)
                        require(!target.exists()) { this@MainActivity.tr("Game already installed: %1\$s", id) }
                        java.nio.file.Files.move(app.toPath(), target.toPath())
                        id
                    } finally {
                        staging.deleteRecursively()
                    }
                } ?: error(this@MainActivity.tr("Falha ao abrir o arquivo"))
            }
            mainHandler.post {
                if (!isFinishing && !isDestroyed) {
                    showMessage(result.fold({ this@MainActivity.tr("PKG installed: %1\$s", it) }, { this@MainActivity.tr("PKG installation failed: %1\$s", it.message ?: it.javaClass.simpleName) }))
                    if (result.isSuccess) onScanRequested()
                }
            }
        }
    }

    private fun openFolderPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
        StoragePaths.nearestExistingFolder(settings.gamesRoot)
            ?.let(StoragePaths::initialUriFor)
            ?.let { intent.putExtra(DocumentsContract.EXTRA_INITIAL_URI, it) }
        try {
            startActivityForResult(intent, REQUEST_PICK_GAMES_FOLDER)
        } catch (e: ActivityNotFoundException) {
            showMessage(this@MainActivity.tr("No folder picker is available on this device."))
        }
    }

    /** User chooses a destination (including Download); the app never needs root access. */
    private fun openLogExport() {
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "application/zip"
            putExtra(Intent.EXTRA_TITLE, Diagnostics.suggestedFileName())
        }
        try {
            startActivityForResult(intent, REQUEST_EXPORT_LOGS)
        } catch (e: ActivityNotFoundException) {
            showMessage(this@MainActivity.tr("No document picker is available for exporting logs."))
        }
    }

    @Deprecated("Platform Activity result API; this launcher has no AndroidX dependency.")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQUEST_PICK_PKG) {
            if (resultCode == RESULT_OK) data?.data?.let(::installPs5Pkg)
            return
        }
        if (requestCode == REQUEST_EXPORT_LOGS) {
            if (resultCode == RESULT_OK) {
                data?.data?.let { destination ->
                    showMessage(this@MainActivity.tr("Exporting logs…"))
                    worker.execute {
                        val outcome = try {
                            Diagnostics.export(this, destination)
                        } catch (e: Exception) {
                            Log.e("KytyDiagnostics", "Log export failed", e)
                            this@MainActivity.tr("Log export failed: %1\$s", e.message ?: e.javaClass.simpleName)
                        }
                        mainHandler.post { if (!isFinishing) showMessage(outcome) }
                    }
                }
            }
            return
        }
        if (requestCode == GpuDriverPanel.REQUEST_PICK_DRIVER && resultCode == RESULT_OK) {
            data?.data?.let(drivers::onPicked)
            return
        }
        if (requestCode != REQUEST_PICK_GAMES_FOLDER || resultCode != RESULT_OK) return
        val path = data?.data?.let(StoragePaths::treeUriToPath)
        if (path == null) {
            showMessage(this@MainActivity.tr("Pick a folder on device storage or an SD card (cloud folders can't be used)."))
            return
        }
        settings.gamesRoot = path
        folderPath.text = path
        onScanRequested()
    }

    /** Scans off the main thread. Only the most recent request may update the list. */
    private fun scanGames(root: String) {
        val request = ++scanRequest
        scanStatus.text = this@MainActivity.tr("Scanning games in %1\$s …", root)
        worker.execute {
            val result = try {
                GameLibrary.scan(File(root))
            } catch (e: Exception) {
                Log.e("KytyGameScan", "Scan failed for $root", e)
                ScanResult.Failure(this@MainActivity.tr("Scan error in %1\$s: %2\$s", root, e.message ?: e.javaClass.simpleName))
            }
            mainHandler.post {
                if (request == scanRequest && !isFinishing) renderScan(result)
            }
        }
    }

    private fun renderScan(result: ScanResult) {
        grid.games = (result as? ScanResult.Found)?.games.orEmpty()
        when (result) {
            is ScanResult.Failure -> scanStatus.text = this@MainActivity.tr("Scan failed: %1\$s", this@MainActivity.trDetail(result.message))
            is ScanResult.Found -> {
                val diagnostics = result.diagnostics
                val summary = this@MainActivity.tr("%1\$s folders checked", diagnostics.visitedDirectories)
                val warnings = mutableListOf<String>()
                if (diagnostics.unreadableDirectories.isNotEmpty()) {
                    warnings += this@MainActivity.tr("%1\$s folders could not be read (first: %2\$s)", diagnostics.unreadableDirectories.size, diagnostics.unreadableDirectories.first())
                }
                if (diagnostics.depthLimitedDirectories > 0) {
                    warnings += this@MainActivity.tr("scan depth limit reached")
                }
                if (diagnostics.hitDirectoryLimit) {
                    warnings += this@MainActivity.tr("scan stopped at folder limit")
                }
                val detail = (listOf(summary) + warnings).joinToString("; ")
                if (result.games.isEmpty()) {
                    scanStatus.text = this@MainActivity.tr("No games in %1\$s. %2\$s. Choose a folder containing games or their subfolders.", settings.gamesRoot, detail)
                } else {
                    scanStatus.text = this@MainActivity.tr("%1\$s game(s) found (%2\$s). Tap to play; hold for settings.", result.games.size, detail)
                }
            }
        }
    }

    private fun launch(game: GameEntry) {
        val perGame = settings.gameSettings(game.path).forTitle(game.titleId)
        var dsPatchFile: File? = null
        // Host graphics defaults remain unchanged. The only modification is a
        // title-scoped, managed guest engine config block which is reversible.
        if (game.titleId.equals("PPSA01341", ignoreCase = true)) {
            val firstBoot = perGame.demonsSoulsSkipPrompts && !perGame.demonsSoulsNexusRoute
            val effects = perGame.dsNoSpotShadows || perGame.dsNoLocalLightShadows || perGame.dsNoParticles || perGame.dsCameraDown ||
                perGame.dsNoSsr || perGame.dsNoRemainingShadows
            if (firstBoot || perGame.demonsSouls720p || effects) {
                val prepared = DemonsSoulsFirstBootPatch.prepare(File(game.path),
                    File(filesDir, "game-patches"), firstBoot, perGame.demonsSouls720p,
                    perGame.dsNoSpotShadows, perGame.dsNoParticles, cameraDown = perGame.dsCameraDown,
                    noSsr = perGame.dsNoSsr, noRemainingShadows = perGame.dsNoRemainingShadows,
                    noLocalLightShadows = perGame.dsNoLocalLightShadows)
                dsPatchFile = prepared.path
                if (dsPatchFile == null) {
                    val reason = this@MainActivity.tr("Demon's Souls memory patch not applied: %1\$s", prepared.error ?: this@MainActivity.tr("unknown error"))
                    Log.w("KytyDSBoot", reason)
                    showMessage(reason)
                    if (perGame.demonsSouls720p || effects) return
                } else {
                    Log.i("KytyDSBoot", "Verified memory patch: " + prepared.verifiedMapping)
                }
            }
            // The exact PC workaround for fog freeze is to decline the
            // Tutorial journey, NOT to force DemoLoopA (which enters it).
            // Remove the conflicting managed block before writing the new one.
            val flow = DemonsSoulsDemoFlow.configure(
                File(game.path), perGame.demonsSoulsDemoFlow && !perGame.demonsSoulsNexusRoute
            )
            if (!flow.ok) {
                Log.w("KytyDSConfig", flow.message)
                showMessage(this@MainActivity.tr("Configuration could not be prepared. See the diagnostic logs."))
                return
            }
            val nexus = DemonsSoulsNexusFlow.configure(
                File(game.path), perGame.demonsSoulsNexusRoute
            )
            if (!nexus.ok) {
                Log.w("KytyDSConfig", nexus.message)
                showMessage(this@MainActivity.tr("Configuration could not be prepared. See the diagnostic logs."))
                return
            }
            // Restore the game's real GPU index-culling path, as in Chen's
            // running PPSA01341 renderer. Remove only the managed experimental
            // +doIndexBufferCulling=0 / +doSunShadowIndexBufferCulling=0 block.
            val matrix = perGame.demonsSoulsMatrix.coerceIn(0, 8)
            val geometry = DemonsSoulsGeometryFlow.configure(File(game.path), game.titleId, matrix == 1 || matrix == 2, matrix)
            if (!geometry.ok) {
                Log.w("KytyDSConfig", geometry.message)
                showMessage(this@MainActivity.tr("Configuration could not be prepared. See the diagnostic logs."))
                return
            }
            // Undo any managed fog override left by the unverified experimental
            // build. The fog switch did not cause the PC fork's 3D rendering to work.
            // Keep this one-time cleanup so upgrades restore original game behavior.
            val fog = DemonsSoulsFogFlow.configure(File(game.path), false)
            if (!fog.ok) {
                Log.w("KytyDSFogRollback", fog.message)
                showMessage(fog.message)
                AlertDialog.Builder(this)
                    .setTitle(this@MainActivity.tr("Não foi possível restaurar a névoa"))
                    .setMessage(fog.message + "\n" + this@MainActivity.tr("Os arquivos não serão sobrescritos. O jogo não será iniciado com uma configuração de névoa desconhecida."))
                    .setPositiveButton("OK", null)
                    .show()
                return
            }
            val display = DemonsSoulsDisplayMode.configureGroupedGamePatches(File(game.path),
                perGame.demonsSouls1080p || perGame.demonsSouls720p,
                requirePerfFiles = perGame.demonsSouls720p,
                shadows = perGame.dsNoSpotShadows, reflectionsWater = perGame.dsNoSsr,
                details = perGame.dsNoParticles)
            if (!display.ok) {
                // Never boot with an old managed fog cut when restoration
                // cannot be verified; preserve unknown user edits and explain why.
                Log.w("KytyDSDisplay", display.message)
                showMessage(display.message)
                AlertDialog.Builder(this)
                    .setTitle(this@MainActivity.tr("Configuração gráfica não aplicada"))
                    .setMessage(display.message + "\n" + this@MainActivity.tr("Os arquivos originais foram preservados. Verifique os arquivos do jogo antes de iniciar."))
                    .setPositiveButton("OK", null)
                    .show()
                return
            } else {
                Log.i("KytyDSDisplay", display.message)
            }
            Log.i("KytyDSMatrix", "mode=$matrix, managed geometry switch=" + (matrix == 1 || matrix == 2))
            if (flow.changed || nexus.changed) {
                Log.i("KytyDSBoot", if (perGame.demonsSoulsNexusRoute)
                    "PC Nexus route active: FullGame + force skip-tutorial option"
                    else if (perGame.demonsSoulsDemoFlow)
                    "DemoLoopA tutorial enabled" else "Managed tutorial/Nexus blocks removed")
            }
        }
        val options = LaunchOptions.resolve(
            globalResolution = settings.resolution,
            globalHud = settings.hudEnabled,
            globalTouch = settings.touchControlsEnabled,
            game = perGame,
            globalRenderScale = settings.renderScale,
            globalShadowScale = settings.shadowScale,
            globalGpuTurbo = settings.gpuTurbo,
            globalHudMode = settings.hudMode,
            titleId = game.titleId,
        )
        var args = LaunchArgs.forSettings(game.path, game.titleId, options, perGame,
            drivers.driverDirFor(game.path))
        dsPatchFile?.let { args += arrayOf("--game-patch", it.absolutePath) }
        if (game.titleId.equals("PPSA01341", ignoreCase = true)) {
            // Before starting the guest; only the checksum-valid, exact bad saved
            // position established by #774 can be recovered. All other saves stay intact.
            val result = DemonsSoulsSpawnRecovery.recover(File(game.path), filesDir)
            result.warnings.forEach { Log.w("KytyDSSpawn", it) }
            if (result.recovered > 0) {
                val note = this@MainActivity.tr("Demon's Souls: invalid tutorial spawn recovered; original backed up in spawn-recovery.")
                Log.i("KytyDSSpawn", note)
                android.widget.Toast.makeText(this, note, android.widget.Toast.LENGTH_LONG).show()
            } else if (result.warnings.isNotEmpty()) {
                android.widget.Toast.makeText(this, result.warnings.first(), android.widget.Toast.LENGTH_LONG).show()
            }
        }
        startActivity(
            Intent(this, GameActivity::class.java)
                .putExtra(LaunchArgs.EXTRA_GAME_ARGS, args)
                .putExtra(LaunchArgs.EXTRA_GAME_PATH, game.path)
                .putExtra(LaunchArgs.EXTRA_ENV, (settings.presentationEnv(perGame.presentationOverrides) + options.env.map { it.toString() }).toTypedArray())
                .putExtra(LaunchArgs.EXTRA_HUD, options.hud)
                .putExtra(LaunchArgs.EXTRA_HUD_MODE, options.hudMode.storageValue)
                .putExtra(LaunchArgs.EXTRA_TOUCH_CONTROLS, options.touchControls),
        )
    }

    private fun toggle(text: String, checked: Boolean, onChange: (Boolean) -> Unit) = CheckBox(this).apply {
        this.text = text
        isChecked = checked
        setPadding(0, 0, 12.dp, 0)
        setOnCheckedChangeListener { _, value -> onChange(value) }
    }

    private fun refreshStorageState() {
        val granted = Environment.isExternalStorageManager()
        storageStatus.text = if (granted) {
            this@MainActivity.tr("All-files access: granted")
        } else {
            this@MainActivity.tr("All-files access: not granted. Games live on shared storage, so the launcher needs it.")
        }
        grantButton.visibility = if (granted) View.GONE else View.VISIBLE
    }

    private fun openAllFilesAccessSettings() {
        val appScoped = Intent(
            Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
            Uri.fromParts("package", packageName, null),
        )
        try {
            startActivity(appScoped)
        } catch (e: ActivityNotFoundException) {
            try {
                startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
            } catch (missing: ActivityNotFoundException) {
                showMessage(this@MainActivity.tr("Ative o acesso a todos os arquivos nas configurações do Android para KytyPS5 Plus."))
            }
        }
    }

    private fun showMessage(text: String) {
        message.text = text
    }

    private companion object {
        const val REQUEST_PICK_GAMES_FOLDER = 1
        const val REQUEST_PICK_PKG = 973
        const val REQUEST_EXPORT_LOGS = 4
        const val COVER_DP = 256
    }

    private fun label(
        text: String,
        sizeSp: Float = 14f,
        bold: Boolean = false,
        secondary: Boolean = false,
    ): TextView = TextView(this).apply {
        this.text = text
        textSize = sizeSp
        if (bold) setTypeface(typeface, Typeface.BOLD)
        if (secondary) alpha = 0.7f
        setTextColor(if (secondary) Color.rgb(151, 171, 198) else Color.rgb(237, 245, 255))
        setPadding(0, 4.dp, 0, 4.dp)
    }
}
