# PPSA01341 01.007.000 — real tutorial MSB / original spawn selector reference (R3)

APK #774 remains a60de645. No new APK. User supplied m08_00_00_00.msb.

## Real asset
77450 bytes; SHA256 31fb79a516fa0648dca13bf78b9765c2ba6c0f4ea0e8d8afc83f4fe4a2f263b0.
Little-endian 64-bit offset tables: MODEL_PARAM_ST 107, EVENT_PARAM_ST 43, POINT_PARAM_ST 49, PARTS_PARAM_ST 180, MAPSTUDIO_TREE_ST 158. Part types 0:85,1:28,5:27,8:18,10:11,2:10,4:1.
The sole player record c0000_0000 at file 0xc538 has entity data offset 0xc0, entity ID 0xffffffff, position (201.0,-1.100000023841858,-96.19999694824219), rotation (0,115.00000762939453,0), scale (1,1,1). Nearest legacy collision part origin h1020B0 approximately (204.455,-0.919,-97.741); origins do not establish triangle coverage or physics support.

## Executed reference
Native Linux x86_64, verified eboot SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5; text file offset 0xfe50. Mapped only original inspected function bodies 0x3ec1b0..0x3ec4fa and 0x3e5a60..0x3e5a9a and synthetic stack cookie. Runtime containers are synthetic; player record bytes real, entity pointer rebased. Output position w=1, rotation w=0. Twelve controls executed twice, identical output. Both packed and pointer-list layout: requested correct map, unspecified map, nonexistent entity with fallback, nonexistent map with only the real map loaded, correct map second in two-map list -> exact MSB position and rotation. Nonexistent map with two loaded maps -> first map synthetic position (13,7,42), not real spawn, as expected. No claim about actual Android list contents, FEX code generation, selected producer path or live map. 
The original 0x795350 has saved position/transition/lookup paths; 0x79543b calls 0x3ec1b0, 0x795449 and 0x795452 publish, 0x7954ed calls actual application. Map lookup reads map UID +0x228. Packed discriminator +0x254; packed count +0x2bc/base +0x928, pointer count +0x1a8/base +0x1b0. Fallback to first map was reproduced, not inferred as the Android cause.

## Dynamic linkage
APK #774 fb18 slot2 first two object transforms: f234 X/Z near zero, f258 X/Z approximately -20/-20 and Y about 6.4, f315 Y about 4.3, f317 Y 2.8, f320 Y -1.3, f327 Y -13.5, f340 Y -53.6, f355 Y -116, f426 Y -433, f450 Y -514.3. Separate f451 direct draw140 root transform (-20,-514.87097,-20). Object identity and coordinate convention relative to MSB are not certified. Horizontal displacement precedes the observed descent. 154 distinct nonzero part XYZ tuples searched as exact contiguous bytes in 227276844 captured binary bytes and JSON arrays (130495 arrays, 8830038 unsigned words), zero matches. No captured original CPU selector list or result. Absence of exact matches does not prove no map was loaded.

## Distinguish modern world resources
Executable strings name:
$/scripts/worlds/m08_00_00_00/m08_00_00_00.sgpr
$/scripts/worlds/m08_00_00_00/_cmn/m08_00_00_00_legacy_instances.cgpr
$/scripts/worlds/m08_00_00_00/m08_00_collision/_cmn/m08_00_part01_collision.cgpr
$/levels/m08_tutorial/_cmn/tutorial_1_og_collision.cgpr
These names do not certify which path was opened. The legacy MSB alone cannot establish the modern spawn locator or the transform into the render coordinates. The SGPR path is NOT a required acquisition: all three direct code references are unit-test command-line samples (see erratum below). CGPR references are a tutorial resource list, not proof of an actual open. Live selector inputs/outputs remain necessary. No asset name inferred solely from an executable string is a mandatory prerequisite. Do not inject StartupScript, coordinates, save edits, gravity changes, or render hacks.

## V4
Reference operation closed only on the real asset plus synthetic containers. Active contract is original producer/selected map and entity/position -> applied transform on same live object. No global causal branch eliminated, no proven functional correction. No new APK authorized merely for speculation.

## #774 — correção da referência SGPR (R3 errata)

O usuário verificou que `m08_00_00_00.sgpr` não existe na pasta do jogo. Reinspeção do EBOOT: as três referências RIP-relative, em RVAs 0xb4148b, 0xb41a43 e 0xb41b0a, estão na rotina `unittests_core_commandLine_command`, identificada por `UnitTests_CommandLine.cpp` e pelas asserções `UnitTest Failed: %s` e `cmdString == ...`. São exemplos de parsing de argumentos, não prova de dependência do jogo comercial. Remover a solicitação desse arquivo como pré-condição. As referências CGPR em 0x144be27/0x144bebb pertencem a uma lista de recursos do tutorial (strings vizinhas: tutorial, m08_01, m08_02, m08_everywhere); ainda não há confirmação de abertura/uso runtime. Busca por nomes SGPR/CGPR/MSB e StartupScript nos membros .txt/.log/.jsonl de 16 ZIPs locais retornou zero linhas; isto não prova ausência de operações. A identidade mapa/objeto e o resultado real do produtor de spawn permanecem em aberto. Manter o MSB real e replay de 12 controles como referência local; não tornar a aquisição de nomes de arquivos de strings estáticas um bloqueio. Nenhuma correção funcional nova e nenhuma build.

