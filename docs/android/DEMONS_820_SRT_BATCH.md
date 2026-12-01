# #819 evidence -> structural SRT validation and counter ownership repair

Last six complete DS_COST windows: 126 flips/30.589 s, 242.77 ms/flip;
PM4 CPU 174.94 ms/flip; SRT walk 42.14, coherent 42.35, download 51.00,
op16 29.60. Sampled extrapolation 596636 clean-page proofs, 52002 wide
memo attempts, 164852 generic evaluations and 343306 wide copied words/flip.
These scopes overlap. No additive or guaranteed savings.
The log confirms the exact counter certificate and all attempted refusals
at image_owner, after reaching a strict witness; it does not identify
which condition of the old image proof failed. The consumer ISA contains
four image loads, one image store, one buffer atomic and a buffer store.
The producer 1cb7de463e98c8d1 is 96 bytes: load previous counter, reset it,
store previous value at base+4 and into the separate 32-byte output at
+16, then fields +20/+24=1, +28=0. It depends on a prior GPU-produced
counter; do not substitute a CPU guess.
The new image proof uses the same exact_format selection as ResolveTexture.
An unambiguous current SameBacking sampled owner does not require that
every padded overlapping image be absent. No BC conversion, alternative
exact owner, stencil association, requested metadata clear, dirty owner
or rebind permitted. Read-only depth with PC parity and a true depth view
can retain cached HTile/stencil metadata; no sampled HTile clear in this
mode. Storage retains a single current GPU-owned, storage-capable image.
All previous buffer, descriptor, strict witness, alias, mapping and gate
checks remain. Detailed refusal category and image index/address/format.
This is a more faithful sufficient condition, not a proven device admission.
After a refused trial, exponential backoff (2..256 eligible calls); success
resets. Restrict mixed GPU snapshots to two VS that actually admitted in
#819, not the repeatedly refused PS. Prior settings and graphical patches
unchanged; compare with learned producer lead OFF to remove its known noise.

Batch exact replay: compile only complete successful mapped/read pairs,
8+ fragments with >=2x group reduction, preserve order, group consecutive
reads in the same page regardless of kind/offset (no reorder). One
ownership+virtual mapping proof per union, one shared backing-map lock
for all groups, compare current bytes in place. No copy of gap bytes,
no cached guest content, no GPU synchronization or pointer retained.
Reject gaps with native ownership, missing mapping, dirty/pending backing,
changed map/ownership epochs, oversized/partial data; fallback to old
compiled or scalar validation. Mismatch rematerializes. Failed batch
admissions back off. Add pending-publication check to scalar clean replay.
KYTY_DS_SRT_BATCH_COMPARE=0 restores the old matcher.

Local GCC and Clang ASan/UBSan: 300000 synthetic replay outcomes
(equal/different/refused), 5438583 original read fragments -> 386341
group probes in the model (not device trace), retry schedule, 2048 image
policy combinations. Existing actual graph and mixed-copy tests retained.
No claim of FPS or real coverage before integrated CI and gameplay.

The independent Android toggle Validar SRT em lotes defaults on and exports its explicit environment setting. The stencil-association check matches the ordinary selector; unrelated padded stencil overlaps no longer block an exact read-only owner. The fast-regression job includes both new local policy tests, and the head commit requests the full native regression job as well.
