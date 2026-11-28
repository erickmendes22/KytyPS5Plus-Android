# Build 770 — real diagnostic and direct-light offline replay (28/11/2026)

## Acquisition

ZIP `20261128-172408`, SHA256 e70be373c62d204a59dc3a612426ee5b4ed4f29ffc083683c5780f99754357de; 34,894,672 bytes, 985 members, CRC clean; 73/73 manifest payloads size/hash checked. Core 7a5e9ac.

| Consumer frame/submit | Probe | z | Producer frame/submit/tick | Source |
|---|---:|---:|---|---|
|343/9670|11418|117|299/8147/18182|0x3a8473800|
|478/14176|3997|161|446/13224/40973|0x3d9473800|
|603/17909|3997|4|446/13224/40973|0x3d9473800|

Fixed position [-16,-512,-16,16]; same 512 raw dwords SHA256 b1ca24a3f1866beb850bb37879533fa81fd3a7ead2021e382a21ba455fd292ca on input/output/backing/consumer. Source row 2279, offset 0x473800, payload size 24,299,520 bytes. Scatter totals 62,375 rows without discrepancies, as before. 210 file reads / 84,136,397 bytes scanned, zero content/address candidates. HLE copy history zero eligible calls. Exact fault query no candidates; newest event IDs 5352 and 15284, oldest 1, no truncation. Source origin still unresolved: existing passive watches only record pages actually watched before writes, and libc HLE does not cover every guest write. No new root cause eliminated by runtime capture.

## New offline direct-light check

Join original V4 trace to legacy relight metadata by exact frame, submit, launch, raw buffer/image/sampler descriptors, probe ID and position. Verify mask writer shader acce347eef557bd2, same frame/submit, captured output prefix exact to consumed mask (only valid rows), same light count 29 and all 29*96 writer light dwords equal the relight prefix. Target mask word0=31, word13=1, word15=5; active IDs 0..4. Word2=3072 belongs to an inactive group, not an admitted light. Fingerprint relight d69e3d40292a18fd7791453fee05c2c896d4791ccd067096ed878b5934efcba2; mask 8493fbd0f509d075dc53da947bb27b3c2b2c29bc8810f30d165121c737ea393d.

Independent formula from original disassembly: octahedral 16x16 directions, packed octahedral hit normals, FP16 depth and probe-world hit position. For type3 point lights, distance, radius, quadratic falloff, denominator, light RGB and clamped cosine / pi. For type2 light4, hit transformed by three SRT matrix rows (inferred flattened SRT[136:148] binding), light box transform, per-axis fade, clamped cosine / pi. Raw observed output is used only in comparison. Textured IDs1–3 cannot affect the 109 colored rays because their pre-cookie terms are zero. This is a narrow conditional formula reference, not a complete ISA replay or independent proof of the SRT producer.

| Capture | Frame | Probe | Direct RGB matched | Direction fields matched |
|---|---:|---:|---:|---:|
|#767|524|4893|327/327|768/768|
|#767|548|4893|327/327|768/768|
|#768|474|5981|327/327|768/768|
|#769|746|5533|327/327|768/768|
|#770|603|3997|327/327|768/768|

Total direct 1,635/1,635 (max error 1.23385796e-10), direction 3,840/3,840 (max error 9.08998515e-8); tolerance 2e-7. Each direct colored contribution count per light [0,0,0,0,4], lit rays148,149,150,166. Native positive direct black-albedo rays 61 in first four and 69 in #770. No independent cookie oracle for those rays; do not extrapolate. Negative controls on actual #770 data detect changed observed direct value; reject mismatched descriptors, altered producer mask, position, light bytes and raw ray row. The f343/f478/f603 RGB half payload hash b5d235a1cf2ea00d9965b655857c867d604522a35bf45ad1fe211f1a86b1c537 is identical (768/768 across all three, 8 nonzero rays). No healthy reference established by phase flag.

## Decision

New local conditional match: direct lighting of colored rays as explained by captured inputs. No new root-cause closure, no proof of invalid ray content. Previous local closures remain valid. Passive CPU-source acquisition remains incomplete; the fixed probe's output is invariant through the phase labels and is not itself a demonstrated counterexample for the visible scene transition. Need symptom-linked same-surface control or a validated acquisition that actually sees the missing original producer. Do not force gain, alter baked rows, or implement unvalidated page watching. This update is host-only; no new APK or native fix represented as delivered.
