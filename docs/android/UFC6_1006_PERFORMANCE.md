# UFC 6 #1006: measured bottleneck and integration
Source: diagnostics 20261206-105829 (#1005 391a796) and 20261206-115015 (#1006 225ad4a). Compare one-second windows with at least 4 flips and at least 4000 work items per flip.
| Metric | #1005 | #1006 |
| --- | ---: | ---: |
| Windows | 70 | 97 |
| Time (s) | 70.32 | 97.55 |
| Flips | 893 | 1191 |
| FPS | 12.70 | 12.21 |
| Work/flip | 4920.9 | 4946.7 |
| PM4 thread CPU ms/flip | 49.09 | 51.18 |
| Timeline ms/flip | 2.71 | 3.48 |
The 21 high-load 5-second windows in #1006 contain 1244 flips. Sampled extrapolated stages include SRT walk 12.18 ms/flip and coherent read 7.25 ms/flip; these are not guaranteed savings. 1,059,674 generic SRT call counters and zero compiled calls. GPU occupancy not measured. 0x27 indexed draw and 0x76 shader-register handlers dominate elapsed samples, which are not exclusive CPU attribution.

The UFC exact serial reader was enabled but ResourceMaterialization only built arithmetic programs for DS. Prepare existing arithmetic programs for UFC when both UFC performance and exact reader are enabled; retain Control mode and existing runtime clean-reader/active-mask/eligibility checks. No relaxed coherence, new speculation, or skipped shaders. Single-word SGPR writes now use direct assignments instead of general memmove/fill, with identical marker/max-count behavior; no claim about the fraction of 0x76 packets that are unit writes.

Output confirmed at 1280x720, HD guest output policy enabled; actual guest internal render target dimensions not present in the capture. Restore per-game 720p/1080p output and explicit host scale, with UFC default remaining native (not inherited from global scale). DS retains guest resolution selection. Explicit scaling requires gameplay validation and is not part of the native-resolution performance comparison.

Local focused tests on the changed helpers: 343 policy cases and 63192 SGPR equivalence plus 12464 overlap cases, passed GCC and Clang; 180 Kotlin policy cases. Full native/Android tests remain CI checks. Compare next device run at native scale and same scene/work filter. Inspect compiled SRT counters, PM4 CPU and total frame time; if compiled counter remains zero inspect plan eligibility rather than claiming gain. No gameplay gain or fix proven yet.

Integrate with 1a76d2a (DS exact-read changes) and ff68d47 (Astro shader host-plan lifetime correction) without modifying the signing workflow.
