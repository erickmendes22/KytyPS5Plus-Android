# PPSA01341 01.007.000 — #774 spawn/spatial audit (offline)

Base a60de645a5af66b467e2fd8fbdcc4f8adea3ec3c. No production fix and no new APK.

## Measured evidence
Six distinct ZIPs passed CRC. Reinterpret SRT[175:199] from CS fb18d110fab8234e as float32, solve intersection of four lateral frustum planes (1:5) in least squares, rank 3, residual < 0.001. 147 accepted records, maximum residual 0.00003418. VS 868546d85ce5090a source 0x20f97e720, 160 bytes, slot 1, complete GPU dirty capture, translation indices 3/7/11 and 15/19/23.

| ZIP suffix | Camera records | Final frame | Final camera Y | Transform frame | Current Y | Previous Y |
|---|---:|---:|---:|---:|---:|---:|
| 20261128-104236(2) | 15 | 691 | -513.319479 | 428 | -476.417236 | -471.319244 |
| 20261128-172408 | 16 | 770 | -513.320130 | 507 | -497.526001 | -492.428009 |
| 20261128-203109 | 15 | 738 | -513.320110 | 475 | -459.367615 | -455.128571 |
| 20261129-072819 | 16 | 664 | -513.320118 | 401 | -486.380615 | -482.141571 |
| 20261129-100125 | 32 | 712 | -513.317171 | 505 | -349.131256 | -344.892211 |
| 20261129-123451 | 53 | 570 | -513.289314 | 451 | -514.870972 | -514.870972 |

All six current and previous X/Z = -20. #774 f451/s13698 draw140 direct camera SRT[44:47] = (-20.754871, -500.249908, -20.604609). This is a replicated displacement of spatial operands; not a proof of missing collision or of expected world position. The prior f452 coverage replay (1,436,053/1,440,000 sky pixels) and vertex replay (85,280 vertices, 43 comparable draws) remain local certificates. No global elimination.

## Original program reference
eboot SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5, text file offset 0xfe50. Relative instruction addresses:
- MoveMapStep::_InitPlayerPos 0x795480; calls 0x2f1350 and 0x2f1390 at 0x7954b7 and 0x7954c4 read vectors at global pointer RVA 0x27bf378 +0xae0/+0xaf0. 0x7954e2 calls 0x329c10 with position vector.
- STEP_HitStabilizeWaitPostPost 0x796efa calls 0x379dc0; 0x796f1c checks null support, 0x796f53 references missing-floor warning, conditional logger. Support function may return null at +0x598, 0x359650, or final query. 0x796f08 calls SetFloorHitIns 0x324d20.
- BPCollisionMeshManager::CollisionMeshBodyCreate 0xd4597 checks bit 0x80 in mesh state, 0xd4605 references mesh-not-ready warning under additional conditions.
- character_fall_distance_check query 0x385886/0x3858ef.
Six recent archives and five historical Nov6 archives inspected do not capture actual returns of these routines. Static error messages are not dynamic evidence.

## No-build evidence acquisition
Original cp11_debug_print_play_regions registered 0x4052d5, checked 0x40271b; 0x40277b references HitIns with play region %d loaded, logger 0x8456f0 severity 0 category22 Collision. General category3 (0x8430be), Collision category22 (0x8433a3), logging_%s_%s generator 0x843cd5, Messages/Warnings/Errors table; filesystem_logMissingFiles registration 0x830fbf. Preserve existing PackageCmdLineArgs.txt; optional append:
```
+cp11_debug_print_play_regions=true
+logging_Messages_Collision=true
+logging_Errors_Collision=true
+logging_Errors_General=true
+filesystem_logMissingFiles=true
```
Runtime parsing and console forwarding are not validated. Missing messages cannot prove absent operation. No gameplay or visual overrides.

## Active V4 local contract
Position producer -> original spawn/support query -> observed transform, same state, object, map, position and version. Capture initial vectors and query return plus branch and mesh readiness. Invalid initial position: follow transition producer. Valid initial position + null support: follow readiness/query. Valid support + later descent: follow association/integrator. Neither position correctness nor query result is demonstrated yet; no attribution to FEX, Havok, APR, or renderer. No new diagnostic APK by speculation.
