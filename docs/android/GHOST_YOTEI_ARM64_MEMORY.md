# Ghost of Yotei PPSA26344 02.002.000: ARM64 memory bring-up
Base e54333543cd6aa154bef792a349d8960421a752a. Independent branch.
Two Vulkan drivers reproduce ENOMEM:
- KernelBatchMap2, index 0 of 800: guest 0x9000000000, folded host 0x1000000000, physical 0x335200000, 0x20000 bytes.
- KernelBatchMap, index 0 of 3: guest 0x8000000000, folded host 0, physical 0x124c00000, 0x200000 bytes.
- AMPR submission follows; asynchronous native CommandEngine faults at null.
AMD64 executable return PCs match both HLE calls (0x9015a8bac and 0x90111905d), followed by APR call (0x9000f2bf4). The executable is not modified or included.
PC can use high guest VAs natively. Android must preserve low guest VAs and select separate high backing. Existing FEX and APR shift mechanism supports this. Yotei policy checks free host and guest ledgers, plans the initial batch, excludes new low mappings, and never moves the active shift. The bank is VA, not physical RAM. APR rejects null or unpublished upper destinations.
References: https://github.com/KytyPS5/KytyPS5 ; https://github.com/Erlou93/KytyPS5-Erlou ; https://github.com/Ben-Dash/KytyPS5_Ghost_Of_Yotei_Variants (yotei-bringup).
AddressFoldTests covers the witnessed addresses, low identity, no-space rejection and APR backing. Device validation is still required.

## ba16197 device result (2026-11-30)
The bank selected shift 0x3000000000, span 0x1040000000. Previous batch-map failure and AMPR crash were not present in the new session. Audio initializes; 33 compute shaders registered. Next explicit abort: shader 0xeb13469f5d56dd21 (compute, MODE=0xc0, 20 FP64-related instructions). Three ConvertF64S32, one each FPRecip64/FPMul64/FPFma64/ConvertF32F64, remaining bitcasts. Native PC paths require Float64; the Android path uses the existing integer bit representation, exact signed widening and a fused two-limb multiply-add. Host CI evaluates the actual integer emitter helpers against std::fma, signed and unsigned conversions, including edge cases. No gameplay validation yet. Previous signature certificate gate and package identity preserved.
