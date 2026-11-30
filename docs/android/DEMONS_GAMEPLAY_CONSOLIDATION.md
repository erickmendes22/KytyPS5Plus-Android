# PPSA01341 gameplay consolidation after #774 recovery

User confirmed the recovered tutorial save renders the scenario on the same APK. Do not change render/coherency semantics to explain the former black scene. The original writer that created (20,10,-20,0) is not established.

Local verification: reopened actual #774 ZIP (a60de64); six recent launches all matrix=8. #774 989 members, 288875442 bytes uncompressed, ds-lighting-capture 145194506 bytes. Last GPU memory sample 4289 MiB live VMA, 4777 MiB blocks, 1507 MiB available host, 1047 MiB buffers, 912 MiB GPU-written images. The user clarified the NX809J CPU 105 C reading is a permanently incorrect sensor; do not infer throttling from it.

Consolidated changes:
- old persisted matrix selection no longer activates capture; fresh explicit opt-in remains possible. Normal frame trace, targeted probe and color probe are off, shader dump cannot be activated by folder name. No renderer correctness flag removed. Existing diagnostics remain opt-in.
- upload staging 64 MiB instead of 128 MiB; SynchronizeBuffer already caps its window at 32 MiB and half the ring. Same max window, smaller fixed allocation; throughput needs gameplay measurement. Do not lower the 4.5 GiB GPU budget blindly.
- existing sampled PM4/submit/descriptor/GC counters emit DS_PERF once/sec; no GPU readbacks or CPU signal sampler.
- prelaunch exact recovery of the demonstrated bad tutorial profile, SHA-256-verified original EBOOT and MSB; checksum-valid save version 7, map UID, unique contiguous typed fields and exact bad four words. Uses real MSB position, backs up original atomically and verifies backup, rechecks live file bytes before atomic replacement. Unknown variants, corrupt files, valid saves, other maps and other positions are untouched. This is prevention of repeated bad-save loads, not proof of first-ever spawn fix. No user save or game binary committed.
- HUD battery TEMP change retained.

Executed Kotlin/JVM local recovery tests on the real original and validated recovered saves: byte-exact result, 23 differing bytes, seven negative controls, atomic backup and idempotent second launch. Synthetic tests added to Android unit suite. No on-device performance result yet; new APK requires capture-free gameplay and ordinary profile creation validation. No additional causal elimination claimed.
