# DS hot counter: conservative GPU control, based on #817
Capture 20261201-152303, last seven complete windows: 155 flips/35.364s,
228.15 ms/flip, 29.40 ms/flip for dbdf1d552109bd9d's 4-byte branch read.
Guest code at PC 0x1c S_BUFFER_LOAD_DWORD, 0x28 S_CMP_LT_U32, 0x2c SCC0
branches to end. GPU instructions remain unchanged; no assumed value.
Actual 24-block, 8-source, 101-slot graph: all 59049 assignments to the
other ten ternary guards; following both gate edges gives the same ordered
SRT slots and source union as the true edge, containing the false result.
The shader also stores to an image and buffers, including an atomic.
Do not materialize an arbitrary inactive descriptor or claim a different
native image owner. Certificate requires exact graph, actual native scalar
load at PC 0x1c retained in the gate expression, and no control Phi/indirect
descriptor/address writes. Runtime trial only for serial exact DS indirect
dispatch, actual observed hot address and current authoritative buffer.
Clean-only walk refuses just that counter read (unknown branch, both edges);
other refused reads force the original path. No zero/stale counter. Require
descriptor and specialization equality with one of eight strict witnesses and
an installed matching permutation. Retain the deferred read range in the
overlap audit. Preflight mapped finite buffer ranges, no image/buffer aliases
or pending publication, existing clean writable buffer owner; exact current
native image owners, no metadata clears/depth/stencil/alias conversions.
The native shader and ordinary Vulkan ordering/barriers are unchanged. The
trial is never memoized. Refusal restores normal strict materialization;
bounded failure cooldown. KYTY_DS_DEFER_COUNTER=0 disables. Capture records
gate certification, admissions/refusals and reasons.
Host differential tests with actual captured graph: 177147 outcomes, 168
mutations, 128 admission combinations, range/refusal controls, GCC and
Clang ASan/UBSan passed. These do not establish Vulkan/runtime admission or
FPS. #818 grouped mixed-SRT copy repair preserved. The formatted repeating
copy producer 22e0328668b00aa3 still needs live inputs/format proof before
CPU substitution; do not claim its waits eliminated.

The trial marks the active resource-branch index and only the certified block 1 may refuse the live counter. The Android per-title switch Contador de dispatch na GPU controls KYTY_DS_DEFER_COUNTER (default on, independent of lead/mixed copies).
