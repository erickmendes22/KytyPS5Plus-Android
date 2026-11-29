# PPSA01341 01.007.000 — spawn/query audit R2 (offline)

Parent documentation dd34ebc74b7dada8c5ebca87e430fdf6ad6a37ff; tested APK remains a60de645a5af66b467e2fd8fbdcc4f8adea3ec3c. Eboot SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. Relative text RVA; text file offset 0xfe50, relevant RO RVA +0xfa80. Static analysis, no new APK or game-state proof.

## Spawn producer and apply boundary

0x795350 initializes the position vector from RVA 0x24f4e80: little-endian float32 (5,3,-20,1); second vector zero. Four paths replace or retain the initialized vector: calls 0x2ed940, 0x3ec500, 0x2f1650, 0x3ec1b0 at 0x795395/3df/3ff/43b. Stores at 0x795449/452 call 0x2f1330/1370 (transition global pointer RVA 0x27bf378 +0xae0/+0xaf0). The literal is a default, not a reference spawn for Outpost Passage. No proof which path executed.

_InitPlayerPos at 0x795480 reads the two vectors. 0x7954e2 calls 0x329c10, which is a logger (NOT the position setter): exact format RVA 0x2465fd6 PLAYER WARP: %s: (%f,%f,%f) -> (%f,%f,%f). It checks cp11_debug_playerLogWarpEvents (registered via 0x341ee7/341f60; bool storage via RVA 0x27c76d0) and player virtual condition +0x120. At 0x329cfa it calls logger 0x8456f0, severity 0, category 3 General. At callsite 0x7954d5 the label is MoveMapStep::_InitPlayerPos. The actual apply call is 0x7954ed -> 0x329d20 -> 0x384ff0. The logger runs before the apply call and reports old position and requested destination, not proof of successful apply.

## Support selection

0x379dc0 reads +0x598, calls 0x359650; a null at either stage returns zero. 0x359650 performs the prior spatial query and obtains a record. 0x156640 obtains its identifier; 0x379e05 extracts its third byte. 0x379e0d selects the BP static-collision route (cp11_physics_enableBPStaticCollision) or legacy route. 0x379e2f calls 0xd5950 with region byte, 128-bit record mask (+0x54), and flag 1. 0x379e6d calls alternative 0x401fd0. Thus 0x379dc0 is not simply a raycast.

0xd5950 acquires manager lock, scans indexed records and skips null record, negative signed status +0x20, unequal bit5 of +0xd8, null associated object, set bit0 at associated mesh state +0x19b, or mismatched signed region +0x22. At 0xd5a5f/64/68/6d it performs VPAND, VPXOR, VPTEST, JE skip. Accept mask iff ((query_mask & record_mask) XOR reference_mask) != 0 over 128 bits, reference RVA 0x27b1df4. Actual reference contents and input record bytes remain unavailable. No claim of FEX instruction failure. BPCollisionMeshManager warning at 0xd4605 passes severity 2/category 22 Collision.

## APR comparison

Android a60de64 src/libs/libAmpr.cpp ResolveOnePath assigns sequential file IDs, as JonJon1992/KytyPS5-Demon 3248e372 and Jetsku/KytyPS5 dd9f9901dbafc5419a8f8e98b8bda0eb80492b2c do. Known path-hash ID collision mechanism is not present in this implementation; no global claim of I/O correctness. Both Android and the Demon fork return OK with a short byte count for EOF/short read. Jetsku has additional WaitForAmmDestination and optional PrepareHostOverwrite before guest copy; Android has IsValidGuestRange and AprReadRange::Resolve instead. No matching failing file read in captures, so no production port on this basis. Prior logs cannot establish a read/mapping race.

## Acquisition status and next observation

11 ZIPs inspected (six recent and five Nov 6): no exact PLAYER WARP, HitIns region load, missing-floor or not-ready mesh event in the current session.log; recent HLE ring holds 1024 records and no captured APR/KernelRead/KernelOpen. Missing events are not proof of success or that these operations never occurred. No map collision asset obtained by library search. Existing guest printf HLE forwards through LOGF_COLOR; the game's conditional logger's final emission/Android routing still needs runtime confirmation.

Append only +cp11_debug_playerLogWarpEvents=true and +logging_Messages_General=true to prior diagnostic config, keeping original Nexus route and collision/missing-file logging. No culling, physics, spawn-position or executable changes. Use build 774 as is. Local parser tested on four synthetic controls and all 11 existing ZIPs: INCOMPLETE_NO_SPAWN_TARGET. This observation is necessary but may not be sufficient; no guarantee messages are delivered.

V4 active boundary: actual initial position target vs applied position/support query in same spawn. If bad target, follow the selected producer path; if valid target and missing support, follow the region/mask/readiness branch; if valid support then later fall, follow association/integrator. A missing message cannot distinguish these cases. Actual CPU values and expected position for that state are missing; no fix, new cause elimination or new diagnostic APK. Do not force a position or disable collisions.
