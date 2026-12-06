# PPSA01341 01.007.000 — causal matrix


## 2026-12-05 — #984 candidate: rollback ineffective #983 paths, sticky negative SRT ownership

Evidence: #982 and #983 matched on work/flip and submits/flip (21 independent five-second windows within 4%); mean 72.157 -> 73.813 ms/flip, PM4 CPU 53.223 -> 54.931, timeline waits 16.679 -> 16.042, write faults 11.486 -> 11.414. This indicates extra host work rather than an increase in overall GPU wait; scene matching is approximate, not per-function attribution. In full gameplay windows, #983 SRT walk 16.665 and coherent reads 10.142 ms/flip are essentially unchanged; opcode 0x15 0.455 and 0x16 2.367 retain reductions. The exact guest write publication probe recorded one startup hit only; no evidence of useful gameplay coverage. Dynamic 0x16 path reports cumulative milestones of 18,059 accepted out of 18,432 attempts across two consumers; these are sampled counters, not final totals.

Actions: restore ShaderIR.h and SrtWalker.cpp exactly from #982 (0085daa); remove the one-hit exact guest write publication path and its mirror scan. Preserve #983 dynamically scoped 0x16 exact reader/writer proof and #981 0x15, preserve UFC real-zero clear. Do not restore speculative CPU fan-out. Adapt Jetsku's KYTY_CLEAN_UNTOUCHED principle: conservative sticky 64 KiB region membership for buffer GPU writes and image registration, negative proofs only on the existing serial coherent path, existing ownership epochs, pending-publication check and backing mapping lock retained. Hash collisions/large/ambiguous ranges only refuse the shortcut. No cached guest contents or speculative reads. Full ownership proof and all fallbacks unchanged for touched ranges.

Tests: GCC and Clang ASan/UBSan pass 400,000 randomized sticky ownership checks plus 2,560,000 cold/hot proof checks. Synthetic workload full ownership probes 1,280,000 -> 495,100 (61.3% fewer); not a device timing or FPS projection. Add same assertions to native policy suite. Gameplay gain remains unproven. Guest write waits remain unresolved: current captured data lacks the exact writer/store span, so do not bypass publication based on guessed overwritten bytes.

Astro Bot PPSA21564 01.007.000: two independent opt-in mods matching Jetsku/KytyPS5 dd9f990 tests/GamePatchFilterTests.cpp, with original bytes verified in supplied eboot ELF. Non-tiled site 0x73eb993 only changes the renderer branch, GI-off site 0x711d0b3 only forces GI flag zero. Four combinations checked locally. Retire old nonrt/particle/DOF options from active list; old selections do not enable new patches. Recommended non-tiled on, GI-off off; no change to resolution. No claim of actual gameplay visual or performance equivalence until measured.


## 2026-12-05 — performance follow-up to #981 (f94b5be) and UFC #978 (004f7e2)

- Input: diagnostics 20261205-175357(1), logs/session.log and logs/previous-session.log. DS: 0x16 SRT 503037057cade3df / 0x20fa6b890 has 310 attributed events / 3190.781 ms, 873eb8affbd8bf12 / 0x207b22960 has 376 events / 3164.636 ms. All 28 and 128 representative window records respectively have writer == required tick < reader tick. These aggregate records do not identify every individual producer. Other 0x16 readers remain.
- Performance contract: only ordinary 4-byte SRT reads of those two measured pairs, not dispatch arguments, branches or specialization. Exact version, same mapped buffer owner, complete writer coverage and dirty range, host-coherent mapped native allocation, no pending/priority publication, CPU dirtiness or cached image overlap. If writer is closed, wait only for that tick if necessary, recheck same identity and return a private word; otherwise retain original fallback. No dirty/protection state mutation, no broad fan-out, no change to 0x15 proof or GPU arithmetic. Residual native wait is logged separately per pair, not claimed eliminated. MATCH: same-version native and independent legacy publication bytes match; compare combined old and new wait plus CPU work. DIVERGENCE: restore fallback for first incorrect guard/byte. INCOMPLETE: missing writer/owner/mapping/host visibility remains refused. No real gameplay causal branch eliminated by this candidate.
- UFC #978: log has live/layout alias refusal counters to at least 8192; no UFC6_COLOR_SLICE_FAST or UFC6_METADATA_WITNESS rows. Preserve owner/order guards. Before alias fallback, a single independently clean aligned word (first, last, or middle, up to three checks per unresolved slice), if nonuniform or its byte is undecodable, proves the original full-slice scan cannot clear. Check CPU/GPU dirty bytes, publication, mapping and image overlap. No additional GPU download and no independent CPU reads joined into a snapshot. Full uniform clear still needs existing proof. Enable bounded existing fallback witness via UfcPerf::Enabled; compare actual code/mismatch and authority before extending alias coverage. Unproved slices retain old path.
- Local GCC and Clang C++20 ASan/UBSan policy tests: 40480 closed-read decision cases (4370 admitted); 4210688 code/word cases and 200000 synthetic slices (120879 no-clear), zero incorrect admitted decisions. Tests cover rejection/mutation and output preservation in the policy callback model. These are synthetic checks, not full renderer or Android compilation, Vulkan visibility or gameplay timings. CI runs the new policy cases in the existing ufc_color_slice_policy_test. No new device result or FPS increase claimed. DS write-fault and SRT costs and UFC incompatible aliases without no-clear proof remain unresolved; no change in build policy.


## Launcher sobre a base #902

PPSA01341 1.07. Controle: 144 flips em 30,265 s na captura 110207. Dois cortes independentes em RAM, cinco comparadores de sombras locais e quatro de partículas. Cada um usa o zero verificado em rodata e o desvio original. O teste x86-64 confirmou os flags da opção desligada nos nove pontos. Comparar PM4 e ms/flip no mesmo save; nenhum ganho em gameplay certificado.


> **Diretriz vigente — confirmação explícita do usuário, 27/11/2026:** P8/P(8) foi descartado como modelo de investigação. O único método operacional é V4, por contratos causais locais. Não há obrigação de decidir uma divisão global nem reportar seu intervalo ou status. A documentação histórica abaixo conserva evidências e decisões anteriores, mas seus roteiros, prioridades e estados globais antigos não são instruções vigentes. Os identificadores P8_USE são apenas marcadores técnicos de captura.

Contrato normativo: [V4](DEMONS_V4_LOCAL_CONTRACT.md).

## Candidata após #978 — regressão de custo da visão SRT

| Aresta | Evidência / correção | Estado |
|---|---|---|
| #975 -> #978, 120 janelas | 2224,25 -> 2211,03 work/flip, PM4 50,45 -> 69,43 ms, materialize 1,62 -> 10,79, snapshots amostrados/flip 0,011 -> 5,933 | Regressão medida; percurso semelhante confirmado, patches não idênticos |
| 22e0328668b00aa3 -> identidade canônica -> replay | Captura completa da entrada vinculada ao writer; antes cada escalar revalidava, agora visão imutável reutiliza a autoridade e a entrada; comparação em grupos com backing real | 5.120.000 consultas locais, zero incorreto; CI/gameplay pendentes |
| 0x16 b0667a34/0x20ed7fd70 e 7d5ad40f/0x2088800d0 | Ambos DWORD 48 de recursos 180/796; visão por identidade e fallback medido | 0x16 0,084 -> 10,033 ms/flip, correção de dependência SRT, não argumentos indiretos |
| Snapshot -> materialize/bind | Recusar cópia nativa se palavra tem visão exata; preservar memo e fallback GPU-only em ausência de autoridade | Custo real após correção pendente |
| Fonte parcial -> PM4 | Reduzir sondagens de 64 para 5/22, preservar admissões antigas; fallback escalar canônico limitado por writer | 40.000 casos sem palavra inventada |
| Write/rebind/download/remap/BDA -> validade | Invalidar ou bloquear visão, manter GPU-dirty, não escrever backing e não alterar dependências | Testes locais, nenhuma regressão real certificada |

Meta local: manter redução 0x15, recuperar 0x16 e remover custo serial adicional, não alterar UFC, patches ou política CI. Nenhum ramo real novo eliminado até captura.

## Candidata após #977 — 0x15 por produtor/versão

| Aresta | Evidência e controle | Estado |
|---|---|---|
| 22e0328668b00aa3 → 796 palavras → índices 768,608,180,24 | #975 190 janelas; 21053,12 ms + 2851,80 ms nos dois maiores leitores; recuperar fragmentos sem espera, variante RNE 796 preservada | MATCH aritmético local para valores variáveis; ocorrência/espera em gameplay pendente |
| Mesmo produtor → 180 palavras → índices 156,72,80,168 | Variante RNE 180 com valores exatos recíproco/produto, 180 lanes verificadas; fallback de outros períodos | MATCH local; equivalência temporal com versões GPU antigas INCOMPLETE |
| Upload nativo → palavra disponível | Dono/mapping/writer, invalidar só palavras tocadas; invalidação integral de proprietário/BDA | 480000 consultas sintéticas, zero resultado incorreto |
| Consumidor 0x15 → ReadRange | Não depende de lista de hashes; exige registro de produtor e cobertura efetiva | 40000 cenários, nenhuma admissão anterior perdida, máximo 64 sondagens por fallback |
| Leitor 5d51122b / 0x37a47fed8 e 415 eventos sem detalhe | Não há identidade e operandos suficientes no ZIP | INCOMPLETE, manter sincronização original |
| UFC → metadados → decisão de clear | Dois bytes válidos diferentes ou código inválido; guarda de owner/versão | 200000 fatias sintéticas, 98912 no-clear contra 10861, zero incorreto; alias conflitante e tempo em luta pendentes |

Contrato ativo: a mesma operação de leitura no produtor exato, identificar valor, intervalo e writer, comparar com referência independente. A candidata mantém 0x16 e não declara redução real até medir espera agregada 0x15 e PM4 no mesmo save. Sem mudança de política CI.

## Contrato local após #917 (03/12/2026)

| Aresta local | Evidência e controle | Estado |
|---|---|---|
| 22e0328668b00aa3 → 180 DWORDs → ced3513fca739c65 0x15/0x20ed7fdf0 | Espelho singleton registrado writer 55; endereço/consumidor hot recorrente, mas sem todos os valores das versões posteriores | MATCH de identidade inicial; INCOMPLETE de toda a espera |
| Singleton S# → memo exato → backing CPU | Log ordinário dos 16 B substituído por testemunha do conjunto singleton atual; mapeamento, alteração de valor, múltiplos candidatos e ausência de autoridade controlados | DIVERGENCE de caminho corrigida; 100.000 comparações modeladas sem erro, CI integrada pendente |
| Tabela 796 → folha exclusivamente shader | Recusas aritméticas reais; envelope de quocientes ambíguo. Não confundir folha com operando CPU. Caminho nativo mantém verificação de ownership/ordem e recusa clean slot | Conservação GPU condicional; INCOMPLETE de cobertura em gameplay |
| Produção → preparação serial | Reusar domínio puro somente com entradas completas e período iguais; rejeição aritmética antes das consultas de posse | Teste integrado ampliado, sem tempo no aparelho |
| Coleta → publicação → vida útil | Autoridade completa de writers concluídos, prioridade/publicação vazias e view host-visible; reusar in-place e vida útil diferida, fallback original | 524.288 decisões locais sem divergência; redução de espera ainda não medida |
| Fault de escrita → publicação | Skip de lookup apenas quando página já limpa e sem bytes GPU/publicação pendente; witness limitado de dirty range/tick | INCOMPLETE: ainda não há prova de que fault com writer ativo possa dispensar publicação |

Recorte somente session.log #917: 220,58 ms/flip, PM4 170,02, downloads 20,67, write 10,21, GC 6,05. Não somar contadores sobrepostos. Manter 0x16. Contrato ativo é singleton/versão da faixa; demais melhorias não provam corte do ramo. Próximo APK verifica no mesmo caso se desaparece a leitura ordinária recorrente ou se a autoridade/uso CPU muda.

## Candidato integrado após #914 (dados somente session.log)

| Aresta local | Controle ou alteração | Estado antes da nova CI |
|---|---|---|
| Mapeamento global → certificado de 180/796 palavras | Histórico delimitado de mutações disjuntas; controles de alias, remap, descarte e perda de histórico | MATCH no teste isolado de 10.000 casos modelados; execução integrada e incidência real ainda a confirmar |
| Plano sem folha elegível → validação GPU | Classificação imutável; não habilitar callbacks sem elegibilidade; preservar batch coerente quando a interseção não contém folha GPU | Código integrado e teste de materialização pendente |
| Descriptor S# → alocações transitórias | Scratch exclusivo por caminhada; zerar endereço e flag, limpar valores preservando capacidade | Código integrado e teste pendente |
| PM4 sem captura ativa → consultas redundantes | Evitar consulta de frame e leituras extras de disponibilidade na rota desativada | Código integrado, custo real ainda não medido |
| GC crítico → descarga de buffers sujos excedentes | Reavaliar limiar após cada vítima; manter publicação de todos os selecionados | Controle de limiar compilável; sem medição de redução no aparelho |
| Falha de escrita → publicação do proprietário | Preservar caminho original até testemunha suficiente | INCOMPLETE, 6,41 ms/flip na #914 |

Janela 11–16 da sessão atual: 133 flips/30,625 s, CPU PM4 179,37 ms/flip e downloads 24,87 ms/flip; referência histórica #902 160,65 e 23,83. Não somar métricas sobrepostas, não usar sessão anterior, não confundir testes sintéticos com redução medida.

## Após captura #914 — testemunha de espera da tabela de 180 palavras

| Aresta | Evidência | Estado |
|---|---|---|
| Produtor 22e0328668b00aa3 → faixa 0x20ed7fcb0/720 B | 176 bytes de ISA idênticos ao certificado, despacho e descritores observados no tick 6 das duas sessões do ZIP 20261203-174441; DWORD 80 em 0x20ed7fdf0. | MATCH de identidade e forma; não certifica os valores de cada versão posterior. |
| Faixa → ced3513fca739c65 / 0x15 | 85 chamadas hot em 141 flips, 12,70 ms/flip; controle de segunda sessão 44/99, 8,04 ms/flip. Três registros de espelho com um candidato nas duas sessões. | MATCH da localização e do sintoma; INCOMPLETE da identidade completa do writer e dos operandos por chamada. |
| Geração global → registro de autoridade | Causa de recusa mapping_or_owner_epoch registrada para o leitor; o código de LiveScalarTableRegistry exclui registros com stamp divergente. Ensaio C++ isolado: 10.000/10.000 perdas de admissão com mudança global disjunta modelada, 10.000/10.000 rejeições de sobreposição real. | DIVERGENCE de seletividade no caso sintético; INCOMPLETE quanto à atribuição causal de toda a espera real. |
| S# → seleção Vulkan sem readback | Caminho de um candidato ainda copia o descritor CPU; múltiplos candidatos usam SSBO e seleção nativa. | INCOMPLETE para toda a tabela, todos os consumidores e versões. |
| 0x16 → espera | 0,019/0,058 ms/flip nos recortes. | Preservar. |

Contrato ativo: comprovar autoridade local do intervalo e discriminar remap alheio de remap/sobreposição/publicação real; preservar identidade física, aliases, writer e ordem. Não afrouxar verificações de segurança ou declarar o ganho sintético como gameplay. Ver registro de eliminação.


## Após a #909 — preparação de descritores no buffer nativo

| Aresta | Evidência | Estado |
|---|---|---|
| V# completo → seleção e offset do buffer | A fixture conjunta expôs um ID SPIR-V zero causado pela ausência de offset e uma carga curta que ignorava a seleção. A execução local do módulo corrigido comparou as cargas e confirmou qual destino mudou. | DIVERGENCE corrigida no Vulkan local. |
| Versão da tabela → escalares, imagens e samplers | Os 796 slots da fixture são encaminhados ao buffer nativo. No replay dos quatro binários guest há zero callbacks para a faixa, com entradas externas modeladas. | MATCH local. As versões vivas restantes aguardam confirmação Android. |
| Recusa da rota nativa → caminhada coerente | Uma prova recusada na faixa, zero consultas ao produtor fora da faixa, sem reexecutar a leitura externa. Em 256 preparações alternadas, a entrada quente voltou a ser usada depois de revalidada. | MATCH do controle sintético de custo e conservação do memo. |

## #907 — publicação da faixa de recursos

| Aresta | Evidência | Estado |
|---|---|---|
| Produtor → matriz | ZIP 131946: aff9c7ef505c6253, tick 23072, 0x2088800d0, 4 bytes, produtor 22e0328668b00aa3, faixa 3184; espera da página 16,34 ms/flip. | INCOMPLETE: motivo individual de recusa não gravado. |
| Identidade nativa → folha GPU | Código exige espelho CPU e capacidade de indexação de imagens; recusa de entrada CPU no tick 1128. Separar identidade e espelho, testar propriedade e materialização. | DIVERGENCE estrutural; efeito em gameplay não medido. |
| Faixa integral → zero download | Sem prova para todos os consumidores. | INCOMPLETE. |

## APK #907 — evidência de entrega, sem resultado de gameplay

| Aresta | Evidência | Estado |
|---|---|---|
| Admissão → materialização autoritativa | #906: nove grupos de regressão de shaders aprovados, inclusive resource_materialization; #907: testes rápidos e compilação Android aprovados. | MATCH local nos casos testados. |
| Matriz → uso vetorial | ISA real do leitor 1114dd977f3d0adb: PCs 0x74/0x7c/0x84/0x8c, 21 DWORDs usados como constantes, descritores V# separados. | MATCH local da função dos operandos; zero espera no aparelho não comprovada. |
| Faixa integral → zero espera | APK #907 assinado e verificado, sem nova captura. | INCOMPLETE. |

## Entrega solicitada após #906

| Aresta | Evidência | Estado |
|---|---|---|
| Admissão da tabela → leitura pré-decodificada | Reutilização do plano e rejeição antecipada de escritas não rastreadas ou imagens graváveis; teste de regressão integrado. | Em validação. |
| Faixa integral → zero espera | Não há replay completo de todos os consumidores. A entrega solicitada não fecha a aresta. | INCOMPLETE. |

## Validação nativa da correção #904 (revisões e156fab e e283b46)

| Aresta | Evidência | Estado |
|---|---|---|
| Memo → consulta de proprietário | #905: testes rápidos passaram, incluindo a fixture de intervalos e recusa por alias. | MATCH local do roteamento; efeito em PM4 no aparelho não medido. |
| Tabela → folhas exclusivamente GPU com leitura externa suja | #906: caminho autoritativo implementado, testes rápidos passaram; teste integrado de aceitação/recusa/mudança de versão ainda aguarda resultado da regressão completa. | INCOMPLETE; não fechar a aresta. |
| Tabela → demais recursos e decisões de todos os consumidores | ZIP atual sem ISA/operandos completos; acesso aos bytes dos ZIPs históricos negado nesta sessão. | INCOMPLETE; não liberar APK como solução integral. |

## #904 — regressao de preparacao da tabela, sem nova APK

| Aresta | Evidencia | Estado |
|---|---|---|
| Consulta ao cache -> tentativa nativa | A #904 tenta materializar antes de consultar o memo. A fixture de roteamento elimina 100.000 chamadas externas e reduz 796 chamadas recusadas a uma por alias. | DIVERGENCE do custo local, correcao em validacao integrada. |
| Escritor -> leitura da matriz | ZIP 120808: tick 12408, produtor 22e0328668b00aa3, leitor 1114dd977f3d0adb, 0x2088800d0, dentro da faixa 3184 bytes. O download continua. | INCOMPLETE: motivo concreto da recusa nao registrado. |
| Tabela -> todos os consumidores GPU | #904 tem prova sintetica de apenas tres binarios e nao do conjunto completo. | INCOMPLETE; nao atribuir ganho ou corte global. |

## Após a #902 — versão nativa da tabela no renderer

| Aresta | Evidência | Estado |
|---|---|---|
| Intervalo de 3.184 bytes no tick escritor → binding de buffer do shader | O renderer exige propriedade GPU em toda a faixa e a mesma versão na entrada e saída da materialização. Os três binários capturados foram materializados sem callback de leitura host da tabela, com entradas externas modeladas. | MATCH local da materialização. Cobertura das versões vivas no Android aguarda captura. |
| Condição, T# e S# → seleção nas palavras da mesma versão | A preparação mantém ambos os destinos de controle e o emissor opera sobre as palavras do buffer nativo. O módulo de teste produzido pelo recompilador passou 320 verificações Vulkan. | MATCH da fixture. O ganho de timeline e as saídas em gameplay aguardam comparação à #902. |

## #902 — recursos consumidos pela tabela compartilhada

| Aresta | Evidência | Estado |
|---|---|---|
| Condição da CPU → espera da mesma página | `0x208880320`: 201 cobranças na #901 e zero no recorte #902. `c32e209b1c986a3b` é cobrado pelo T# em `0x208880c10`; `b358b44018ddbcaf` pelo T# em `0x208880bf0`. A página ainda soma 20,10 ms/flip de duração atribuída. | MATCH do deslocamento entre leitores e endereços. Sem corte da tabela. |
| T# vivo → amostragem | A carga de oito DWORDs no PC `0x13c` do VS alimenta `image_sample_lz` 3D no PC `0x148`. No CS, a carga no PC `0x280` alimenta a amostragem no PC `0x2b4`. O teste do bit 10 do DWORD 196 também está na ISA dos dois leitores. | MATCH entre a função da tabela e o código guest. Faltam os T# vivos nas versões lentas e a seleção equivalente no renderer. |
| T# completo da versão viva → imagem Vulkan | Protótipo Vulkan compara os oito DWORDs completos, usa duas imagens 3D e verifica a saída de ambos os leitores e a impressão digital dos 796 DWORDs. O único readback mede o resultado final do teste. | MATCH do protótipo. Integração e cobertura de todos os consumidores permanecem abertas. |

## Após a #901 — coleta, preparação e faixa compartilhada

| Aresta | Evidência | Estado |
|---|---|---|
| Retirada de buffers limpos → espera do coletor | O corpo do coletor anterior registra readbacks antes dos itens limpos na mesma lista. O novo corta 128 readbacks do cenário sintético com testemunhas limpas suficientes e conserva a publicação quando faltam candidatos limpos. | DIVERGENCE corrigida no replay. As 46 esperas da #901 não têm subtipo. |
| Palavras de metadados → upload e índice do descritor | Teste com bytes previstos por uploads independentes, diferenças no conteúdo e troca de tick que reaproveita o índice do anel. | MATCH local em 65.536 solicitações. A frequência do reaproveitamento no aparelho está aberta. |
| Palavra em `0x208880320` → seleção de recursos → espera da faixa | `0x15` e `0x25` avaliaram a versão da palavra na CPU, na mesma página da matriz do `0x35`. A execução local conserva o resultado nos casos equivalentes e nos casos em que os dois resultados mudam recursos. | INCOMPLETE para esses consumidores no Android. A aquisição já existente inclui os dois códigos guest. |

## #894 — dependência do descritor de escrita no 0x15

No ZIP `190429`, a sessão Normal da revisão `448676a` forneceu 112 bytes
da ISA guest com XXH3 `7cbb6b7bf8165d80`. O LLVM gfx1010 decodificou:

| PC | Operação e dependência |
|---|---|
| `0x0c` | `s_load_dwordx4 s[0:3], s[0:1]` lê a entrada que fornece o ponteiro em `s[2:3]`. |
| `0x18` | `s_load_dwordx2 vcc, s[0:1]` lê os limites que controlam as máscaras dos dois stores. |
| `0x20` | `s_load_dwordx4 s[0:3], s[2:3], 0x2a0` lê todo o V# do destino. A leitura cara é seu DWORD inicial, índice 168 em `0x20ed7fcb0`. |
| `0x40`, `0x60` | `buffer_store_format_x` escreve zeros usando o mesmo V#. Os índices são `v0 + 0x2000` e `v0 * 8 + 3`, sob suas respectivas máscaras. |

Os quatro DWORDs iniciais capturados (um por chamada) foram `0907b020`.
O candidato foi `22e0328668b00aa3`, com a cobertura de quatro bytes no
tick observado e faixa iniciada em `0x20ed7fcb0`, 720 bytes. Os pares
escritor/leitor foram 32829/32834, 32884/32889, 33104/33109 e 33159/33164.
O comparador não tinha referência do produtor válida para nenhum dos
quatro pares. A decodificação fecha o uso de destino. A autoridade sobre
o V# completo e a previsão do valor na versão do escritor seguem abertas.

Nem os DWORDs 168–171 nem sua associação módulo-período são certificados
pela envoltória conservadora atual nos períodos 2–180. Por exemplo, no
período 180 o intervalo corrigido admite quocientes 0 e 1 no índice 168.
Isso bloqueia a substituição pelo resto simples. O teste offline percorreu
135.880.624 combinações da envoltória para essa faixa. Os casos adversos
do modelo não demonstram divergência real no Android.

O caminho nativo de folhas SRT exclui operandos de descritor. O caminho
BDA indireto atual recusa stores formatados. Além disso, a contabilização
de páginas escritas em BDA usa `CollectBdaWrites()`, que espera pelo tick
da GPU. O próximo contrato exige o V# completo e sua autoria no mesmo
despacho, formato/stride/limites e conjunto de destinos autorizados. Uma
seleção na GPU pode evitar a espera se os buffers candidatos puderem ser
rastreados antecipadamente, com as mesmas garantias de escrita.

O replay Vulkan local implementou esse arranjo com destinos R32_UINT
sintéticos, o primeiro DWORD observado e as duas expressões de índice
da ISA. Foram 13 casos e 234.000 DWORDs de saída coincidentes com a
referência de CPU, incluindo igualdade das quatro palavras, limites,
descritor nulo e mutação de cada palavra. A transferência que publica
o descritor e o despacho foram registrados juntos, sem leitura CPU
intermediária. Isso valida a seleção entre destinos pré-preparados,
sem demonstrar que os destinos reais da captura podem ser preparados.
Para período 180, o enumerador de domínios existente gera só os
quatro índices 168–171 juntos ou quatro leituras fora de faixa;
o período dos quatro escritores tardios ainda é desconhecido.

A aquisição local agora reaproveita o V# já materializado pelo
despacho. Só junta os 16 bytes com uma leitura lenta que ocorreu
naquela preparação, com o mesmo DWORD inicial. A versão do escritor
é verificada separadamente para cobrir todos os 16 bytes, inclusive
uma escrita sobreposta no último DWORD. O comparador recusa amostras
de outro tick ou sem cobertura. O protótipo permanece fora da rota
de produção e nenhum APK foi disparado nesta etapa.

## #893 — dados para manter as leituras na GPU

Comparação nas seis janelas finais de carga de cada captura, com o mesmo
aparelho, resolução 1280×720, driver e versão do jogo. Câmera e quadros
idênticos não estão demonstrados.

| Revisão | Flips | Janela | Tempo por flip |
|---|---:|---:|---:|
| #823 `e50571d` | 140 | 30,378 s | 216,99 ms |
| `cb3877d` | 143 | 30,579 s | 213,84 ms |
| #883 `6a3609c` | 131 | 30,454 s | 232,47 ms |
| #891 `86d1709` | 110 | 30,406 s | 276,42 ms |
| #893 `09a2b22` | 133 | 31,338 s | 235,62 ms |

No recorte da #893, as últimas 30 janelas de espera cobrem 31,306 s.
O download soma 31,25 ms/flip. Ele inclui 23,01 ms do 0x15, 4,28 ms
do 0x25 e 3,93 ms do 0x35. Os valores de 0x16 e 0x2D ficaram em
0,02 e 0,01 ms/flip. A espera do 0x25 se divide em 3,77 ms no leitor
de branch e 0,51 ms no leitor SRT. Não somar os subtotais ao total.

| Aresta | Evidência no mesmo endereço | Decisão |
|---|---|---|
| 0x15 / `7cbb6b7bf8165d80` / `0x20ed7ff50` / 4 bytes | 134 chamadas atribuídas, 2,908 s. Todos os 30 registros agregados mostram o último tick escritor do intervalo cinco ticks antes da leitura. Exemplo `36220 → 36225`. | A exportação normal registra ticks, sem os bytes da ISA, o uso SSA, os dados do despacho ou a identidade do último escritor dos quatro bytes. O endereço cai a +672 de `0x20ed7fcb0`, sem prova de que o mesmo produtor o escreveu. |
| 0x25 / branch | 3,77 ms/flip no leitor de controle. | Identificar se o valor escolhe trabalho de GPU ou muda descodificação/estado PM4. A rota de folhas SRT não pode substituir um predicado host. |
| 0x35 / SRT | 3,93 ms/flip. Os pares quentes recorrentes incluem `ee9ce9e1fe74d658` / `0x2088806c4` e `acae9f33e95dd9c9` / `0x208880a10`. | Provar usos e autoria por intervalo antes de ampliar o caminho nativo, mantendo a testemunha principal no 0x15. |

O ZIP `182219` contém duas sessões da #893. A sessão anterior reproduziu
172 chamadas da testemunha com 2,898 s atribuídos. Um par explícito
registrou escritor `47854` e leitor `47859`. A sessão F não registrou o
consumidor e nenhum dos 100 binários guest do ZIP produz o XXH3 dele,
inclusive sob outro nome. Essa tentativa não respondeu à aresta ativa.

O coletor local reserva espaço para a ISA de `7cbb6b7bf8165d80` no lookup
e captura até quatro ocorrências lentas na mesma sessão Normal. Registra
os SGPRs, os quatro bytes já entregues à CPU, o intervalo do candidato,
os ticks e a cobertura por byte. Quando existe registro certificado de
`22e03286` com o mesmo buffer, faixa, mapeamento e tick, registra também
o valor calculado para comparação. Um candidato sem toda a cobertura
ou com escritas concorrentes não constitui prova. O ZIP usa o log original.
Ainda falta executar o coletor no aparelho.

## Regressão da #891 na leitura coerente

| Seis janelas finais de carga | 6a3609c | 86d1709 |
|---|---:|---:|
| Flips | 131 | 110 |
| Tempo por flip | 232,47 ms | 276,42 ms |
| Espera de download por flip nas 30 janelas finais | 26,81 ms | 23,63 ms |
| Espera de download 0x2D por flip | 4,37 ms | 0,05 ms |
| Custo amostrado de leitura coerente nos pacotes 1/128 | 38,726 ms | 56,152 ms |

As configurações de lançamento conferem. Os ZIPs permitem comparar
janelas de carga e endereços, sem confirmar quadros idênticos. Os totais
amostrados são descritivos e não são somados às esperas de timeline.

A #891 registrou pelo menos 16.777.216 recusas de leitura exata. A
ordem antiga consultava o produtor antes de testar a autoridade do
backing limpo. O replay do trecho de produção verifica zero sondagens
exatas em 16.777.216 leituras limpas e preserva o hit e a recusa em
memória modificada pela GPU. Leituras escalares comuns sem evidência de
custo também ficam fora do caminho de certificação.

Todas as amostras de admissão de sampler na #891 registraram um único
candidato. A materialização agora vincula esse descritor comprovado como
sampler ordinário, registra os quatro DWORDs para revalidação e conserva
seleção nativa quando houver dois ou mais. Em 1.024 draws estáveis, o
teste exige um só espelho, 1.023 reutilizações, um probe de 16 bytes por
revalidação, zero SSBO adicional e substituição do sampler após mudança
do primeiro DWORD. O ganho total em gameplay segue em aberto.

## Autoria e seleção do sampler após a captura de 6a3609c

| Operação | Referência | Resultado |
|---|---|---|
| `22e03286` → leitura de 4 ou 16 bytes | Último escritor de cada byte | Rejeição de DWORD parcialmente sobrescrito e de lacunas, mais 880.000 comparações locais sem divergência. |
| `22e03286` → `d9a54cb7` / `3265b01e` | Descritor de quatro DWORDs carregado pela ISA guest | `d9a54cb7` carrega +0xc0 e amostra nos PCs 0x74 e 0x174. `3265b01e` usa +0xa0 e +0xc0. O emissor de produção passou em 12 amostragens Vulkan sintéticas no Lavapipe, com três samplers e alteração de um DWORD por vez. As decisões da revisão nova no driver Android ainda precisam de captura. |
| `22e03286` → `87f8e2ab`, 796 DWORDs | ISA guest do mesmo shader na captura | O load de s[10:11]+0x2a8 no PC 0x64 fornece o DWORD 170 e o seguinte às multiplicações em 0x90 e 0x8c. A revisão capturada registrou admissão de dois escalares nativos. |

Na captura de 6a3609c, os últimos 30 relatórios de espera abrangem 30,455 s
e somam 3,512 s de download. O 0x15 responde por 1,797 s e o 0x2d por
0,572 s. O maior leitor atribuído no 0x15 é `7cbb6b7bf8165d80`, em
`0x20ed7ff50`, com 1,632 s atribuídos nesse intervalo. Falta o destino
SSA desse load para decidir se pode usar entrega nativa ou exige
especialização. A captura não inclui a revisão que habilita os dois
tamanhos no ponto real de despacho.

O teste Vulkan antes do APK executou três versões consecutivas dos quatro
DWORDs no mesmo lote. A referência conferiu 36 amostragens e 48 canários
nos formatos de 180 e 796 DWORDs, com deslocamentos +160, +192 e +680.
O sampler em +680 é sintético. O uso observado em 87f8e2ab permanece um
escalar. A captura no Android mede as admissões e as esperas após a entrega.

## Dependência CPU da SRT gráfica

| Operação | Referência independente | Evidência |
|---|---|---|
| Escritor no lote aberto → SRT consumida no draw | Publicar a página e ler os DWORDs do backing | O snapshot GPU registrou os mesmos bytes, inclusive zero válido, antes de uma sobrescrita posterior no mesmo tick. O caminho elegível eliminou o submit síncrono local. |
| Materialização → bindings | Materializador original e descritor `FlattenedSrt` | O plano admite a cópia para valores exclusivos do shader. Os controles de dependência de descritor e intervalo descontínuo conservaram a leitura CPU. |

O contrato foi exercitado no host, inclusive com cópias Vulkan, e a captura
agregada de gameplay não determina quantos draws o satisfazem. O teste
no aparelho não faz parte do critério de compilação e entrega.

## Build #807 — contratos locais em integração

Contrato ativo: a mesma materialização serial deve conservar snapshot,
especialização, log semântico e autoridade dos bytes ao compor quatro mudanças.

| Operação | Condição preservada | Certificado local |
|---|---|---|
| Capture (`54799b7`) | Capacidade pura e `userdata` atravessam wrappers; observadores mantêm campos e ordem originais | `ObservedFunctional`: snapshots, publicações, logs, composição de wrappers e recusas |
| Ponteiro aninhado já resolvido | Identidade das expressões, duas metades concluídas no contexto/geração atuais; nenhuma avaliação antecipada | `NestedFunctional` e `MemoStateFunctional`: rotação, políticas de leitor, estados incompletos/stale e mutações de userdata |
| Inline IR (`4b4743c`) | Trinta definições `Value`/`Inst` com corpos e layout idênticos | Conferência de definições e regressões de materialização, aritmética e clean batch nos dois modos exatos |
| Readback concluído (`c90941b`) | Writer exato concluído, memória coerente, execução serial e ausência de publicação pendente; backing/dirty/proteção intactos | Quarenta controles do corpo de produção e três mutações inseguras rejeitadas |

`SrtCapturedFields` e `SrtNestedFields` podem se sobrepor; não somar suas
contagens. Preservar dirty no readback pode aumentar misses da memo. O saldo de
desempenho permanece condicionado à cobertura e ao tempo total no aparelho.
Os agrupamentos novos ficam disponíveis por opt-in devido ao custo observado
em recusas repetidas. A decisão no aparelho começa pelo readback concluído,
com o agrupamento adicional desligado.
Compilação, assinatura e auditoria do APK final estão pendentes. Nenhum novo
ramo visual eliminado; os resultados host não certificam FPS ou Vulkan.

[Fontes, testes e limites do conjunto](DEMONS_807_RESOURCE_REVIEW.md).

## Build #806 — integração compilada e auditada

A retirada do lote #804 foi publicada em `5905c3e` sem build. Essa revisão
é o checkpoint de identidade da #802; a árvore ativa passa a incluir três
mudanças novas, com validação própria, sem reativar o lote retirado.

| Operação | Contrato ativo | Prova local | Verificação de integração |
|---|---|---|---|
| Receitas escalares (`5cd7899`) | Mesmos valores atuais, memo e ordem dos leitores; condições conservam suas fronteiras | Materializador real, ponteiros rotativos, branches, strict/stateful, falhas e orçamento de nós | Comparação da árvore combinada com a #802 congelada |
| Replay do log exato (`f6c0f08`) | Prova limpa sobre intervalo de uma página; recusa conserva fragmentos originais, diferença de conteúdo invalida imediatamente | Mutex/ownership, gaps, mudança do último byte, ponteiro ancestral e churn/admissão | Hit e stale inicial/intermediário/final no caminho completo |
| Leituras do miss (`564fe38`) | Somente cargas diretas independentes e ordinárias; bytes atuais, limites de página e ordem preservados | 6.480 comparações, tabelas grandes, logs completos, leitores com estado e sequência de memo | Composição com a validação exata e as receitas |
| Atribuição de espera | Mesma ordem de Submit/Wait; causas particionam cada família e subconjunto de tick corrente | Relógio controlado, causas, nesting, reset, concorrência e modo desligado | CI aprovado; cobertura no aparelho ainda precisa ser medida |

A integração `9ba659cd3bd389ac449168a1670e47f019c7086d` gerou o APK #806.
[CI #806](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46560322427)
concluiu os três jobs com sucesso: checks rápidos, APK e regressões nativas.
Passaram 11 CTests de áudio/memória e oito de shader, incluindo os quatro
casos novos de intervalos e atribuição de espera. O APK foi baixado e
auditado: núcleo correto, versão instalável, dependências e assinatura V2
com o mesmo certificado das versões anteriores. A identidade completa
está no registro de entrega do contrato detalhado abaixo.

Nenhum novo ramo visual eliminado. Os certificados acima são locais. A
build composta precisa confirmar cobertura, equivalência visual e redução
do tempo total no aparelho. Contadores TLS amostrados distinguem receita,
validação ampla e leituras amplas no miss; não são medidores de GPU busy.

[Contratos e limites do conjunto](DEMONS_BOUNDED_RESOURCE_REVIEW.md).

## Checkpoint histórico de recuperação — identidade de produção da #802

A revisão `5905c3e` restaurou integralmente `src`, `android`, `CMakeLists.txt` e
`tests` ao estado de `8862100` (continuidade documental em `7de897d`).
Projeção da chave, capacidade adaptativa e folhas SRT GPU do lote #804 são
retiradas em conjunto. A preparação serial, coerência e política exata da
#802 foram restabelecidas como base.

O contrato de recuperação é identidade dos arquivos e dos 877 inputs
nativos, não a atribuição de um custo individual a cada mudança retirada.
A seleção de testes volta à #802; permanece apenas o gate de CI que permite
validações futuras sem outro APK. O mecanismo original de cache nativo não
foi alterado e só pode reutilizar bibliotecas se chave e hashes coincidirem.

Compilação, assinatura e comportamento no aparelho têm verificações próprias.
Nenhum novo ramo visual eliminado. A análise do lote #804 abaixo é histórica.

## Build #804 — identidade exata e leituras híbridas

Revisões individuais publicadas sem build: `f403e19` (projeção de
dependências), `24d1a97` (capacidade limitada) e `a1f7a04` (leituras limpas
agrupadas e folhas aninhadas residentes). Os três pushes usaram `[skip ci]`
e não iniciaram workflows. A integração `99ef3cb` gerou somente o
[APK #804](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46546855002).
O APK foi baixado e teve assinatura V2, revisão do núcleo e proveniência
verificadas. O reparo `fdc0924` muda somente uma fixture e o roteamento do CI;
as árvores de produção são idênticas. A execução #805 passou os gates rápidos
e nativos, com 11 + 7 CTests, compilação de 707 casos em defaults e duas
configurações fast, e nove módulos SRT validados pelo SPIRV-Tools. O job de
APK ficou `skipped`.

| Operação | Contrato | Prova local | Pendente |
|---|---|---|---|
| Projeção da chave | Excluir somente entradas sem dependência CPU; preservar bytes, ponteiros relevantes e captura anterior aos callbacks | Materializador real, mutações de entrada, falhas, planos desconhecidos e troca de política | Cobertura e tempo total por flip no aparelho |
| Capacidade adaptativa | Crescer apenas para chaves expulsas recorrentes, dentro da reserva global | 32.768 comparações, streams, quota, devolução, entradas grandes e sanitizers | Distribuição real de chaves e pressão de memória |
| SRT híbrida | Blocos limpos mantêm leitura CPU; somente folhas aninhadas sem dependência CPU podem usar backing residente demonstrado no bind | Classificador, materializador, binder e emitter reais; fixtures de ordenação/ownership e nove módulos SPIRV-Tools aprovados no CI #805 | Cobertura, tempo e validação visual/Vulkan no aparelho |
| Publicação de backing | Cópia limpa recusa publicação pendente; espera coerente limitada a produtores sobrepostos | Corpos de produção, ticks aberto/submetido, mutex, não sobreposição e controles negativos | A fixture não comprova ocorrência em gameplay |

Nenhum novo ramo visual eliminado. [Contratos, testes e limites do lote](DEMONS_SRT_HYBRID_REVIEW.md).

## Build #802 — equivalência da materialização serial

Revisões individuais: `e4f3c63` (oráculo CFG), `77d98fa` (programa SRT) e
`005de6a` (provas de ausência de imagens). Os três pushes usaram `[skip ci]`
e não iniciaram workflows. A integração `8862100` acrescentou os testes ao
CI e gerou somente a [build #802](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46535218939).
Fast gate, regressões nativas e APK passaram. APK assinado, baixado e
auditado no core `8862100`, versionCode `902`.

| Operação | Contrato | Prova local | Pendente |
|---|---|---|---|
| Programa aritmético SRT | Mesmos valores, memo, specialization e sequência de leitores | Comparação com evaluator original, leitores stateful, falhas, unknown epochs, máscaras e reentrada limitada; testes integrados da #802 aprovados | Cobertura e custo agregado no aparelho |
| Intervalo sem imagem | Uma prova negativa exige ausência de qualquer imagem registrada na mesma geração | 640.000 comparações por byte, limites, aliases, efeitos de publicação e dois controles negativos | Cobertura real e balanço de hits/misses no aparelho |
| Oráculo CFG | Rejeitar enumeração inclusiva sem impedir fallback BDA autorizado | Modos BDA=0/1 isolados; ownership, ausência de enumeração e SPIR-V conferidos; shader_cfg aprovado na #802 | Nenhuma pendência local desse teste; gameplay tem escopo separado |

Contrato ativo: conservar a materialização com os mesmos leitores e dados
atuais. Os resultados são certificados host das operações exercitadas;
não eliminam um ramo visual. A aceitação de desempenho exige menor tempo
total por flip com equivalência visual. Baixa cobertura ou regressão do
cache de intervalos exige revisão independente dessa parte. O teste de CFG
é corrigido sem alterar o matcher de produção.

[Implementação, benchmarks e limites](DEMONS_SERIAL_EVALUATION_REVIEW.md).

## Build #801 — matriz local de validação

A continuidade sobre `aabb78e` preserva a preparação serial e a coerência.
As operações de desempenho abaixo não reinterpretam os contratos visuais
ou certificados anteriores, preservados no histórico fixado.

| Operação | Contrato | Prova local | Pendente |
|---|---|---|---|
| Prontidão de timeline | Tick aberto não é publicado como concluído; espera obrigatória e ordem de publicação permanecem | Corpos de produção, 157.080 estados, quatro cenários, dois controles negativos | Comparação pareada no aparelho |
| Chave do memo exato | Mesma sequência de palavras, hash e igualdade integral; captura anterior ao primeiro callback preservada | 200.000 layouts diferenciais e ResourceMaterializationTests, incluindo callbacks que alteram a entrada | Efeito em gameplay pareado |

O contrato ativo de integração deste lote é preservar as saídas dessas
operações enquanto se elimina trabalho serial redundante. O teste host
não certifica comportamento de driver, visibilidade de memória ou races.
Nenhum corte visual novo. APK 801 compilado, assinado, baixado e verificado
no core `251e6ea`. Fast gate e job do APK aprovados. O conjunto nativo
adicional falhou em `shader_cfg` na recusa do limite inclusivo de indução;
`resource_materialization` e `demons_souls_idle_arm64` passaram.
[Build e testes](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46524518528).

Decisão encaminhada à #802: atualizar a regressão de CFG para distinguir a recusa
do plano limitado e o fallback BDA válido. A reprodução nos dois modos
confirmou que o matcher de limites permanece correto. A próxima
otimização serial precisa conservar resultados e sequência de leitores.
A avaliação no aparelho compara estabilidade, equivalência visual e tempo
total por flip com os mesmos dados de entrada.

[Testes, referências e limites](DEMONS_798_PERFORMANCE_REVIEW.md).

## Histórico preservado

[Versão histórica completa em `aabb78e`](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/aabb78e4fe074bfc543651183632fd22e822235a/docs/android/DEMONS_CAUSAL_MATRIX.md).

A referência é imutável. As evidências, limites e decisões anteriores
continuam disponíveis nessa revisão; este resumo não os substitui nem
amplia seu alcance. Consulte essa versão antes de retomar uma aresta
histórica. O mesmo conteúdo pode ser recuperado no checkout com:

```sh
git show aabb78e4fe074bfc543651183632fd22e822235a:docs/android/DEMONS_CAUSAL_MATRIX.md
```

## PPSA01341 — opções de desempenho após a captura 810

Sete janelas, 136 flips em 35,479 s. A atribuição de download por opcode e a leitura escalar de bytes de um produtor concluído são selecionáveis por jogo. A projeção de registradores da chave exata e a reserva do grupo prime da PM4 têm controles independentes. A reserva inicia desligada. Nenhum ramo de divergência visual foi eliminado por esta alteração. A captura 810 não registra os consumidores por opcode, a residência por núcleo ou o ganho destas opções.

## Seguimento do diagnóstico 820 (d4ceee5)

Seis janelas da cena contêm 138 esperas do contador (29,10 ms/flip). Leituras de 0x2d somam 10,69 ms/flip. O candidato usa o seletor de sobreposição normal com recusa antes de qualquer mutação e reconhece o plano de stencil corrente do mesmo proprietário. O teste usa os dois pares endereço/tamanho observados com estados de cache modelados; o ZIP não identifica os candidatos vivos. Leituras SRT adjacentes no mesmo grupo podem compartilhar uma comparação dos bytes atuais. Para o PS d9a54cb7, a tentativa limitada aceita leitura ordinária já concluída sem esperar; controle, especialização e validação continuam exigindo dados limpos. Nenhum ramo de defeito visual eliminado. Cobertura e tempo por flip do candidato continuam sem captura.

## Espera do contador após a captura 821

A #821 registrou 140 esperas no tick atual e 29,51 ms/flip em 0x16. As nove recusas de imagem amostradas foram no índice 1, formato 100, nos endereços 0x282b60000 e 0x284c80000. A verificação agora aplica a mesma normalização de formato e aspecto de FindView ao proprietário corrente. O teste reproduz os dois intervalos com proprietários modelados e detecta a retirada da normalização.

## Releitura SRT de 796 palavras — 2 de dezembro

M3, captura 20261202-100928. O filtro no despacho excluía a tabela de 796 DWORDs antes da prova do produtor 22e0328668b00aa3. O teste dos índices 170, 180 e 48 admitiu 456, 436 e 700 períodos dos 795 exercitados. A queda de espera no aparelho permanece em aberto.


## #883 — contrato V4 de espera de downloads (02/12/2026)

Captura 20261202-144138, revisão 6a3609c. Aresta ativa M3/M7: descritor S# produzido por 22e0328668b00aa3, consumidor d9a54cb7b549b1b9, endereço 0x20ed7fd70, 4 bytes por leitura, registro de candidato com writer_tick=14325, reader_tick=14325, base 0x20ed7fcb0, 720 bytes, ambiguous=false. [DS_SRT_MIXED] admitiu 16 palavras com hot_word=false: a otimização não cobriu a leitura cara. O plano de iluminação tem 32 slots. A espera 0x15 do consumidor 7cbb6b7bf8165d80 em 0x20ed7ff50 é testemunha seguinte, não se declara o produtor desse endereço comprovado por mera proximidade. A amostra de tick 15445->15448 registra 83.035.937 ns/4 chamadas; é uma versão anterior na mesma fila de registro. O registro não contém a ISA completa desse consumidor.

Candidato host-only: S# completo com domínio finito dos quatro DWORDs; bind nativo de SSBO e seleção SPIR-V dos candidatos, sem publicação GPU->CPU quando a prova de autoridade é admitida. Domínio 180/796 palavras; 6.281 domínios, 858.663.696 avaliações de referência e 9.692 tuplas completas, máximo 25 candidatos nos casos exercitados, GCC e Clang. Header de certificado e domínio têm blobs b889d78087533a810544d4e729d766f974898fa3 e b0e46cd51e60be3aa48253b0226dde9ed9fdf253. Teste de faixa complementar: 5.844 espelhos, 3.710 leituras atômicas admitidas e 2.134 recusadas sem alteração da saída. Caso de controle n=180,p=180,índice=168 possui duas tuplas incluindo OOB zero: não usar cálculo CPU aproximado. Estes são certificados locais, não reprodução dos operandos reais da #883 nem prova de ganho em gameplay. A autoridade de entradas do produtor permanece bloqueada em recusas source_not_authoritative; a origem exata ainda deve ser confrontada, sem enfraquecer mapping/dirty/writer/alias.


## Consolidação pós-#922 — launcher/HUD e patches de efeitos (03/12/2026)

Base `afb35341`. Solicitação explícita: remover opções internas de DS e consolidar a configuração observada no launcher; restaurar névoa atmosférica e partículas de névoa anteriormente alteradas; cinco grupos gráficos opcionais; não acumular escala host sobre resolução interna própria de DS/UFC6. A revisão não altera os algoritmos de SRT/PM4, nem reabre os contratos causais V4. Capturas: quatro imagens do launcher e relato do usuário de que a névoa não trouxe ganho. Nenhuma causa de renderização/performance em gameplay é declarada eliminada; o controle anterior e as provas existentes permanecem no escopo original. Testes de migração e restauração de configuração, argumentos por título, disposição da HUD e guardas de patch são certificados locais; execução no dispositivo pendente. Verificar visualmente névoa restaurada e medir mesma cena/driver, e no UFC6 comparar placa de plateia original versus modo ampliado em mesma arena, sem deduzir ganho a partir da contagem de patches.


## Revisão completa do perfil, após feedback e print 1320452 (03/12/2026)

Correção de lançamento solicitada pelo usuário: FullGame/Skip Journey ON, DemoLoopA OFF, Skip first-boot prompts OFF; switch legado de idle OFF, com default nativo adaptativo intacto (não passar KYTY_DS_IDLE_BACKOFF=0 nem forçar 1). O print 1320453/1320454 comprova a seleção de PM4/SRT e o escalar OFF. Seis logs atuais distintos (135307, 144138, 120808, 174441, 185348, 202849) têm exatamente 58 envs iguais, 1280x720 de saída, Vulkan driver escolhido pelo usuário, sem GPU turbo, sem --render-scale, --tessellation, readback-linear-images=true, sync-raw-image-buffers=true, async-shaders=0 e vma-block-size=32. A captura 202849 confirma também 720p interno (dois sites aplicados) e sombras/partículas opcionais. O novo teste compara o argv real completo antes do --game-patch com essa referência, verifica a configuração FullGame em arquivo, a restauração da névoa e preserva escolhas individuais de patches antigos até mudança explícita de grupo. Não altera core, relógios, algoritmo de CPU/GPU ou assinatura. A HUD arrastável tem âncora por jogo, posição inicial na faixa livre superior e evita também a margem de toque. UFC6 recupera nome, ID e quatro bytesets originais, com add-on opcional. Nenhum ramo causal V4 de gameplay foi eliminado; o defeito de configuração do launcher está isolado pela comparação, a execução integrada no dispositivo permanece pendente.


## Pós-#926: melhorias gerais e UFC6 (03/12/2026)

Base d53ece9, perfil completo de DS, boot FullGame, 58 envs e HUD preservados. Interface: cartão vertical com capa maior e alvos de toque maiores, adaptado à altura real disponível; não muda a biblioteca, pasta, seleção de driver ou configurações salvas. UFC6 SELF fornecido SHA256 538d8cf0e03e17bb24454f128d6a0e960bd334ef38a75a1fa6e426e31a9ecf32. Novos opcionais, desligados por padrão: callback crowdFillAnim (VA 0x4a31260, referência fxandrei 8d40d8b2ad e scripts/patches/ufc6-no-crowd-fillanim-v1005.json; somente em conjunto com seis cortes anteriores); lens flare foreground (VA 0x758e4a2 e 0x758ef4d, metadata LensFlaresForegroundEnable -> offset 0x860; nome lensFlareCreateDrawJob em 0x9360017; manter retornos e saídas originais). As três assinaturas são únicas no segmento de código e mantêm o slide comum 0x3c1d0. Nenhum patch de tempo, física, lutadores, cabelo ou roupa. Native whitelist admite apenas grupos completos e combinação independente; os dois perfis anteriores são mantidos byte a byte. Upstream KytyPS5 4c971e6217079c7ec12fe67ffa4429fb802e9d7f: somente memo local de extração ResourceMaterialization (forwarded IR, índices de bloco, curto-circuito do booleano); não transplanta walker divergente. Upstream 61db2f8874d4a94fd2908a87cefa973ddc48ef6e: retirar logs por espera de event queue, manter timeout e erros. CapyPS5 37067b2701 e port28: a base já tem índice de usuários de memória e conjunto visitado; 6e963472c0 depende de MaterialKey ausente; não forçar transplante. O swizzle d3e325159e já está representado por branches no nosso código. Não reabrir contrato causal V4 ativo ou fan-out. Nenhum ramo de gameplay eliminado; validar imagem/estabilidade e CPU em A/B no UFC, medir compilação e latência no Android, não prometer FPS a partir da prova estática.


## Após #927 — UFC6 / interface (04/12/2026)
Captura KytyPS5-Plus-diagnostics-20261204-090257.zip, core 575c2f7, PPSA23566, 720p, Turnip V39 patched. Os dois efeitos novos constam como aplicados com sucesso, usuário rejeitou ganho; não constituem A/B pareado. Retirados dos perfis ativos e das seleções antigas; os dois cortes anteriores são preservados. 52 janelas com work>=20000: 52,41 s, 1.538.411 trabalhos, 61.127 idle submits de 67.963 totais (89,94%), PM4 CPU mediana 701,75 ms/s, timeline 247,55 ms/s, descriptor prepare 5,8 ms/s. Controle independente usa a política existente IdleMinWorkDefault=64, somente PPSA23566 opt-in: limite contábil hipotético de ~24.089 submits opcionais na mesma quantidade de trabalho (não previsão de tempo ou FPS); flushes obrigatórios intactos, proteção de pass existente. Próxima decisão: comparar a mesma luta/driver/resolução/plateia com 16 vs 64, exigir redução do custo total/flip sem corrupção ou piora, desativar se piorar. HUD Full em células fixas, fallback CPU do app identificado e GPU intervalar quando percentual é zero; capas preenchem a largura com banner local ou recorte proporcional. Nenhuma alteração nativa nem de assinatura, launch DS ou contrato V4; nenhum ramo causal DS cortado: captura é UFC6, não contém testemunha DS nova. Mantido contrato DS ativo anterior.


## Camera de performance e UFC6 apos #930/#931

Captura: KytyPS5-Plus-diagnostics-20261204-102154(1).zip; DS #930, UFC6 #931. UFC6 ultimas cinco janelas (combate): mediana 6,98 flips/s, 634,5 ms/s de CPU PM4, 315,6 ms/s de espera timeline, 250 submits, 123 ociosos, 28.770 trabalhos, 14,66 us de lookup de shader por amostra contra 0,90 us de alvo. A baixa de submits em relacao a #927 nao demonstrou ganho de FPS; nao repetir aumento de limiar nem reativar timeline. Novo caminho serial de memo puro, limitado a quatro entradas por source e com cooldown de 128 oportunidades, exige igualdade da chave e log de leituras externas vazio e completo; fallback integral em leituras/mapeamentos, sem suprimir sincronizacao. Medir hits/capture_walks, lookup e flips/s na mesma luta; KYTY_UFC6_PURE_SRT=0 reverte. A captura anterior nao prova frequencia dos hits. DS: patch opt-in da camera 35 graus para baixo, assinatura em tres sites v1.07 e cave externa validada; EBOOT SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. Hook apos interpolacao original, so sem entrada vertical e fora das flags de camera especial identificadas; preserva yaw e limites. Oraculo local x86: 4000 comparacoes executadas; teste Kotlin verifica bytes e recusa assinatura divergente. Nao e prova de ganho de FPS nem de compatibilidade em todas as transicoes. Nenhum ramo causal de defeito de renderizacao V4 foi cortado; camera e uma alteracao de jogabilidade solicitada, nao uma explicacao causal de albedo. Preservar contrato V4 anterior e sua proxima decisao. Para medir performance: mesmo save, posicao, driver, patches e resolucao, camera original versus inclinada; nao misturar cutscenes. Reverter toggle se comprometer controles/lock-on ou nao melhorar desempenho.


## Câmera inclinada após #932 (2026-12-04)

Base: db9dfc8ee4e6d633abca1602c5ded47a108041d7. Testemunha observada pelo usuário: câmera sobe/desce ao andar; ganho apenas parado. Não foi fornecida nova captura ZIP neste retorno. EBOOT PPSA01341 01.007.000 SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5, SELF text base 0xfe50. Em 196dd4/196ddc o guest salva pitch/yaw anterior em ctx+110/114. Em 18c8cc–18c8fb o guest reconstrói pitch com atan2 de target-eye, e 18d3e0 suaviza o pitch antes de gerar matriz. A #932 interpolava esse valor já perturbado; a correção interpola o snapshot anterior, antes da reconstrução. 18bef5–18bf02 mostra que ctx+118 se refere a qualquer eixo da entrada da câmera; ctx+120 é o eixo vertical (18d0d3), logo não excluir horizontal isolado. Em 196e4d–196e55 é copiado obj+90 em ctx+260; 18b4b6 fornece a transformação atual e 18c4da–18c4e2 usa a diferença para deslocar a câmera. Compensação experimental usa delta Y e comprimento XZ do deslocamento da referência, não uma normal de terreno: alvo 35° no plano, mínimo 20° subindo, máximo 45° descendo, interpolação 4/s com dt, limites nativos, fallback para movimento quase vertical, saltos grandes, valores não finitos. Ao parar o alvo volta a 35°. Entrada vertical, flags de câmera especial, lock-on/recentralização e caminho de colisão posterior não foram substituídos. Teste x86 independente: 12.000 casos e sequências 7/10/15/30/60 FPS, com perturbações de pitch nativo por quadro, rampa, descida, retorno e controle manual; os casos foram executados localmente. Sete probes read-only adicionais validam produtores e consumidor além dos três sites modificados. Nenhum ramo causal V4 de albedo/geometria foi eliminado: não há captura da mesma operação de renderização, e este contrato trata apenas da alteração opcional de câmera. Próxima validação: mesmo save, driver, resolução e patches, andar/correr em plano e escadas nos dois sentidos, liberar eixo vertical após comando, medir flips/s e verificar comportamento de lock-on/colisão; se a câmera continuar oscilando, rastrear a saída posterior (1901a1 e matriz efetivamente apresentada), sem remover a proteção de colisão por hipótese. Configurações e alterações UFC da #932 preservadas.

## Câmera após #933 — contrato local da base final (04/12/2026)

Base a5983c07a29e694738d8f53c35bd9110a0390a29, núcleo reutilizado db9dfc8; PPSA01341 v1.07, SELF SHA-256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. Capturas KytyPS5-Plus-diagnostics-20261204-114508(1).zip e -115719.zip. Sintoma do usuário: inclinação continua variando em movimento; custo de CPU cresce. Comparação descritiva de 60 janelas DS_PERF (índices zero-based 90..149), em 115719 previous=patch ativo, current=original, ambas idle_min=32: 487 flips/60,99s contra 653/60,37s; PM4 thread 76,12 contra 62,53 ms/flip; trabalhos 3333,02 contra 2647,62/flip; timeline 23,92 contra 26,03 ms/flip. Cenas não identificadas como iguais, ausência de perfil guest/FEX e GPU busy: não atribuir todo o custo PM4 à cave nem afirmar causalidade de FPS.

Contrato local: após 18d3e0 (hook antigo 18d49c), caminho normal chama 18db30, 18de20, 18f0d0. Em 18f98e, 18fc00 gera a base look-at de eye e target. Em 196f6f..196ff5 há atualização/colisão nativa adicional da posição; 196ffd chama 190c80 (finalização/reset de flags), seguido de 190dd0 (validação e fallback nativos). O ramo especial 18fff0 é anterior e pode pular a finalização normal, portanto não alterado. A orientação intermediária não é contrato sobre a base final. Retirar os três sites #933 e substituir exclusivamente CALL rel32 em 196ffd por cave 08000000, com oito testemunhas read-only, tail-jump para 190c80. Não alterar arquivo do jogo, save, campos pitch +130/+140, posição, direção horizontal, alvo, flags, colisão ou código do core. Em neutral vertical e base horizontal unitária, H=(-Rz,0,Rx); U=(sin35*Hx,cos35,sin35*Hz,0); F=(cos35*Hx,-sin35,cos35*Hz,0). Senos/cossenos pré-calculados. Guardas de modos/limites/transição, eixo vertical, base degenerada e NaN; retorno imediato a 35 graus ao soltar eixo; posição nativa acompanha desnível, sem compensação angular experimental por velocidade. Sem sqrt/div/trig adicionados; 352 bytes vs 516, sem promessa de economia em ms. O comparador executável x86 (12.000 casos + 1.464 poses de movimento a 7/10/15/30/60 FPS) passou tanto com stub ABI quanto com rotinas originais 18fc00, 190c80 e 190dd0 do SELF local. Para entradas neutras válidas, saída angular constante e posição/right/restante objeto idênticos; casos de bypass comparam bytes completos inclusive recuperação nativa. Testa a operação local, não o percurso integral em Android/FEX.

MATCH local do contrato da base final; nenhum ramo causal V4 do defeito de renderização cortado: faltam identidade temporal dos draws, operandos e saída efetiva de gameplay. Não declarar efeito de visibilidade, custo de CPU ou FPS até comparação pareada no mesmo save, percurso, driver, resolução e flags. Próxima decisão: se estabilizar movimento e reduzir trabalhos/flip sem perda de jogabilidade, manter; se não, observar base efetivamente consumida pelo renderer e condição de bypass, sem aumentar cálculo por quadro ou retirar colisão. Validação real de inclinação em escadas, lock-on, eixo vertical e enquadramento ainda pendente. Manter opção reversível, configurações e otimizações UFC/core intactas.


### #935 candidate — camera/idle cave collision and native target orbit (2026-12-04)

- **Observed divergence:** `KytyPS5-Plus-diagnostics-20261204-124049.zip`, #934 core 636d8ec, camera enabled: `[DS_IDLE] disabled: guest code cave not available`. Previous camera-off session: idle installed and counter reached 8,000,000 empty-job yields. #932/#933 camera-on captures reproduce the disable; camera-off capture 115719 has idle installed. Camera helper and idle thunk both requested guest page at EBOOT+0x08000000, size 0x4000. GamePatch allocates it first. This is a proven lost optimization, not evidence quantifying aggregate CPU or a guaranteed FPS gain. #934 compared with previous session also changed idle submit threshold (64 vs 32), scenes and ordered-flat SRT option, so aggregate counters are not controlled A/B.
- **First camera divergence:** #934 overwrote orientation after the native look-at while retaining old eye; target no longer necessarily lies on the view axis. Remove finalizer hook at 0x196ffd. At 0x18db5e, derive desired eye direction from original e0 minus actual c0; preserve XZ azimuth, set Y=hypot(X,Z)*tan(35deg), then use original radius and collision path 0x18db30/0x18de20. At 0x18f106, use existing native direct-update continuation 0x18f965 only if resolved f0 relative to c0 already has 34.5–35.5 degree slope, no vertical input, collision flag, special mode, transition or clamp update. All other cases retain original behavior. Native look-at 0x18fc00 constructs eye and basis together; no final matrix rewrite.
- **Implemented:** camera page moved to 0x08004000, native idle page unchanged. Native loader refuses a legacy plan writing into the idle cave; new camera must be external and fit one page. Exact original 2 hook signatures + 12 producer/consumer witnesses checked. Other title options unchanged.
- **Local certificates:** assembled 600-byte code; 2,000 randomized orbit inputs with fallback guards and page isolation; 1,464 moving/elevated target cases executed in original SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5 SELF 0x18db30 and 0x18f0d0/0x18fc00 on x86-64. Assert 35 degree orbit and radius 5; matrix axis intersects actual focus; direct-update result byte-identical to native forced direct path. These are local certificates, not Android gameplay or live collision certification. No other V4 rendering branches eliminated. Re-test same save/route/settings on device: both camera patch and idle installed in same log, target framed when moving, manual vertical/lock-on, collision/stairs, FPS and CPU per thread. Neutral direct path may change smoothing; real gameplay acceptance remains pending.

### #936 candidate — stable movement orbit, retain #935 idle fix (2026-12-04)

Base 54e9707, diagnostic KytyPS5-Plus-diagnostics-20261204-130533.zip. Camera patches applied and idle backoff installed; empty_job_yields reached 8,000,000, idle_min=64. User confirms CPU/focus problem resolved but neutral pitch still rises/falls while moving and settles only when stopped. The ZIP contains no per-frame camera operands; real oscillation is not yet causally closed. No change to unrelated render investigations or the core.

Local counterexample on the verified PPSA01341 01.007.000 SELF (SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5): desired eye f0 is at 35 degrees around c0, but #935 rejects direct update when either native range limit must increase (1a4 > 1a8 or 1b8 > 1bc). Native 18f15a..18f18e updates those fields, then the interpolation beginning at 18f1a2 mixes previous and desired eye. Eight reproduced old-patch cases yielded ~26.43–26.86 degrees rather than 35. Correct the local contract: keep every special/vertical-input/collision/transition/finite-direction guard, verify the collision-resolved f0, perform both original range clamps even when they require writes, then enter native direct update 18f965. Unordered comparisons fall back without partial stores. Also use byte +260 rather than word +260 at both hooks: +261 is parameter-profile selection (191e75 witness), not a lock-on flag; +262/+263 remain guarded. No added sqrt/divide, no final basis rotation; same guest pages, same native collision solver and idle core.

Local executable tests: 2,000 randomized synthetic orbits and bypass/NaN/collision/clamp checks, 1,464 original SELF orbit/look-at poses with changing target and elevation, 1,464 original SELF movement/clamp counterexamples with old native slow reference and patched output. In the latter, pitch within 0.002 degree of 35, exact clamp bytes equal to reference, f0 eye and focus retained. Host powf substitutes for the imported interpolation helper in the native slow-path oracle; not a full Android gameplay test. Two new producer/interpolation witnesses and expanded clamp witness; exact assembled patch 616 bytes, 16 signatures including hooks. Continue on-device confirmation using same camera setting, walking/running, stopped, turning, vertical input, slopes, walls and lock-on. Physical collision may legitimately require pitch changes. Do not assert FPS gain or complete gameplay resolution until measured.

### #937 candidate — close stable subject orbit (2026-12-04)

Base 2def0ef; diagnostic KytyPS5-Plus-diagnostics-20261204-132626.zip. User confirms #936 improved vertical stability but camera still moves focus away and enlarges the visible area during locomotion; asks for closer fixed distance. Backoff remains installed and counter reaches 6,000,000. No per-frame camera operands in ZIP: cannot prove all gameplay causes or compare FPS at identical poses.

Verified original PPSA01341 01.007.000 SELF (SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5): strings cp11_cameraParameter_Distance, cp11_cameraParameter_FreeDollyOffset and cp11_cameraPreemptiveZoom; camera parameter registration 1a6fcc, radius read 19248a and store 19263f into obj+17c. Constructor 191c04 copies a constant vector whose distance field is 4.0. 18b65b/18b66e publish native subject pivot obj+b0 and ctx+180; 18c48e..18c4b9 add a dynamic offset to b0, publish ctx+160 and obj+c0/d0. 18db30 computes desired eye around a sphere whose radius is obj+17c; 18fa5d can subsequently replace the radial distance from ctx+180 with obj+174. Thus preserving pitch alone does not constrain distance or focus relative to the subject. No FOV modification.

With the existing camera option enabled, normal neutral-input path at 18db5e anchors all relevant focus copies to the verified native subject pivot, translates e0 without changing its original relative direction, caps desired radius to min(native radius,3.0) (25% below the 4.0 constructor default), caps later native radial distance without lengthening closer values, and computes the 35-degree desired eye in one sqrt/divide, jumping to original store 18de04 before original collision 18de20. No change to original look-at or #936 range-clamp selector, except relocated constant displacements. Existing manual/special/transition guards remain; invalid pivot falls back to #936 pitch-only behavior. Four added byte witnesses (20 total); code cave 0x08004000, idle cave 0x08000000 unchanged. Exact assembled 1076 bytes SHA256 ba898b90a5004cbc089fb7d06ada240c67af377bfdb10b1349ce166d0907e404.

Executed local x86 tests: 3,000 random orbits and 24,000 special/manual guards, invalid pivot, collision-flag fallback and range updates; 2,400 simulated moving/elevated subject poses through actual SELF orbit, empty collision and look-at routines, with varied native radii and offsets, and radial override. Desired radius fixed at 3.0 when native request >=3.0, smaller native distances retained; final aim intersects native pivot, pitch error <0.004 degrees in tested poses. No real world collision queries or complete game replay, no claim of gameplay FPS gain. Keep same branch/core/UFC options; verify real walking/running, turning, stairs, walls, lock-on and manual release; allow physical collision to shorten radius. No additional V4 rendering branch eliminated; live camera operands remain missing.

### #938 candidate — eliminate persistent camera feedback without removing distance cap (2026-12-04)

Base 92f0d99; diagnostic KytyPS5-Plus-diagnostics-20261204-135130.zip: current session applied #937 camera sites, DS_IDLE installed and 2,000,000 yields; previous session #936 had 6,000,000 yields. User reports involuntary camera rotation. No live camera operands, so local counterexample is not claimed to be a complete gameplay trace.

DIVERGENCE in same-input local camera contract. Original SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. At 18c4da..18c52b the native translation producer reads persisted obj+e0 and writes e0 plus the current motion delta. 18c496..18c4b9 rebuilds the native focus, including its offset relative to b0. #937 translated e0 by minus the offset, then overwrote c0/d0/context+160. The subsequent frame restores the offset to c0 and carries forward the modified e0. With exact #937 bytes and the original translation slice executed for 240 consecutive poses (constant 0.05 horizontal focus offset, nonzero motion, zero requested yaw), the output deviates -71.493 degrees. Previous tests recreated e0 each frame and concealed the feedback. This is a reproduced local regression, not an inference of exact in-game degrees.

Correction: remove the #937 stable_orbit state writes entirely, restore #936 native direction and sphere-intersection path. Initial hook 18db5e reads obj+17c into caller-saved xmm15 (unused by the entire native leaf routine). Cap this register to 3.0 only in eligible neutral modes, finite radius <=64 and finite same-W ctx+160 minus ctx+180 offset length <=2.75. 18dce4 consumes this register instead of reading the original field. Preserve native radius otherwise and all smaller radii. 18fa5d similarly caps only the consumed radial scalar obj+174, with transition, manual, special and collision guards; no field write, no FOV changes. Retain #936 range clamps, original collision and look-at. Four hook signatures, 20 witnesses (24 total); same separate camera/idle pages; 1148 assembled bytes SHA256 b8b193c14ab8e4ae97fd40e4393e4c666195bdf505e712f8c191b2e44314f9b0. No new sqrt/div beyond #936 native orbit path. Focus remains the original game focus rather than forced b0; fallback for large offsets may exceed the cap.

Actual local execution: 3000 randomized radius cases, 24000 manual/special guard cases, zero changes to input object/context; 2400 native orbit cases with pitch and native yaw checks; 1200 native orbit/empty-collision/look-at/radial cases exactly equal to explicitly supplied capped-radius reference after restoring the two source scalar fields; 2400 consecutive native translation updates retaining e0, no yaw drift beyond 0.02 degree, pitch error <0.005 degree, radius 3 within 0.0002 units. Prior #937 counterexample fails that contract. Real collision queries, whole-game input producers and gameplay FPS are not validated here. No further V4 rendering branch eliminated. On-device decision: test same save with camera neutral while walking/turning and standing, manual/lock-on and walls; confirm no spinning and DS_IDLE still installed. Same core/branch/CI policy.

### #939 candidate — fixed subject radius and consistent look-at, without persistent feedback (2026-12-04)

Base 5145655; diagnostic KytyPS5-Plus-diagnostics-20261204-140819.zip, current session: all four #938 sites and separate cave applied; DS_IDLE installed and 3,000,000 empty-job yields. User observes distance variation again while walking. ZIP does not retain live camera operands or the actual projection/FOV, so the gameplay cause is not fully closed. Do not attribute global FPS to this comparison.

DIVERGENCE reproduced in the local contract: original PPSA01341 01.007.000 SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5 and exact #938 cave. #938 used min(native desired +17c,3) and min(interpolated +174,3); neither is a fixed radius. Native 18c48e..18c4b9 publishes moving offset focus; native 18f9a3..18fabd applies a second radial adjustment only to the matrix translation; 190d5f feeds actual distance into +174, while 18b8ca..18b8f5 uses previous native collision sample +2f8 to interpolate +174. 190730 samples actual obstacle distance, writes +2f8 (negative sentinel when disabled). In 480 synthetic collision-free moving poses with varied +17c/+174 and focus offsets, old #938 actual eye-to-pivot distance was 1.300050..3.000001; maximum perpendicular aim error relative to pivot 1.143178 units. This identifies a concrete local mechanism, not the actual per-frame values in the device log.

Correction: replace only the two original hooks 18db5e and 18f106; restore 18dce4 and 18fa5d unmodified (read-only witnesses). Before original collision, construct native f0 output from the original horizontal direction (e0-c0), the verified native subject pivot ctx+180 and fixed radius 3, pitch 35. No writes to persistent e0/c0/d0/ctx+160, +17c/+174. Allow shorter nonnegative finite preemptive sample +2f8 when native preemptive path enabled (ctx+10 present, ctx+74 bit 0x20); near-zero, invalid input or special/manual/transition modes fall back. At 18f106 certify post-collision f0 against the same pivot, expected radius and pitch; preserve both native range clamps, call original 18fc00 with pivot as transient look-at argument, store same native eye +100, continue at 18fac2. Skip dynamic radial history only for verified fixed pose; primary-collision flag retains original path, original later collision calls, finalization and NaN recovery remain. No FOV modifications, no persistent feedback, no additional core modifications. Separate cave at 0x08004000; 1580 assembled bytes SHA256 6b1fc5d6e6a620ca4f2f6657e11cba9c8e5df036687c406ded3ae2a0c8960b19. Two hooks and 30 witnesses.

Executable local results: 3000 neutral orbits, 3000 positive synthetic preemptive samples, 24000 mode guards, 9000 invalid pivot fallbacks. 4800 consecutive native translation/orbit/empty collision/look-at/finalizer/validation updates with persisted e0 and varying offsets/radii, final radius 2.999999..3.000001, max error radius 0.00000114, pitch 0.000017 degree, yaw relative to native direction 0.000032 degree, lateral/up aim error 0.00000035 units. Look-at matrix exactly equal to native look-at with independent target/eye reference. 1200 supplied preemptive-distance consumer cases, 240 resolved-collision fallback comparisons byte-identical to native camera. Host powf substitutes for the imported helper in the fallback oracle. No complete world raycast or full gameplay replay, no proof of actual FPS or fixed distance in every game mode. No V4 renderer branch eliminated. Next decision: gameplay in same save/route/driver with neutral manual axis, no obstacles and with walls/steps, check constant framing and no rotation; if still divergent, capture camera input/output and actual projection rather than change another unrelated parameter. Keep same branch and core; preserve native collision, manual camera and idle behavior.

### #940 acquisition — camera distance remains unstable in real #939 gameplay (2026-12-04)

Base 0917df8; diagnostic KytyPS5-Plus-diagnostics-20261204-142725.zip. Current session applied both #939 camera hooks and separate cave; DS_IDLE installed, empty_job_yields reached 5,000,000; previous session has #938 and 3,000,000 yields. User reports unchanged distance oscillation. ZIP has only last-launch, session/previous logs, process exits, profiling events and inventory; no per-update camera operands, collision flags/outputs or projection inputs. Local synthetic #939 certificate remains valid for its inputs, but does NOT describe the observed movement. INCOMPLETE at the live camera update; no V4 renderer branch eliminated.

Actual verified SELF control flow: 191d70 constructs context via 188640, branches at 191dc4 between full 196d40 and alternate 1926a0. Normal path 196f46 orbit, 196f4e collision, 196f56 view; 196f6f calls 1904f0, then two actual collision adjustments at 196fae/196fdc may modify obj+40 AFTER the tested view. 196ff5 preemptive sample; 196ffd finalizer clears modes; tail 190dd0 may restore saved matrix on invalid values. Outer 191e2a calls 190f50 before return. FOV/aspect inputs obj+50/+54 are read by 1bb590 (tan half angle, aspect, atan doubled); capture actual source inputs, not downstream renderer projection matrix. No evidence yet which live path causes the reported symptom. Do not repeat speculative camera modifications or override world collisions.

Acquisition only: preserve exact #939 1580-byte camera code. Seven verified CALL sites add a sampler in the same dedicated camera page, not the idle page. Guest code at +0x800; separate non-executable data page at EBOOT+0x08008000 with 64-byte header and eight 320-byte stage records; code payload 2818 bytes and data payload 2624 bytes. No writes to executable pages during acquisition; idle page and camera page remain independent. One sample per 16 context builds, atomic ownership by context, mask for missing stages; one host HLE call per complete sampled transaction, no background reader. Stages: 0 context constructed, 1 pre-orbit, 2 desired f0, 3 resolved f0 after collision, 4 view output, 5 after later collision/preemptive sample but before flag reset, 6 after validation, 7 outer output. Context and object identity, flags, input, time, pivot, focus, eye, basis, history, desired and resolved positions, source radii, actual preemptive distance, transition and projection inputs in raw bytes. Host validates installed cave pointer, magic, mask, logs bounded 640-character stage records to existing session.log. Diagnostic ZIP already exports session logs up to 16 MiB; parser refuses mixed/incomplete transactions. No FOV or gameplay change claimed. Added HLE callback and native rebuild are required only for evidence; sample overhead not measured in gameplay.

Executed local x86 sampler test: 513 transactions, 33 samples, exact 8 stage mask/values/identity, alternate mask and competing-context isolation; 1000 #939 original SELF orbit/empty collision/view/finalizer cases compared with/without wrapper, complete object/context bytes identical and traced eye matches output. The full game context builder, real raycasts, renderer projection and Android FEX are not reproduced. Seven original CALL bytes independently read from verified SELF. Active contract: compare stage1->2 (guard/desired orbit), 2->3 (primary collision), 3->4 (selector/zoom), 4->5 (late collision), 5->6 (validator), 6->7 (outer update) for the same context/seq; check projection input changes across same object during neutral motion. Missing stages report alternate/early path rather than falsely assuming ordinary camera. If divergence at a stage, reduce that exact operation using captured operands; if all normal outputs fixed, follow actual published transform/projection consumer rather than change orbit again. Collect standing, walking, running, stairs and walls in one session with neutral right stick. Existing branch/core behavior and idle patch preserved.

### #941 — first real camera divergence closed by #940 acquisition (2026-12-04)

Base 0a09f39; actual device capture KytyPS5-Plus-diagnostics-20261204-155142.zip. 31 complete mask=ff transactions, same camera object 0x275f81eb0, sequence 1..481, 56.62s. Seq1 initialization has special +12c=1; exclude from locomotion. Seq17..481: all 30 neutral vertical input, mode/transition zero, flags 0x1b3e7. DS_IDLE installed, 2,000,000 yields. Stage0 uninitialized context vectors are NOT valid geometry; use stage1 onward. Stage2 desired f0 has radius 2.676657..3.000006 and pitch 34.999917..35.000085; 29 near exactly 3, seq193 shorter native preemptive sample. Stage2->3 f0 is byte-identical in all 30. Stage3->4 eye changes to radius 2.732030..4.499996, pitch 15.77..35.00; lateral aim error up to ~0.525 units. Stages4->5->6->7 eye unchanged in all 30, and projection inputs constant (0.75049156 rad, 1.77777779 aspect, near .1, far 3000). Thus MATCH for orbit and primary collision output; DIVERGENCE at view selector in this actual trace, not FOV or later transforms. +298 byte=1 in all 30 BEFORE AND AFTER primary collision; #939/#940 cave at +19f cmp +298,0 / jne slow rejects the certified pose unconditionally. Native view then runs old interpolation and radial-history override (+174), measured final radius equal to that history within float tolerance. Do not infer that flag 1 means no collision; it can coexist with unchanged output.

Change only 32 machine-code bytes in #939 1580-byte cave, same hooks, addresses, projection, source positions and persistent fields. Accept +298 0 or 1 initially; radius/pitch/pivot/finite/mode checks still required; if fixed-pose certificate fails and flag nonzero, exact prior slow path. Preserve flag, preemptive shorter radius, native resolved f0, original look-at/clamps, later collisions, finalizer and validator. A new helper fits previously unused padding +380; code size unchanged. SHA256 012cf14b234df6b58501ab03d4c02ff78fe044d26ec3a04465e539da1cf0b257; original cave SHA256 6b1fc5d6e6a620ca4f2f6657e11cba9c8e5df036687c406ded3ae2a0c8960b19. Preserve #940 trace and non-executable data page for direct verification of same case, no change to CPU backoff/core semantics. Log marker DS_CAMERA940 identifies schema, not revision.

Actual local executable replay of captured stage3 operands using exact original SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5: 30/30 old selector slow -> new fixed, initial special direct unchanged. Native view output equals independent native look-at of captured resolved f0 and subject pivot byte for byte; eye radius 2.676657..3.000006, pitch 34.999917..35.000085, aim error <=0.00000017. 60 modified collision outcomes and 120 mode/invalid cases preserve slow path. Range clamps not present in capture; tested finite synthetic values and preserved exact expected stores. Pointer presence reproduced, not real world query. Native finalizer/validator executed locally and preserve eye. This closes actual selector divergence in local scope, not yet gameplay confirmation; do not claim real FPS gain or a V4 render branch eliminated. Next acquisition: identical save/route, compare stage3->4->7 and projection, confirm no zoom oscillation outside genuine obstacle contraction; if still divergent, follow the first actual changed stage. Do not change unrelated renderer settings or code.

### Pós-#941 — quatro patches do jogo, HUD e cortes de passes (04/12/2026)

Base 5509ffdf6a00d64b1554a5a60a7b9ffc0ce207fb; diagnóstico KytyPS5-Plus-diagnostics-20261204-160903(1).zip, sessão atual 5509ffd. 179 janelas DS_PERF com >=5 flips/s e >=1000 trabalhos: 2256 flips, 12,44 flips/s, PM4 thread 44,16 ms/flip, timeline 29,91 ms/flip, 2000,89 trabalhos/flip. Nas 36 janelas DS_COST com >=25 flips (2243 flips, amostragem 1/128), estimativas por flip: wait 20,33; SRT walk 13,64; coerência 7,50; pipeline 5,70; buffers 3,97; descriptors 3,01; materialize 1,38 ms. Últimas 60 janelas: 621 flips / 60,49 s, downloads 18,90 ms/flip, write fault 14,96, opcode 0x16 10,11 e 0x35 6,77. Os maiores leitores de espera agregada são bcbcc6ba1e68c974 (0x16) e aff9c7ef505c6253 (0x35); não há identidade do passe gráfico para esses hashes, GPU busy não medido. Não atribuir seu custo a sombras/água nem somar custos sobrepostos. Sem supressão de shader ou alteração de coerência por hipótese.

Contrato local dos cortes opcionais: SELF original PPSA01341 01.007.000 SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. Oclusão ambiente: registro 945e62/2441129, campo +10c, CMP/JNE 9cf314->9cf6fa sai antes de preparar o passe. SSR: registro 94d2fe/2407e0b, faixa inteira 1..256 em 94d314, transferência DWORD de +79c a +214 em bfb2f1; limitar a 32 apenas se atual >32, preserve limite menor. Água: simulação +929, registro 960536/24ec1a3, CMP/JE a6a3e9->a6a4b9; geometria independente +928, registro 9604b5/2470e12, CMP/JNE a0f67f->a0f799 evita preparação de superfície. Desabilitar ambos só sob patch de água; pode reduzir/desaparecer superfície visível. Mantém caminhos nativos de fallback, sem hooks novos por quadro; sem mudança de CPU/core, câmera, física deliberada, ou neblina. 1024 comparações executáveis x86 de instruções originais (256 por guarda e transferência), quatro registros/strings correspondentes; não é medição do ganho Android. Verificação dos registros, strings e consumidores exatos antes de mudar configs. Testes Kotlin de 16 combinações, restauração de perfil legado, limite SSR inferior, recusa de alteração externa e assinatura de consumidor divergente; resultados de CI ainda pendentes.

Quatro seleções independentes no launcher: sombras + AO/SSR, água + geometria, partículas, câmera #941. Retirar opções de decal/vento e demais seleções gráficas legadas independentes; restaurar seus efeitos originais sem ativação oculta. CPU agrupamento/lookup/SRT permanece obrigatória (KYTY_DS_SUBMIT_BATCH=1, KYTY_BIND_MEMO=11, KYTY_DS_IDLE_MIN32=1, KYTY_DS_LOOKUP_FAST=1 e KYTY_SRT_MEMO=1); preferências antigas e overrides conflitantes são filtrados. Guardar configurações de resolução e demais jogos. Botões superiores movidos para y=.19, 15,5% de margem no layout padrão, teste de seis aspect ratios; migração de layout versão 1 move somente os seis botões superiores acima da faixa e preserva X, escala, visibilidade e posições mais baixas. Sem alteração de fluxo de CI.

Nenhum ramo causal de defeito de renderização V4 cortado: capturas não têm temporização ou identidade individual dos passes. Contrato local de desvio/transferência validado, não desempenho comprovado. Na próxima captura, comparar mesmo percurso/save/driver/resolução e mesmas opções, desativando individualmente sombras e água; observar tempo/flip, trabalhos/flip e efeitos visuais, sem atribuir ganho a um único passe por correlação. Se qualidade/compatibilidade regredir, desligar grupo e restaurar arquivos originais; se não houver ganho, não declarar otimização eficaz. Preservado o contrato de câmera #941.

### Pós-#942 — corrigir a origem real dos dois controles CPU (04/12/2026)

Base 87793e5; ZIPs 165809 e 170206 confirmam core nativo 5509ffd, driver e resolução iguais à captura 160903(1) da #941, ambas as opções já ativas (`KYTY_DS_IDLE_MIN=64`, `KYTY_DS_SRT_ORDERED_FLAT=1` no final do last-launch; idle_min=64 no DS_PERF). Divergência de launcher: as duas opções restantes não são campos GameSettings, mas manifests PPSA01341/exterior64 e srtordered; GameSettingsDialog usa GamePresets.available e prepareLaunch reaplica os argumentos ao final. Corrigir o catálogo ativo e IDs efetivos, mover exatamente os dois valores para LaunchArgs.forGame, filtrar valores antigos/conflitantes de GameSettings e LaunchOptions.resolve. Preservar manifests para proveniência, não exibir/instalar nem aplicar os dois presets. Independente de fresh install, restauração, preferências antigas ou caixa baixa do title; testes das quatro combinações de seleção histórica, catálogo e argumentos após merge, e comparação das 60 variáveis. Nenhuma mudança nos quatro patches gráficos e nenhuma troca de branch/assinatura.

Últimas 60 janelas >=5 flips/s >=1000 trabalhos de cada sessão: #941 621 flips, 10,266 flips/s, 97,41 ms/flip; 3064,91 trabalhos/flip; PM4 thread 60,29 ms/flip; downloads 18,90; 0x16 10,11; 0x35 6,77; write fault 14,96. #942 165809: 745 flips, 12,339 flips/s, 81,05 ms/flip, 2293,60 trabalhos/flip; PM4 48,65; download 17,55; 0x16 0,07; 0x35 14,09; write fault 11,05. #942 170206: 667 flips, 11,007 flips/s, 90,85 ms/flip; 2299,01 trabalhos/flip; PM4 55,66; download 17,50; 0x16 0,08; 0x35 14,02; write fault 12,27. Mesmo core: ganho compatível com redução de trabalho guest, mas trajetórias não são replay idêntico. Nenhum ganho novo da emulação comprovado. Próxima testemunha de desempenho: 0x35, leitor aff9c7ef505c6253, 4 bytes em 0x2088800d0, produtor 22e0328668b00aa3, faixa 0x208880010+3184; ticks exemplares 108484 (165809) e 103943 (170206) com 152415625 e 128821042 ns/10 chamadas da janela, respectivamente. Capturas confirmam exact_snapshot de outras instâncias do produtor (796 palavras), e source_not_authoritative em ticks 4834/1109, mas não demonstram a primeira recusa para os ticks caros; `TryReadExactProducer` ainda retorna antes do log se não achar registro/span. Não afirmar que a recusa de fonte é a causa dos ticks caros, não relaxar coerência nem retirar shader. Sem corte de ramo causal V4 ou novo ganho nativo certificado; correção de launcher tem prova direta de origem e é independente desse gargalo. Câmera e diagnósticos da #941 preservados.

### Pós-#944 — caminho nativo da matriz de 796 DWORDs, sem novo patch gráfico

Capturas reabertas: KytyPS5-Plus-diagnostics-20261204-165809.zip e 170206.zip; session.log. 269 janelas com hot35 do mesmo VS aff9c7ef505c6253 e endereço 0x2088800d0; 21,456694212 s e 19,617970374 s agregados de espera atribuída ao leitor (não somar com timeline). Nas linhas hot exportadas, nenhum outro leitor da mesma página tem o mesmo primeiro tick registrado na janela; o log não retém todos os acessos. Leitura branch de b358b44018ddbcaf 0x208880320 na mesma página existe; política SlowSrtPages retém HostOperand para a página inteira. Isso comprova contraexemplo de seletividade do veto, não prova que cada recusa real veio dele. Código original do VS 304 bytes e do produtor 176 bytes capturados; plano real 32 slots, 18 folhas GPU-only, sem CFG/phi; SRT 13,09/13,81 e coerência 7,04/7,55 ms/flip estimados por 1/128 (33/34 janelas com >=25 flips). Primeiro tick quente exemplar 103943, produtor exato 22e0328668b00aa3, range 0x208880010+3184; primeiro DWORD +192. Registro de admissão aritmética não vinculado a todos os ticks; não inventar valores. A #944 já fixa exterior64/srtordered e mantém quatro patches.

Correção nativa em três pontos do mesmo contrato produtor->folha: (1) CopyExactProducerInput aceita bytes já concluídos do MESMO VkBuffer/offset host-coerente quando toda faixa está dirty e coberta pelo mesmo tick conhecido, sem esperar, publicar ou aceitar imagem concorrente; revalidar mapping/CPU/pending após cópia. Fallback antigo permanece. (2) Leitura ordinária do VS 0x35 na matriz faz até 16 DWORDs com UMA prova de ownership+versão, mantendo cálculo por DWORD e resultado atômico, e habilita batching de base aninhada apenas nesse plano. Não alterar clean replay/strict/branch, não ampliar readback ou escopo de outros jogos. (3) Caso a prova CPU falhe, somente as folhas já comprovadas por SSA, do escritor aberto de identidade/range exatos e medida real, podem usar o caminho nativo existente apesar do veto histórico de outro host operand na página. Mantém guardas de NativeSrtWordSource, HasExactWriterCoverage, mapeamento, publicação, CPU dirty, imagem e ordem; revalida no commit. Prefere leitura exata em vez de snapshot; se não houver proprietário/range/tick/capacidade, fallback original. Sem fan-out, sem desativar shader, sem novos gráficos, sem mudança de CI. A captura continua indicando modo exact_run, native_leaf, restore e serial_fallback com o tick, para separar a redução de espera de mero deslocamento. Testes de equivalência de todos os runs 1..16 no formato 796, 6 períodos e 3 padrões, recusa atômica, escopo de escritor. Resultado Android a medir; não atribuir 14 ms a ganho realizado, nem somar o custo de SRT com wait. Caso a espera permaneça, as novas recusas vinculadas ao writer apontam a próxima dependência; se desaparecer sem aumento de tempo/flip, comparar mesmas cenas, preservação de imagem e eventual migração para outro leitor. Nenhum ramo de defeito visual V4 cortado.

### Pós-#946 — fonte parcial e consumidores da matriz compartilhada

Captura 20261204-174406(1), core 6a090d6. O ZIP confirma exact_run>=16384 e native_leaf>=4096. Em 168 janelas o leitor ced3513fca739c65, 0x15, 0x20ed7fdf0 (4 bytes) aparece entre os hot: 25,250 s agregados em 1751 chamadas; d95ac098a977da71, 0x2D, 0x208880b10: 4,836 s, 254 chamadas em 131 janelas. São agregados das linhas hot da captura inteira, não custo exclusivo nem FPS. O primeiro pertence ao intervalo 0x20ed7fcb0+720 (offset 320), cujo sampler mirror foi admitido em ticks 51,119,434,26533. Segundo e outros consumidores acessam 0x208880010+3184, inclusive 0x15 b358b44018ddbcaf (+0xbe0), 0x35 6254880342eb8db4/ee9ce9e1fe74d658/61c1a9fca991c819 (+0x6b4), 0x38 d60f1ba105f5f71c (+0xc50). A #946 não retém a primeira recusa de cada tick caro, portanto não prova que toda a espera vem de source_not_authoritative ou da página HostOperand. Em tick 1101 há recusa source_not_authoritative da forma 180. O código recusa a tabela inteira se uma parte do input não for certificada, mesmo quando todos os índices do domínio do sampler são certificados. Contraexemplo local reproduzido em teste de 180 posições de recusa e 32400 verificações de palavras: não usar byte não provado como zero ou valor. Captura esparsa somente para a forma e destino 180 medidos; no máximo 17 provas menores após recusa integral, sem espera, usando o VkBuffer/offset original e guardas anteriores. Cada Word, domínio de sampler e candidato writable verifica a máscara de entrada; não altera o shader nem o fallback. Os demais leitores da matriz podem ignorar o veto de página somente para folha SSA já comprovada, record do produtor exato, mapping atual, cobertura exata da versão, guardas de owner/ordem e nova verificação no commit de snapshot. Preservar o caminho da #946 e todos os patches. Nova recusa do sampler quente tem motivo e ticks, limitada por amostragem. Teste executável local do helper passou (32400 verificações); testes integrados no CI necessários. Não há corte novo de ramo visual V4, pois o ZIP é de desempenho e não traz comparador de albedo/mesma testemunha. Medir em gameplay todos os opcodes, downloads totais, write faults e tempo/flip; MATCH de desempenho significa economia total sem transferência para outro consumidor, caso contrário identificar a primeira recusa do writer real e tratar sem relaxar autoridade. Meta de 2–3 ms/flip de downloads é alvo, não ganho comprovado.


### Pós-#948 — preservação de certificados por faixa e sombras UFC

ZIP 20261204-182838, core 86f9a87, últimas 60 janelas válidas: 707 flips / 60,378662 s, 85,40 ms/flip, download total 16,68 ms/flip vs 17,46 na #946. 0x15 12,95 vs 12,35; 0x2D 2,35 vs 3,63; 0x35 0,94 vs 1,14; 0x38 0,33 vs 0,26; 0x16 0,11 vs 0,09. Trajetória não é replay idêntico. Hot 0x15 ced3513fca739c65 em 0x20ed7fdf0 (sampler +320 da tabela de 180 DWORDs), 11,82 ms/flip. Recusas amostradas descriptor_scope e descriptor_no_record, não partial_domain; o primeiro motivo confundia tabela inativa e estado do recorder. Não atribuir a perda de todos os certificados à mesma causa. Contraexemplos locais concretos: escrita de 1 byte numa palavra não consumida descartava todos os 180/796 DWORDs; leitura de input bound era vetada por publicação prioritária disjunta. Novo InvalidateWritten envenena DWORDs sobrepostos, mantém as guardas de versão/mapping/owner e invalidação integral em unregister/CPU; ReadRange é atômico, espelho cacheado precisa de 4 DWORDs intactos. A cópia da fonte continua sem espera, verifica o ledger de publicação por faixa (callback não classificado é global), e revalida escritor/publicação. Fallback de sampler somente para o endereço quente e a matriz medida: 16 bytes reais de writer GPU concluído, sem submit/wait/publicação, com checks de autoridade antes/depois. Amostragem arm_target distingue ambas as tabelas; nenhum corte de ramo visual V4 provado, não somar esperas como ganhos. Testes de faixa, invalidade e versão; medir próximos logs com a mesma cena/patches.

UFC: patch independente noshadowmaps para PPSA23566, 11 assinaturas únicas conferidas no eboot de referência, 6 cópias de flags +0x221 ShadowmapsEnable e +0x235 TransparencyShadowmapsEnable e 5 desvios para o caminho disabled; não altera instruções de combate. Grupo completo exigido no loader, combinável com a plateia sem sobreposição. Não afirmar redução de CPU/FPS antes de gameplay. PlanarShadowEnable, categorias laterais e Pres_DisableRefereeVisLayerDuringFight encontrados na reflexão/registro, mas faltam os consumidores comprovados; não inventar patch para esses alvos. Sem mudança de CI, branch ou assinatura.


### Auditoria pós-#949 — portão de evidência antes de outra build

A #949 (bf0ef0e) compilou nativamente, mas falhou em Ufc6CrowdPatchTest: o catálogo esperado não incluía noshadowmaps. Esta proposta corrige a expectativa e acrescenta testes de seleção e combinação com os dois perfis da plateia, em ambas as ordens, e rejeição de duplicatas. A suíte Gradle ainda não foi executada sobre esta revisão. Não mover a branch nem disparar CI enquanto a investigação pedida estiver incompleta.

DS #948, ZIP 20261204-182838, SHA256 69572dfa887eab50ba9cceca5bb95904895272d4fd24891a3d9bb2bf9a6fa6ee: 22 recusas amostradas do endereço 0x20ed7fdf0, 16 descriptor_scope e 6 descriptor_no_record. Nove têm writer=current, portanto o fallback de leitura concluída não as resolve. 149 janelas hot15 do leitor ced3513fca739c65. Somente duas correspondências exatas entre ticks de recusa e registros hot agregados: writer/current 334/334 (483903332 ns, 7 chamadas) e 905/910 (166403907 ns, 2 chamadas). Não atribuir esses agregados a uma recusa individual. O ISA desse consumidor não aparece nos dez hashes DS_SRT_CODE; o produtor 22e0328668b00aa3 aparece, mas faltam operandos e descriptor de saída do mesmo despacho recusado. O balanço de ramos cortados continua zero para a causa dominante. Testes sintéticos de preservação de registro não demonstram qual perda ocorreu nos ticks reais; não afrouxar ownership ou mapping. Próximo contrato de prova: vincular cada tentativa de leitura ao writer, identidade da tabela, registro/invalidade, entrada e parâmetros do produtor, domínio e saída do mesmo despacho, sem espera adicional para o coletor. Nenhum ganho novo certificado.

UFC: no eboot de referência, 20 assinaturas originais únicas (9 anteriores + 11 de shadowmaps) no mesmo slide. Ensaio diferencial x86-64 isolado das instruções originais/patched: 256 estados de cada flag nos 11 pontos, 2816 casos aprovados; as cópias preservam os demais bytes, e os saltos selecionam o sucessor original desativado. Teste C++ ufc6_effect_patch_test passou 315216 casos. Isso prova o comportamento local das instruções e a validação de assinatura, não FPS nem execução completa da luta. PlanarShadowEnable em RenderingOverrides é BoolOverride (0 herdar, 1 ativar, 2 desativar), não um booleano simples; o enum de passagens WorldRenderType é distinto. UfcPlayerType separa Fighter, Referee, SidelineActor e RingGirl. Pres_DisableRefereeVisLayerDuringFight tem registro localizado, mas não foi comprovada a chamada que controla a visibilidade ativa em luta. Sem alterar ainda sombras planares, pessoal lateral e árbitro; faltam as ligações efetivas aos consumidores/ativos de apresentação. Não confundir metadados de reflexão ou animação de replay com execução de render. Manter o portão de evidência; sem APK novo e sem publicação nesta branch.


### #948 — retained same-version S# witness (staged, not built)
- **Active contract:** hot 0x15 reader `ced3513fca739c65`, descriptor 0x20ed7fdf0, 16 bytes, producer `22e0328668b00aa3`, 180-DWORD table. In #948, 22 refusals were sampled, nine on an open writer. The logs do not retain the same-version source/parameters/output or identify all intervening invalidations. The actual cause of those refusals is not certified. Branches eliminated for gameplay: **0**.
- Acquisition repair: detached candidate captures bound source, four parameters, and actual 16-byte GPU output in the original command sequence (96-version cap), separately tracks version and tick, and joins the consumer's original publication or singleton sampler. It makes no admission decision. Missing or overwritten data remains INCOMPLETE. An independent 180/180 comparator enumerates 7056 reciprocal seed/lane combinations and passed 80000 local C++ tests; local replay-parser test passed 7000 synthetic cases. The integrated GPU capture and Android build remain unvalidated.
- MATCH with an exact refusal identifies a failure of retention/admission, not arithmetic; DIVERGENCE requires distinguishing source-to-producer output from producer-to-consumer output. No claimed reduction in ms/flip. This is a staged acquisition candidate, not permission to generate the next performance build before the user's proof gate.
- UFC: only map shadows and transparency shadow maps are instruction-level validated. The remaining planar-shadow and actor/referee controls lack a certified runtime presentation consumer in the supplied assets; no speculative bypass applied. #949's launcher test fix remains staged. No branch update or APK.


### Next integrated APK — authorized combined UFC patches and #948 hot-sampler acquisition
- Contract active: `ced3513fca739c65` / 0x15 / 0x20ed7fdf0, producer `22e0328668b00aa3`, 180 words. #948 22 sampled refusals, nine open writer; 12.95 ms/flip in 0x15, 16.68 total. Offline replay cannot recover same-version operand bytes. No new branch eliminated. Retain #948 production behavior; the unmeasured #949 full-table invalidation refinement, range-priority relaxation, added scalar consumer and completed sampler fallback are removed from this diagnostic to avoid masking refusal. Only the more precise diagnostic reasons remain.
- Capture after verified dispatch and retag, actual native bindings and non-overlap checks, read-only input/params plus 16-byte output, original synchronous consumer publication or singleton mirror. Separate serial even at same tick, explicit invalidation and capture refusal, mapping and writer guards; no new Finish/Wait/Submit. At most 96 captures (188 DWORDs each). Local independent seed reference and 80000 version/compare cases, 7000 replay-parser controls. MATCH with refusal -> retention/admission; DIVERGENCE -> distinguish producer arithmetic from consumer version. Missing reference stays INCOMPLETE. The APK is diagnostic, not a certified download reduction; gameplay result pending.
- UFC: add independent opt-in maps of shadows (11 previously checked eboot sites), hide cameraman/security via the actual ShowSLCs/HideSLCs macro, referee presentation flag, and exclude LODs from planar-shadow view in five MeshLodGroup assets (GUID e4c441009d48259aa18579632f49565e, signature 1a4325a7, field +0x5f, raw +0x97; main-view field untouched). CAS original and result SHA256, update SHA1 resource entries in all four known referencing manifests, no permanent disk modifications, all selected extents preflight before enabling. Both AMPR and normal reads go through Common::File::Read. 5338 local C++ checks on actual sparse CAS extents across all seven masks and corruption/wrong-title controls; runtime consumption logged once per extent. Planar excludes the tested LOD groups only, not an assurance of all planar shadows gone; sideline covers cameraman/security only, not every judge/coach/photographer. Runtime visibility and FPS need gameplay confirmation. Preserve crowd options; no signature/CI policy change.


### Pós-#950 — correção de retenção de fonte e substituição dos patches UFC
- Captura 20261204-204258, logs/previous-session.log (DS; sessão atual de outro título). Testemunha 0x15 ced3513fca739c65 / 0x20ed7fdf0 / produtor 22e0328668b00aa3. 96 entradas/params/saídas GPU completas, params (180,180,1,0); source[80..83] igual à saída GPU em 96/96; 13 leituras aceitas e 30 recusadas com referência idêntica na publicação, 27 das 30 com escritor aberto. 31 source_not_authoritative, uma sem consumidor registrado. MATCH aritmético no escopo dos 96 despachos; **não** provar todas as entradas possíveis nem um ganho em gameplay. Nenhuma nova causa de albedo cortada. A aresta agora é a admissão da fonte nativa, não a fórmula.
- Correção: registrar as fontes/parâmetros antes da resolução de buffers do despacho reconhecido, guardar os bytes efetivos do upload para o owner exato, exigir versão/mapping, ausência de escrita GPU sobreposta, ausência de imagem/publicação e cobertura completa. Invalidar em CPU/GPU writes, registro, BDA e imagem. Sem espera/submit e sem hardcode dos valores observados. Ler também o caminho antigo clean com dependência de publicação por faixa em vez de fila global. O replay local de 96 entradas reais passou 768 casos de retenção/reconstrução/invalidação, mas não comprova que todo source_not_authoritative real era upload; fallback permanece. Próximo resultado acionável: admissão com DS_NATIVE_INPUT_PROOF + igualdade GPU/consumer e redução real de downloads, ou recusa e seguir o produtor da fonte específica. Não afirmar ganho antes do log. Corrigida declaração auxiliar de NoteHotSamplerPublication no fixture extraído que falhou na #950.
- UFC logs 203608/203828: overlays dos atores/LOD validados e consumidos, mas o usuário confirma ausência de efeito; 203912: grupo de 11 alterações de sombra aplicado e tela preta. Remover esse grupo do launcher, manter histórico. Substituir macro/flag por exclusão Main no prefab compartilhado SLC (array existente), limiar CullScreenArea 0.95 nos grupos específicos SLC/referee, e seis distâncias LOD x0.5 em cinco grupos; confirmar visualmente alcance de atores/árbitro, sem afirmar ocultação completa. Sombras: limitar os níveis Medium/High/Ultra de LocalLightShadowResolution ao Low original 256/188 no SportsRenderSettingsAsset deferredgameplay_upsampled; flags, inicialização e sentinelas preservadas. Não é desativação total. Sete recursos, dois manifestos, SHA256 originais/resultados, SHA1 por entrada. Teste C++ local de todos os 16 masks, 10290 leituras fragmentadas e hashes reais aprovados; não é prova de efeito em gameplay. Preservar opções independentes de plateia e configuração CI/assinatura.

### #951 / 0bfee38 — captures 212058 (DS) and 212354 (UFC); next contract
- DS: last 34 DS_PERF/DS_WAIT intervals, 34.24 s, 380 flips, 11.10 flips/s; 90.11 ms/flip. 0x15 13.84 ms/flip (SRT 13.74, branch 0.10), total downloads 18.77, write faults 13.29 (wait families may overlap). Across the full log hot15 b358b44018ddbcaf / 0x208880bf0: 24.27 s / 1867 hot-read observations, 75c33e9d0087944f / 0x208880990: 2.10 s / 158. Same producer 22e0328668b00aa3 / 796 words, table 0x208880010. 21 sampled source_not_authoritative refusals for that table, no DS_NATIVE_INPUT_PROOF hit in log. #951 only watched the 180-word table and capped upload retention at 180 words; this excludes the dominant 796-word table. Extend exact watched scope to 796 with unchanged owner/mapping/write guards, iterate only overlapping upload words. Local standalone Clang C++20 ASan/UBSan test: 7,996,160 independent byte/owner/partial-upload checks. Not proof of a gameplay speedup.
- Active contract: hot 0x15 b358b44018ddbcaf scalar lane 760 of 796/796. The reciprocal envelope permits source[760] or out-of-range (independently enumerate all seed/first-lane pairs; static assertion). Arithmetic refusals remain; do not replace a GPU word with guessed source or zero. Acquire at the existing synchronous download only, after exact writer, source availability, mapping and covered-copy checks; recheck writer/epoch/mapping at actual native publication, log source and observed, budget 96, no additional GPU copy/submit/wait. Local comparator/identity/coverage controls 786432 checks. Matching source, distinct zero, other or source-or-zero ambiguous are separate outcomes; missing evidence remains incomplete. Match with nonzero source identifies the observed candidate for that version, not a general arithmetic certificate; distinct zero calls for actual native seed/robust load path, other requires checking first arithmetic/transfer divergence. No new albedo cause eliminated. The captured #951 data do not contain the corresponding actual GPU word and cannot decide the ambiguity offline. Keep fallback and existing 180-word path.
- UFC: same core, mask 15, two CAS files validated, nine distinct consumed extents. Last 20 UFC6_PERF intervals: 20.12 s / 144 flips, 7.16 flips/s, 139.72 ms/flip; PM4 actual thread CPU 102.28 ms/flip, timeline 28.03 ms/flip. Fight reached, previous black-screen cut not enabled; logs cannot establish individual visibility or FPS gains vs matched baseline. Do not change the current guarded independent patches without new visual evidence; no CI or signing policy changes.


### 2026-12-04 #953 follow-up: exact period-796 seed (next APK pending gameplay)
Capture 214924, revision 10aea68: 95 same-version 0x15 scalar comparisons (producer 22e0328668b00aa3, reader b358b44018ddbcaf, 796 DWORD table 0x208880010, lane 760 at 0x208880bf0) match authoritative source 0x03636000; one incomplete, no divergence. This is a local MATCH, not an albedo branch cut. The independent reciprocal envelope includes an out-of-range case; observed equality alone does not justify replay. The new compiled shader selects the correctly rounded binary32 seed 5395687 only for period 796, exact raw ISA and a single matching multiply/IFLAG chain. Integer correction yields identity for all 796 in-range words. The compiled variant flag gates the existing ownership/mapping/source/writer proof, with generic arithmetic and download fallback elsewhere. No hard-coded source value or skipped dispatch. Next validation: compiled DS_MATRIX_SEED exact=1, same-scene 0x15 SRT download cost, no new render regression; if absent, inspect the actual IR chain and do not claim admission. No additional causal branch eliminated.

### #956 — leitura escalar de Demon’s Souls e visibilidade no UFC

Captura 223756, revisão 729961e, últimas 34 janelas: 389 flips em 34,329673 s. O consumidor b0667a3457482156 em 0x16 pediu quatro bytes em 0x20ed7fd70, deslocamento 0xc0 da tabela de 180 palavras. Esse par respondeu por 20,08 ms/flip. A entrada 48 tem resto certificado para período 180. A política anterior excluía 0x16 antes da verificação do produtor. Admitir somente esse consumidor, tamanho e posição, com as verificações existentes de versão, GPU, imagem e propriedade. Falta medir quantas leituras passam por todas elas e quanto tempo se recupera. Não foi demonstrada regressão causal entre cenas diferentes.

No UFC a captura 224038 confirma afinidade PM4 e consumo dos quatro blocos do controle de apresentação. O árbitro permaneceu visível. O substituto complementa esse controle no grafo exclusivo referee_fade_prefab. Duas conexões Show passam à porta Hide existente. A leitura fragmentada é comparada com o CAS original modificado apenas nas duas portas, incluindo os hashes no manifesto. Falta confirmar a visibilidade na luta.

### Regressão de desempenho das builds #956 e #958

Capturas 212058, 223756 e 231859. Nos últimos 60 intervalos DS_PERF, as taxas foram 11,40, 10,30 e 10,21 flips/s. O componente 0x16 da espera de download subiu de 0,10 para 20,15 e 12,01 ms/flip. As cenas não têm sincronização suficiente para atribuir toda a diferença a uma instrução. Restaurar conjuntamente os blobs de renderização, recompilação e testes da revisão 0bfee38 (#951). Não há novo corte causal em gameplay; a próxima comparação mede recuperação com mesmo save, percurso e câmera. As alterações do árbitro e da afinidade UFC permanecem.

UFC PPSA23566, captura 232123. 516 flips em 60,20 s, 8,57 flips/s. O último evento do anel HLE foi 409439702. Desligar o anel no perfil normal do UFC elimina a formatação e as escritas de diagnóstico na execução dos thunks. O custo eliminado é conhecido em operações; o efeito no tempo de quadro ainda precisa de medição no aparelho.


### #960 follow-up — DS V39 and measured 0x15 / UFC metadata (2026-12-05)

Baseline `33b0f87`, branch `investigate/ds-htile-origin-apk-20261125`. Reopened ZIPs 20261205-000356 (DS) and 20261204-235501 (UFC), both core 33b0f87 and Turnip V39. Last 60 reports per family: DS 724 flips / 60.42 s (11.98 flips/s), UFC 585 / 60.15 s (9.73 flips/s). DS hot15: shader b358b44018ddbcaf, read 4 bytes at 0x208880bf0, 721 recorded hits, 10.31 ms/flip; 0x15 total 10.36 ms/flip. UFC timeline metadata 29.02 ms/flip, total timeline 34.82 ms/flip. These overlapping wait scopes are not additive or guaranteed recovery.

Local V4 witness: #953 same-version producer 22e0328668b00aa3, 796 DWORD table at 0x208880010, word 760. 95 captured same-version reads matched source; earlier seed replacement #956 regressed 0x16 and was reverted. Keep original producer and fallback: this does not certify the ambiguous reciprocal domain, so a permanent exact 0x15 fast path is not claimed. New default-off experimental launcher option skips only direct 0x15 dispatch b358b44018ddbcaf before SRT materialization. The captured 864-byte shader has two 3D image stores and one 3D sample: outputs may be missing/stale, so never enable this automatically or treat omission as a correctness proof. Decision: compare same save/driver/camera, switch OFF vs ON, verify hot15 disappears and output remains acceptable; revert option on visual or stability regression. If OFF, keep investigating exact descriptor producer. No new causal branch eliminated.

DS launch forces KYTY_PACKED_INTERP=0 only for PPSA01341 (user-tested V39; actual #960 gameplay log reports packed_interp=false). Native barycentric path remains. Remove seven camera acquisition hooks and trace page while retaining original two functional hooks, 1580 code bytes and 30 independent witnesses. Hot sampler witness becomes opt-in (1,579 diagnostic log lines in the reviewed session); existing exact read proof stays independent. Added independent static water (retains geometry), SSR cap16 (never increases lower value) and experimental distant tessellation using existing EBOOT signatures, reversible configuration backup and unknown-edit refusal. Optional controls default OFF.

UFC: materialize only selected color metadata slices; no readback for CMASK when its only supported clear code cannot decode. For a recorded uniform GPU fill, skip a read solely if the entire selected range has exact native owner, writer tick, mapping, coverage and no competing image/CPU/pending publication, AND the known byte cannot decode into a supported clear. All decodable or unproved cases retain the original download/clear. GPU ownership remains authoritative for guest reads. Local g++ C++20 -Wall -Wextra -Werror test passed all 256 byte values, selected range and partial overwrite, changed mapping/owner, overflow, eviction, BDA reset and DS title/hash/opcode selection; the exact tested headers' blob hashes are 8be1c646df63d0285891d7a8755951b7120f8994 and 3e3cefbc1578f8a5439e889659e3432cdc608abc. Integrated regressions remain CI-gated under existing workflow. No FPS improvement claimed before new gameplay capture; measure UFC metadata wait, admitted proof and fallback, visual stability, and DS unchanged default-off shader behavior.


### #961 device results — 2026-12-05 00:42–00:45 BRT

Revision `b364312c16355e91d5ef962ea2b5de9dbe048e06`, APK run 47473639644. Current-session ZIPs (CRC valid): DS `20261205-004244` SHA256 c4374946da2de74de16bb3254f370342791dc51c3ca5fc2513c9ed7b96b2da1a; UFC `20261205-004542` SHA256 8ad80e9be161e92fe6b1472caea4dd55aabd9fe969783c2a1f865f59db574058. Both confirm core b364312 and Turnip V39. DS launch explicitly sets KYTY_PACKED_INTERP=0 and KYTY_DS_SKIP_HOT_VOLUME=1; native packed_interp=false. UFC packed_interp=true. No fatal in current session logs. No inference about enabled renderconfig-only patches without their config files.

Last 60 complete performance intervals (exclude final report; independent wait-family durations close but not identical): DS #960 729/60.38s=12.074 flips/s, 82.826 ms/flip; #961 758/60.34s=12.562, 79.604 ms/flip. UFC #960 585/60.15s=9.726, 102.821 ms/flip; #961 592/60.14s=9.844, 101.588 ms/flip. Last 30: DS 12.662 -> 12.953; UFC 9.870 -> 9.837. These are different gameplay paths, not a fixed-camera A/B.

DS hot 0x15: original b358b44018ddbcaf / 0x208880bf0 (4B, index760 in 796-DWORD table at 0x208880010), 727 hits / 10.351ms/flip in #960, absent in #961 current log. New reader 3854cd9ed63e9e6b / 0x208880c10 (4B, index768), 755 hits / 11.662ms/flip. Total op15 wait 10.408 -> 12.025ms/flip, op2d 2.628 -> 1.989, op35 0.712 -> 1.441, all download 13.866 -> 15.703, write fault 11.054 -> 11.344. PM4 CPU 55.669 -> 50.334. Camera940 and hot sampler witness lines 1841 and 1579 -> 0; log 2.78MB -> 0.58MB (sessions differ in length). Shader skip evidence is the explicit launch flag and missing old consumer; LOGF skip record absent, not an exact dispatch census. No new visual causal branch eliminated: output equivalence of skipped 3D shader not measured, and delay migrates to another consumer. Recommend restoring shader for normal use, no chain of additional shader omissions.

Local V4 active shared-table contract: log confirms producer 22e0328668b00aa3 dispatch 13x1x1 writing the 796-word range and exact_snapshot records period=796. Neither new 3854 shader ISA nor its exact same-version input/output bytes are retained in this ZIP; identity of each writer tick requires the existing writer proof, not a range-only assumption. Offline replay of ExactModuloCertificate::BoundSeeds/Corrected over conservative independent seeds for period 796 yields two possible remainder indices for guest words 760 and 768, respectively {760,4294965668} and {768,4294965676}; out-of-range case cannot be assumed equal. This explains why blanket modulo replacement is not a certified fix. Preserve prior 0x16 certificate and original GPU producer. Next decision: obtain exact native reciprocal/seed or prove identical outputs of all admissible indices with the real same-version data, or keep selection GPU-side without CPU read. No arbitrary output or global descriptor skip; no new branch.

UFC metadata 29.019 -> 29.130ms/flip, 3.075 -> 3.125 waits/flip; timeline 34.809 -> 33.385, PM4 CPU 64.756 -> 65.693, read+write faults 5.788 -> 4.252. No demonstrated metadata-wait improvement. UFC6_COLOR_PROOF is logged via LOGF and absent; absence is not proof of zero admissions under silent policy. Source inspection: certificate only recorded in GPU FillBuffer path for known color metadata ranges; shader producers outside that path not covered, even certified decodable clear still downloads. Next contract: same native metadata range/writer/version, clear code/decoded value, uniformity and original clear/expanded backing output, measured across fallback vs exact record; use bounded counters through WriteToConsoleAndLog, distinguish no record, invalidation, ownership, valid clear and no-clear. For a proved uniform valid clear, preserve actual image clear and expanded keys in scheduler order; never elide unrelated guest writes. Actual writer identity and code unavailable in these captures; no new correction or APK asserted. This capture review updates documentation only.


### #961 follow-up: measured shared-table downloads and GPU metadata resolution (candidate)

The V4 active DS contract remains the 796-DWORD shared table, producer 22e0328668b00aa3, destination 0x208880010. The #961 device capture showed that skipping b358b440 merely transferred the 0x15 readback wait to 3854cd9e (index768; 11.662ms/flip). Restore normal shader execution by resetting the old saved trial choice; keep explicit independent control and default PACKED_INTERP=0. No new visual branch eliminated.

DS candidate is not a global reciprocal replacement or a certificate for the old approximate GPU output: only the exact raw producer ISA, original descriptor format/slot identity, direct 13x1x1 group shape, 796 words, actual authoritative parameter pair 796/796, exact destination and complete source snapshot can record the deterministic RNE-reference identity transfer. The binary32 seed 5395687 yields corrected quotient 0 for all active indices 0..795. Record the authoritative source bytes via Vulkan updateBuffer and barrier, register exactly those bytes as the read proof, and retain the original dispatch plus existing conservative envelope whenever any admission condition fails. Separate 796-word native-upload retention from the original 180-word table so it cannot evict its certificates. No change to 0x16 or global guest shader arithmetic. The reference is mathematically deterministic, but exact device equivalence of all 796 original outputs was not captured; assess visual and timing parity. The previous 95 index760 matches support the targeted reference, not all lanes.

UFC #961 baseline timeline 33.385ms/flip, of which metadata 29.130ms/flip and ~3.125 waits/flip. The new conditional GPU path uses the actual resident native metadata bytes for the admitted span, not a guessed producer code. First compute pass scans each DWORD and checks the existing host decoder mask; only for a uniform, supported code does it expand to 0xff and generate an indirect clear dispatch with the decoded color. Second pass writes the image. Order shader/transfer/image dependencies explicitly; retain original readback if image authority, format/storage, mapped native buffer or other eligibility checks fail. Already-current unique color owner only, no depth/stencil/volume/MSAA/video-out or incompatible format. This is a bounded production fast path, not proof that all observed waits qualify.

Local standalone host check: 796/796 RNE-reference identity lanes; 120,480 metadata comparisons (all code/mask pairs, every single-byte mismatch in a 4 KiB block, and 100,000 seeded differential cases) matched the scalar reference. The actual SPIR-V pipelines and integrated tests must pass CI, and device equivalence/admission/time must be measured. Track DS recorded_matrix_copy/0x15/0x2D/0x35/0x16 and UFC6_COLOR_GPU admitted/fallback/metadata timeline; if residuals move to a new consumer identify the true same-version writer instead of skipping a shader. No gameplay performance claim.

### #962 device result (2026-12-05) / #963 correction
- DS capture 011717 SHA256 861fbb84157cf538cff745aca64fdfa7b3f879392760d53244ddadb493a656a2; UFC 011422 SHA256 fc780ecca574ab374bd9c7d1d7d26274f92efe0914b91c9ea0d9d872132b8704. Compared last 60 complete intervals to #961, not a fixed trajectory.
- DS 625 flips / 60.487 s = 10.333 flips/s vs 12.562; 96.78 vs 79.60 ms/flip. Downloads 11.688 vs 15.703; 0x15 2.691 vs 12.025; 0x16 8.984; 0x2d zero; PM4 thread CPU 69.348 vs 50.334. 796-word matrix producer removed most of its wait, but exact reads increased to at least 4,194,304 logged successes and the hot consumer moved to a separate 180-word table. #962 also reset the user shader-omission preference, so this is not an isolated A/B. No visual branch eliminated; restore legacy preference.
- Hot 0x16 b0667a3457482156 at 0x20ed7fd70 (180-word source index 48, 467 waits, 8.795 ms/flip) is excluded by generic opcode gate despite exact modulo proof. Admit only this shader/address/width/period and actual valid writer. 0x15 71e0e2994d683e35 at 0x20ed7ff20 (index 156, 2.487 ms/flip) has ambiguous reciprocal domain: only defer a proved GPU-only leaf, not a guessed scalar. Cache whole recorded matrix ownership within a serial tick and image epoch; invalidate on writes, readback, mapping/owner changes and BDA. Retain 180-word input proof and original unsafe-case fallbacks.
- UFC 596 flips / 60.239 s = 9.894 flips/s; timeline 35.028 vs 33.385, metadata 29.128 vs 29.130. #962 zero admissions, at least 8192 combined image/format refusals (formats 97,37,16). Also the permanent back-thread existence veto precludes the fast route even after automatic pipeline drains. Replace storage-image formatless writes with GPU scan + conditional indirect color attachment draw; preserve existing pixels on no-clear, exact per-slice mask reuse only, require compatible view, no competing GPU owner, mapped authoritative buffer and drained single recorder. Track exact dirty bytes rather than page-only state. Test gate exercises code/mask scan, indirect draw arguments, serial ownership and resolved proof invalidation. Device equivalence, admission and FPS remain unverified until gameplay; no synthetic timing claim.


### #961 restoration after #962 / #966 measured regression (2026-12-05)
- User requested restoring #961 and a different DS download strategy. Original runtime base: b364312c16355e91d5ef962ea2b5de9dbe048e06. Current head before rollback: 178c9034d1cdc40e5c313c4e247d6ce723f46d48. Preserve all historical evidence in these documents. Restore the entire runtime and its matching tests to the #961 tree, including original launcher preferences, default PACKED_INTERP=0, game patches, and the original 180-word certificate. Remove the post-961 DS matrix replacement and associated CPU proof expansion; the post-961 UFC metadata experiment is also removed because it has no measured improvement and shares cache code. No force push, new branch, workflow-policy change, or patch removal relative to #961.
- Original DS capture 20261205-004244, UFC 20261205-004542; current 20261205-064250(1) previous-session DS #962 6c4ad73, session UFC #966 178c903. CRC checks passed. Last 30 complete one-second windows before final window: DS #961 390 flips / 30.11 s = 12.953 flips/s, 77.205 ms/flip; #962 303 / 30.24 s = 10.020 flips/s, 99.802 ms/flip. Actual PM4 thread CPU 49.582 -> 72.246 ms/flip; downloads 15.246 -> 11.689; 0x15 12.078 -> 2.958; 0x16 0.072 -> 8.724; write-fault 10.152 -> 12.521. Captures are not a fixed trajectory or matched shader-toggle A/B, so do not attribute all CPU increase to one code hunk. The #962 diagnostic records >=16384 recorded_matrix_copy admissions and >=4194304 successful exact reads. This is evidence of an ineffective tradeoff, not proof of equivalent native GPU output.
- UFC #961 296 flips / 30.09 s = 9.837 flips/s; #966 295 / 30.17 s = 9.778. Timeline 33.592 -> 31.735 ms/flip; metadata 29.128 -> 29.153; PM4 actual CPU 65.360 -> 67.270. #966 records >=8192 competing_image refusals, >=512 attachment admissions, >=128 resolved reuses; these are sampled cumulative landmarks, not totals. No measurable metadata reduction. The competing_image guard protects live overlapping image owners and must not simply be removed. Next UFC contract: distinguish actual current image owner and overlapping subresource ranges and writer version, then reproduce original metadata decode/clear and no-clear preservation for that owner; the ZIP lacks alias identities, orders and full per-writer metadata bytes. Do not assume a newer alias is interchangeable or force a clear.
- Sole active DS performance contract on restored baseline: 0x15 scalar SRT consumer 3854cd9ed63e9e6b reads 4 B at 0x208880c10 (word 768 in 796-DWORD table produced by 22e0328668b00aa3). #961 logs DS_SRT_SINGLE_PASS native=0, words=6, and current writer waits. The actual consumer ISA and same-version scalar use are absent. Preserve original producer dispatch and the already working 0x16 path. Inspect the six-word resource plan and establish if this leaf is GPU-only vs a host descriptor/pointer/branch operand; only GPU-only leaf may stay native, using existing versioned native SRT binding; a required host operand needs a versioned exact read or scheduled readback of the original bytes. Do not synthesize the whole matrix, widen the reciprocal approximation, or disable another shader. Require same version, mapping, source/destination, original output, and controls for equality, divergence, overwrite/alias, and unavailable operand. No new causal branch eliminated. Rollback is a recovery of a previously measured better baseline, not a new download fix or proof of gameplay parity. New source tree is to be validated against #961 and Android CI.


### Three-path performance candidate on restored #961 (2026-12-05)
- User explicitly requested optimizing all three measured paths after rollback c9c65ab. Restoration run #967 completed successfully. Candidate runtime changes DS 01fd20fe7cac1b5b96d5af9ebbffd5ca658ec674 and UFC 3dbc442a7371205da4e5482b7b611bef0e0015e3. Branch remains investigate/ds-htile-origin-apk-20261125; no build-policy/launcher/patch changes.
- Active DS contract: preserve producer 22e0328668b00aa3 original dispatch, original 180-word sampler certificate and existing 0x16 path. Only for the measured opcode 0x15 consumers 3854cd9ed63e9e6b (current #961 hot) and b358b44018ddbcaf (previous same-table reader), admit native bytes without CPU arithmetic certificate when the actual buffer owner, exact writer coverage, serial recording and mapped GPU-only SSA leaf pass. At commit retain still-native leaves and incorporate only already-clean backing leaves, rather than abandon the six-word mixed snapshot when a host read has published one leaf. No guessed arithmetic, matrix replacement, new shader omission, fan-out, or expanded CPU certificate. The capture has native=0 and 6 deferred words but not the first per-leaf refusal or raw consumer ISA; admission and effect on actual 0x15 waits remain unverified. Fallback retains original readback. MATCH in gameplay means lower 0x15 and total download cost without increasing 0x16 or CPU work; DIVERGENCE/INCOMPLETE identify actual remaining host operand or native-owner refusal before further changes.
- Write-fault path: #961 last 30 windows ~10.15 ms/flip. Learn only a real single <=4 KiB dirty range with exact open writer, in-place flush and measured >=2ms latency; require two observations of the same range, existing safe serial packet boundary and shared 16-tick submission budget. No early CPU ownership, extra fault-thread command round, new front/back pipeline or assumed overwritten bytes. Synthetic controls exercise no-training, repeat, exact overlap, gap, blocked boundary, cross-page refusal, and legacy 0x16 lead. Device trace lacks the fault ranges, so no admission or latency claim; compare total flip cost and submissions as well as write-fault waits. Revert fault hints if submit overhead dominates.
- UFC: #966 sampled competing_image includes selected buffer-dirty with no competing GPU flag (0x804) and actual GPU overlapping writers (0x809). Restore only UFC attachment components, not DS changes from #962-966. Permit selected current owner to retain ownership over non-GPU aliases or older exact-layout GPU aliases with strict writer order; dirty selected image only admitted with same-layout non-GPU aliases, then refresh before LOAD. Require matching guest ranges, extent, resources, format, transforms, tiling, mip layout and strides for equivalent live aliases; reject newer/different-layout live writer, partially preserved alias, invalid native owner/format. For a certified uniform native fill, original decoder and ClearImage select the actual owner and expanded keys remain a standard native fill; no conditional ownership change. Exact dirty-byte check avoids page-only false-positive readback. No resolved-reuse proof transplanted from #966. Real alias layout, admission and timing still unknown; measure certified_clear, attachment_count, live_or_layout_alias, metadata waits and PM4/flip.
- Host test: manually compiled the actual helper bodies CaptureRemaining, DemonsReadbackLead, AliasAllows, Scan with Clang C++20 ASan/UBSan -Wall -Wextra -Werror; PASS 8 subsets, 2 refusal controls, learned/legacy submission controls, 9 alias decisions and 20,480 metadata code/mask/mismatch comparisons. Integrated manual tests are in the repo and must run before Android APK per existing workflow. This is not GPU or gameplay validation. No new causal branch eliminated. Preserve previous evidence and measure same-settings gameplay after delivery.


## 2026-12-05 — revisão após #969 (capturas 072412 / 072720)

- DS, últimas 30 janelas, comparadas à #961 sem replay idêntico: 12,95 → 12,91 FPS; PM4 49,58 → 49,43 ms/flip; 0x15 12,08 → 13,69; 0x16 0,072 → 0,071; downloads 15,25 → 16,93; falhas de escrita 10,15 → 8,51; submissões antecipadas 7 → 257. Shader 3854cd9ed63e9e6b lê 0x208880c10 (388 ocorrências, aproximadamente 12,95 ms/flip), com writer aberto. O log SINGLE_PASS confirma seis folhas adiadas e native=0, mas não identifica as seis nem prova que o endereço caro seja folha GPU-only. Nenhum ramo de custo real eliminado; não somar famílias sobrepostas.
- Contrato DS ativo único: materialização/captura das folhas GPU-only desse consumidor 0x15 (e consumidor já medido b358b44018ddbcaf). DIVERGENCE de política local: a primeira recusa de CaptureRemaining implica restauração de todo o lote mesmo com outras folhas admissíveis. Substituir pelo FinishSelective que restaura apenas palavras recusadas com o reader original, revalida após publicação e captura as restantes uma vez. Não substituir operandos aritmeticamente nem promover operandos CPU a folhas. Remover veto de histórico de página para folhas já provadas, mantendo autoridade de mapping, ownership, writer, publicação e barreiras. Adquirir plano/código guest e registros limitados por potência de dois de slots, endereços, admissão, valores restaurados e tamanho/resultado da captura. MATCH: folhas realmente nativas, comparar bytes/slots e 0x15/flip; se o endereço caro é outro operando ou a admissão recusa, seguir essa dependência e não declarar ganho. Teste integrado cobre todos os oito subconjuntos, publicação de vizinho, falha de captura e restauração atômica.
- Restaurar exatamente a política de lead anterior à #969: retirar aprendizado por fault e submissões disparadas fora do 0x15/0x16. Preservar coerência e lead legado. Não alegar que a espera de escrita foi eliminada: aceitar retorno de parte dela em troca de evitar custo de submits extras; medir tempo total.
- UFC, mesmas janelas comparativas: 9,82 → 9,43 FPS; PM4 65,36 → 69,89; metadata 29,13 → 25,95 ms/flip; jobs/flip 4680 → 5002. >=16384 recusas live_or_layout_alias, >=512 attachments, >=256 certified clears (marcadores amostrados). Preservar prova de fill; unificar consulta/decode, adiar decodificação das seis cores até passar gates de ownership/layout; registrar identidades, writers e formatos em recusas reais. Não flexibilizar aliases incompatíveis ou afirmar solução da espera.
- UFC, controles opcionais noslc e noreferee: além da alteração visual existente, dois sites por grupo na cópia/atribuição de UfcTransformSpaceSettings forçam RigamateInGameOnSidelines (+0x41) ou RigamateInGameOnReferee (+0x3c) a false, respectivamente, sem alterar campos de lutadores ou replay. SELF fornecido (SHA256 538d8cf0e03e17bb24454f128d6a0e960bd334ef38a75a1fa6e426e31a9ecf32), segmento executável VA 0/file 0x401d0; quatro assinaturas únicas no arquivo, coordenada loader VA+0x3c1d0. MOV imediato preserva flags, instruções de store e tamanho. Defaults do construtor já são false; o consumidor real e valor vivo podem continuar iguais. Não afirmar que toda IA/animação ou arbitragem foi desativada. Os presets mantêm as regras e são independentes; validação combinada exige grupos completos, contagem correta, título, versão e todos os bytes originais. Testar jogo com e sem controles, não exigir resultado em aparelho antes da entrega. Comparadores locais e CI não certificam ganho de FPS.


## 2026-12-05 — #972, captura 083822 (PPSA01341)
- Sessão atual, 720p, Turnip v39 patched, pipeline/fan desativados, packed interp=0. 200 pares DS_WAIT/DS_PERF; últimas 30 janelas: 384 flips/30.180919 s = 12.7233 FPS, 78.5961 ms/flip. PM4 thread CPU 50.3704, timeline 26.8227, downloads 15.8197, 0x15 13.2934 (SRT 12.3629, branch 0.9305), 0x16 0.0765, 0x2d 1.1449, 0x38 0.7497, falhas de escrita 10.1317, leituras 0.2078 ms/flip. 6 readback lead submits vs 257 em #969 e 7 em #961; famílias podem sobrepor. Últimas 60 janelas 800/60.418383 s = 13.2410 FPS; últimas 10, 144/10.042288 s = 14.3394 FPS. Comparação com #961 (12.95 FPS, 15.25 ms/flip downloads) não é replay idêntico.
- Contrato anterior: 96/96 folhas reportadas (16 amostras de seis) recusadas; restauração ok=1, zero DS_15_LEAF_CAPTURE, SINGLE_PASS native=0 até contagem 2048. Slots 31..36 em 0x208880538,548,530,534,540,544; nenhum é 0x208880c10. Não são constantes todas as palavras (valores 538/530/534 estáveis nessas amostras, 548/540/544 variam). O caminho seletivo não eliminou a espera dominante. O retorno do lead legado cortou submissões extras, não demonstrou redução total de custo. Nenhum ramo de causa de produção do jogo eliminado.
- Testemunha ativa única: 0x15 shader 3854cd9ed63e9e6b, SRT DWORD 0x208880c10, 384 leituras atribuídas nas últimas 30 janelas, 12.3677 ms/flip (~78.2% da espera de downloads), writer e tick corrente coincidentes nos registros finais. Plano guest capturado 2016 bytes, 11 blocos, 4 fontes, 58 slots, 26 mixed leaves possíveis, 6 executadas e adiadas. Recusas EXACT_PRODUCER_READ do mesmo shader reason=arithmetic (sem endereço nesses logs: não afirmar que correspondem exatamente a c10). Candidato produtor 22e0328668b00aa3, destino 0x208880010, 796 words, grupos 13, ticks de exemplo 11/74/154; endereço caro fica no índice 768 (offset 0xc00). Esses registros não vinculam o produtor ao tick caro da mesma operação; falta esta prova.
- Replay independente das fórmulas de ExactModuloCertificate.h (p=796, i=768, condicionado a esse candidato e período): corrected envelope [5395678,10791382], q=0..1; com seed=5395687, índice=768; com seed=5395688, índice após correções uint32=4294965676. O envelope conservador não certifica o índice. Não tratar resultado fora de faixa como zero, nem afirmar que driver efetivamente escolheu o segundo seed. Não substituir por módulo simples no host sem prova. A falha aritmética também pode ser falta de disponibilidade de entrada (Word); distinguir os casos.
- Próxima aresta: vincular ao mesmo writer o descriptor/range e parâmetros reais do produtor de c10, índice de origem (recíproco/seed/quotient), dados de origem disponíveis e DWORD efetivamente entregue ao consumidor, com o plano de SRT indicando se o slot é estrutural ou leaf. Usar os bytes guest capturados, manter o produtor e os reads de controle já certificados. MATCH local permite escolher a representação exata/uso nativo do valor ou antecipar publicação apenas nesse produtor; DIVERGENCE reduz a primeira instrução do produtor/consumidor. Se operandos incompletos, reparar aquisição, sem forçar resultado. Não voltar ao aprendizado global de write fault, nem repetir otimização de seis folhas erradas.
- Esta atualização é documentação da captura #972, sem mudança de código e sem nova CI. #973 (c10c642) é a revisão separada UFC/Astro já em compilação; não cancelar nem substituir a execução.


## 2026-12-05 — follow-up after #973, Astro/UFC/DS
- #973 Astro 085139 confirms guest INT 0x41 (RIP 0x90029c326, trap 13, error 522); previous signal-routing correction now captures the real guest assertion. Jetsku c2fde80648c41d58287fca11778d55456e5ccc59 documents ProductNextLoad failing on truncated Linux file reads into protected memory. Port EFAULT-only bounded bounce to SysFileRead, retaining EOF and count. Real local Linux mmap/mprotect tests of first/middle/last page passed with original bytes, fault delivery and file position. Android/game root still unconfirmed; bounded PROTECTED_FILE_READ witnesses actual retries. No assertion bypass or fake success.
- #973 UFC 084928 final 30 windows: 314 flips/30.149229 s = 10.4149 FPS, 96.02 ms/flip; CPU about 59 ms/flip, metadata wait 31.77 ms/flip, work 4349/flip. #972 comparison 10.16 FPS, 21.85 metadata. Not a fixed replay. No recorded proof-copy admissions; >=8192 alias refusals, >=512 GPU attachment admissions, >=256 certified clears. Refused aliases include truly newer and differently laid-out images. Keep guard. Preserve only untouched complete metadata blocks during partial writes, same writer and mapping; no touched block retains a certificate. A decoder-rejected exact first byte for every slice proves no-op even when full range has multiple writers. Reuse UFC scan scratch; no speculative owner adoption. Tests cover all 256 bytes, every pair of touched pages, mapping/writer control and alias equivalence. No claim of actual wait reduction.
- DS active contract remains #972 083822 hot structural scalar 0x208880c10 (shader 3854cd9ed63e9e6b, 0x15, 12.37 ms/flip), not six refused deferred leaves. Exact producer candidate 22e0328668b00aa3, destination 0x208880010, 796 words, period 796. Source bound descriptor matches exact code; SPIR-V LoadFormattedPrepared uses explicit bounds default, FormattedConstantBits returns zero for memory component; selector X. For the hot index only, evaluate every quotient in unchanged envelope using existing ProducerSamplerDomain::SourceIndex, require available source and unanimous value including explicit formatted zero. Source 768=0 makes ambiguous case decidable; differing or missing source refuses. No change to GPU dispatch, 180-word sampler or 0x16. If full native input copy fails, salvage only actual bound word 768, mask all other inputs unavailable, require exact mapping/writer as before. Bounded logs of real source/period/writer plus fallback value distinguish admission and remaining ambiguity. Tests exercise in-range/out-of-range agreement, differing source, missing source, wrong shape. No actual device-side admission proven; no new causal branch eliminated. If the measured scalar is not invariant, fallback retains exact original bytes; next decision requires same operation actual source and fallback evidence. No new fan-out, global lead or reciprocal approximations.


## 2026-12-05 — #975 capture 110702, exact 0x15 producer and launcher overrides
- Matched prior 974 witness 091627 (22/22 0x020b7c00) and 975 witness 110702 (22/22 0x020b9500) within each own producer version. In #975 last 30 windows: 379 flips / 30.33s = 12.50 flips/s, 80.03 ms/flip; opcode 0x15 download 11.50 ms/flip (SRT 10.70, branch 0.80). Hot structural scalar 3854cd9ed63e9e6b / 0x208880c10 / writer 22e0328668b00aa3 / word 768. Actual source and fallback agree but differ between sessions; a fixed value is invalid. The old reciprocal envelope refuses due to the competing formatted-zero outcome, not proven source corruption.
- Active contract: exactly matched guest producer instructions; for runtime period 796, derive RNE reciprocal 0x3aa4a9cf and scaled product 0x4aa4a9ce with integer rational arithmetic, seed 5395687. Emit deterministic GPU selection for those two operands, retaining ordinary GPU arithmetic for other periods. Compiled-module flag requires both operations actually emitted. For 796 lanes multiply-high and corrections yield each original index. Narrow CPU proof only for that compiled variant and live source/parameters/native owner/exact writer; preserve fallback for unproved inputs or other periods. Watch the actual hot source word and parameter span before binding upload. No CPU shader replacement, no SRT fan-out.
- Second measured 0x15 wait: branch reader 2c94b316cd9a2eca address 0x20ec7ff70. #975 producer tick 5605/submit 4010 has complete same-code descriptor source 0x20ec7ff60, destination 0x20ec7ff70, four DWORDs, group 1. Positive period 1..4; index zero independent of reciprocal (mulhi(any,0)=0 and both corrections leave zero). Reserve separate record; require actual source/params and existing ownership proof, certify only word zero. Missing operands and mutation refuse. The branch may have other writers; keep fallback when writer does not match. Both admissions are measurable in normal logs. Synthetic tests cover old ambiguous vs canonical precision, different source values, all 796 indices, missing words and invalidation; actual device wait reduction pending. No new gameplay causal branch declared eliminated.
- UFC6 #973 084928 fight tail: metadata wait about 33 ms/flip; repeated live/different-layout alias refusals. Preserve incompatible owners. Exact per-slice first-byte no-op proof from authoritative clean backing or current uniform producer; a clear requires full uniform certificate. Retain certificates across unrelated buffer eviction only when actual owner and mapping/writer match; reuse vacant slots. All slices must resolve before mutation, otherwise original path. No assumed FPS gain. No changes to game patch behavior.
- Launcher: per-title presentation settings inherit global defaults and persist only on Apply. Five tabbed pages and compact global choice rows, no changes to existing resolution policy; native options and manual env precedence tested. The prior full optional suite had a pre-existing missing standalone PM4 symbol; add a test-only recorder stub without changing CI policy.


### Continuation from #976 (2026-12-05)
- No new #976 device capture is available. Preserve the #976 Demon's Souls runtime and the active local V4 contract: producer `22e0328668b00aa3`, consumer `3854cd9ed63e9e6b`, address `0x208880c10`, structural index 768. The prior validation covered 796 indices and 22 recorded structural reads (native validation run 47534065022); no additional gameplay wait reduction is established. Qualify the ambiguous test fixture names without changing runtime behavior. Keep 0x16 unchanged; no SRT fan-out.
- UFC 6 #975 session 111348, final 60 windows: 615 flips / 60.276 s, 10.203 flips/s, 25.889 ms metadata wait/flip. Exact uniform proof now retains untouched byte intervals, joins same-code adjacent certificates only after independent writer validation, and proves nonuniformity from different authoritative native endpoint bytes under the same mapping generation. Preserve owner, mapping, dirty/pending/priority and image overlap guards; unresolved slices retain the original fallback. Independent synthetic models: 400,000 range queries, 206,286 baseline vs 212,769 candidate accepts, no false accepts or lost accepts in that workload; 200,000 decision comparisons, 92,376 vs 105,487 resolved, zero wrong decisions. These are not device timings or an estimate of FPS gain.
- Sample bounded existing CPU fallback readbacks under profiling to associate each slice with its authority, observed decoder result and decisive bytes (first byte, complete uniform run, or first mismatch), without an additional GPU readback. Compare same-version evidence with `docs/android/tools/ufc_metadata_replay.py`. Mixed or unavailable writer authority is INCOMPLETE; do not infer clearance of live/incompatible image owners. Next device diagnostic must measure residual waits and admission/fallback distribution. No new Demon's Souls causal cut is claimed.


### Post-982 integration: exact publication, coherent SRT, UFC real clears, Astro lighting

Evidence: #982 Demon's Souls steady windows about 14.15 FPS; write faults 11.04 ms/flip (1808 attributed waits, 23.28 s, reader 0x101); SRT walk 16.67 ms/flip and coherent reads 10.08 ms/flip; opcode 0x16 2.59 ms/flip. Costs can overlap. Both measured 0x16 consumer addresses relocate; keep shader-scoped exact ownership and closed-writer validation, not absolute addresses. No observed store extent permits an unconditional page discard.

Candidate: publish the existing exact identity mirror for *all* dirty intervals of a guest write-fault page only when each interval, mapping, owner and pending-publication check passes. Otherwise retain the original download. Reuse immutable SRT flat-slot decodes in nested evaluation; enable only contiguous captured ordinary root runs of at least four DWORDs using existing coherent proof callbacks, not broad sparse/nested speculation. Keep 0x15 path. UFC #982 witnesses: 81 real full zero clears out of 98 records, 97 image overlaps overall; full-zero clears account for 99.96% of sampled wait. Certify only actual executed complete uniform zero compute writes with matching binding and writer. Permit buffer-only full-page expansion for certified zero and complete single-color subresource; retain the existing conditional GPU alias refusal. No new three-word no-op probing. Astro PPSA21564 01.007.000: retain original tiled selector, keep the byte-verified no-GI patch, two optional byte-verified particle/DOF changes, no resolution reduction. Explicit optional GPU profile and export current-launch timings.

Local policy tests: GCC and Clang ASan/UBSan, 3600 page-geometry cases, 100000 interval sets, 53976 admitted, zero mismatches. Eboot original bytes checked at all three patch sites. This is an integration candidate, not measured performance or proof of gameplay correctness. No unobserved branch is considered cut. Re-test #982 scene and compare full window, exact-publication admissions, SRT and coherent costs, real clear admissions, floor color and RT dispatches. Preserve previous fallback on refusal.

### #984 real capture / staged candidate, no APK authorized

[Local performance audit](DEMONS_APK_984_PERF_AUDIT.md). No new causal branch eliminated. Preserved existing 0x15 and 0x16 contracts; remaining 0x16 exact-read refusals and reader 101 write-fault byte authority are unresolved. Current capture supports the measured performance comparison only, not a new visual root cause. No build triggered.


## 2026-12-05 — #984 audit, native-only candidate 882472a (no APK requested)

Offline replay of the actual #984 PPSA01341 223445 capture and #983 210223: 142 vs 120 independent high-load windows (25000..40000 work, >=8 flips/s). #984 2099 flips / 143.277537 s, 68.260 ms/flip, 2144.963 work/flip; #983 1741 / 120.889093 s, 69.437 ms/flip, 2144.582 work/flip. Scene identity is not established. #984 PM4 thread 49.667 ms/flip, timeline 16.474, read faults 1.383, writes 10.987 (1828 waits), downloads 3.633, opcode 0x15 0.522, 0x16 3.086. Wait families may overlap; do not sum them as independent gains.

Same-operation scope: measured hot 0x16 SRT consumers 873eb8affbd8bf12 (390 sampled waits, 1.446 ms/flip; address 0x207b25f40) and 503037057cade3df (211, 1.285; 0x20fa6bc50), 357f975113c02969 branch (84, 0.180; 0x2092e0024), c81ea83ba9cf3225 scalar (21, 0.082). Hot 0x15 branch 2c94b316cd9a2eca (451, 0.477; 0x20ec7ff70). These are sampled hot-reader reports, not complete attribution. Existing candidate e847332 restricts the exact closed-writer admission to measured shader/opcode/word scopes; the live owner, mapping and writer checks still determine authority. No new open-writer submit or arbitrary output value, no SRT fan-out. The previous actual performance evidence does not certify the new revision.

Active local contract remains M3/M6: compare the exact same authoritative producer version and 4-byte reader result with legacy publication; MATCH only for validated same-version operands, DIVERGENCE only for an observed mismatch, INCOMPLETE where no paired version/bytes are available. The write-fault page-preservation subproblem remains blocked: old log reports elapsed waits, but not guest instruction/overwrite extent, per-interval producer identity or preserved bytes. The bounded witness in 882472a logs originating host PC/LR, actual dirty spans and writer/current/known ticks from the existing download; it is not a complete x86 store or byte-equivalence proof and does not authorize skipping preservation. No additional GPU synchronization is introduced. No new gameplay causal branch eliminated. Do not treat a native compile as evidence of FPS improvement.

Separate title audit (not an additional DS causal branch): UFC6 #984 224738, 54 existing fallback records, 43 observed full zero clears (all exact writer and stable mapping; 146588 us out of 146657 us total sample wait), 11 no-clears (69 us). All 54 overlap images; prior strict uniform proof returned false. This does not prove the underlying producer certificate exists. Final 60 one-second windows: 620 flips / 60.292276 s, 10.283 flips/s, metadata wait 28.149 ms/flip. New partial-image publication must require actual complete zero certificate and retain original clear/expansion ordering. Astro Bot #984 220428: both independently selected lighting patches applied; user reports visual parity and gain, no timing capture. SELF ELF executable starts at file offset 0x3b1f0; confirmed x86-64 RIP-relative references to OcclusionCullingEnable (0xc592f5), GfxRenderStageOcclusionCullingCS (0x745f9df), QueryProcessorCS (0x745fa46), OcclusionQueryWriteResult (0x708a183), GfxRenderStageScreenSpaceReflectionEmpty (0x73f1daa). These are registration/use references, not a verified bypass of culling or SSR. No further eboot patch authorized by these strings alone.

Validation on actual 882472a run 47596840499: fast-regressions success; APK job skipped as explicitly requested; full native regression job still running at Build shader regressions when checked. No APK, no new build-elimination claim. Keep the same branch and do not modify CI trigger policy.


## #984 continuation — exact zero slices and bounded clean-cache retention (2026-12-05)

Re-examined the original 223445 (DS), 224738 (UFC) and 220428 (Astro) ZIPs.
UFC: 43 true uniform-zero clears, 19 distinct metadata addresses, all single-slice,
all exact current native writers and stable mapping, no CPU dirtiness/pending/priority;
37 same-tick, 1 one tick old, 5 two ticks old. 146588/146657 us sampled wait (99.953%).
The old strict proof rejects image overlap. This does not prove an executed
uniform-fill producer certificate existed. Keep the actual clear and expansion:
certify complete zero bytes, publish original zero, perform original selected
image clear, invalidate buffer and publish FF. For the measured single-slice
partial views this avoids redundant alias classification and backing scans;
no change to uncertified fallback or conditional alias adoption. The sampled
witness now separates strict image proof from legacy buffer-only proof.
The full-image pre-existing exact path remains unchanged.

Astro: #984 reports clean image evictions even below 80% budget and sufficient
host RAM; later live usage exceeds 4608 MiB, so never relax critical or low-RAM
collection. Retain clean images until the existing pressure target only for
Astro with a known >=2 GiB headroom sample, once per second. GPU-authored and
bound images keep their previous ownership/eviction rules. The memory policy
is a candidate, not measured FPS. Mesh multipass c4146ff passed native and
fast regressions in 47598966191; no gameplay verification. Occlusion event
0x39 still writes an always-visible synthetic counter: do not claim native
occlusion or patch SSR on string references.

DS: staged 7c76134/a0d1dc7 acquire actual faulting x86 instruction and compare
store extent with dirty intervals. No proof of bytes overwritten or safe retry
in #984; never discard preserved bytes. Active V4 contract and old 0x15/0x16
certificates remain in their demonstrated scope; no new gameplay causal cut.
New exact-slice order and memory policy tests are included; integrated CI
and device results not yet obtained at this revision. No APK approval based
on gameplay, no change to workflow trigger policy.


## #984 224738 exact replay and integrated candidate

The archived ZIP SHA-256 is 6bcc7571dea482bf9dbfdf528d4a01c6174cd5ffb0db49cfef34d3b4c1183001; session.log SHA-256 is 0b62349cc26471c22ae92466ab4315ddba0e7ec3713b2d22b95df7039fa975c5. ZIP CRC passed. All 54 original rows retained in tests/manual/ufc984_rows.inc; the old witness lacks actual producer identity and buffer-only certificate. 43 observed zero clears/11 no-clear; the 43 have exact writer, stable mapping, single slice (4–24 KiB), no CPU/priority/pending write. There are 0/43 independently proven *pre-read* producer certificates in the old capture (not evidence of zero actual future hits). A controlled complete uniform producer admitted 43/43 with the original geometry/version/owner; 258 mismatched mapping/owner/writer/overlap controls refused, and 3,145,728 producer-geometry cases matched an independent arithmetic reference. Local isolated C++ test passed; CI exercises the actual production headers. The sum of observed waits potentially replaced is 146588/146657 us, including 145941 us in 37 same-tick cases; 647 us in six closed-tick cases. This is not a guarantee of 146588 us net savings nor a device FPS measurement. All 11 no-clear cases preserve fallback.

Producer admission now accepts a proven complete dword-aligned producer up to 1 MiB that encloses at least one complete 4 KiB slice; consumers still require whole tracker pages, exact complete zero coverage, same mapping/owner, no dirty CPU or pending publication, and current writer identity. An executed direct dispatch can update its actual writer tick only after proof of the same native binding and complete dirty coverage; no generic retag or broader shader admission. The real dispatch tick is captured before execution is recorded and must still be current. Successful certificates log shader/address/bytes/tick. No image-alias ownership change. Exact one-slice path uses legacy clear/expansion ordering.

DS #984 remains an INCOMPLETE local V4 contract at write preservation: old captures do not contain the instruction and exact overwritten spans. The staged acquisition and independent store-footprint comparator are included, without suppressing dirty-byte preservation. MATCH/COVERED is a candidate only; unsupported/partial instructions retain the previous path. No new gameplay causal branch eliminated. Mesh native regression previously passed in c4146ff. Astro clean-cache retention changes only the clean collection target with known adequate RAM; critical/unknown headroom unchanged. No native occlusion or SSR bypass claim: exact guest query scope and counter semantics remain unresolved. No device gameplay prerequisite for a signed candidate APK; new gameplay results must be logged after delivery.


## #988 actual / integrated next APK — reset false sharing, native disabled effect paths (2026-12-06)

Capture 20261206-004152 ZIP SHA256 2952bdf38a95edfdca7e120300101f2a2719202d95f067ea986c7e1a687ced30; CRC passed, title PPSA01341, version 01.007.000, core cd740df. Matched workload filter (25k..40k work, >=8 flips/s) #984 vs #988: 2099 flips/143.277537 s vs 1827/124.860477 s; 68.260 vs 68.342 ms/flip; work/flip 2144.96 vs 2106.88; PM4 thread 49.667 vs 49.491 ms/flip; write fault 10.987 vs 10.604; 0x15 0.522 vs 0.504; 0x16 3.086 vs 2.957. No material net gain, not frame-identical, no causal regression inferred solely from scene mix. Closed-path cumulative waits at equal attempt counts increased (873eb8affbd8bf12: 9.045 ms -> 2384.128 ms/16384; 503037057cade3df: 170.767 -> 1057.901 ms/2048), but slow fallback hot16 largely disappeared. Retain exact closed-read path rather than reintroduce fallback; refuse open/missing writers before mapping lookup. 0x15/0x16 certificates remain scoped.

V4 active local edge: 128 actual first-store witnesses, 19 distinct instructions. Independent disassembly and GPR footprint agree with fault address 128/128; 94 DISJOINT, 27 PARTIAL, 7 COVERED; 4554/4832 dirty bytes need preservation, 278 bytes overlap first store; COVERED never implies safe discard (retry/ownership unresolved). 104 already completed, 14 open, 10 closed pending. All 14 open writers and nine of ten closed-pending writers are attributed to first reset at 0x900a92611 on 0x23b2e9000. The other closed-pending event is sequence 19 (0x900802850), 384 dirty bytes at 0x20934ae80, which retains fallback; original eboot VA 0xa92600 calls timestamp emission via 0x99a080, paired end 0xa92640, consumer 0xa924de computes a duration. Do NOT remove or fake timestamps; duration influences native decisions. 28 captured reset rows include 14 open, 9 closed pending, 5 complete. Production single handoff only for this exact address and current sole 80-byte dirty span at offsets 0x50/0xa0/0xf0 with verified writer. On pending writer flush only if it is the current recorded writer; faulting CPU waits outside PM4, then original preservation re-runs, with new writers checked. No speculative extra preflight for other faults, no discard, no change to page protection. The local C++ test passed all 28 actual rows (23 admitted, 14 open, nine closed, five already complete) and 224 mutation controls. Independent objdump disassembly matched all eight real SELF site signatures and all five RIP-relative NUL targets. The measured wait is offloaded, not assumed eliminated or equal to net FPS. No new visual causal branch cut. Next gameplay: log handoff hits/actual wait and total PM4/flip; fallback if scope moves; compare the same store/dirty producer/version. Existing write witness remains active.

Game effects explicitly requested, separate from emulator correctness: two default-off per-game switches. Real supplied 1.07 SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5; code VA->physical +0xfe50, read-only data +0xfa80. SSR integer registration offset +0x788 range 0..2; mode zero skips dispatch at 0x9d5143 and pre-render at 0x9d6052; IBL variant at 0x9d6948 receives zero, never skips IBL/GI. Set native config r_ssrMethod=0 plus exact memory gates, verify original opcode bytes, immutable SpotShadows NUL. Remaining shadows: native ambient +0x10c producer and variant consumer (0x9cf314,0x9d15af), contact +0x91 variant checks and predicate (0x9e005e,0x9e0521,0x9e3d1b), original false branch; configure AO/contact flags, preserve other lighting. No claim all specular/probe reflections or all shadow passes are removed. Existing patches unchanged, reversible config and exact signature refusal tested. No change to original eboot or save.

UFC/Astro integration retains 260614d. Astro sampled GPU pass names now include pixel and geometry hash, observed per-pass region/draw counts, and no full profiler requirement. Alternate retirement also rate-limits unsuccessful pressure checks. Native occlusion guest result semantics still synthetic; do not claim a validated hardware replacement. UFC known completed no-clear proof and nonzero producer extension already integrated; preserve 43-clear success. Remaining uniform proof misses need actual producer witness. No extra fan-out, no workflow trigger policy change, no device test prerequisite. APK request authorized.

### 2026-12-06 — 010534 / 010759 post-5d966e9 regression audit (native-only candidate)

DS capture SHA256 3edf94ea16b1234a28de0d88aee2af649b2b36714454b0e6f5246faa4160c1b3. With the prior matched-load filter, 68.43 ms/flip versus 68.34 (#988); PM4 CPU 51.02 vs 49.49 ms/flip. Write-fault wait 8.89 ms/flip, 0x15 0.21, 0x16 3.23. No frame-identical comparison or net FPS gain established. Reset guest RIP 0x900a92611 and store 48 c7 00 00 00 00 00 unchanged, but RAX/fault address relocated from 0x23b2e9000 to 0x229670800. No handoff activation. Of 128 new witnesses, 18 pending, 15 are this reset (16 total reset rows, one completed). Old address policy rejects all 15. New policy identifies the live guest store/RAX, page-local geometry, sole 80-byte interval, exact writer coverage and pending version; capture on the faulting thread even outside diagnostic samples. Original fallback, dirty-byte preservation, ownership and timestamp semantics remain. Offline replay of the 128 actual rows and 28 historical reset rows passed, including 7095 relocation and 314 refusal controls. Admission is conditional on live exact producer coverage; no guaranteed gameplay activation or net savings. CI replay includes all 16 new reset rows. No new visual causal branch cut.

SSR/shadow patches report successful byte application, not executed-pass elimination. The approximately 1.4% lower work/flip is insufficient evidence of pass removal or frame-identical savings. Retain exact native semantics pending executed-path evidence. Astro capture SHA256 f24c5c9ad8d5a81fa1877cf97db628f6a88a55ab07e44c55d39f4370b1da907f: heavy windows 2068 flips/75.725 s, 2069 read-fault waits (2042 current-tick submissions), 13.03 ms/flip; PM4 CPU 20.55 ms/flip. 0x25 is an observed hot indexed-indirect path, but no demonstrated attribution of all read faults. Inactive alternate allocations fell 1022 to 638 MiB; actual GPU utilization unmeasured. Next isolate producer/version and exact CPU fallback before changing indirect semantics. No new APK: native-only regression gate; Astro/patch validation unresolved. Preserve UFC proven clear certificates and GI/tiled quality constraints.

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


### #1003 serial 0x38 performance follow-up (2026-12-06)

No change to the active visual causal chain or witness; no causal visual cut claimed. Measured 808 sampled packet records, all split=0 with real instance destination 0x8e. New scoped rule proves exact first-instance backing before GPU admission, otherwise original CPU path. Index type and runtime ownership still INCOMPLETE in existing capture. See elimination ledger for timing, local checks and remaining 0x16/SRT work.




### #1003 integrated follow-up — exact serial 0x16 and SRT

Both sessions in capture 102438(1), SHA256 2fb451aaaee350571ae9dafcc576abbe56423b130039685dbda34ae3f5ad2dd5, show continued exact closed-writer reads. Latest session cumulative sampled reports: 873eb8affbd8bf12 32768/32768 accepted, 10.277 s wait; 503037057cade3df 4096/4096, 3.379 s; 8d81d528da05dbb3 512/512, 0.614 s; 357f975113c02969 strict 1024/1024, 0.394 s. Earlier session confirms the first two hot readers. These are cumulative sampled reports, not independent per-flip gains. 873eb8 already admits native snapshots (15 words at sampled count 4096), so not all of its waits are a missing native snapshot. Preserve every actual CPU descriptor, pointer and branch operand. No full producer/consumer operand graph is retained for all hot reads, so full wait elimination is INCOMPLETE.

Production: extend existing selective native-leaf commit to the five measured ordinary 0x16 readers, retaining still-proven GPU leaves if another leaf must be restored. A completed contiguous 8..64-byte scalar run may use one exact same-writer proof and private copy; reject pending/current writers, cross-page, aliases, unknown owner/version and competing publications; never wait in the grouped callback. Existing scalar/native paths remain for refusal. Grouped proof logs hit/word counts separately from existing closed wait totals; selective path logs restored leaves. Exact DS memo now also requires repeat admission after a complete zero-hit active window, retaining existing hits and fallback; no change to equivalence key. UFC, Astro and DS 0x38 changes retained. Local tests target positive and negative cases; no new visual cause eliminated or FPS gain asserted. Next device capture must report actual run acceptance, restored leaves and per-op wait, and compare matched load. The workflow and signing identity remain unchanged.


### #1005 no-build performance follow-up

No change to the active visual V4 contract. Observed false admission at 0x38 and stripped scoped run callback at 0x16 corrected in the local performance path; exact CPU record, GPU-only leaves and strict host operands retain their distinct ownership and semantics. No new causal visual cut or gameplay gain claimed. See elimination ledger for evidence, remaining producer/operand gap, and validation requirements.


### #1008/#1009 matched-work performance follow-up

Active visual V4 contract unchanged; no new visual causal cut. #1008's 910 sampled 0x38 GPU admission refusals all lacked first-instance proof. Bounded retry avoids repeatedly testing the measured unsuccessful instance-only shape while retaining the authoritative CPU record and original register updates. Exact 0x16 and 0x38 host operands remain unchanged; their residual producer evidence remains INCOMPLETE. See elimination ledger for normalized metrics, Astro and UFC changes, local policy tests and next-capture requirements.


### Post-1010 performance follow-up (2026-12-06)
- Matched-work captures: DS 131221 (#1008) vs 144906 (#1010), 15 common 100-work/flip bins, common weight 1803 flips, 2035.339/2036.092 work/flip, 66.211/64.905 ms/flip, PM4 CPU 49.818/47.492 ms/flip, timeline 11.178/12.136, downloads 6.422/7.254, opcode 0x16 6.090/6.791, 0x38 read fault 3.461/3.443. These are performance results, not a new visual V4 causal cut. Preserve existing visual witness, active contract, and all older certificates.
- The #1010 0x38 cooldown is active; 116 sampled refusals, all missing instance proof; exact CPU record reader cumulative 131069/131072 hits. Keep fallback and authoritative register values. Residual wait is not eliminated.
- #1010 slow 0x16 attribution: 90/91 identified candidate rows refer to 22e0328668b00aa3; bound-write candidates are not proof of actual stores. The two captured guest code streams match the complete existing ISA gate. Observed destination/word pairs: 207b00000/1048576 (indices 31932 and 35312), 20fa6bb20/24 (index 4), 20fa7f500/24 (index 4), 2092e0010/392 (index 5). Live parameters/source for the exact hot ticks are missing, hence INCOMPLETE for device admission. Existing shape admission refused 24-word producer. Add bounded sparse certificate: exact code/descriptor/dispatch validation, actual params total=period=words, independently bounded reciprocal/correction seeds prove direct source index for the five observed words, read only authoritative bound inputs, actual destination owner/writer/mapping and dirty/pending/priority/image guards. Invalidate on overlap, preserve old read on every refusal. No CPU wait, publication, or GPU dispatch suppression introduced. Do not claim the candidate covers all residual 0x16 reads.
- UFC 135551 (#1009) vs 142906 (#1010): 12 matched bins, weight 1167 flips, 4681.48/4683.624 work/flip, 78.124/76.549 ms/flip, PM4 CPU 48.368/47.243, timeline 4.062/2.465, write fault 2.664/1.937. 145 sampled 0x1810 write-fault records, 96 exact four-byte dirty spans at the fault address with completed writer. Source identifies NOP subcommand RELEASE_MEM (not ordinary flip); apply existing completed overwrite rule to real 32/64-bit stores only, with full-page dirty-span, writer, mapping and owner checks unchanged. No actual admission/gain claimed before replay.
- Astro 143227: matched heavy-load FPS 27.21 -> 31.22; preserve #1010 implementation; no Astro-specific changes this revision. User explicitly prioritizes UFC and DS.
- Local C++20 standalone tests using staged production headers: 15,360,000 overwrite admission cases (2016 admitted); 600,587 independent seed pairs across measured targets, invalidation/refusal tests passed. Header blob IDs match local tested bytes (PerformanceAdmission 65cbf9d43f7a82f7c76a0ce1f82ea522ccffea06; MeasuredProducerWords a704cf560c83b46c47586dd8bde4cba14989c0dd). Full native integration and Android replay require CI/device. Next measurement: compare matched work, measure DS measured-word hits and 0x16 wait, UFC RELEASE_MEM overwrite hits and write faults; no visual branch eliminated.

### Post-1011 matched-work integrated correction candidate (2026-12-06)

Parent c654178989d660b2cfd6e99bb4373433be3a2626 (#1011); reference 5e7b123f29b6620fb76988b622b045eb50d96c4b (#1010). Captures DS 144906/152404 and UFC 142906/153407: CRC checked; same launch arguments and driver per pair. Normalize by common 100-work/flip bins with minimum flip-count weights and repeat at 50-wide bins; exclude menus. DS 1800..2399 work/flip, six bins/1204 common weighted flips: work 2084.144/2082.250, wall 64.743/67.869 ms/flip, PM4 CPU 48.151/51.094, downloads 6.410/6.952, 0x16 6.125/6.634, 0x38 read fault 3.609/3.158. UFC 4500..4899 work/flip, 462 common weighted flips: work 4700.317/4700.238, wall 76.543/81.155, PM4 CPU 47.672/48.362, timeline 2.068/5.140, reader 0x63 0.019/2.130, metadata 0.0002/0.7581. Work is the logged PM4 proxy, not an assertion of identical pixel or shader work. Timeline and opcode breakdown overlap; never sum them as independent savings.

Active visual V4 witness and prior verified contracts remain unchanged. No new visual causal branch eliminated. For performance M3 the exact residual operation is the serial 0x16 producer/consumer word. DIVERGENCE in acquisition/admission: five fixed targets from #1010 do not follow live word indices/relocated allocations in #1011; reader 873e index 31932 -> 24564, 8d81 35312 -> 30524, 357f 5 -> 3. #1011 recorded 92 slow 0x16 writer candidates for 22e0328668b00aa3, which are bound-write observations, not exact stores. The measured certificate reached the older 357f word but not the relocated word. Learn only a uniquely matched observed slow-read target for each of the five measured consumers; hints are not admission authority. Preserve exact complete ISA, dispatch, binding, params, direct-index bound, immutable input, owner, mapping, exact writer and overlap invalidation. Certificate retains its own address, not the mutable hint. Reject unobserved large shapes before expensive witness/log setup; no GPU dispatch removed. Local scope MATCH for relocated-target admission/invalidation policy; real source and writer values at the next tick remain INCOMPLETE. Next decision: observed relocated hint + exact measured-word admission and 0x16 wait decline supports this mechanism locally; refusal or unchanged normalized cost requires the actual bound source/params/writer evidence, not another guessed address. For 0x38, allow the actual first-instance word from an already completed exact coherent native writer, never wait in the optional probe, retain cooldown and original record fallback; no fabricated instance value. CPU read costs are not assumed eliminated.

UFC regression: restore pre-#1011 RELEASE_MEM stores and restrict the completed overwrite shortcut to original flip label 0x10. The extension had thousands of admissions but no net benefit; individual causality is not proved by aggregate counters. 0x63 is SET_SH_REG_INDIRECT; read the complete one-page pair packet using existing live mapping/dirty-range/alias/priority guards only when its page is GPU-protected; a refused copy preserves the old pointer and register dispatch, marker and SGPR bank semantics. This addresses false page dependencies without publishing unrelated writes. Existing actual overlapping GPU writes must still synchronize. For metadata, add bounded 4..8192-byte exact completed-native-owner scan only after prior cheap probes and fill certificates fail; one authoritative word can disprove uniform decodable clear, no waiting or new publication. In-flight or ambiguous versions fall back. This addresses timeline contributors, not every possible wait. Preserve Astro #1010 behavior; no unrelated rendering/policy changes.

Opt-in patch contracts: UFC PPSA23566 SELF SHA256 538d8cf0e03e17bb24454f128d6a0e960bd334ef38a75a1fa6e426e31a9ecf32. Reflection at 0x7ccfaae/0x7ccfac0 names EmitterSpotLightsEnable, field +0x8a5; its consumer at 0x021f9081 has bytes 80b9a50800000175b7, disabled branch 0x21f9041. Replace conditional with the same unconditional disabled branch, preserve the separately reflected global/punctual/quad illumination and every other option. Actual 21 chroma/lightshow asset payloads (115016 bytes) missing from supplied archives; this control is emitter spotlights, not a proven chroma-only filter. DS PPSA01341 1.07 SELF SHA256 d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5. Verify five existing local-light shadow consumer signatures 0xa0b2e9,0xa0c1ed,0xa10e46,0xaafb75,0xaafe48; expose independently of cascade/contact/AO/SSR controls, keep default off and original global option semantics. This preserves solar shadows but does not prove indoor-only spatial classification; local lights outside can also be affected. Both visual options require opt-in and actual game visual validation. No other title modified.

Pre-build executed standalone C++20 tests on exact staged header Git objects: 2,105,354 relocated producer and whole-packet policy cases, 819,600 completed-metadata gate cases + all 2048 word positions, 26,250 emitter signature/combination/refusal cases. Production headers checked by git hash-object: MeasuredProducerWords 6ab8c9dab0bd005ae6df1538cf293c8a1cb97750, IndirectShRegReadPolicy 6af69b83fcccdd375394616e45b5a01230d319a8, CompletedMetadataSlice 355ef741bc4cf0bec38128e12685a752e25f2088, UFC guard dd6076754117bb64edf21798818c0f7b7db3d61e. Original executable signatures verified offline. Integrated C++/Android tests and signed APK verification are CI gates, not claimed passed at this point. No new branch, workflow or signer change. Device performance confirmation remains pending.


### Post-1012 UFC selective baseline restoration (2026-12-06; candidate, no build)

User explicitly selects #1010 (5e7b123) as the UFC reference. Preserve the other titles, branch, signing and workflow. Captures UFC 142906 / 153407 / 172134: same launch options, actual crowd/rig patches, driver, scale; CRC clean. First 110 comparable fighting windows, common work bins, 587 matched weighted flips per version: 4608/4606/4607 work per flip, 74.78/78.19/76.36 ms per flip, 16.2288/16.9746/16.5754 ms per 1000 work. Exclude the noncomparable late #1012 sequence. #1012 recovers 2.41% work/s vs #1011 but remains 2.09% below #1010. CPU PM4 46.30/46.80/46.82, timeline 2.09/5.37/5.61, metadata 0.004/1.60/3.16, 0x63 0.015/2.119/0.005, 0x10 aggregate write fault 1.99/1.55/2.36 ms/flip. The wait metrics overlap. Work counts do not guarantee identical GPU scene load or temperature.

Restore byte-identical #1010 TryOverwriteCompletedFlipLabel and TryProveColorMetadataNoClear implementation span (5176 source characters), its BufferCache declarations and graphicsRun.cpp, PerformanceAdmission.h, and the original ufc_color_slice_policy_test. Remove the unused CompletedMetadataSlice header and 4/8-byte overwrite expansion tests; retain four-byte tests, exact packet and DS tests. The #1011 RELEASE_MEM extension is already withdrawn. Keep the measured #1012 UFC 0x63 complete-packet read on its exact existing proof and original fallback: its local improvement relative to #1011 is demonstrated (at least 32768 successful admissions), but its small incremental difference relative to #1010 is not proof of net improvement or of no shifted wait. This candidate is the #1010 UFC-specific code plus that scoped repair and the corrected independent opt-in emitter patch, not a full-tree rewind. No DS/Astro-specific behavior changed here.

Residual causal edge: #1010 metadata samples batch 256/512/768 had previous writer age 11/15/14 ticks, 9/11/12 us waits, same 4096-byte slice with first mismatch at 768. #1012 batch 256 same 4096-byte address 0x11c2620000 (different live versions), mismatch 704, writer age one tick, wait 6604 us; batches 512/768 at 0x11c26a0000 are 8192-byte slices, first code 238/255, writer age one tick, wait 8730/8012 us. All have image overlap. These different inputs/versions are INCOMPLETE for proving a specific producer regression; do not claim the scan caused the regression or bypass image ownership. Only three scan hits, insufficient to retain the extra path. Existing 0x10 aggregate wait includes sampled 0x1810 and 0x1001 subcontexts; #1010 and #1012 have zero sampled successful flip-label overwrite reports. Do not treat the whole 0x10 aggregate as eligible four-byte stores. Next correction needs matched producer/consumer versions, exact byte authority and no current-tick wait; do not expand RELEASE_MEM or metadata guesses again.

UFC patch composition DIVERGENCE: #1012 emitter site used guest RVA 0x021f9081 but all 24 previous patch offsets share source base 0x3c1d0. Corrected source offset 0x02235251, unchanged original/replacement bytes; native and manifest agree. Prior commit d291a0d replays the original SELF, 46 failures before / 94 valid plans after, and independently records all 25 guest RVAs. Retain all existing crowd/rig choices and signatures. Visual efficacy still pending. Local pre-build executable tests for the restoration: exact #1010 PerformanceAdmission.h Git blob 59f218b32fbe01f966a6f1e9cf8c3cae8cff23fa, 3840000 admission comparisons and 720 byte-identical writes, cooldown; 2105354 producer/packet cases and 26250 emitter gate cases passed. Full native/Android CI not run. No APK requested for this turn, no branch update or build. DS V4 visual contract unchanged, no new visual causal branch eliminated. Next device comparison must use #1010 and equivalent work, with emitter patch off for the performance comparison.
