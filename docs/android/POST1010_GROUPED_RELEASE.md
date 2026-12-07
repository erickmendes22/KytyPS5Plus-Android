# Consolidated launcher and renderer release


## Consolidation after #1015 / Astro completion #1016

Inputs: DS 191907 and 193021, UFC 193600, 194739 and 200944, Astro 204103 and 204522. The DS combinations did not demonstrate a net improvement over #1010. The UFC lazy evaluator/allocation combination reduced work-normalized PM4 CPU by about 2.9% and showed a small FPS improvement; 0x63/cold memo pair regressed, so remove those branches. Restore rejected native files byte-for-byte to #1010; retain lazy evaluator and diagnostic allocation changes solely for UFC, with eager strict evaluation for dispatch-count updates so the runtime snapshot matches the original. User explicitly requested idle threshold 64 fixed. No DS post-1010 opt-in remains; no new performance claim for DS.

Launcher: four deterministic DS groups (shadows; reflections plus static water; details plus particles; corrected camera), four UFC groups (crowd including preparation; referee and sidelines; low shadow resolution; LOD). Legacy selections migrate to their corresponding group, old water removal becomes static water, shadow group no longer implicitly changes SSR iterations. Preserve original camera bytes, resolution selection, GI, fog and driver options. No rejected volume shader skip, light patch, animation-only crowd cut or retired emulation setting in the launcher. Original native patch signatures and combined version validation retained.

Astro: retain c1c7c7f demanded graphics completion, patch identity, and current-launch-only exit trace filter. Do not claim that the screenshot discrepancy is fully solved without matched gameplay evidence; cache/mesh preserved. No new V4 branch or visual cause eliminated. Active V4 contract unchanged; missing same-operation producer/consumer witness prevents a new elimination, not a reason to invent one. Consolidation is based on measured prior comparison and explicit UI policy, with device validation pending.

Validation targets: focused host native policy tests, Android group migration and all 16 UFC combinations, reversible DS config groups, original camera fixture, fixed env and old crash trace filtering. No workflow edits, no force push, no signing changes. Record actual CI and delivered revision separately after completion.
