# PPSA01341 — cache exato e leituras SRT híbridas

Contrato normativo: [V4](DEMONS_V4_LOCAL_CONTRACT.md).

## Estado atual: lote retirado da produção

As mudanças de produção e os testes específicos desta experiência foram
revertidos em conjunto. A revisão de recuperação `5905c3e` voltou ao estado da #802
(`8862100`), com identidade dos arquivos e inputs nativos verificada. O código
experimental e seus testes continuam preservados no histórico em `99ef3cb`
e no reparo de fixture `fdc0924`.

As medições abaixo descrevem os cenários host exercitados naquele lote.
Elas não constituem aceitação de desempenho no aparelho e não justificam
reativar isoladamente uma das três mudanças. Esse checkpoint conservou a coerência e a preparação serial da referência.
A árvore posterior acrescenta um conjunto serial distinto, descrito em
[DEMONS_BOUNDED_RESOURCE_REVIEW.md](DEMONS_BOUNDED_RESOURCE_REVIEW.md).

Este lote combina operações seriais que conservam a descoberta dos recursos,
a especialização e as leituras coerentes necessárias. Os testes descritos aqui
exercitam código de produção em fixtures host. Seus tempos não são medidas de
FPS Android, e os testes host não certificam a execução de um driver Vulkan.

## Chave do memo baseada nas dependências da CPU

Revisão individual: `f403e19` (`[skip ci]`). A análise estática reúne os
`GetUserData` usados pelos descritores, condições, endereços e demais raízes
retidas pelo plano. A chave exata pode ignorar somente palavras ausentes
desse conjunto. Identidades de ponteiros, tamanho/layout, argumentos indiretos
e contagens de grupos continuam exatas. Um plano não demonstrável conserva a
chave completa.

O memo captura a entrada completa antes do primeiro callback. Em um hit válido,
atualiza apenas as palavras excluídas da chave que ainda serão enviadas ao
shader. Não troca o valor de uma dependência relevante por uma entrada que
um callback acabou de alterar. A validação dos bytes lidos e da coerência
continua obrigatória; não há equivalência por delta de ring.

`ResourceMemoProjectionTests` compara snapshots, especialização, valores
enviados ao shader e comportamento dos leitores. Inclui mudança de ponteiro,
entrada irrelevante, falha no segundo acesso, escrita/publicação, callback que
altera a entrada, união de dependências, plano desconhecido, mais de 64
palavras e mudança da política de leitura GPU.

Benchmark host, mediana de sete rodadas de 60.000 materializações:

| Fixture | Chave completa | Chave projetada |
|---|---:|---:|
| Mudança apenas em entrada sem dependência CPU | 28,618 ms | 6,009 ms |
| Ponteiro relevante diferente a cada draw | 28,407 ms | 27,762 ms |
| Ponteiro diferente a cada oito draws, 32 páginas | 28,500 ms | 12,498 ms |

Os checksums e saídas foram iguais. A distribuição dessas entradas em um
jogo real precisa ser medida separadamente. `projected_hits` registra uso
da projeção; `input_changed_hits` distingue entradas excluídas que realmente
mudaram antes da validação.

## Capacidade limitada para chaves expulsas que retornam

Revisão individual: `24d1a97` (`[skip ci]`). O cache começa com oito entradas.
A tabela de admissão existente conserva hashes de expulsões reais. A
recorrência dessas chaves permite crescer para 16 e depois 32 entradas;
um fluxo de chaves sem reutilização continua com oito.

O acréscimo é limitado por uma reserva global de 1.024 slots, cobrados
conservadoramente a 16 KiB por slot: limite contábil de 16 MiB. Essa cobrança
não é uma medição do heap. Entradas com retenção acima do limite de 8 KiB
não autorizam expansão. Reset e destruição liberam armazenamento e devolvem
a reserva. Não há crescimento ilimitado por shader ou por título.

`ResourceMemoCapacityTests` compara 32.768 materializações com o caminho sem
cache e verifica working sets, streams, limite de slots, 130 memos concorrendo
pela reserva, devolução e entradas grandes. O helper de reserva também foi
exercitado com 80.000 ciclos concorrentes. ASan/UBSan passaram; a verificação
de vazamentos ficou desativada no ambiente local que não oferece esse suporte.

Benchmark host, mediana de nove rodadas de 120.000 materializações, com a
projeção já ativa:

| Fixture | Oito entradas | Capacidade adaptativa |
|---|---:|---:|
| Ciclo de oito chaves | 106,6 ns | 110,9 ns |
| Ciclo de 16 chaves | 339,812 ns | 103,857 ns |
| Ciclo de 32 chaves | 396,099 ns | 112,034 ns |
| Fluxo sem reutilização | 482,3 ns | 467,8 ns |
| 128 chaves, oito repetições | 226,557 ns | 228,404 ns |

O custo adicional do controle aparece no caso já atendido com oito entradas.
A melhora de um fluxo sem reutilização, com contadores idênticos, não deve
ser atribuída à política. As médias de fixtures com pesos arbitrários não
representam a distribuição de draws de um jogo.

## Leitura limpa primeiro; folhas residentes quando necessário

Revisão individual: `a1f7a04` (`[skip ci]`). Os três commits de otimização
foram publicados sem executar workflows. A ativação Android e os gates de
CI foram reunidos em `99ef3cb`, que gerou o APK #804.

O plano de compilação seleciona somente palavras escalares usadas pelo shader
que não participam de nenhuma decisão da CPU. Endereços, raízes de descritores,
condições, alvos indiretos e ponteiros intermediários continuam sendo resolvidos
na CPU. O grafo de `ReadConst` volta à leitura original retida, inclusive quando
um descritor e o shader compartilham uma palavra.

A primeira integração exige um programa que já use DMA/BDA. Não ativa BDA
para outros shaders. Também exige um endereço aninhado, com uma leitura raw
ancestral que permanece na CPU. Folhas de endereço direto conservam o plano
original, sem palavras auxiliares. Recusa escritas por endereço desconhecido, layouts
indiretos/bindless, fills, fontes ligadas ou não demonstráveis e endereços
dependentes de Phi ou de ReadFirstLane. Limites estáticos: 4.096 slots,
128 folhas selecionadas e 65.536 visitas ao grafo. A materialização especial
de relight conserva seu caminho CPU.

A preparação preserva os blocos limpos diretos existentes e agrupa também
endereços aninhados contíguos em blocos de até 64 bytes, dentro da mesma
página. Cada sucesso registra os valores atuais e os acessos ordinários no
memo. A geração não substitui a releitura dos bytes. Depois de uma recusa,
não antecipa a cópia limpa de uma folha posterior a uma publicação pendente.

Quando uma folha não obtém a prova limpa, o snapshot conserva seu endereço
guest em dois DWORDs auxiliares. O slot original continua disponível para
o fallback CPU. `has_deferred_srt=false` permite a preparação comum sem
inicializar estados por folha ou construir a união de escritores. A flag
é reinicializada antes de materializar e só é publicada com uma saída válida.

O binder finaliza essas folhas depois da descoberta de imagens e buffers.
Para admitir a leitura GPU, exige um buffer já residente, intervalo mapeado,
device address válido, ausência de modificação CPU, publicação pendente,
imagem sobreposta e escrita concorrente do próprio draw. A união das escritas
conhecidas inclui todas as etapas e usa os limites finais dos buffers. Uma
escrita por endereço desconhecido veta a delegação.

O subconjunto inicial aceita somente spans na faixa de identidade abaixo de
`AddressFold::kFoldSize`. Assim, a prova é válida tanto para um shader emitido
antes quanto depois da ativação de folding; não altera o mecanismo BDA geral.
O helper residente não faz descoberta, upload, readback ou espera. Ele
atualiza a retenção do buffer já existente.

Grupos recusados usam o leitor coerente original e sua política de zero e
diagnóstico para falhas. A ordem dos slots é conservada mesmo quando os
endereços estão em ordem decrescente. Uma publicação obriga revalidar as
escolhas GPU que sobreviveram. Fallbacks CPU são conservados durante um rebind
da mesma preparação; decisões GPU são reavaliadas. Uma admissão sem residência
repetida reduz temporariamente as sondagens, sem guardar bytes ou ownership.

## ABI do shader e dependências de publicação

O shader carrega o valor CPU quando o endereço auxiliar é zero. Caso contrário,
resolve o endereço guest na tabela BDA existente e só converte o ponteiro
físico dentro do ramo válido. Página ausente produz zero, inclusive em shaders
que também emulam BVH. A leitura física de DWORD tem alinhamento explícito
de quatro bytes. O memo nunca armazena um ponteiro nativo.

Os produtores existentes de draw, dispatch, cópia, preenchimento e publicação
de imagem já emitem as dependências para leituras posteriores de shader.
Esta integração usa o mesmo backing e não acrescenta uma barreira por draw
nem uma quebra adicional de render pass apenas para o consumidor SRT.

Uma publicação de backing enfileirada pode deixar o registro de bytes sujos
antes de executar seu callback. A prova limpa agora recusa essa condição;
o leitor coerente conclui apenas os produtores com ranges sobrepostos,
usando o maior tick desses produtores e liberando o mutex antes de esperar.
Um range vazio ou não sobreposto não provoca submit nem espera. O rastreamento
é ativado também pela opção de folhas SRT, independentemente da opção de
indirect zero.

Esse último teste fortalece um contrato local. O chamador assíncrono atual
de download é o GC, que drena as publicações antes de retornar à thread GPU
serial. A fixture não demonstra que a condição pendente ocorreu no gameplay.

## Verificações e alcance

- `srt_gpu_word_tests`: classificação, dependências, snapshot, especialização,
  memo, flags, ramos ativos/inativos, rebind, fallback, publicação e ordenação.
- `tests/manual/srt_gpu_resident_range_test.py`: corpo de produção do helper,
  índice de páginas e folding; modelos independentes de ownership e tracker.
- `tests/manual/shader_resource_pending_test.py`: corpos de produção dos
  leitores e consultas, tick aberto/submetido, intervalos, mutex e dois
  controles negativos. Scheduler e armazenamento são modelos host.
- `shader_recompiler_compute_tests`: compilador e emitter reais, ABI dos slots,
  guardas estruturadas, ponteiro físico, zero/fallback e validação SPIRV-Tools
  no CI, em defaults e nas configurações fast.
- Regressões existentes de materialização, projeção, capacidade e programa
  aritmético são recompiladas contra os headers do lote completo.

A primeira versão que delegava inclusive os blocos limpos foi recusada por
regredir esses casos. A comparação da seleção híbrida inclui materialização,
memo, leitores de produção e finalização, com casos diretos/aninhados,
valores estáveis/variáveis e residência ausente/presente. Tracker, execução
Vulkan e custo da GPU não são simulados como se fossem um aparelho real.

Na medição de sete rodadas alternadas de 50.000 draws host, com 64 folhas,
as tabelas aninhadas limpas reduziram 39–43% do custo nos percursos de miss,
memo com valores variáveis e memo estável. Com o modelo de bytes escritos
pela GPU e residência demonstrada, o memo reduziu 72–73% do tempo host e
retirou os eventos lógicos de readback. Sem residência, o miss aninhado ficou
próximo do controle e o memo aninhado reduziu 54–56%. Foram conferidos
o checksum acumulado dos descritores e as 64 palavras do snapshot final de
cada execução. O relógio monotônico mede somente o loop de preparação;
construção do plano, aquecimento e consumo GPU simulado ficam fora dele.

O modelo de readback publica bytes atuais sobre um backing deliberadamente
antigo, mas não simula latência Vulkan. A seleção anterior de endereços
diretos acrescentava 655 ns/draw no miss sujo com residência, apesar de
retirar esse readback lógico. Como seu benefício dependia de uma latência
real não medida, a seleção final exclui essas folhas. Não converte essa
troca de custo em ganho de FPS. Os números host de tabelas aninhadas também
não incluem o upload Vulkan ou a execução GPU do consumidor.

## APK #804 e validação do compilador

A integração `99ef3cbb9f11f47215d910cf32de09d87d5518fc` produziu o
[APK #804](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46546855002).
Gates rápidos e job Android passaram. O arquivo final tem 18.699.298 bytes,
`versionCode=904`, pacote `com.kytyps5.plus` e ABI arm64-v8a. Seu SHA-256 é
`98265d239eff1748d1a56fffbf83b6cceb437dfbbdac39a89e34bddddfa1bc04`.
A assinatura V2 foi validada com apksig oficial 9.4.1, sem erros ou avisos;
o certificado corresponde ao signatário esperado. A revisão completa foi
conferida em `native-core.json` e `libmain.so`. O log Android comprova build
nativo novo, stripping executado e hash final idêntico ao artefato.

O job nativo da #804 passou pelas 11 regressões iniciais, mas Clang/libstdc++
recusou `optional.emplace()` sem argumentos na fixture de projeção. O reparo
`fdc09246bf40807f465553ee9ebb7a092c9c2158` usa o agregado explícito, como os
testes existentes, e altera apenas a fixture e o roteamento do CI. Os objetos
Git de `src`, `android`, `3rdparty` e `CMakeLists.txt` são idênticos aos da #804.
A [execução #805](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46549123342)
repete a validação nativa com `[native-only]`; o job de APK está `skipped`.
A execução #805 concluiu com sucesso: 11/11 CTests de áudio, metadados e
memória; 7/7 de shader, materialização, memo, programa SRT e idle; 707 casos
de compilação defaults e os mesmos 707 em duas configurações fast. A fixture
`SrtGpuWordCodegen` passou nas três configurações, com três cenários cada:
nove módulos validados pelo SPIRV-Tools em `SPV_ENV_VULKAN_1_2`, além das
verificações de ABI, ramos, fallback e alinhamento. Os gates rápidos também
passaram. O único artefato da #805 contém resultados nativos, sem APK.

A aceitação de desempenho em gameplay exige menor tempo total por flip no
mesmo trecho e equivalência visual. Nenhum novo ramo visual é eliminado por
estes testes host, e os certificados históricos mantêm seu escopo original.
