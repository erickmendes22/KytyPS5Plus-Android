# Preparação gráfica após a build 930

O perfil de Demon’s Souls conserva os controles independentes de SRT e de envios opcionais. As duas capturas variaram ambos ao mesmo tempo. A correção compartilhada com UFC pré-calcula a mesma tabela de formatos de alvo de cor usada na preparação de desenhos. A comparação com a implementação anterior cobriu 65.536 pares de layout e tipo, inclusive valores inválidos, conferindo formato, componentes e suporte à ordem de canais. Nenhuma causa de perda de FPS em gameplay foi eliminada por esse teste.

No UFC, desconsiderar o preset de timeline inclusive em seleções antigas. A medição das etapas de preparação usa a mesma decisão de amostragem dos draws indexados. As conclusões de flip por janela permitem comparar a luta e relacionar tempo de CPU a quadros entregues. Manter câmera, cenário, opções e driver fixos na comparação.


### 2026-12-04: UFC6 visual controls and PM4 placement
User confirms lateral SLC hiding is the only visible effect in the previous build. Last 30 report windows: lateral on (#951, 212354) 213 flips/30.18s = 7.06 flips/s, PM4 actual CPU 102.27 ms/flip; lateral off (#953, 215545) 219/30.17s = 7.26, PM4 actual CPU 88.08 ms/flip, timeline 28.11 vs 39.47 ms/flip. Unmatched sessions, no causal performance credit for lateral removal. Both select serial fan/pipe off during fight. Preserve mask 1 byte-for-byte when alone. Replace referee CullScreenArea with the named Pres_DisableRefereeVisLayerDuringFight default and corresponding compiled NOA reference, updating both default-settings and ufc_game_config manifests. Stronger LOD thresholds 50/100/150/200/250 to 1/2/3/4/5; retain far limit, visibility and counts. Three local shadow-map dimensions 64/48, never disable the shadow graph. All 16 combinations verified offline against original CAS extents and manifest SHA1 references; gameplay effect, safe minimum shadow dimensions and CPU gains are not yet proven. Reuse PM4 prime reservation in UFC6 by a title-specific launch env; keep original DS switch; only reserve when PM4 pin succeeds and other cores exist. No signing, CI policy, or game file changes.

## 2026-12-05 — revisão após #969 (capturas 072412 / 072720)

- DS, últimas 30 janelas, comparadas à #961 sem replay idêntico: 12,95 → 12,91 FPS; PM4 49,58 → 49,43 ms/flip; 0x15 12,08 → 13,69; 0x16 0,072 → 0,071; downloads 15,25 → 16,93; falhas de escrita 10,15 → 8,51; submissões antecipadas 7 → 257. Shader 3854cd9ed63e9e6b lê 0x208880c10 (388 ocorrências, aproximadamente 12,95 ms/flip), com writer aberto. O log SINGLE_PASS confirma seis folhas adiadas e native=0, mas não identifica as seis nem prova que o endereço caro seja folha GPU-only. Nenhum ramo de custo real eliminado; não somar famílias sobrepostas.
- Contrato DS ativo único: materialização/captura das folhas GPU-only desse consumidor 0x15 (e consumidor já medido b358b44018ddbcaf). DIVERGENCE de política local: a primeira recusa de CaptureRemaining implica restauração de todo o lote mesmo com outras folhas admissíveis. Substituir pelo FinishSelective que restaura apenas palavras recusadas com o reader original, revalida após publicação e captura as restantes uma vez. Não substituir operandos aritmeticamente nem promover operandos CPU a folhas. Remover veto de histórico de página para folhas já provadas, mantendo autoridade de mapping, ownership, writer, publicação e barreiras. Adquirir plano/código guest e registros limitados por potência de dois de slots, endereços, admissão, valores restaurados e tamanho/resultado da captura. MATCH: folhas realmente nativas, comparar bytes/slots e 0x15/flip; se o endereço caro é outro operando ou a admissão recusa, seguir essa dependência e não declarar ganho. Teste integrado cobre todos os oito subconjuntos, publicação de vizinho, falha de captura e restauração atômica.
- Restaurar exatamente a política de lead anterior à #969: retirar aprendizado por fault e submissões disparadas fora do 0x15/0x16. Preservar coerência e lead legado. Não alegar que a espera de escrita foi eliminada: aceitar retorno de parte dela em troca de evitar custo de submits extras; medir tempo total.
- UFC, mesmas janelas comparativas: 9,82 → 9,43 FPS; PM4 65,36 → 69,89; metadata 29,13 → 25,95 ms/flip; jobs/flip 4680 → 5002. >=16384 recusas live_or_layout_alias, >=512 attachments, >=256 certified clears (marcadores amostrados). Preservar prova de fill; unificar consulta/decode, adiar decodificação das seis cores até passar gates de ownership/layout; registrar identidades, writers e formatos em recusas reais. Não flexibilizar aliases incompatíveis ou afirmar solução da espera.
- UFC, controles opcionais noslc e noreferee: além da alteração visual existente, dois sites por grupo na cópia/atribuição de UfcTransformSpaceSettings forçam RigamateInGameOnSidelines (+0x41) ou RigamateInGameOnReferee (+0x3c) a false, respectivamente, sem alterar campos de lutadores ou replay. SELF fornecido (SHA256 538d8cf0e03e17bb24454f128d6a0e960bd334ef38a75a1fa6e426e31a9ecf32), segmento executável VA 0/file 0x401d0; quatro assinaturas únicas no arquivo, coordenada loader VA+0x3c1d0. MOV imediato preserva flags, instruções de store e tamanho. Defaults do construtor já são false; o consumidor real e valor vivo podem continuar iguais. Não afirmar que toda IA/animação ou arbitragem foi desativada. Os presets mantêm as regras e são independentes; validação combinada exige grupos completos, contagem correta, título, versão e todos os bytes originais. Testar jogo com e sem controles, não exigir resultado em aparelho antes da entrega. Comparadores locais e CI não certificam ganho de FPS.

Local x86-64 execution check on 2026-12-05: all four unique signatures verified against the complete SELF SHA256. Executed isolated original/patched MOVZX/MOV + byte store with all 256 source byte values per variant/site: 2,048 cases, flags and every other destination byte unchanged. This certifies only the field copy; live actor job reduction remains unproven. Run #970 stopped in the focused test at a signed/unsigned comparison under -Werror; corrected assertion type without weakening tests.

### #972 follow-up — UFC6 and Astro (2026-12-05)

Evidence: diagnostics 081938 (UFC) and 082548 (Astro). UFC final 30 windows:
306 flips/30.10393 s, 10.1648 FPS, 98.36 ms/flip. #969 comparison:
283/30.132022 s, 9.392 FPS, 106.47 ms/flip. PM4 effective CPU 70.16 -> 62.59,
metadata wait 25.83 -> 21.85 ms/flip, read fault 4.01 -> 2.33,
write fault 0.36 -> 3.14; work 5013 -> 4781/flip. Not a matched replay:
no individual rig-patch attribution or projected FPS guarantee.
The sampled refused aliases include real incompatible layouts and newer writers;
retain the ownership checks. Stop at the first decisive conflict and skip
layout comparisons when flags/order alone decide the same result. Retain up to
32 actual uniform GPU fill certificates, including aligned 4–64 KiB native
fills before descriptor discovery; propagate only an exact current uniform
certificate through a disjoint native DMA copy with matching buffer owners,
offsets and mapping generation. Preserve actual copy and barriers, as well as
all existing consumer-side writer/mapping/ownership checks. Measure real
certified hits and metadata wait; no new DS causal cut or DS policy change.

Astro: both Turnip v32 and v39 patched logs fault at null in ProductNextLoad_ATQT
with identical ARM64 dispatcher instructions 52800001 f9400021. FEX pinned
5285020de0b30dbdae7b44d0d83541af2d13d002 Dispatcher.cpp deliberately emits
this sequence for generated SIGSEGV after spilling guest registers, before
ThreadPauseHandlerAddressSpillSRA. Kyty's ARM64 host exception wrapper
previously only recognized translated code-buffer PCs. Route the exact
dispatcher fault (pending synchronous exception, exact interval/PC/opcodes
and x1=0) to the saved FEX handler; preserve real guest RIP, trap, error and
registers in a bounded diagnostic. Do not advance guest RIP or ignore the
exception. This fixes proven signal misclassification, not yet the underlying
guest exception: no guest RIP/opcode was available in either uploaded trace.
A device run is needed to establish whether correct delivery resolves the
crash, or to identify the remaining guest fault from FEX_GUEST_EXCEPTION.
