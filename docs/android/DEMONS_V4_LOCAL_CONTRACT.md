# V4 — contraexemplo local e recuperação mensurável (27/11/2026)

> **Diretriz vigente — confirmação explícita do usuário, 27/11/2026:** P8/P(8) foi descartado como modelo de investigação. O único método operacional é V4, por contratos causais locais. Não há obrigação de decidir uma divisão global nem reportar seu intervalo ou status. A documentação histórica abaixo conserva evidências e decisões anteriores, mas seus roteiros, prioridades e estados globais antigos não são instruções vigentes. Os identificadores P8_USE são apenas marcadores técnicos de captura.

## #773 / 9b97e01 — captura do despacho e controle de emissão

Replay local dos dois comprimentos em 558 lanes. Nas 518 lanes sem projeção, o zero veio do DWORD guest em `s[24:25]+0x1f9c`. No controle f410/s12118, 20 lanes emitiram e o contador passou de 34 a 54. O diário de f506 fecha a aresta argumento → cobertura para três draws de material: zero instâncias antes e depois do fixup, zero amostras e hash inalterado. O writer registrado é f0c140 no tick 45826. Segue aberta a origem da entrada desse writer, sem snapshot da mesma versão, e a cobertura de um controle com contagem positiva. [Auditoria](DEMONS_APK_773_SPATIAL_AUDIT.md).

## Aquisição do produtor dos comprimentos

Os ZIPs da #771 e #772 não gravam os registradores de origem dos comprimentos. A aquisição compara, na mesma lane de fb18, os vetores subtraídos, as duas seleções de classe, os deltas, a soma e a raiz em 0x0888 e 0x08ac. O replay cobre FP32 normal e zero e marca outros operandos indisponíveis. MATCH segue o produtor dos vetores. DIVERGENCE identifica a primeira operação diferente para redução.

A auditoria ampliada reproduziu a escolha que zera os vetores da #772: projeção desativada em 216 lanes e clipping nas outras 40. As duas projeções foram admitidas nas oito lanes do controle da #771. A mesma aquisição segue o marcador de projeção, entradas de câmera e registros de objeto até o comprimento e a rejeição. [Replay e limites](DEMONS_APK_772_FB18_AUDIT.md).

## Estado após a captura da #772

O replay de fb18 e o SRT[111] deram MATCH local nas 256 lanes completas. A seleção de s3=0 já ocorre antes da transição. O próximo contrato é reproduzir os dois comprimentos espaciais zerados em 0x0888 e 0x08ac, ligados à mesma lane e versão. O controle f330 emite com os mesmos escalares SRT[98:112]. [Evidência e limites](DEMONS_APK_772_FB18_AUDIT.md).

## Aquisição V4 após #771 — seleção do limiar em fb18

O slot 111 é zero em todos os 316 registros arquivados, inclusive nos oito
despachos em que os dois contadores de saída sobem pelo número de lanes
admitidas. f330/s9695 fornece o controle de emissão, com 2→6 e seis
instâncias no draw seguinte. f570/s17182 rejeita as 20 lanes pelo fallback.
Esses frames têm seus próprios operandos. O contrato é comparar a mesma
lane, objeto e despacho ao replay da ISA guest 0x8b0–0x968 e verificar o
dword usado em 0x9b0. A captura usa os dois módulos já identificados,
registra as cinco comparações, os operandos e o resultado do seletor. O
backing é lido diretamente duas vezes para o ponteiro e para os 21 dwords
que incluem o slot 111. Backing com autoridade GPU ambígua fica indisponível.
A leitura de backing ocorre após materialização. Uma diferença ali requer
validar versão antes de concluir corrupção.

Se a seleção divergir com operandos iguais, reduzir ao primeiro predicado.
Se bater, seguir o produtor do operando que mudou. O comparador tem casos
finitos, NaNs, denormais e as 32 combinações booleanas. A build apenas
instrumenta o modo de evidência. A execução no dispositivo e o resultado
causal ainda estão pendentes.

## Estado anterior — auditoria de geometria após #771 (28/11/2026)

**Sem nova build diagnóstica, por decisão do usuário.** A auditoria offline ampliou o conjunto para 145 ZIPs distintos por SHA-256, 118 identificados como PPSA01341 no session.log, 1.596.643.543 bytes comprimidos, sem erro CRC. Este é o conjunto materializado e examinado; o restante do catálogo não é declarado esgotado.

### Contraexemplos e certificados locais novos
- Quatro relatórios f0c140 de 24/11 capturaram o endereço do descritor 1 em vez do descritor 2 real. Descartar integralmente os 168 pares desses relatórios: 126 divergentes e 42 coincidentes por acaso. Dos 140 relatórios, 136 têm endereço, tamanho e layout corretos (input 2816 DWORDs, output 21504, slots 2 e 3); 5.796/5.796 pares ativos conferem. A discrepância antiga era da instrumentação, não do renderer. O valor 5.838 é uma contagem indevida que retira só os 126 pares diferentes; usar 5.796.
- Comparações entre snapshots de produtor e consumidor: 3.816.496 DWORDs iguais de 3b7e54e11ee65120 para fb18d110fab8234e (candidato identificado por shader/endereço/frame/submit e ordem da captura); 199.936 DWORDs iguais de fb18 para f0c140 (71 pares de snapshots de 2816 DWORDs). Não são replay semântico integral, nem autoridade de versão GPU comprovada para toda a cadeia.
- Replay de dois módulos nativos de fb18 (737447ebe010052e e bc2046dc2a822ad8), 316 relatórios, 24 ZIPs. 163.968 comparações locais de predicados registrados com operandos disponíveis, 5.105 comparações do DWORD de slot3/stride12 na lane ativa, zero diferenças. 5.105 lanes ativas passaram o primeiro e o filtro do fator; 4.989 tomam fallback, SRT[111] = 0, razão = 1.0 e são rejeitadas; 116 seguem caminho dinâmico e atingem atomic. 287 dos 316 relatórios têm saída de 2816 DWORDs inteiramente zero. Em #771 f570/s17182, 20/20 lanes ativas seguem fallback zero, nenhum atomic, saída zero. O replay é condicionado ao SRT arquivado; não prova o valor da memória original nem que cada objeto rejeitado pertence ao cenário de mundo.
- Os módulos têm set0/binding53 de flattened SRT, access chain %3906 índice111, load %3908, select %3909 quando %3904 é verdadeiro, phi %3910, teste de positividade %3965/%3966, select %3973/%3974 com constante 1.0, razão %3979 e rejeição %3980. ISA guest 0x09b0 s_load_dword vcc_lo,s[42:43],0x94, 0x09bc v_mov v7, 0x0a08..0x0a14 rcp/select, 0x0a18 v_cmpx_nge_f32 e 0x0abc atomic. Logo o fallback com o zero observado explica a rejeição sem inverter o predicado, forçar atomic ou contagem.
- Na #771, as três chamadas indiretas de material 741/753/765 não geram amostras; os descritores de instância observados têm zero registros. Os produtores exatos dos argumentos desse ciclo não estão todos capturados. O f570 não é o f476, portanto não afirmar equivalência temporal. Vértices finitos das malhas diretas examinadas ocupam pequena região compatível com personagem; não identificam independentemente todas as malhas do cenário. Shader de skinning 102f0d4c553811c9 contém store XYZ; dispatch f476/s14382 escreve 31.632 bytes em 0x20d277400, range de posição anterior consumido por draw691 f476/s14368. Esse writer é posterior, não produtor comprovado do conteúdo do draw691. Preservar a hipótese de descarte intencional dos NaN; não forçar finitos.
- Revisão de código PC U59 dd9f9901dbafc5419a8f8e98b8bda0eb80492b2c vs Android c4f5aaf: sem contraexemplo causal nos comparadores de classe FP, MAD e reciprocal sqrt; diferenças de opções/denormal não demonstram a causa do caso.

**Contrato V4 ativo:** material de mundo ausente no G-buffer, seguir os argumentos de geometria indireta da mesma operação e determinar a autoridade da entrada SRT usada em fb18 (guest s[42:43]+0x94 vs flattened index111). O zero do snapshot não é prova de erro de materialização. A cadeia só avança para um fix se houver divergência entre valor guest com versão/identidade adequada e valor entregue ao shader, ou erro anterior verificável no produtor com as mesmas entradas. O resultado da auditoria não autoriza mudança de produção/patch visual; não reabrir luzes e transferências validadas sem nova evidência. Detalhes: [auditoria ampliada](DEMONS_APK_771_GEOMETRY_AUDIT.md).

## Estado anterior arquivado — #771 real / auditoria local (28/11/2026)

**Nenhuma causa de produção nova eliminada pela #771; nenhuma #772 diagnóstica autorizada.** O usuário determinou que, sem uma correção fundamentada, a sequência de builds cede lugar à investigação local com o acervo existente. O V4 continua vigente. O [relatório de auditoria](DEMONS_APK_771_LOCAL_AUDIT.md) distingue o que foi medido de hipóteses e conserva as provas locais anteriores.

- A aquisição ativa de origem funcionou: dois mapeamentos físicos, linha inicial e pré-escrita zeradas, mesma identidade física e 512/512 DWORDs idênticos entre backing/scatter/consumo. A primeira falha com contexto contém RIP 0x910004142 e VMOVNTDQ; o candidato RSI/RDI sem ajuste só coincide em 200/512 palavras, mas com +128 bytes de diferença de posição coincide em 480/480 palavras sobrepostas (349 não nulas). Isto é compatível com RSI avançado; não certifica as 32 palavras faltantes nem prova erro do produtor. Não repetir captura de relight para resolver esse falso indício.
- O inventário local processou 53 ZIPs efetivos (23–28/11), 890.113.035 bytes comprimidos e 26.829 membros, CRC sem erro; 823 entradas completas de manifesto verificadas por tamanho e SHA-256, duas entradas budget_exceeded. É uma auditoria substancial porém parcial da biblioteca, não a análise integral dos centenas de nomes listados.
- 43/43 registros bright usam PS b631777eb4aee68c, stencil 68 e 1.440.000 pixels com material não preto antes e depois; onset/dark usam outros PS e stencil 86. Não são controles equivalentes de superfície. Das 20 imagens finais reconstruídas, 18 mostram gameplay escuro, uma neblina e uma menu. O probe fixo tem a mesma linha de 512 DWORDs e os mesmos 768 campos RGB FP16 em 18/18 capturas (12 dark_phase=true e 6 false). Não discrimina a transição. Os certificados de aritmética permanecem condicionais, não provam que o cenário recebe os materiais corretos.
- 20/20 capturas completas: 28.800.000 pixels comparados, máscara RGB não preto do layer 0 do G-buffer exatamente igual a stencil 86 (zero diferenças). Em #771 f476, 580/1.440.000 pixels, Q0/Q8/Q33 com 5/532/562 pixels RGB não zero, respectivamente, e zero fora dessa máscara; só um pixel com luminância >=0,006 após Q33. O problema de cobertura/material é observável antes da iluminação; a causa de produção permanece aberta.
- O precedente NaN de #737 nunca demonstrou origem correta dos dados. Em 17 ZIPs com VS 868546d85ce5090a, malha de 2.624 vértices tem 2.624 POS0 XYZW NaN e buffer XYZ já NaN; em 16 deles, a malha de 2.636 tem 2.516 NaN e 120 finitos. #771 draws 237/264 (f475) e 661/691 (f476) confirmam a mesma situação. Os padrões repetidos podem ser descarte intencional; não substituir NaN nem declarar causa. Nenhum write sobreposto aos ranges exatos foi registrado no recorte cut_use dos 17 ZIPs. Isto não demonstra ausência de produtor no jogo. O replay de POS0 não certifica a produção de seus operandos.

**Contrato V4 local ativo:** primeiro explicar a falta de material de mundo, usando uma testemunha de gameplay real e a cadeia de produção de geometria/material disponível em arquivos anteriores. Manter identidade de draw, índices, versão de dados, superfície e pipeline. Reexaminar o produtor dos operandos de vértice e a produção/compactação de geometria indireta, sem reabrir aritmética já validada. Se NaNs forem descarte previsto, excluí-los do candidato causal e examinar as malhas de cenário e os draws não emitidos. Se houver divergência de produtor/consumidor com mesmas entradas, implementar a primeira correção mínima e validar localmente antes de APK. Sem divergência demonstrada, manter auditoria local e ampliar acervo; não gerar #772 por hipótese, não usar ganho artificial, não forçar stencil/depth, não inventar luzes. Os estados históricos a seguir permanecem preservados e não são instruções vigentes.

## Estado anterior arquivado — #770 real / #771 aquisição ativa

#770 não eliminou uma nova causa. Os 62.375 registros scatter foram revalidados, e os 512 dwords permaneceram iguais. HLE elegível zero, escrita passiva na linha zero, sem truncamento; 84.136.397 bytes de arquivo examinados sem candidato. O replay independente de cinco joins fechou condicionalmente 1.635 campos RGB diretos e 3.840 campos de direção, sem provar que a baixa radiância está errada. O probe fixo tem saída invariável através das fases; não é controle saudável. Preservar [resultado #770](DEMONS_APK_770_RESULTS.md).

#771 adquire o primeiro acesso de escrita desde o mapeamento real, com um watcher adicional do PageManager em uma página candidata por MiB, identidade física/aliases, bytes iniciais/pré-escrita, RIP/GPR/código e candidato RSI/RDI, cancelamento no ciclo de vida e comparação com a linha real no scatter. Sem alteração visual. [Contrato e decisão #771](DEMONS_APK_771_V4_ORIGIN_WATCH.md). Conforme pedido do usuário, se a #771 não identificar uma correção fundamentada, interromper novas sondas APK e auditar localmente todo o acervo acessível antes de qualquer #772. O resultado de gameplay ainda está pendente; nenhum corte previsto é contabilizado.

## #766 real / next APK — V4 relight sample binding and provenance (28/11/2026)

- Capture 20261128-093400 SHA256 c66dd8cd74b6db25af7fe47b31fb19a737217c89ec05fa7148b3ff569732d22d, ZIP CRC clean; all 75/75 raw manifest files SHA256 and length valid. Three actual schema2 traces frame363 submit10556 probe10586 z250, frame480 submit14300 probe7133 z233, frame595 submit17727 probe7133 z6. All exact position, 512/512 historical raw ray words (SHA256 b1ca24a3f1866beb850bb37879533fa81fd3a7ead2021e382a21ba455fd292ca); the fixed spatial witness selection now works.
- New local closures: 4,608/4,608 observed corner admissions agree with mask (1536/frame); 4,284/4,284 active integer extraction, float conversion and shared atlas/shadow layer match, no nonintegral active layers. Frame595 independently captured 856 unique packed words and all 1428/1428 active loads agree exactly. Other two packed snapshots rejected descriptor_range; cannot certify these reads independently. Legacy speculative nonintegral layers not reproduced in actual EXEC-active visits.
- Actual fingerprinted guest ISA d69e3d40292a18fd7791453fee05c2c896d4791ccd067096ed878b5934efcba2 replayed from actual captured operands, original MODE192. All 4284 corner slices <=7 ULP; 768 normalization slices <=2 ULP; all 768 material, 768 environment and 768 final RGBA arithmetic slices bit exact. Accumulator chain and normalization input 4284/4284 and 768/768 exact. All 3072 native FP16 fields exact RTZ. This is conditional local arithmetic closure, NOT independent sample or global visual correctness. Each dispatch 83/256 FP32 rays nonzero RGB but only 8/256 after store, max FP32 0.00014239573, max native approximately 0.0001423; 248/256 native zero. Atlas active samples max 0.00042009354. This is the measured incoming radiance; no artificial gain.
- The remaining indispensable edge is actual relight atlas/shadow sample versus exact texels. All six footprint exports fail 'descriptor' although live raw descriptors are present, invariant within each dispatch. Actual #766 captured resource ordinals 5 RGBA16F (native binding 4 element2; owner15457058816) and 6 D16 (element1; owner15315501056). The diagnostic used metadata.descriptor_index (category-local array element) to index ResourceSnapshot.images, contrary to actual binder in descriptors.cpp. Also used buffer native slot as snapshot ordinal and unfolded address. Fix ONLY the diagnostic: resolve unique read-only resource ordinal against same-ordinal raw descriptor, use actual native binding/slot separately, require exact version, verify folded buffer base and range. Actual all 1428 atlas/shadow coordinates in each dispatch are interior at their correct extent (256x256 atlas, 384x384 shadow). Old #766 same-version legacy atlas footprints at f595 belong to other probes; zero overlapping texels with active target, cannot substitute them.
- Next acquisition retains exact native 2x2 bytes for all active visits and deduplicated historical atlas writer records by physical tile. Real #766 has 594 unique atlas footprints spanning 565 tiles per dispatch; bounded at 1428 visits/site, up to three same-position traces. Host checks raw binding ordinal, native binding element, version and footprint tile census. If actual sample differs, reduce first proven sampling/descriptor divergence and fix production; if all match, follow the low radiance producer/coefficients using the recorded tile provenance, not repeat q8/q33 or relight arithmetic. Any missing historical writer is explicitly unknown, not invented. No game output change.
- New tests use exact real #766 descriptor arrays and repeated native array elements, buffer ordinal vs slot, wrong binding, duplicate/written resource, wrong version, and missing provenance. No new rendering correction claimed until sample reference is independently validated.


## Registros históricos e evidências preservadas

## #761 real / #762 — indirect radiance q33, same pixel pair (27/11/2026)

- ZIP 20261127-201555 SHA256 1cbb6841b8029b53a87da6c68387bc08a18e90f3f56e458931f3e0baac54accd, core 1cc3209, 39/39 manifest entries verified. Writer shader 1ce1a858f62b5a11 frame353 submit10796 P8_USE_10 serial256096, mask guest 0x20ae6ae70 native11573980101893681772 offset175728, 351424 bytes. Reader frame354 submit10815 P8_USE_94, identical entire mask SHA256 59f339261f58ecc705ddcb9b94e41479e3a05a6774959228be0af1b3c9328b1a, no changed words, same native owner.
- Independently execute original producer ISA SHA256 6c2e72dfd79a528d48633244ce9387fa460fe27430c01632bb2643d53cca9f0e, exact scalar and four BEFORE buffers, 255 original wave64 workgroups over 34x19x17 grid. 10982/10982 masks (87856/87856 dwords) and 10982/10982 summaries bit exact. No injection of observed output. Both cluster generation and publication locally MATCH; do not reopen without evidence. Reproducible host adapter v4_cluster_isa.py uses captured dimensions and output census.
- Same q8 tile13700 lanes48/56 pixels (800,550)/(800,551), stencil86, zero incoming HDR. Corrected reference matches original cluster indices23792/23793, sample addresses and conditional RGB (max1 ULP), BRDF 474/474 within1 ULP. Only light0 contributes ~6.6e-5/~8.1e-5. Lights1/2 outside radius and light3 category rejected. Relative control, not healthy. Native samples still conditional inputs.
- Q0 excludes tile13700; q33 P8_USE_120 includes it (workgroup12196), but its HDR contribution is not representable at either witness: identical half RGB before/after q33. q33 has its own 3D lookup, probe buffers and atlas/shadow; not the q8 clustered mask. Prior arithmetic/atlas sample findings on other frames do not certify these witnesses. Active contract: the q33 lookup/load/sample/accumulator chain, from exact same pixels, actual descriptors and versions, not new assumptions about direct light masks.
- #762 acquires 23 original guest PC sites including 3D lookup 0x5a4/0x600, records 0x618/0x708/0xb44, both dynamic 8-corner loops and actual image_store 0x1174. Original q8 pair is transferred to actual q33 queue tile by unique membership, not picked independently. Six pre-dispatch buffer inputs (18MiB bounded), scalar operands, exact per-site coordinates/descriptors/samplers, wave masks and native HDR two-pixel before/after. Post-dispatch footprint readback restricted to same read-only native image identity/version and non-aliasing outputs; records 3D texel bytes, interior screen/atlas/shadow 2x2, actual sampler metadata and atlas writer candidates. Unsupported cases explicitly INCOMPLETE. Original reference is conditional on actual sampled bytes; independent footprint/record comparison and arithmetic replay are separate. No visual fix claimed. Global P8 remains historical BLOCKED [0,16]; two newly closed local producer edges, no global cut.


[Detailed #762 contract](DEMONS_APK_762_V4_INDIRECT.md).


### Additional offline verification on the real #760 consumer

- Original guest ISA with the corrected SDWA sign semantics was stopped before actual buffer load PC 0xcf8; both captured lanes independently compute v47=39296 and the exact four consumed descriptor dwords. No observed index injected. The host replay now reports this checkpoint and rejects a mismatch before certifying the conditional shader. This host-only improvement does not require another native APK.
- Actual wave's 4 unique consumed indices: 39296=1, 39297=0xf, 54800=0, 54801=0. Independent native comparisons matched all 64 prefix loads/tile indices/coordinates, 64 stencil, 64 depth, 192 material loads, and 128 outer/inner mask loads. Slot2 authoritative backing remains byte-identical.
- End-to-end local comparator controls reused the real #760 consumer and injected clearly synthetic producer records only: MATCH_CONSUMED for equal output, CHANGED_CONSUMED for a mutation of dword 39297 (31 vs actual 15), reject missing/stale writer serial, wrong native binding and out-of-order ticks. These controls exercise the linkage and do NOT substitute for the actual #761 writer capture.
- Whole material population in this frame: 1805 admitted pixels; mean HDR luminance after q8 2.6575293e-5, after q33 2.6579838e-5, zero pixels >=0.006. q8 covers 464 of those, so neither witness nor queue is a complete lighting oracle. Cluster masks are shared by the lighting variants. P8 global remains open.


## #760 real / #761 — last clustered-light mask producer -> q8 (27/11/2026)

- ZIP 20261127-195446 SHA256 473cd86ccb0fdd085f464bb8d4efb551e39e5f777b75b592d4f61def4f237263; core b126d63; frame359 submit10707 P8_USE_86, tile13498 WG0, lanes44 (788,541) and52 (788,542), stencil86. All 66 manifest entries length and SHA256 verified. 16 q8 tiles, 464 admitted nonzero-material pixels, 0 incoming luminance, 395 nonzero afterward, zero >=0.006, max 0.00390217781. Relative control is not a healthy reference.
- Independent actual guest ISA replay, corrected SDWA sign semantics (16/16 lane/condition controls): 20/20 dynamic sample sites exact coordinates/descriptors/samplers; final RGB/accumulation <=6 ULP dark and <=2 control; all eight light terms within 6 ULP. All 6 entered BRDF slices (474 instructions) same-input <=1 ULP, all 222 live-in comparisons <=8 ULP. No arithmetic divergence, no q8 shader fix warranted. Light0 alone contributes, light1 and3 have zero attenuation, light2 category rejected. Native sample results remain conditional inputs. Local closure, no global P8 cut.
- Mask slot3 guest 0x20ae6d070, 351424 bytes / 87856 words, native 17297821438182927471 offset168048. Both witness cluster bases 39296, outer=1 inner=0xf, waves also read cluster54800 with inner=0. All observed mask words match retained native bytes. 34 bindings in full-frame P8 journal are read-only. Legacy DS_BUFFER_PRODUCER logs repeatedly identify direct shader 0x1ce1a858f62b5a11 writing this exact guest range (slot2), including preceding frames. Its slot3 summary 43928 bytes, 8:1 ratio. Legacy f481 producer/consumer payloads differ in 54/87856 words but lack a shared writer serial and are recorded at different points of the cycle; not a corruption proof. #760 full journal lacks writer because it is normally in preceding frame; producer guest binary not retained.
- #761 active bounded contract: acquire exact direct producer in both EvidenceFrame frames, all 4 pre-dispatch buffers and 2 post-dispatch written ranges, actual launch, scalar operands, guest binary. MarkUse makes guest code mandatory in exporter closure. Link last overlapping bound writer by serial/frame/submit/range to actual q8 slot3, compare exact consumed dwords independently of full-buffer changes. Capture state/ticks/native identity and transfer candidates; MATCH_CONSUMED closes only publication of observed words and leads to original producer ISA/input analysis; CHANGED_CONSUMED identifies exact boundary to investigate, not necessarily illegal write. INCOMPLETE rejects missing serial, mismatched/truncated payload, out-of-order tick/dispatch, missing code and unsupported layout. Never assume native producer output is correct guest assignment.
- Producer-specific cap 12MiB copies / 8 dispatches, individual 2MiB; existing raw critical caps still apply. No new GPU arithmetic/brightness changes. Retain schema4 q8 witness for precise indices; do not repeat BRDF investigation unless new evidence. Actual #761 device capture pending. P8 historically BLOCKED [0,16], no global cut.


[Detailed #761 contract](DEMONS_APK_761_V4_CLUSTER.md).


## 759 oracle correction — supersedes the provisional BRDF divergence (27/11/2026)

- Same ZIP 20261127-183012, SHA256 a32cfbdc07d0579642bc6894caa12f87f9b7c3bac97f5c4c620b1b300f4263c2; frame475 submit14104, tile16287 WG0, lanes31/39. Corrected offline reference: **MATCH_CONDITIONAL for both**, final RGB ULP [3,0,2] and [0,1,2], all 8 individual light terms <=3 ULP, ten sample addresses/descriptors/samplers per lane exact.
- The previous zero prediction for light1 was an oracle defect: original SDWA V_CNDMASK_B32 at PC 0x2e8 ignores selected source NEG in the independent executor. Actual encoded comparison (s69=2047, v2=2812) and negative v11 produced wrong negative sign rather than positive. Verified exact sign-bit XOR followed by ordinary CNDMASK on lanes 0/31/39/63, both condition outcomes. Guarded exact two sign-select encodings at PCs 0x2c0 and 0x2e8, using verified-unused scratch v100. No Android shader edit. The host comparator now runs semantic controls before replay.
- #760 native BRDF schema4 was built from b126d63 before this late counterproof. Its instrumentation is not a demonstrated rendering fix and is not necessary to retest #759's already matched arithmetic. The host-only correction applies to both schemas 3/4; no extra APK compilation for the host fix. The provisional BRDF claim below is historical, not current.
- Next active contract: provenance of light assignment / sample input (not the already matched accumulator). Actual q8 mask slot3 guest 8772865392, native 8932172584204275344, offset 167280, bytes 351424; all captured bindings to the exact range in this frame are read-only. The writer is not yet located; do not assume absence of light4 is a defect. The q8 witnesses visit only indices 0..3, while light4 is present in other cluster words and absent in these witnesses. q0 excludes their tile and q33 does not change their HDR. This is an upstream lead, not proof of missing intended light.
- Global P8 remains BLOCKED [0,16]; exact local match only, no inferred half cut or healthy reference. Prior findings retained in scope.


## #758 real / #759 paired V4 contract (27/11/2026)

- ZIP 20261127-163934, SHA256 8edd69c67c099d3e3c75189ba270c893b7ffc34b828178a86705360db56a2fec,
  revision 3a2da6e, frame451, submit13436, P8_USE_93, tile16694, WG17.
  Slot2 publication 86016 bytes identical to stable guest backing;
  24/24 admitted dynamic fields and four category decisions match in lane2.
  Prior mask, load and accumulation checks remain scoped to the captured wave.
- Real defect in witness selection: the largest packed material RGB is a lit
  control, not the dark target. Material population 4408; 8/4408 have HDR
  luminance >=0.006 before q8; 12/4408 after q8. Contrast is already present:
  lane0 (752,664) L before=0, after=0.00000402110815;
  lane2 (754,664) L before=0.0746182434, after=0.0749275818.
  Same stencil 86; 99.58715% of final control luminance is incoming.
  The q0-after snapshot and q8-before payload are byte-identical; tile16694
  is not in q0, only q8 and q33. The earlier HDR writer is not proved.
- Offline original ISA conditional replay of #758 lane2 checks ten dynamic
  image reads (all coords/descriptors/samplers match exactly), final RGB
  bitwise, accumulated RGB <=2 ULP, and four per-light RGB terms <=4 ULP.
  #757 selected pixel (882,669) also replays with <=2 ULP
  (use actual launch lane in the archive). Reference inputs are observed
  samples and verified wave reductions, not independently sampled textures.
  Dark lane0 replay checks the first five loads and reaches missing sample
  PC0x1e8. It cannot complete from #758. Mutation of 0x1e8 coordinate,
  missing sample, and altered light2 term distinguish candidate divergence
  from incomplete, without using observed output as reference.
- #759: same q8 dispatch/workgroup; choose two admitted material lanes of
  same stencil with dark incoming HDR and strongest contrasting control.
  Tested selector on real #758 yields exactly (752,664)/(754,664).
  No new dispatch, synthetic light, or global P8 certificate. Schema3 shares
  64-lane fixed/mask fields and stores separate term, sample and light-record
  tails (3,631,296 bytes). Both paths use the same original guest binary
  and native operand versions. Correct the subnormal half comparator to
  accept adjacent rounding while treating non-adjacent zero flush as
  ambiguous. Actual Android result pending.
- Next: paired local divergence -> isolate and correct that operation;
  conditional arithmetic MATCH -> trace exact differing sample source or
  upstream incoming HDR writer, not repeat accumulator/publication tests.
  The contrast thresholds are descriptive, not expected guest brightness.
  If no absolute lit control exists, the relative-control flag explicitly
  says so; do not call it a healthy reference. P8 global still historically
  BLOCKED [0,16], no fictitious global cut.

[Detailed contract](DEMONS_APK_759_V4_PAIR.md).

## #757 — resultado real / contrato ativo #758

- ZIP 20261127-161050, SHA256 c6cde2375d5082e261711c022880d328dac0f499c73b6ae955151f60232a5e0f. Frame 383, submit 11412, P8_USE_84, q8 WG287 lane42, pixel (882,669), stencil 0x56, tile 16710.
- MATCH local: 64/64 coordenadas, stencil, depth; 192/192 leituras de material; 320/320 operações de máscara; 9/9 acumulações; 576/576 operações HDR RGB compatíveis. Não elimina outras waves/filas ou amostragem independente. P8 global permanece historicamente BLOCKED [0,16], zero metades globais eliminadas.
- Replay condicional da ISA original, com valores de amostras observadas e reduções já comparadas: RGB a até 2 ULP float32, mesmo FP16. A luz 0 possui RGB 0.00828048; luz 1, raio ~1.35 contra distância ~1.467; luz 2, flag 0x21 contra bit de categoria 0x20. Essas explicações intermediárias são derivadas da referência, não captura nativa dos loads escalares. A soma baixa não demonstra defeito de iluminação intencional.
- **Único contrato ativo #758:** backing guest estável e autorizado -> slot 2 (224 registros de 384 bytes) -> loads escalares dinâmicos da luz e decisão AND/EXEC. Capturar a mesma fonte antes/depois da cópia e após dispatch, propriedade/geração/offset, e registros realmente consumidos (inclusive rejeitados). MATCH encaminha ao produtor dos valores; DIVERGENCE no campo consumido autoriza localizar/corrigir a publicação ou load; INCOMPLETE não certifica autoridade. Sem alteração artificial de luz.
- Ver [DEMONS_APK_758_V4_LIGHT_RECORDS.md](DEMONS_APK_758_V4_LIGHT_RECORDS.md). #758 preparada, resultado de aparelho ainda não existe.

## Decisão

O usuário autorizou expressamente substituir o método se não for possível
certificar o prefixo bilateral de P8. A captura #756 não permite isso:
743 ocorrências de predecessores não resolvidos, 1136 ocorrências de
bindings de buffer sem contrato de versão/acesso e nenhuma referência
independente de todos os roots relevantes. O commit histórico 838d12c8
é referência de rosto visível, não de iluminação saudável. Aumentar o
replay global não é uma estratégia de redução garantida.

**O modelo P8 foi descartado integralmente.** V4 não depende de uma divisão
ou classificação global; localizar a operação por suas dependências reais.
Não se exige certificar todos os ancestrais para corrigir uma violação
local reproduzível.
Preservar todos os certificados anteriores no seu escopo. AGENTS.md
continua obrigatório, inclusive entrega de APK quando a tarefa for de
implementação/compilação, não encerrar em progresso e não emitir build
sem objetivo verificável. A presente alteração é de método/host.

## Resultados reais, não controles sintéticos

ZIP 20261127-130905 (#756, f6d4030), frame427, submit12635, modo F.
SHA256 5939751db8dba1970af22ed1451f67df442f6f5ffde66e2fda4e24d6dee3b7cf.
Reprodução:
```
python3 docs/android/tools/p8_observable_split.py DIAGNOSTICS.zip /path/to/kyty_p8_guest_ref --draw 783
```
Runner independente: artifact p8-independent-guest-isa, run 46012579033.
Requer NumPy, LLVM gfx1010 e xxhash. O relatório verifica bytes, versões,
identidades, ordem, vínculo com o draw, listas de tiles e compositor.

* 41/41 capturas POS0: 83.190 invocações, 332.760 componentes com igualdade
  numérica (319.040 bitwise, 13.720 diferenças apenas no payload de NaN).
  Nenhuma divergência numérica nem draw unsupported. O erro do comparador
  no draw634 era exigir o mesmo offset nativo de dois descritores guest
  duplicados com 14.196 bytes completos e idênticos. Corrigido apenas no
  oráculo de computação; não é fix de renderer nem certificado de alias.
* 20 pares prepass/material têm mesmos índices e XYZW/clip bitwise.
  O material após draw783, v48781 ordem198797, tem 2825/1440000 palavras
  com RGB baixo de 24 bits não zero (proxy de material, não radiância).
  Os 1437175 pixels restantes coincidem EXATAMENTE com a máscara de
  alterações de depth do prepass do céu; zero discrepâncias de máscara.
  O céu e o cálculo POS0 comparado deixam de ser prioridade. Isso não
  comprova visibilidade esperada, nem elimina a origem dos inputs.
* Os consumidores q0/q8/q33 leem os mesmos bytes da v48781, com
  listas de tiles vinculadas aos respectivos dispatches observados.

| Checkpoint | Versão HDR | Pixels de material nos tiles | Média luminância sobre 2825 | >=0.006 |
|---|---:|---:|---:|---:|
| q0 | 9727 | 99 (3 tiles) | 0.0000147641 | 0 |
| q8 | 9743 | 2726 (69 tiles) | 0.0002150015 | 3 |
| q33 | 9791 | 2825 (72 tiles) | 0.0002150656 | 3 |
| entrada pós | 9821 | n/a | 0.0002218574 | 3 |

0.006 é apenas limiar descritivo de triagem, não valor guest esperado.
Em q8, o bit 64 do stencil original está ativo em todos os 2825 pixels
de material. A ISA faz image_load dmask:2 no PC 0x118 e AND 64 em 0x124;
isso descarta ausência desse bit nos bytes capturados, não a tradução
do load ou cobertura de invocação.

## Testemunha ativa e redução de escopo

A anterior (960,540 no flip) tem zero interseção espacial entre os 16
texels da cena amostrados e os pixels com material. Não explica o
escurecimento de uma superfície observada. Nova testemunha determinística
(799,553), palavra material 0xf4d1cfd0, tile 13899 (x99,y69), pixel local
(7,1), q8 workgroup0, q33 workgroup12139, ausente de q0. Stencil=86.
HDR observado nessa coordenada:
* q0: RGB=(0,0,0)
* q8 e q33: RGB=(0.00006628036,0.00006556511,0.00006693602)
* entrada pós: RGB=(0.00009262562,0.00008851290,0.00008255243)

O flip espacialmente correspondente (959,664) reproduz exatamente
0xc0b00400 via ISA independente; 4 dos seus 16 texels de cena têm
sobreposição espacial com a máscara material. Isso NÃO estabelece a
dependência HDR->cena (a ponte ainda aberta), apenas escolhe região
diagnóstica relevante. Não reabrir compositor por falta de autoridade
do prefixo. A baixa radiância já existe na região material antes do pós.

## Roteiro histórico da q8 — substituído pelo contrato ativo acima

Um contrato ativo por vez. Começar na fila 8 (P8_USE_93, packet7738,
CS 3dfe402653925fbf, workgroup 0, local 7,1). O alvo é a operação do
próprio shader, com a saída RGBA16 na mesma versão, não aumentar a luz
artificialmente. A q8 abrange 96,5% dos pixels materiais retidos; q33
não alterou a testemunha. Não atribuir todo o incremento q0->q8 a uma
única escrita: existem 8 dispatches nesse intervalo.

1. **Admissão.** Comparar mapeamento do tile em 0x44/0x80, coordenadas,
   bounds/EXEC e load/AND do stencil em 0x118/0x124. Os dados nativos
   já mostram tile válido e bit ativo. A igualdade só fecha a
   admissão observada, não toda a geração de tiles.
2. **Comparação local com os mesmos operandos.** Reter ISA original,
   SGPR/MODE/EXEC, argumentos consumidos, os quatro buffers efetivos
   (1.024, 1.036.800, 86.016, 351.424 bytes), SRT/regiões escalares,
   e leituras dinâmicas no workgroup da testemunha. Preservar a ordem
   e os valores das leituras e o HDR antes/depois da escrita 0x1d9c.
   Incluir versões/descritores dos 4 layers G-buffer e depth/stencil
   já suportados; para arrays, cubemap e shadow maps capturar os
   subrecursos/texels realmente acessados, coordenadas, LOD, gradientes
   e Dref, não todos os arrays. Uma trilha nativa de valores de
   amostragem permite comparar a aritmética guest desde as mesmas
   leituras, mas não é um oráculo independente de amostragem.
   Exercitar diferença de aritmética, de leitura, máscara EXEC e
   ausência de bytes. Se a execução completa do CS for inviável,
   dividir no primeiro slice de saída com valores observados e
   limites de dependência explícitos, ou portar um caminho de
   referência da mesma operação com os mesmos dados (não uma captura
   PC de outro frame).
3. **DIVERGE:** reduzir ao primeiro load, operação, branch, sample
   ou store divergente. Corrigir só a implementação demonstrada,
   testar igualdade no caso real e controle, medir contribuição
   no HDR e no sintoma. Não aguardar PASS global.
4. **MATCH:** remover a operação comparada no escopo e seguir a
   entrada que determina a contribuição baixa (por exemplo, a
   lista/coeficiente de luz ou a amostra shadow efetivamente usada).
   A referência não pode reutilizar a saída observada como resposta
   esperada. Se o resultado baixo for correto dados os operandos,
   a próxima comparação é o produtor específico desse operando.
   Uma diferença de sample exige confronto com texels/descritor e
   contrato guest, não uma substituição arbitrária.
5. **INCOMPLETE:** não compilar novamente só para recolher outro
   inventário; resolver a aquisição e o comparador offline ou mudar
   para uma referência local executável. Uma captura por contrato
   preparado. Antes de emitir APK, demonstrar controles de igualdade,
   divergência, associação de versão, ausência/truncamento, e que
   os desfechos apontam ação concreta. Não transformar uma aquisição incompleta em obrigação de resolver
   outro modelo de investigação.

A baixa população de material é uma dimensão de verificação separada,
não uma segunda hipótese simultânea nem prova de duas causas. Depois
da correção da contribuição ativa, medir a população no mesmo save e
câmera. Se persistir déficit observado, seguir a geometria não admitida/
os produtores de posições e contagens; não repetir os 41 VS ou o céu.
Nenhuma restauração de luz/projeção/depth/contagem artificial. Validar
a correção em gameplay com a mesma configuração e controle positivo.

## Entrega e limites

O programa de auditoria V4 e o ajuste de oráculo foram executados
offline no ZIP real. Não houve correção de produção, nem APK #757
qualificado nesta etapa metodológica. O contrato de execução de q8
ainda precisa do comparador e captura de operandos descritos; este
documento não declara que o shader é culpado nem que já pode decidir.
A continuação com APK deve implementar esse contrato, testar e
entregar o binário assinado conforme AGENTS.md, sem exigir certificado
global impossível e sem emitir outra build de inventário.

### Additional offline reference on #763 (host only)
Original q33 replay with the actual scalar operands, prefix/tile buffers and same-version stencil/depth/G-buffer bytes reached 0x508 and 0x5a4. Screen UV reference dark (0.5021874905,0.6905555725), contrast (0.5028125048,0.6927778125); both first 3D lookup coordinates (16,0,3). Varying the unretained screen sample across zero, one and mixed values leaves those lookup coordinates unchanged in this test; this is a reference prediction, not a native q33 comparison. At 0x4c0 the scalar load spans two unretained padding dwords (s11/s15, overwritten before use by 0x84c). Original ISA and zero/nonzero poison controls confirmed identical prefix/lookup results. Host comparator fills ONLY those exact dead padding words when absent after fingerprint check; missing live data still fails. No native source change and no additional APK required. The actual q33 operations remain the sole active contract.

### Additional offline controls before #765 delivery (host only)

- Actual #764 q33 FP16 output is exactly RTZ; the atlas's 96/96 sampled RGB fields also match RTZ (RNE only 48/96). The q33 auditor now distinguishes complete RNE and RTZ policies, rather than treating an explained storage conversion as a shader divergence. This does not assert that arbitrary guest rounding modes are equivalent.
- On real f503 probe4957, 252/256 dominant D terms are inside the bounds of gamma-decoded albedo times min/max sampled atlas RGB divided by pi. Rays148/149/150/166 exceed that conditional bound, so do not attribute D entirely to recursive atlas: earlier direct contribution also enters the actual material join. #765 explicitly captures v20/v21/v8 separately at 0x17bc.
- Legacy SPIR-V trace f503 recorded 1536 atlas and 1536 shadow visits; 76 atlas entries on 19 rays have nonintegral layers (e.g. 1.4503871202468872), often repeated identical out-of-range coordinates. Four of those rays have nonzero albedo, only three have nonzero D. This is not a certified original instruction mismatch: old instrumentation observes host image operations regardless of guest EXEC (possible inactive/speculative lanes). The original v45 at 0x16e4 is v_cvt_f32_u32 and must be integral on a guest-active lane. #765 records only actual guest EXEC-active PCs, the loaded packed index, and both actual layer values. Host comparator checks this invariant separately even if footprint acquisition rejects the coordinate. If active invalid layer persists, reduce producer 0x16e4 and EXEC restoration; if absent, do not mistake old speculative accesses for live samples. No native sampling or brightness changes.
- Original relight ISA controls ran on 64 historical atlas/shadow and sky samples with explicitly synthetic weights and raw albedo. All five slices reproduced the separately evaluated arithmetic; zero emission and nonzero emission controls passed, and deliberate altered output detected. These controls validate the replay plumbing, not actual #765 device results.


### Additional same-version offline replay on the real #766 (host evidence only)
- f595 relight reads atlas owner15457058816/version679, equal to actual retained f594 s17699 atlas writer output owner/version. Its complete 256-entry map has 256 distinct physical tiles; 20 intersect the target's active footprints. All four texels of 277/1428 active samples belong to those 20 tiles. No assumption about older unretained writers.
- Original atlas ISA SHA256 f8a9a431d076920cfd4ede67a44c1f1f106d6b34ca99c26947afa2e010d7b76c evaluated with actual map indices and actual 14 coefficient dwords for each tile (inferred producer MODE192, actual mode absent in legacy report), four wave64 groups/tile: 5120 unique reconstructed texels. Both actually retained native writer texels intersecting these tiles match RTZ RGB exactly (6/6 fields). Conditional independent bilinear comparison of all 277 samples: 182 within FP32 subtexel interval, 95 within its FP16 RNE interval assuming eight subtexel bits; zero unexplained, maximum absolute RGB difference 4.163901e-8. This is a partial writer-to-consumer reference, not full raw-footprint or guest sampler certification. It supports following the low incoming coefficients rather than changing brightness or redoing relight arithmetic.
- Same spatial witness across f363/f480/f595: all 768 stored RGB fields equal between each pair despite physical tile remapping. Active RGB sample visits: f363 vs f480 1428/1428 exact; f363 vs f595 1417/1428 exact. Native shadow samples 1427/1428 equal in each comparison. The remaining sample/producer contract needs the exact native bytes and tile provenance retained by the already-started #767. No further native build needed for this host-only evidence.

For indirect geometry, classify the guest command path, builder slot-2 counter, output instance field and effective indexed draw of the same writer generation. Preserve source program addresses, raw command words, issue/skip offsets, original index data and measured coverage on a positive emission and the selected dark cycle. An inactive builder lane needs its earlier writer. A positive draw with no coverage moves the comparison to geometry/visibility.


## #988 actual / integrated next APK — reset false sharing, native disabled effect paths (2026-12-06)

Capture 20261206-004152 ZIP SHA256 2952bdf38a95edfdca7e120300101f2a2719202d95f067ea986c7e1a687ced30; CRC passed, title PPSA01341, version 01.007.000, core cd740df. Matched workload filter (25k..40k work, >=8 flips/s) #984 vs #988: 2099 flips/143.277537 s vs 1827/124.860477 s; 68.260 vs 68.342 ms/flip; work/flip 2144.96 vs 2106.88; PM4 thread 49.667 vs 49.491 ms/flip; write fault 10.987 vs 10.604; 0x15 0.522 vs 0.504; 0x16 3.086 vs 2.957. No material net gain, not frame-identical, no causal regression inferred solely from scene mix. Closed-path cumulative waits at equal attempt counts increased (873eb8affbd8bf12: 9.045 ms -> 2384.128 ms/16384; 503037057cade3df: 170.767 -> 1057.901 ms/2048), but slow fallback hot16 largely disappeared. Retain exact closed-read path rather than reintroduce fallback; refuse open/missing writers before mapping lookup. 0x15/0x16 certificates remain scoped.

V4 active local edge: 128 actual first-store witnesses, 19 distinct instructions. Independent disassembly and GPR footprint agree with fault address 128/128; 94 DISJOINT, 27 PARTIAL, 7 COVERED; 4554/4832 dirty bytes need preservation, 278 bytes overlap first store; COVERED never implies safe discard (retry/ownership unresolved). 104 already completed, 14 open, 10 closed pending. All 14 open writers and nine of ten closed-pending writers are attributed to first reset at 0x900a92611 on 0x23b2e9000. The other closed-pending event is sequence 19 (0x900802850), 384 dirty bytes at 0x20934ae80, which retains fallback; original eboot VA 0xa92600 calls timestamp emission via 0x99a080, paired end 0xa92640, consumer 0xa924de computes a duration. Do NOT remove or fake timestamps; duration influences native decisions. 28 captured reset rows include 14 open, 9 closed pending, 5 complete. Production single handoff only for this exact address and current sole 80-byte dirty span at offsets 0x50/0xa0/0xf0 with verified writer. On pending writer flush only if it is the current recorded writer; faulting CPU waits outside PM4, then original preservation re-runs, with new writers checked. No speculative extra preflight for other faults, no discard, no change to page protection. The local C++ test passed all 28 actual rows (23 admitted, 14 open, nine closed, five already complete) and 224 mutation controls. Independent objdump disassembly matched all eight real SELF site signatures and all five RIP-relative NUL targets. The measured wait is offloaded, not assumed eliminated or equal to net FPS. No new visual causal branch cut. Next gameplay: log handoff hits/actual wait and total PM4/flip; fallback if scope moves; compare the same store/dirty producer/version. Existing write witness remains active.

Game effects explicitly requested, separate from emulator correctness: two default-off per-game switches. Real supplied 1.07 SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5; code VA->physical +0xfe50, read-only data +0xfa80. SSR integer registration offset +0x788 range 0..2; mode zero skips dispatch at 0x9d5143 and pre-render at 0x9d6052; IBL variant at 0x9d6948 receives zero, never skips IBL/GI. Set native config r_ssrMethod=0 plus exact memory gates, verify original opcode bytes, immutable SpotShadows NUL. Remaining shadows: native ambient +0x10c producer and variant consumer (0x9cf314,0x9d15af), contact +0x91 variant checks and predicate (0x9e005e,0x9e0521,0x9e3d1b), original false branch; configure AO/contact flags, preserve other lighting. No claim all specular/probe reflections or all shadow passes are removed. Existing patches unchanged, reversible config and exact signature refusal tested. No change to original eboot or save.

UFC/Astro integration retains 260614d. Astro sampled GPU pass names now include pixel and geometry hash, observed per-pass region/draw counts, and no full profiler requirement. Alternate retirement also rate-limits unsuccessful pressure checks. Native occlusion guest result semantics still synthetic; do not claim a validated hardware replacement. UFC known completed no-clear proof and nonzero producer extension already integrated; preserve 43-clear success. Remaining uniform proof misses need actual producer witness. No extra fan-out, no workflow trigger policy change, no device test prerequisite. APK request authorized.

### 010534 / 010759 follow-up
[Scoped DS effect and Astro indirect-read audit](DS_ASTRO_0105_FOLLOWUP.md): two independent residual ambient inputs (+0x10f local light list, +0x10e reflection occlusion) now gated by existing remaining-shadows option, verified on real 1.07 SELF. Main SSR gates unchanged; GI/IBL retained. Astro exact-clean indirect subpage read only under ownership/version proof. No new visual causal branch cut; actual pass execution and wait savings unverified. Preserve previous DS reset witness and UFC certificates.


## 2026-12-06 — follow-up to #993, three-title consolidation

- Evidence: DS capture 062146, Astro 062410(1), UFC 063544. DS write faults 8.89→0.52 ms/flip; total timeline 14.73→11.93, but 0x38 1.90→3.43 and 0x16 scalar 3.12→6.77. Prior reset handoff retained. Only four measured ordinary 0x16 consumer hashes are admitted to the existing GPU-only native SRT leaf path, and only with exact current/closed writer coverage, mapped native ownership and no conflicting CPU/pending/image publication. Branch and host descriptor operands are not replaced. Native leaf gate tested locally (983040 cases including negative cases); not a measured gameplay saving. 0x38 remains open.
- DS visual patch status: original executable disassembly verifies SSR producer gates 0x9d5143/0x9d6052 and IBL-without-SSR selector 0x9d6948. The separate IBL/specular controls register at 0x94cc9c/0x946fe3; turning off IBL would also affect diffuse lighting. All selected prior patch writes applied in capture, but neither runtime execution of every shadow/reflection producer nor a frame cost reduction has been demonstrated. No unproved visual patch or new causal closure. Need actual pass attribution and same-save A/B; retain existing patches.
- Astro: 62/62 sampled native/fast-launch renderer fallbacks and 19 sampled GPU-dirty read-fault records at 0x56e35a7e0 (20 bytes, current writer); 99.97% read-wait attribution to 0x25, 11.82 ms/flip. Native GPU indirect ABI for one indexed record, no count address, stride 20, no restart/partial index mapping/image alias; compile/validation failure retains original native CPU path. Nonblocking feedback reports actual arguments and clamping. Local extracted production shader arithmetic vs independent CPU enumeration: 400000 cases, zero failures. No proof of runtime admission or visual parity yet.
- UFC: matched-load PM4 13.55 vs 12.57 us/work; 17.08% higher per-frame work overall; roughly 3.99 ms/flip unexplained normalized CPU increase. Stage timings made opt-in, zero-hit pure memo disabled, exact serial current-byte replay only with no competing recorder, complete plans and refusal on producer overlap/version change. Independent counters for actual replay hits. Existing metadata elimination retained. No new gain assumed.
- Same branch, one integrated CI; results pending. No reopening settled DS V4 nodes and no speculative parallel SRT. All new runtime paths need capture validation.

## Follow-up to cancelled #994 (native-only candidate; not an APK)

* UFC #993 logs 063544/065635: comparable sustained combat varies from 10.76 to 11.66 FPS, PM4 CPU/work 13.43 to 13.35 us. Read waits 2.09 to 0.07 ms/flip. The latest sampled SRT walk/materialization costs remain the primary target. Retain #994's exact serial SRT replay and remove per-DWORD SGPR packet updates in four handlers; copy actual values and marker runs, update max written count once, preserve reset/clipping. Local independent scalar equivalence: 63,192 cases. No measured gameplay savings.
* DS #993 capture 062146: 171 hot38 report rows, 1,808 aggregate requests, 8.369 s. The latest request in each row has exact writer == page writer < current tick. Closed-writer waits are not eliminated just by copying fewer bytes. Historical 3-record, stride-20, type-32 capacity 22,020,096 indices is 84 MiB, above the generic 64 MiB GPU-indirect guard. Scoped fixed-count child route preserves the original static draw index, refuses dynamic CPU-visible SGPR outputs and unknown/mixed ownership, and accepts the historic large index range only if fully mapped and already preserved in the native cache. CPU fallback remains per child, NUM_INSTANCES follows the final child. Policy tested locally over 20,928 combinations. Current capture lacks actual packet SGPR destinations, so admission fraction and gameplay parity remain unproven; dynamic register and GPU count cases stay on CPU. Bounded packet/refusal/child records distinguish admission from continued rejection. No visual causal branch cut claimed.
* DS game patches: original 1.07 SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. The r_enableCascadeShadows registration at 0x9476eb uses +0xcd, with four uncovered byte comparisons at a0b15f, a0bd6d, a11300, ab1b1f; use the original false branches a0b2e9, a0bd10, a1131d, ab1770. The distinct IBL occlusion preparation flag r_enableIBLOcclusion +0x771 is verified via registration 94d5d7 and branch 9d5fb6->9d6009, not the debug byte +0x769. For reflection removal, RenderSpecularIBL at a079f0 calls 9d66d0 from a07a55; 9d6941 reads the global IBL flag solely into the local specular shader selector and 9d6948 reads SSR. Combine the adjacent checked writes into one 23-byte site, force IBL=false and SSR=0 in that selector only; diffuse IBL and GI remain untouched. Original executable bytes, NUL constant, branch targets and 12 selector combinations verified locally. Native false paths/selector proof, not runtime shader output or measured pass saving. Existing configuration migration remains unchanged. UI names now identify expanded optional scope. No claim all shadows or reflected radiance removed.
* #994 cancelled by user; this commit is native-only, no new APK request. Existing Astro native mesh indirect and UFC metadata optimizations retained. Active visual V4 evidence remains unchanged. Do not treat synthetic policy checks as an on-device performance or visual certificate. Remaining: actual full 0x38 packet/SGPR provenance and runtime activation, remaining 0x16 host operands, SRT/0x27 effectiveness, actual patch pass accounting.

### Cross-check of the shadow option and log export

The #993 062146 session explicitly lists successful applications of all four cascade-shadow sites under the existing broad shadow option. They are **not a new eliminated pass in that capture**. The new remaining-shadow option shares the same site list, emitting each address only once when both options are enabled; combined-option unit test asserts disjoint writes. The actual newly proposed visual changes are the local specular-only selector and the optional IBL-occlusion preparation branch. No shader execution or performance conclusion follows from patch installation. Route the bounded 0x38 packet/refusal evidence through the persistent session logger, with atomic counters.



### Post-993 / APK candidate after 6309e0b (2026-12-06)

Scope: performance and optional effect patches, independent of the active visual V4 contract. No reopening or visual causal cut claimed. Same branch and normal APK workflow; no intermediate native-only validation. Earlier Astro native indirect changes remain included.

* DS 0x38: real 062146 capture has 171 hot attribution rows, 1,808 aggregate requests, 8.369 s wait; sampled exact writer equals page writer and precedes current tick. Exact historical indexed batch capacity is 22,020,096 32-bit indices (84 MiB). The previously rejected large-range path now accepts only that fully mapped extent with a preserved cache buffer OR clean CPU-authoritative backing, refusing pending publications, priority writes and image overlap. An unmapped record/count no longer causes a fatal clamp during eligibility probing. Child admission has explicit ownership-refusal counters. A CPU-authoritative range may incur a one-time upload; net cost and admission rate are unmeasured. Actual packet SGPR destinations and live ownership are not fully retained in #993: INCOMPLETE for a runtime admission certificate, not a claimed elimination.
* DS 0x16: residual ordinary shader b213157ad251f2c7 (20fa74650/20fa77650) and strict branch 9f9677a03f555ffc (2eed7fd48) added to the measured reader policy. Only proven GPU-only SSA leaves of ordinary consumers may take native exact-writer path; strict branch values are still read with exact closed-writer proof. True CPU operands, including branch 357f975113c02969, retain dependencies. No fabricated value or inferred producer result. The previous 873eb8affbd8bf12 closed-read counter had 32,768 attempts, 32,766 hits and 10.582 s cumulative waits; this is not eliminated by accepting exact read alone.
* UFC: exact serial contiguous SRT reads (6f77208/8ea33c4) and same-key/same-slot validated output retention remove redundant lookup/materialization/copy work. Retention uses existing ResourceMemo validation and preserves DS's mutating reconciliation exclusion. No speculative cross-thread preparation. No measured on-device saving yet.
* Reflections: exact DS 1.07 SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. Native 9d6748 test AL, 9d674a JNE 9d679d, 9d674c CMP candidate count, 9d6751 JNE 9d679d. Disabled SSR path returns AL=0; replace only candidate-count jump with two NOPs, preserving AL branch, native no-candidate path 9d6753 (calls 91de60/913cb0) and shared epilogue 9d6d5a. This bypasses heavy specular candidate processing without skipping resource publication; fallback pass remains. New signature checked both in executable patch and config preflight. Existing diffuse IBL/GI, local/cascade/ambient/contact shadow gates remain; no new unverified shadow suppression. Actual GPU effect-pass counts and performance need matched-save gameplay.
* Local focused C++ policy checks: 20,960 range/split cases; 138,240 exact closed-read cases; 1,105,920 native-leaf cases. Local independent binary signature/branch checks: 131,074 conditions. CI repeats production-header tests and builds the APK. These are local policy/branch certificates, not whole-device correctness or FPS evidence.
