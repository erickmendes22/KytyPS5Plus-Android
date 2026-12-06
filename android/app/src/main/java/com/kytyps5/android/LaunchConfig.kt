package com.kytyps5.android

import com.kytyps5.android.library.EnvVar
import com.kytyps5.android.library.GameSettings
import com.kytyps5.android.hud.HudMode

/** Output resolution the emulator renders at. Values are passed as --screen-width / --screen-height. */
enum class Resolution(
    val label: String,
    val width: Int,
    val height: Int,
    val storageValue: String,
) {
    HD_720(label = "720p", width = 1280, height = 720, storageValue = "720"),
    FULL_HD_1080(label = "1080p", width = 1920, height = 1080, storageValue = "1080");

    companion object {
        fun fromStorage(value: String?): Resolution =
            entries.firstOrNull { it.storageValue == value } ?: HD_720
    }
}

/**
 * Internal render scale: frame-sized render targets are allocated at this fraction of their guest
 * size (the output resolution stays as chosen). Passed as --render-scale; omitted at native.
 */
enum class RenderScale(
    val label: String,
    val factor: String,
    val storageValue: String,
) {
    NATIVE(label = "Native", factor = "1.0", storageValue = "1.0"),
    THREE_QUARTER(label = "75%", factor = "0.75", storageValue = "0.75"),
    HALF(label = "50%", factor = "0.5", storageValue = "0.5"),
    THIRD(label = "33%", factor = "0.33333334", storageValue = "0.33333334"),
    QUARTER(label = "25%", factor = "0.25", storageValue = "0.25");

    companion object {
        fun fromStorage(value: String?): RenderScale =
            entries.firstOrNull { it.storageValue == value } ?: NATIVE
    }
}

/** Optional conservative shadow atlas downscale (square depth-only passes). */
enum class ShadowScale(val label: String, val factor: String, val storageValue: String) {
    NATIVE(label = "Native", factor = "1.0", storageValue = "1.0"),
    MATCH_RENDER(label = "Mesma escala interna", factor = "match", storageValue = "match");

    companion object {
        fun fromStorage(value: String?): ShadowScale =
            entries.firstOrNull { it.storageValue == value } ?:
                if (value == "0.5") MATCH_RENDER else NATIVE
    }
}

/**
 * Builds the emulator command line for one game. The emulator (src/main.cpp) reads
 * these flags starting at argv[1]; SDL prepends argv[0] itself.
 */
object LaunchArgs {
    // Managed by the new patch switches, never by a stale manually saved value.
    internal val post1010PatchKeys = setOf(
        "KYTY_POST1010_DS16",
        "KYTY_POST1010_DS_PREFILTER",
        "KYTY_POST1010_UFC63",
        "KYTY_POST1010_LAZY_SRT",
        "KYTY_POST1010_LAZY_DRAW",
        "KYTY_POST1010_COLD_MEMO",
    )
    /** Intent extra carrying the Array<String> handed to the emulator by GameActivity.getArguments(). */
    const val EXTRA_GAME_ARGS = "com.kytyps5.android.extra.GAME_ARGS"

    /** Emulator working directory for logs, shader dumps and caches; GameActivity supplies it. */
    const val FLAG_DATA_DIR = "--data-dir"

    private const val FLAG_GAME = "--game"
    private const val FLAG_SCREEN_WIDTH = "--screen-width"
    private const val FLAG_SCREEN_HEIGHT = "--screen-height"
    private const val FLAG_RENDER_SCALE = "--render-scale"

    /** Max Adreno GPU clock (device-global; the emulator resets it on exit and in the background). */
    const val FLAG_GPU_TURBO = "--gpu-turbo"
    const val FLAG_GPU_EVICT_WRITTEN = "--gpu-evict-written"
    const val FLAG_VMA_BLOCK_SIZE = "--vma-block-size"
    const val FLAG_TESSELLATION = "--tessellation"

    /** Launcher-only extras read by GameActivity (not emulator flags). */
    const val EXTRA_GAME_PATH = "com.kytyps5.android.extra.GAME_PATH"
    const val EXTRA_ENV = "com.kytyps5.android.extra.ENV"
    const val EXTRA_HUD = "com.kytyps5.android.extra.HUD"
    const val EXTRA_HUD_MODE = "com.kytyps5.android.extra.HUD_MODE"
    const val EXTRA_TOUCH_CONTROLS = "com.kytyps5.android.extra.TOUCH_CONTROLS"

    /** Directory of an imported Vulkan driver package; omitted for the system driver. */
    const val FLAG_GPU_DRIVER = "--gpu-driver"

    /** The game path in an emulator command line (the value after --game), or null. */
    fun gamePath(args: Array<String>): String? =
        args.indexOf(FLAG_GAME).takeIf { it >= 0 }?.let { args.getOrNull(it + 1) }?.takeIf { it.isNotEmpty() }

    /** The launcher's effective command line before optional game-patch and data-dir. */
    fun forSettings(gamePath: String, titleId: String?, options: LaunchOptions,
                    game: GameSettings, gpuDriverDir: String? = null): Array<String> {
        val perGame = game.forTitle(titleId)
        var args = forGame(
            gamePath, options.resolution, gpuDriverDir, options.renderScale, options.gpuTurbo,
            titleId = titleId,
            shadowScale = options.shadowScale,
            inlineWaitSubmit = options.env.find { it.key == "KYTY_DS_INLINE_WAIT_SUBMIT" }
                ?.let { it.value == "1" } ?: true,
            reservePm4 = perGame.reservePm4,
            projectSrt = perGame.projectSrt,
            scalarReadback = perGame.scalarReadback,
            readbackLead = perGame.readbackLead,
            deferCounterGate = perGame.deferCounterGate,
            omitEmptyCompute = perGame.omitEmptyCompute,
            srtBatchCompare = perGame.srtBatchCompare,
            nativeSrtSnapshot = options.env.find { it.key == "KYTY_DS_NATIVE_SRT_SNAPSHOT" }
                ?.let { it.value == "1" } ?: true,
        )
        if (titleId.equals("PPSA01341", ignoreCase = true)) {
            // Normal gameplay no longer inherits the old heavy capture setting.
            // Evidence capture is an explicit, newly selected diagnostic mode.
            val matrix = perGame.demonsSoulsMatrix.coerceIn(0, 8)
            args = DemonsSoulsDiagnosticArgs.append(args, matrix >= 7, false, false)
            args += arrayOf("--env", "KYTY_DS_MATRIX=$matrix", "--env", "KYTY_DS_DEPTH_EQUAL_RELAX=0",
                "--env", "KYTY_DS_PC_DPP=0", "--env", "KYTY_DS_ISOLATE_DEPTH_OCCLUDERS=0",
                "--env", "KYTY_DS_HTILE_FILL_SEMANTICS=1",
                "--env", "KYTY_DS_RAY_SOURCE_HISTORY=" + if (matrix == 7) "1" else "0")
            args += arrayOf("--env", "KYTY_DS_SKIP_HOT_VOLUME=" + if (perGame.dsSkipHotVolume) "1" else "0")
            if (matrix == 5) {
                // Match the tested PC fork's synchronous guest-frame boundary:
                // drain all queues before the boundary, without the Android
                // ahead-of-GPU semaphore (which can wait forever on an unretired
                // end-of-pipe completion after a cutscene).
                args += arrayOf("--env", "KYTY_DS_STRICT_FRAME=1",
                                "--gpu-frames-in-flight", "0")
            }
        }
        val isDs = titleId.equals("PPSA01341", ignoreCase = true)
        val isUfc = titleId.equals("PPSA23566", ignoreCase = true)
        if (isDs || isUfc) {
            if ((isDs) && perGame.dsExact16) args += arrayOf("--env", "KYTY_POST1010_DS16=1")
            if ((isDs) && perGame.dsProducerPrefilter) args += arrayOf("--env", "KYTY_POST1010_DS_PREFILTER=1")
            if ((isUfc) && perGame.ufcClean63) args += arrayOf("--env", "KYTY_POST1010_UFC63=1")
            if ((isDs || isUfc) && perGame.post1010LazySrt) args += arrayOf("--env", "KYTY_POST1010_LAZY_SRT=1")
            if ((isDs || isUfc) && perGame.post1010LazyDraw) args += arrayOf("--env", "KYTY_POST1010_LAZY_DRAW=1")
            if ((isUfc) && perGame.ufcColdMemo) args += arrayOf("--env", "KYTY_POST1010_COLD_MEMO=1")
        }
        return args
    }

    fun forGame(
        gamePath: String,
        resolution: Resolution,
        gpuDriverDir: String? = null,
        renderScale: RenderScale = RenderScale.NATIVE,
        gpuTurbo: Boolean = false,
        titleId: String? = null,
        shadowScale: ShadowScale = ShadowScale.NATIVE,
        inlineWaitSubmit: Boolean = true,
        nativeSrtSnapshot: Boolean = true,
        reservePm4: Boolean = true,
        projectSrt: Boolean = true,
        scalarReadback: Boolean = false,
        readbackLead: Boolean = true,
        deferCounterGate: Boolean = true,
        omitEmptyCompute: Boolean = true,
        srtBatchCompare: Boolean = true,
    ): Array<String> =
        arrayOf(
            FLAG_GAME, gamePath,
            FLAG_SCREEN_WIDTH, resolution.width.toString(),
            FLAG_SCREEN_HEIGHT, resolution.height.toString(),
        ) + (gpuDriverDir?.let { arrayOf(FLAG_GPU_DRIVER, it) } ?: emptyArray()) +
            (if (renderScale == RenderScale.NATIVE) emptyArray() else arrayOf(FLAG_RENDER_SCALE, renderScale.factor)) +
            (if (shadowScale == ShadowScale.NATIVE) emptyArray() else arrayOf("--env", "KYTY_SHADOW_SCALE=" + shadowScale.factor)) +
            (if (gpuTurbo) arrayOf(FLAG_GPU_TURBO) else emptyArray()) +
            // The same 32-MiB VMA-block experiment used for Silent Hill now runs
            // alongside GT's existing memory-collector experiment, not in a
            // separate graphics-patch build. Smaller blocks can reduce unused
            // allocator reservation; this does not reduce the game's live
            // image demand and is not a native executable patch.
            (if (titleId.equals("PPSA10112", ignoreCase = true) ||
                 titleId.equals("PPSA24156", ignoreCase = true))
                arrayOf(FLAG_GPU_EVICT_WRITTEN, "1", FLAG_VMA_BLOCK_SIZE, "32") else emptyArray()) +
            // PPSA03671 needs GPU-keyed bindless texture tables (the old fixed
            // shader layout expanded 2,497 images and failed allocation on Turnip).
            // The Vulkan backend still checks device features/limits and
            // rejects unsupported drivers; never enable this for other games.
            (if (titleId.equals("PPSA03671", ignoreCase = true))
                arrayOf("--env", "KYTY_BINDLESS_IMAGES=1", "--env", "KYTY_MONITORWAITX_CHECK=1",
                    "--env", "KYTY_REBIND_AFTER_JOIN=1",
                    "--env", "KYTY_GUEST_FRAME_TRACE=1", "--env", "KYTY_TITLE_WORKAROUNDS=1",
                    "--gpu-memory-budget", "auto", "--gpu-evict-written", "1",
                    "--vma-block-size", "32", "--env", "KYTY_STAGING_MIB=32",
                    "--env", "KYTY_PRESENT_COMPACT=1", "--env", "KYTY_WOLVERINE_RT_ALIAS_RECLAIM=1") else emptyArray()) +
            // Astro telemetry uses sampled command buffers and existing PM4 counters.
            // No full CPU profiler, clock probe, GPU readback or forced submission.
            (if (titleId.equals("PPSA21564", ignoreCase = true) ||
                 titleId.equals("PPSA21567", ignoreCase = true))
                arrayOf("--env", "KYTY_ASTRO_PERF=1") else emptyArray()) +
            // UFC 6 (PPSA23566) uses persistent depth and stencil state across
            // dependent graphics passes. Asynchronous shader translation skips a
            // draw whenever a shader/pipeline is still being built; that draw is
            // NOT replayed for the same game frame. The skipped depth/geometry
            // pass leaves holes in the following lighting/composite pass.
            // Make graphics and pipeline creation synchronous for this title.
            // Preserve the user's GPU driver, all render-target fixes and other titles.
            (if (titleId.equals("PPSA23566", ignoreCase = true))
                arrayOf(
                    "--async-shaders", "0",
                    // Give Frostbite the correct <=1080p display status when
                    // the user selects 720p/1080p in Android. It can then
                    // choose its own HD render preset instead of receiving
                    // the emulator's old default UHD status.
                    "--env", "KYTY_UFC6_HD_OUTPUT=1",
                    // The default Android mode 8 reserves the prime cluster
                    // for two GPU stages only while pipelined; UFC6's log says
                    // fan-auto switched the pipeline OFF. Mode 17 (16|1)
                    // keeps PM4 on the hardware prime cluster. Reuse the DS
                    // reservation to place guest/FEX/submit workers on the
                    // other cluster even when the GPU pipeline is serial.
                    // If prime topology or affinity is unavailable, do not
                    // exclude other workers. No frequency/priority changes.
                    "--env", "KYTY_CPU_PLACE=17",
                    "--env", "KYTY_UFC6_RESERVE_PM4=1",
                    "--env", "KYTY_DS_SRT_COHERENT=0",
                    "--env", "KYTY_DS_LOOKUP_FAST=1",
                    // #958 formatted more than 409 million guest HLE events during one session.
                    "--env", "KYTY_RECENT_HLE_RING=0",
                    // CPU-side memo of pure CB register -> render target descriptions.
                    // Keep TextureDesc (bit 0) and ColorClearScan (bit 3) enabled;
                    // RenderTargetDesc (bit 1) only avoids repeated decoding of
                    // *identical* registers and slice offsets. No shader, Vulkan
                    // attachment, HTile, or depth/stencil state is bypassed.
                    "--env", "KYTY_BIND_MEMO=11",
                    // Keep Jetsku U59 descriptor reuse available by explicit
                    // custom --env only. Android gameplay logged zero hits in
                    // 34,316 descriptor writes; auto-enabling it pays hashing,
                    // array copies and cache insertions for no avoided updates.
                    // UFC6 measured fan-auto switches at 5.5, 34.4 and
                    // 14.7 us/walk. Avoid costly record/walk handoffs until
                    // walks exceed 40us, without disabling parallelism when
                    // the scene genuinely needs it.
                    "--env", "KYTY_FAN_AUTO_ON_US=40",
                    "--env", "KYTY_FAN_AUTO_OFF_US=18",
                    // One low-overhead summary each second: PM4, Vulkan submit,
                    // timeline waits, descriptor work and GC. No sampler
                    // signals, per-draw logs, readbacks or GPU instrumentation.
                    "--env", "KYTY_UFC6_PERF=1",
                    // Keep continuous counters; deep per-stage timings are opt-in only.
                    "--env", "KYTY_UFC6_PURE_SRT=0",
                    "--env", "KYTY_UFC6_EXACT_SRT=1",
                    // U59-derived fix: skip only per-draw fatal scalar-overlap
                    // audit, not actual resource barriers or producer tracking.
                    "--env", "KYTY_UFC6_SKIP_SCALAR_OVERLAP_AUDIT=1",
                    // Don't block PM4 draw preparation on guest-memory priority
                    // callbacks; explicit waits/flushes still drain in order.
                    "--env", "KYTY_UFC6_PENDING_NOWAIT=1",
                    // Threaded submit batches only an already-queued backlog,
                    // using one Vulkan driver entry with multiple ordered
                    // VkSubmitInfo/timeline signals. No extra waiting or frame
                    // barriers; zero-backlog scenes retain the original path.
                    "--env", "KYTY_UFC6_SUBMIT_BATCH=1",
                    // Free cold, clean guest buffers before force-evicting
                    // GPU-written render targets at the shared 4.5-GiB budget.
                    "--env", "KYTY_GPU_CLEAN_BUFFER_FIRST=1",
                    // 21:34 UFC6 report: fan_off≈300/s but pipe_on≈300/s,
                    // PM4 front ≈990ms/s. Forced recording/prefetch kept
                    // allocation and handoff overhead enabled against fan-auto.
                    // Restore the adaptive two-stage path: it still enables
                    // parallelism when real walk time warrants it.
                    // The diagnostic shows ~1 GiB reserved beyond VMA's live
                    // allocation bytes under a 4.5 GiB device budget. Smaller
                    // pooled blocks reduce idle allocator reservations; leave
                    // GPU-authored render targets resident (no written-image
                    // eviction or forced readback).
                    FLAG_VMA_BLOCK_SIZE, "32"
                ) else emptyArray()) +
            // BPE mixes raw RDTSC with sceKernelGetTscFrequency. Disable FEX's
            // minimum-1GHz scaling only for this title; native APIs use CNTFRQ.
            (if (titleId.equals("PPSA01341", ignoreCase = true))
                arrayOf(
                    // The PC Kyty compatibility preset requires tessellation for
                    // Demon's Souls. Without this flag GetDrawTopology(kPatch)
                    // returns false, silently discarding the scene's patch draws.
                    FLAG_TESSELLATION,
                    // U59's PPSA01341 compatibility preset also requires
                    // readback of GPU-written linear images. This is guest
                    // memory coherency, not the disabled diagnostic readbacks.
                    "--readback-linear-images", "true",
                    // Upstream KytyPS5 743fdc699: raw SSBO reads must publish
                    // GPU-modified image aliases before obtaining the Vulkan buffer.
                    // This was enabled for formatted reads but left off for
                    // raw lighting buffers, so the consumer could see stale zeros.
                    // Only Demon’s Souls opts in; preserve other titles' policy.
                    "--sync-raw-image-buffers", "true",
                    // A guest-memory zero is not authoritative for a GPU-produced
                    // indirect lighting dispatch. Vulkan still reads the actual
                    // arguments; the existing clamp handles device limits.
                    "--env", "KYTY_DS_GPU_ZERO_INDIRECT=1",
                    // Device-tested V39 workaround, title-scoped; keep native barycentrics.
                    "--env", "KYTY_PACKED_INTERP=0",
                    // Match U59 guest-visible renderer semantics; no debug depth suppression.
                    "--env", "KYTY_DS_PC_RENDER_PARITY=1",
                    // Turnip lacks native shared 64-bit atomics. Only compute
                    // programs actually using them take StorageBuffer-backed LDS.
                    "--env", "KYTY_DS_LDS64_STORAGE=1",
                    "--env", "KYTY_DS_NATIVE_TSC=1",
                    "--async-shaders", "0", "--env", "KYTY_REBIND_AFTER_JOIN=1",
                    "--env", "KYTY_PRESENT_COMPACT=1", "--env", "KYTY_DS_GPU_LAYER_KEEP=1",
                    // Chen's renderer keeps the guest's backed CB color targets
                    // present when translating the PS; dropping one leaves the
                    // scene/G-buffer black although draws and flip still succeed.
                    // The separate CB_SHADER_MASK write gating prevents depth-only
                    // passes from damaging those attached surfaces.
                    "--env", "KYTY_DS_GUEST_COLOR_TARGETS=1",
                    "--env", "KYTY_DS_START_INSTANCE_SGPR=1",
                    // Diagnostics are opt-in: avoid GPU readbacks during gameplay.
                    "--env", "KYTY_DS_COLOR_PROBE=0",
                    "--env", "KYTY_DS_COLOR_PROBE_TARGETED=0",
                    // Gameplay baseline: no scene-chain tracing or synchronous evidence capture.
                    "--env", "KYTY_DS_FRAME_TRACE=0",
                    "--env", "KYTY_RECENT_HLE_RING=0",
                    // Same bounded 32-MiB upload windows as #774 (half of the ring).
                    // Reduce the fixed 128-MiB Android staging allocation to 64 MiB.
                    "--env", "KYTY_STAGING_MIB=64",
                    // Reuse the existing low-overhead PM4/submit/GC timing counters.
                    "--env", "KYTY_DS_PERF=1",
                    // Exact SRT replay: verify current CPU bytes and native ownership; no rebase.
                    "--env", "KYTY_SRT_MEMO=1",
                    "--env", "KYTY_DS_RESERVE_PM4=" + if (reservePm4) "1" else "0",
                    "--env", "KYTY_DS_SRT_PROJECT_USER_DATA=" + if (projectSrt) "1" else "0",
                    "--env", "KYTY_DS_SCALAR_READBACK=" + if (scalarReadback) "1" else "0",
                    "--env", "KYTY_DS_READBACK_LEAD=" + if (readbackLead) "1" else "0",
                    "--env", "KYTY_DS_DEFER_COUNTER=" + if (deferCounterGate) "1" else "0",
                    "--env", "KYTY_DS_OMIT_EMPTY_COMPUTE=" + if (omitEmptyCompute) "1" else "0",
                    "--env", "KYTY_DS_SRT_BATCH_COMPARE=" + if (srtBatchCompare) "1" else "0",
                    "--env", "KYTY_DS_SRT_EXACT=1",
                    "--env", "KYTY_DS_NATIVE_SRT_SNAPSHOT=" + if (nativeSrtSnapshot) "1" else "0",
                    // DS regression #790: strictly serial materialization; no stage speculation.
                    "--env", "KYTY_DS_PIPE_STATE=1",
                    "--env", "KYTY_GPU_FAN=0",
                    "--env", "KYTY_GPU_PIPELINE=0",
                    // #775: 6 GiB live VMA and sub-768 MiB host headroom;
                    // early, clean sampled-texture-only reclamation.
                    "--env", "KYTY_DS_MEMORY_PRESSURE=1",
                    // Reuse mapping metadata and shader registry entries, not guest contents.
                    "--env", "KYTY_DS_LOOKUP_FAST=1",
                    // Existing exact render-target description memo (same format/size key).
                    "--env", "KYTY_BIND_MEMO=11",
                    // Coalesce only opportunistic GPU-idle submits and already queued
                    // driver entries; do not change any mandatory waits or barriers.
                    "--env", "KYTY_DS_IDLE_MIN32=1",
                    // Both formerly optional CPU/emulation presets were enabled
                    // in the measured #941/#942 launches. Keep their exact values
                    // unconditionally, with no launcher switch or duplicate env.
                    "--env", "KYTY_DS_IDLE_MIN=64",
                    "--env", "KYTY_DS_SRT_ORDERED_FLAT=1",
                    "--env", "KYTY_DS_SUBMIT_BATCH=1",
                    // Avoid a worker handoff only for an immediate wait and an idle submit queue.
                    "--env", "KYTY_DS_INLINE_WAIT_SUBMIT=" + if (inlineWaitSubmit) "1" else "0",
                    // Fan-auto disabled the pipeline during gameplay on #775.
                    // Prefer prime for the command thread without excluding guest threads.
                    "--env", "KYTY_CPU_PLACE=17",
                    "--env", "KYTY_DS_CB_MASK_PREPARE=1",
                    "--env", "KYTY_DS_STABLE_IMAGE_BINDINGS=1",
                    // Source-derived view placement: different guest G-buffer
                    // addresses must not silently become the same sampled
                    // mip/layer after the image overlap/merge scan.
                    "--env", "KYTY_DS_VIEW_PLACEMENT=1",
                    // The lighting graph uses both buffer and image views of GPU-authored
                    // resources. Publish the image backing to the buffer-cache GPU timeline
                    // before read-only shader storage buffer bindings.
                    "--env", "KYTY_DS_SHADER_BUFFER_IMAGE_ALIAS=1",
                    // Preserve existing GPU-written image pixels when a
                    // write-only shader buffer begins at the same backing.
                    "--env", "KYTY_DS_GPU_WRITE_PRESERVE=1",
                    // Existing software BVH and indirect SRT resources consume
                    // prior GPU writes; preserve cross-stage visibility.
                    "--env", "KYTY_DS_BVH_SRT_COHERENCE=1",
                    // Title-scoped SRT readiness must work from the first shader,
                    // even before TITLE_ID is populated in the native SFO state.
                    // Read back GPU-authored V# tables, branch selectors and
                    // single-owner image buffers before materialization.
                    "--env", "KYTY_DS_SRT_COHERENT=1",
                    // A missing D16 shadow descriptor sampled with GREATER is
                    // not a filled shadow map. Keep it unshadowed instead of
                    // forcing every comparison to fail with depth=1.0.
                    // Real depth/shadow targets are not affected.
                    "--env", "KYTY_DS_NULL_SHADOW_LIT=1",
                    // Guest pages that were previously unmapped can contain
                    // newly streamed textures after MapMemory. Invalidate any
                    // cached images/buffers covering those pages, as in U59's
                    // streamed-material fix; do not force invalidations on
                    // unchanged mappings or on other titles.
                    "--env", "KYTY_DS_MAP_INVALIDATE=1",
                    // U59: keep shader-runtime/loop-carried SRT loads on the GPU;
                    // do not pre-evaluate their addresses on the host.
                    "--env", "KYTY_SRT_VARIANT_READS=1",
                    // Port PS5 DPP source-EXEC semantics from PC Kyty U59.
                    // Keep the change title-scoped; preserve UFC6.
                    "--env", "KYTY_DS_DPP_SKIP_INACTIVE=1",
                    // PC Kyty light-probe fix: BDA/DMA pointers need resident
                    // guest pages, otherwise the shader reads zeros.
                    "--env", "KYTY_DS_DMA_PREFAULT_KB=4",
                    // Stamp actual writer tick when preparation submits early.
                    "--env", "KYTY_DS_SHADER_WRITE_RETICK=1",
                    // Prioritize reclaiming cold buffers over G-buffer,
                    // stencil and lighting image readbacks at GPU pressure.
                    "--env", "KYTY_GPU_CLEAN_BUFFER_FIRST=1",
                    // Indirect geometry consumes GPU-generated draw records and counts;
                    // the LDS64 fallback must size shared storage from GPU-authoritative
                    // dispatch arguments rather than an obsolete guest RAM zero.
                    "--env", "KYTY_DS_GPU_DRAW_ARGS=1",
                    "--env", "KYTY_DS_GPU_LDS_GROUPS=1",

                    "--vma-block-size", "32") else emptyArray()) +
            // The GT reference fork enables LS/HS/TES explicitly. Keep it title-scoped.
            (if (titleId.equals("PPSA24156", ignoreCase = true))
                arrayOf(FLAG_TESSELLATION) else emptyArray())
}

/** Explicit full-trace opt-in only; no automatic frame tracing. */
object DemonsSoulsDiagnosticArgs {
    fun append(base: Array<String>, fullPixelTrace: Boolean, perFaceBias: Boolean,
               pcMrt: Boolean = false): Array<String> {
        // Exactly one env assignment; normal launch retains the current title policy.
        val attachmentArgs = if (pcMrt) base.map {
            if (it == "KYTY_DS_GUEST_COLOR_TARGETS=1") "KYTY_DS_GUEST_COLOR_TARGETS=0" else it
        }.toTypedArray() else base
        val bias = arrayOf("--env", if (perFaceBias) "KYTY_DS_PER_FACE_BIAS=1"
                               else "KYTY_DS_PER_FACE_BIAS=0")
        // Override the three known defaults in-place; no conflicting environment keys.
        val value = if (fullPixelTrace) "1" else "0"
        val captureKeys = setOf("KYTY_DS_FRAME_TRACE", "KYTY_DS_COLOR_PROBE_TARGETED",
            "KYTY_DS_COLOR_PROBE", "KYTY_RECENT_HLE_RING")
        val filtered = mutableListOf<String>()
        var i = 0
        while (i < attachmentArgs.size) {
            if (attachmentArgs[i] == "--env" && i + 1 < attachmentArgs.size &&
                attachmentArgs[i + 1].substringBefore('=') in captureKeys) {
                i += 2
                continue
            }
            filtered.add(attachmentArgs[i++])
        }
        return filtered.toTypedArray() + bias + arrayOf(
            "--env", "KYTY_DS_FRAME_TRACE=$value",
            "--env", "KYTY_DS_COLOR_PROBE_TARGETED=$value",
            "--env", "KYTY_DS_COLOR_PROBE=$value",
            "--env", "KYTY_RECENT_HLE_RING=$value")
    }

    /** An extracted folder name alone must never activate the shader dump. */
    fun shouldDumpShaders(args: Array<String>): Boolean {
        val mode = args.lastOrNull { it.startsWith("KYTY_DS_MATRIX=") }
        return mode == "KYTY_DS_MATRIX=7" || mode == "KYTY_DS_MATRIX=8"
    }
}

/** Which GPU driver a launch uses: a per-game override wins over the global choice. */
object GpuDriverChoice {
    /**
     * Effective driver id: [gameOverride] when set, else [globalId]. "" (or an id that is no longer
     * imported, per [isImported]) means the system driver and resolves to null.
     */
    fun resolve(globalId: String, gameOverride: String?, isImported: (String) -> Boolean): String? {
        val id = gameOverride ?: globalId
        return id.takeIf { it != LauncherSettings.SYSTEM_DRIVER && isImported(it) }
    }
}

/** DS keeps its guest resolution patches; UFC allows explicit host scaling without inheriting it. */
object GameResolutionPolicy {
    fun usesOwnInternalResolution(titleId: String?): Boolean =
        titleId.equals("PPSA01341", ignoreCase = true)

    fun usesGuestDefaultScale(titleId: String?): Boolean =
        titleId.equals("PPSA23566", ignoreCase = true)

    fun resolveRenderScale(titleId: String?, perGame: RenderScale?, global: RenderScale): RenderScale =
        when {
            usesOwnInternalResolution(titleId) -> RenderScale.NATIVE
            usesGuestDefaultScale(titleId) -> perGame ?: RenderScale.NATIVE
            else -> perGame ?: global
        }
}

/** Settings a launch actually uses after per-game overrides are applied to the global ones. */
data class LaunchOptions(
    val resolution: Resolution,
    val hud: Boolean,
    val touchControls: Boolean,
    val hudMode: HudMode = HudMode.COMPACT,
    val env: List<EnvVar>,
    val renderScale: RenderScale = RenderScale.NATIVE,
    val shadowScale: ShadowScale = ShadowScale.NATIVE,
    val gpuTurbo: Boolean = LauncherSettings.DEFAULT_GPU_TURBO,
) {
    companion object {
        fun resolve(
            globalResolution: Resolution,
            globalHud: Boolean,
            globalTouch: Boolean,
            game: GameSettings,
            globalRenderScale: RenderScale = RenderScale.NATIVE,
            globalShadowScale: ShadowScale = ShadowScale.NATIVE,
            globalGpuTurbo: Boolean = LauncherSettings.DEFAULT_GPU_TURBO,
            globalHudMode: HudMode = HudMode.COMPACT,
            titleId: String? = null,
        ) =
            LaunchOptions(
                resolution = if (titleId.equals("PPSA01341", ignoreCase = true))
                    Resolution.HD_720 else game.resolution ?: globalResolution,
                hud = game.hud ?: globalHud,
                hudMode = game.hudMode ?: globalHudMode,
                touchControls = game.touchControls ?: globalTouch,
                // Apply before SDL/native libraries load as well as in the native arguments.
                env = game.forTitle(titleId).envVars.filterNot { it.key.uppercase() in LaunchArgs.post1010PatchKeys } +
                    (if (titleId.equals("PPSA01341", ignoreCase = true))
                        listOf(EnvVar("KYTY_PACKED_INTERP", "0")) else emptyList()),
                renderScale = GameResolutionPolicy.resolveRenderScale(titleId, game.renderScale, globalRenderScale),
                shadowScale = if (titleId.equals("PPSA01341", ignoreCase = true))
                    ShadowScale.NATIVE else game.shadowScale ?: globalShadowScale,
                gpuTurbo = game.gpuTurbo ?: if (titleId.equals("PPSA01341", ignoreCase = true)) false else globalGpuTurbo,
            )
    }
}
