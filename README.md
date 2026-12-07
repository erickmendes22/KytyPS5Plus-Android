# KytyPS5 Plus

[![Development version](https://img.shields.io/badge/development-0.2.0-38AAEB.svg)](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/investigate/ds-htile-origin-apk-20261125/docs/releases/v0.2.0.md)
[![Platform](https://img.shields.io/badge/platform-Android%20ARM64-3DDC84.svg)](#requirements)
[![License](https://img.shields.io/badge/license-GPL--2.0-blue.svg)](LICENSE)

**A PlayStation 5 emulator for Android, with FEX CPU translation and native Vulkan rendering.**

KytyPS5 Plus is the Android fork maintained by [erickmendes22](https://github.com/erickmendes22)
/ [Daedalus Emulator](https://www.youtube.com/@daedalusemulator), based on
[tarek369/KytyPS5-Android](https://github.com/tarek369/KytyPS5-Android).
It combines the KytyPS5 core with a landscape mobile interface, touch controls,
per-game settings and integrated Turnip driver management.

[Download releases](https://github.com/erickmendes22/KytyPS5Plus-Android/releases) ·
[Development release notes](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/investigate/ds-htile-origin-apk-20261125/docs/releases/v0.2.0.md) ·
[Build artifacts](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/workflows/android.yml) ·
[Report an issue](https://github.com/erickmendes22/KytyPS5Plus-Android/issues)

The latest development version is **0.2.0**, maintained on the [active Android branch](https://github.com/erickmendes22/KytyPS5Plus-Android/tree/investigate/ds-htile-origin-apk-20261125). The default branch retains older 0.1.0 code; use the matching development build for the features documented below.

## Features

The features below describe the **0.2.0 development version** on the
[active Android branch](https://github.com/erickmendes22/KytyPS5Plus-Android/tree/investigate/ds-htile-origin-apk-20261125).
Individual options depend on the game version, Vulkan driver and hardware.

### Emulation and performance

- **Native Android ARM64 execution environment:** FEXCore JIT translates x86-64
  guest CPU code; the KytyPS5 renderer translates PS5 GPU commands to Vulkan.
- **Android/Adreno renderer adaptations:** shader translation, resource and
  descriptor caching, memory coherency, GPU/CPU synchronization and indirect
  draw handling. Title-specific profiles reduce redundant PM4 work and
  avoid unnecessary GPU readbacks where the existing safety checks allow it.
- **Mesh shader selection:** automatic, emulated or native; native operation
  depends on supported Vulkan features and shader limits.
- **Mesh merge** and **Vulkan state cache** options to reduce redundant
  emulated draw/state work.
- **GPU Turbo:** optional maximum GPU clock on compatible hardware; higher
  power use and temperature are possible.
- Automatic title-specific emulation settings and compatibility workarounds,
  kept separate from user-selectable graphics patches.

### Resolution and image enhancement

| Feature | Available settings |
| --- | --- |
| Output resolution | 720p or 1080p |
| Internal Vulkan render resolution | Native (1080p reference), 720p, 540p, 360p, 270p |
| Shadow scaling | Native or match internal scale (experimental, eligible targets only) |
| Upscaling | Bilinear, nearest neighbor, AMD FSR 1, Snapdragon GSR |
| Sharpening | RCAS, off or adjustable strength |
| Anti-aliasing | Off or SMAA |
| Post-processing | Off, bloom, denoise, filmic, sharpen, vignette, debanding, CRT |
| Frame generation | Off, up to 2×, 3× or 4× presentation multiplier |

Output resolution and internal render scale are independent. The internal
resolution labels use 1920×1080 as the reference; other guest targets scale
proportionally where supported. Games that manage their own rendering
resolution may have title-specific controls instead.
Frame generation can increase the number of displayed frames; it does **not**
increase the native game simulation or emulation FPS. Image effects and
upscalers can add GPU cost.

### Game-specific patches and compatibility profiles

| Game / supported title ID | Available controls and automatic optimizations |
| --- | --- |
| **Demon's Souls — PPSA01341** | Four grouped graphics controls: disable expensive shadows; disable reflections and water (includes SSR and water-related changes); reduce details and particles; optimized camera. Game-specific resolution modes: original, performance (900p internal / 1080p presentation), experimental 720p internal. Automatic CPU/SRT, coherent-memory, indirect-draw and driver compatibility settings remain separate from the graphics controls. |
| **UFC 6 — PPSA23566** | Four grouped controls: disable audience; disable referee and ringside characters; reduce shadow quality; reduce model-detail distance (LOD). Automatic PM4, resource-read and metadata handling optimizations; output resolution can be selected while the game manages its own internal resolution. |
| **Astro Bot — PPSA21564 (01.007.000)** | Stable pass-resolution limit applied automatically, with two independent optional lighting controls: disable GI and disable tiled lighting. The superseded HD output-buffer option and combined no-RT preset are retired. Disabling GI may produce incorrect colors; non-tiled lighting is a separate choice. |
| **Astro Bot — PPSA21567** | Optional half-rate ray-traced lighting path, independent of the host render-resolution setting. |
| **Neptunia — PPSA02721** | Optional depth-of-field and experimental cascaded shadow-map resolution patches (768×768 or 1536×1536). |
| **PPSA10112** | Optional effects controls for depth of field, ambient occlusion, bloom, fog, motion blur, dynamic shadows, screen-space reflections and the ray-tracing setting. |
| **PPSA24156** | Experimental memory-saving depth/HDR effect-buffer options and Turnip geometry-compatibility option. |
| **Wolverine — PPSA03671** | Automatic title-specific bindless image, memory and rendering workarounds. |

These are implemented settings and compatibility paths, not a list of
fully playable games. Patches are title/version-specific, may affect visual
quality and do not guarantee an FPS gain. Experimental options are marked
as such; the core's fixed optimizations do not require a user toggle.
See the [development source](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/investigate/ds-htile-origin-apk-20261125/android/app/src/main/java/com/kytyps5/android/presets/GamePresets.kt)
and [title patch assets](https://github.com/erickmendes22/KytyPS5Plus-Android/tree/investigate/ds-htile-origin-apk-20261125/android/app/src/main/assets/presets)
for supported versions and details.

### GPU drivers

- **Mainline Turnip V32** bundled with checksum verification and automatically
  selected on supported Adreno 8xx devices where appropriate.
- Use the system Vulkan driver or import compatible AdrenoTools/Turnip ZIPs.
- Integrated online driver browser with curated repositories, GPU suitability
  recommendations, download/checksum verification, installation and removal.
- Global driver selection and independent per-game overrides.
- Advanced per-game environment-variable editor, including Turnip/Mesa
  presets (sysmem/GMEM, UBWC, LRZ, VSync and shader-cache settings).

### Library and launcher

- Landscape-oriented library with large game covers, launch buttons and
  per-game settings; fixed landscape orientation through game startup.
- Folder-based game discovery, recursive scan and refresh, including local
  device storage and SD cards when accessible.
- **Integrated PS5 PKG extraction:** select a supported package and extract
  it into the game library. This does not imply support for every encrypted
  retail package or system software.
- Global defaults and five per-game settings categories: graphics,
  post-processing, performance, controls, and patches/driver variables.
- **Launcher language selection:** automatic (system), English, Brazilian
  Portuguese, Spanish, French, German, Italian, Japanese and Simplified
  Chinese. This changes the launcher and in-game menus, not the game's
  own language.
- First-run storage permission prompt, manual permission management and
  scan diagnostics.

### Controls, HUD and in-game menu

- Physical controller support and customizable virtual touch controls.
- Move, resize, hide/show and adjust opacity of controls; save an individual
  game layout or a global default, with reset controls.
- **Draggable performance HUD** with saved position and three display modes:
  full (FPS, frame time, CPU, GPU, battery temperature, RAM, app memory,
  swap and battery level where available), compact and minimal (FPS).
- Scrollable in-game menu via the menu button or right-edge swipe: resume,
  toggle/edit touch controls, change HUD visibility/style, reset HUD
  position and exit back to the library.

### Diagnostics and builds

- Export a diagnostic ZIP from the launcher, including native session logs
  and available Android process-exit information.
- Title-specific performance diagnostics and regression tests for renderer,
  shader, memory and patch paths; no gameplay performance guarantee.
- Android ARM64 APK workflow with unit tests, native dependency auditing and
  signing checks.

## Requirements

- Android 12 or newer (API 31+).
- An ARM64 device with a compatible Vulkan GPU. The bundled Turnip default targets
  Qualcomm Adreno 8xx; compatibility with other GPUs is not established by this release.
- Your own game files. Memory requirements depend on the title.

## Getting started

1. Install a completed, signed Android APK from the project's build artifacts or releases, matching the version you want to use.
2. On first opening, allow **All files access** when prompted. If you decline,
   you can grant it later using the permission button under the library options.
3. Choose the folder containing your games, or use **Install PKG** in version 0.2.0 to extract a supported PS5 package into the library.
4. Open a game's settings to adjust resolution, render scale, driver or presets,
   then select the game to launch it.
5. During gameplay, use the menu button or swipe left from the right edge to
   access the overlay and HUD settings or exit the game.

For Astro Bot PPSA21564 v01.007.000 in version 0.2.0, the stable pass-resolution patch is automatic.
The independent lighting switches are available in per-game settings; disabling GI
may cause incorrect colors. Older versions have different presets.

## Compatibility and reporting

Game compatibility and performance vary by title, driver and device. Booting a
game does not establish that it is fully playable. The
[upstream compatibility notes](docs/android/STATUS.md) describe upstream testing,
not a new benchmark of KytyPS5 Plus.

When reporting a problem, include the title ID and game version, device/GPU,
selected driver and presets, and a diagnostic ZIP exported from the app.

The application ID is **`com.kytyps5.plus`**. It installs separately from earlier
`com.kytyps5.android` builds. Subsequent Plus builds use the same application ID.

## Building and contributing

See [the Android build guide](docs/android/CONTRIBUTING.md). The Android workflow
runs unit tests, assembles the release APK and audits its native dependencies.
Changes limited to the Android interface may reuse checksum-verified native
libraries only when native sources and native build commands are unchanged.
Build checks do not replace testing on an Android device.

## Credits and acknowledgements

KytyPS5 Plus builds on the work of many independent open-source projects.
The following credits cover the project's development history, including the
[active Android development branch](https://github.com/erickmendes22/KytyPS5Plus-Android/tree/investigate/ds-htile-origin-apk-20261125).
A credit for a historical experiment or a technical reference does not mean
that its code is enabled or shipped in every build.

### Project lineage and maintainers

- [InoriRus / Kyty](https://github.com/InoriRus/Kyty) — the original Kyty project.
  Its original MIT copyright and license notice are preserved in
  [LICENSES/Kyty-MIT.txt](LICENSES/Kyty-MIT.txt).
- [KytyPS5](https://github.com/KytyPS5/KytyPS5) and its
  [contributors](https://github.com/KytyPS5/KytyPS5/graphs/contributors) —
  the PS5 emulation core, HLE, graphics, shader and memory implementations.
- [tarek369 / KytyPS5-Android](https://github.com/tarek369/KytyPS5-Android) —
  the original Android port on which this fork is based, including ARM64/FEX
  integration, mobile Vulkan/Turnip adaptations and Android frontend work.
  Its [original acknowledgements](https://github.com/tarek369/KytyPS5-Android#credits)
  are part of our inherited attribution.
- [erickmendes22 / KytyPS5 Plus](https://github.com/erickmendes22/KytyPS5Plus-Android)
  / [Daedalus Emulator](https://www.youtube.com/@daedalusemulator) —
  maintenance of this fork, Android integration, game-specific performance and
  compatibility work, diagnostics, testing and launcher development.
  Thanks to [all contributors](https://github.com/erickmendes22/KytyPS5Plus-Android/graphs/contributors).

### Upstream backports, game patches and community forks

- [Nmzik](https://github.com/Nmzik), [Arda501](https://github.com/Arda501),
  [MrBigBritches](https://github.com/MrBigBritches), [Pipe530](https://github.com/Pipe530),
  [Nawid3333](https://github.com/Nawid3333), [Senaxx](https://github.com/Senaxx)
  and [NevesHenry](https://github.com/NevesHenry) — authors of upstream fixes
  brought into the Android codebase, including shader folding and DPP,
  image usage, NGG indices, AudioOut2 and kernel/USB handling.
  [Leandro Bras](https://github.com/KytyPS5/KytyPS5/commit/4644c5292773095b8ee30483aaf6e017bba3c713)
  and [Artyom Zabroda](https://github.com/KytyPS5/KytyPS5/commit/a875d1b205cda7e156e3334af5b390e0d0fc4530)
  are credited as co-authors of the imported BDA initialization and select()
  fixes, respectively. See [the backport commit](https://github.com/erickmendes22/KytyPS5Plus-Android/commit/1f5c2de19adea39062700d3484fd9de1ee86684b),
  [PC core port notes](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/30901bc80ecea11591d4dc1172c044a2798cd525/docs/PC_CORE_PORTS.md),
  and [upstream resource-plan](https://github.com/KytyPS5/KytyPS5/commit/4c971e6217079c7ec12fe67ffa4429fb802e9d7f)
  and [event-queue](https://github.com/KytyPS5/KytyPS5/commit/61db2f8874d4a94fd2908a87cefa973ddc48ef6e) changes.
- [Ghael-V / CapyPS5](https://github.com/Ghael-V/CapyPS5) —
  pioneering Android PS5 emulation work, a community reference, and the
  upstream source of presentation features inherited through the Android port:
  FSR 1, Snapdragon GSR, RCAS, SMAA, post-processing and frame generation.
  Its driver-browser design also informed the Android frontend. Credit for
  those shaders belongs to their original authors (listed below). Its shader
  and resource-tracking approaches were also studied; not every candidate
  was transplanted.
- [Jetsku / KytyPS5](https://github.com/Jetsku/KytyPS5) —
  independent Astro Bot non-tiled lighting and GI switches
  ([dd9f990](https://github.com/Jetsku/KytyPS5/commit/dd9f9901dbafc5419a8f8e98b8bda0eb80492b2c)),
  the clean-untouched memory-tracking approach, protected guest-page file reads
  ([c2fde806](https://github.com/Jetsku/KytyPS5/commit/c2fde80648c41d58287fca11778d55456e5ccc59)),
  and fault-list synchronization ([3fd14ddb](https://github.com/Jetsku/KytyPS5/commit/3fd14ddbc5b72a1ac3a7199498f4ccf53bbd741c)).
  These informed or were adapted into title-scoped Android fixes.
- [Senaxx / KytyPS5](https://github.com/Senaxx/KytyPS5) —
  renderer and shader work, including the original
  [device-to-host fault-list barrier](https://github.com/Senaxx/KytyPS5/commit/1e7597c01ef709a20adfc6dd2d4b16cc440f5ade)
  subsequently adapted by Jetsku. Credit is due to both projects for that
  contribution.
- [chenxiao07 / KytyPS5](https://github.com/chenxiao07/KytyPS5) —
  Demon's Souls renderer, shader, memory and game-flow work; a PC code
  reference for Android adaptations and compatibility investigation
  ([reference revision 66cdb39](https://github.com/chenxiao07/KytyPS5/commit/66cdb39ba11a748c0c6b1176fc113a445c74f7cf)).
- [fxandrei / KytyPS5-ufc6](https://github.com/fxandrei/KytyPS5-ufc6)
  (commit author [andrei-iorga](https://github.com/andrei-iorga)) —
  UFC 6 rendering, CPU-performance and crowd-preparation research used as
  a reference for Android patch development
  ([8d40d8b2](https://github.com/fxandrei/KytyPS5-ufc6/commit/8d40d8b2ad9932935858f68c8fe1c998257115d3)).
- [bc160201983 / Wolverine-PC-Kyty](https://github.com/Senaxx/Wolverine-kyty)
  (Wolverine research preserved in Senaxx's fork) — historical PC renderer
  compatibility and optimization reference. See its own credits for the
  Jetsku, nmzik and Senaxx lineage.
- [imnotsharingmyname / AstroHybrid](https://github.com/imnotsharingmyname/pcportastrobot) —
  source of Astro Bot game-patch and rendering ideas inherited from the
  Android port, including earlier lighting and compatibility work.
- [boykopovar / AnyPS5](https://github.com/boykopovar/AnyPS5) —
  HLE and relinking research reference; not the CPU execution engine of
  KytyPS5 Plus.
- [shadPS4](https://github.com/shadps4-emu/shadPS4) —
  upstream reference for memory behavior, GPU aliasing, coherency and AVPlayer;
  also part of the PKG extractor and LibAtrac9 dependency lineage.

Further game-specific attribution and the scope of individual adaptations
are recorded in the [Android integration ledger](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/30901bc80ecea11591d4dc1172c044a2798cd525/docs/android/DEMONS_BUILD_ELIMINATION_LEDGER.md)
and [causal investigation notes](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/30901bc80ecea11591d4dc1172c044a2798cd525/docs/android/DEMONS_CAUSAL_MATRIX.md).

### Android frontend, controls and technical references

- [Dolphin](https://github.com/dolphin-emu/dolphin) — inherited touch D-pad
  and analog-stick handling and GPU turbo integration approach.
- [Vita3K](https://github.com/Vita3K/Vita3K) /
  [Vita3K Android](https://github.com/Vita3K/Vita3K-Android) —
  on-screen controller layout, global/per-game profiles and overlay editor design.
- [RPCSX](https://github.com/RPCSX/rpcsx) and
  [RPCSX-UI-Android](https://github.com/RPCSX/rpcsx-ui-android) —
  touch-control and layout editor design, and driver-browser workflow.
- [Eden Emulator](https://git.eden-emu.dev/eden-emu/eden) —
  inspiration for per-game driver and environment-variable settings.
  The launcher reimplements the design rather than importing Eden's GPLv3 code.
- [RPCS3](https://github.com/RPCS3/rpcs3), yuzu, Ryujinx and
  [DXVK](https://github.com/doitsujin/dxvk) — technical ideas studied in the
  original Android port (GPU label deferral, sequencing and invariant positions);
  credited as design references, not as copied implementations.
- GameNative and Winlator — visual inspiration for the performance HUD, which is independently implemented in the Android launcher.
- [GoldHEN](https://github.com/GoldHEN) — reference for the game-patch JSON
  format accepted by the loader.

### PKG extraction (active development branch)

- [not-so-vishal / pkg-extractor-android](https://github.com/not-so-vishal/pkg-extractor-android/commit/e7ca4f3d8b54d4f08eec8e9ebf5124570d19b2c9) —
  Android extractor integration; its PS4 extraction code credits
  [shadPS4](https://github.com/shadps4-emu/shadPS4) and
  [shadPS4Plus](https://github.com/AzaharPlus/shadPS4Plus).
- [awake-devel / pkg-to-anyps5](https://github.com/awake-devel/pkg-to-anyps5/commit/2e9b12267840f9777f8d825335c4b4938160d9c4) —
  pinned PS5 extraction source; its upstream credits identify
  [iStark / PS5PCEM](https://github.com/iStark/PS5PCEM) and
  [SvenGDK / LibProsperoPKG](https://github.com/SvenGDK/LibProsperoPKG) as
  sources of package-format and Kraken decoder work.
  [Crypto++](https://github.com/weidai11/cryptopp) and
  [fmt](https://github.com/fmtlib/fmt) are credited in the Android extractor.
  See the [pinned build script](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/30901bc80ecea11591d4dc1172c044a2798cd525/scripts/android/build-ps5-extractor.sh)
  for the exact source revisions and integration steps.

### Graphics, drivers and third-party libraries

- [FEX-Emu / FEXCore](https://github.com/FEX-Emu/FEX) — x86-64 to ARM64
  dynamic translation. Android-specific patches are maintained in the fork.
- [Mesa / Freedreno / Turnip](https://docs.mesa3d.org/drivers/freedreno.html) —
  open-source Vulkan driver for Adreno GPUs, and
  [bylaws / libadrenotools](https://github.com/bylaws/libadrenotools) —
  loading custom drivers on Android.
- Driver package maintainers:
  [whitebelyash / AdrenoToolsDrivers](https://github.com/whitebelyash/AdrenoToolsDrivers)
  and [freedreno_turnip-CI](https://github.com/whitebelyash/freedreno_turnip-CI)
  (including the bundled Mainline Turnip V32);
  [StevenMXZ / Adreno-Tools-Drivers](https://github.com/StevenMXZ/Adreno-Tools-Drivers)
  (including the historically bundled Gen8 V38 Patched);
  [K11MCH1 / AdrenoToolsDrivers](https://github.com/K11MCH1/AdrenoToolsDrivers)
  and [MrPurple666 / purple-turnip](https://github.com/MrPurple666/purple-turnip).
  Driver-package authors and Mesa contributors retain credit for their work.
- [AMD FidelityFX FSR 1 / RCAS](https://github.com/GPUOpen-Effects/FidelityFX-FSR) —
  Advanced Micro Devices, Inc. (MIT);
  [Qualcomm Snapdragon Game Super Resolution](https://github.com/quic/snapdragon-gsr) —
  Qualcomm Innovation Center, Inc. (BSD-3-Clause);
  [SMAA](https://github.com/iryoku/smaa) — Jorge Jimenez, Jose I. Echevarria,
  Belen Masia, Fernando Navarro and Diego Gutierrez (MIT).
  Their notices are preserved in the development branch's
  [LICENSES directory](https://github.com/erickmendes22/KytyPS5Plus-Android/tree/30901bc80ecea11591d4dc1172c044a2798cd525/LICENSES).
- [SDL3](https://github.com/libsdl-org/SDL) — platform, input and audio;
  [Khronos Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers),
  [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) and
  [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) —
  graphics API and shader infrastructure;
  [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator)
  — Vulkan allocation;
  [LunarG GFXReconstruct](https://github.com/LunarG/gfxreconstruct) —
  diagnostic GPU capture and replay tooling.
- [FFmpeg](https://ffmpeg.org/) and
  [KytyPS5/ext-ffmpeg-core](https://github.com/KytyPS5/ext-ffmpeg-core) —
  multimedia; [LibAtrac9](https://github.com/shadps4-emu/ext-LibAtrac9)
  (shadPS4 integration) — ATRAC9 decoding;
  [Xiph Opus](https://github.com/xiph/opus) — audio.
- Other build dependencies and their contributors:
  [magic_enum](https://github.com/Neargye/magic_enum),
  [xxHash](https://github.com/Cyan4973/xxHash),
  [fmt](https://github.com/fmtlib/fmt),
  [Tracy](https://github.com/wolfpld/tracy),
  [spdlog](https://github.com/gabime/spdlog),
  [nlohmann/json](https://github.com/nlohmann/json),
  [Dear ImGui](https://github.com/ocornut/imgui),
  [Xbyak](https://github.com/herumi/xbyak),
  [Zydis](https://github.com/zyantific/zydis),
  [Zstandard](https://github.com/facebook/zstd) and
  [ZArchive](https://github.com/Exzap/ZArchive).
  See [.gitmodules](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/30901bc80ecea11591d4dc1172c044a2798cd525/.gitmodules)
  and [third-party build configuration](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/30901bc80ecea11591d4dc1172c044a2798cd525/3rdparty/CMakeLists.txt)
  for the actual source dependencies.

The commit history, original copyright notices and third-party licenses remain
the authoritative record of authorship. Attribution here does not change any
component's license, claim endorsement or replace its license obligations.

No game files, keys or Sony system software are included. This project is not
affiliated with Sony Interactive Entertainment or PlayStation.

## License

[GNU General Public License version 2](LICENSE) (`GPL-2.0-only`). Kyty's original
MIT notice is preserved in [LICENSES/Kyty-MIT.txt](LICENSES/Kyty-MIT.txt).
Third-party components retain their respective licenses.
