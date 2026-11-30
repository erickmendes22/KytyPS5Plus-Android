# Demon's Souls — revisão de código da base #798 e continuidade serial

## Base pública

Esta revisão de implementação parte de
`aabb78e4fe074bfc543651183632fd22e822235a`, publicado na branch
`investigate/ds-htile-origin-apk-20261125`.
O [workflow Android #798](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46501083439)
terminou com sucesso.

O histórico público entre `ffe6a08` e `aabb78e` já contém replay serial de
caminhos SRT (`ec9ba9d`), leituras escalares agrupadas (`b1a1042`), intervalos
limpos de buffers por geração (`b749de3`), páginas sem imagens por geração
(`591fd98`), consulta condicional à fila prioritária (`29daa25`) e reutilização
de command buffers concluídos (`aabb78e`). Essas implementações formam a
base da continuidade. Permanece vigente a política serial do AGENTS.md.

## Consultas de prontidão sem utilidade

`CommandScheduler::IsFree` não precisa consultar o driver para um tick
corrente ou futuro: `Submit` incrementa o tick antes de entregar seu sinal.
O retorno falso é conservador; ticks submetidos ainda consultam a timeline
e `Wait` mantém submissão e espera obrigatórias. No stream, uma reserva
que permite espera segue diretamente para `Wait`, em vez de fazer primeiro
um teste cujo resultado seria descartado.

Contrato local: preservar a decisão de prontidão, os watches de reserva,
as esperas obrigatórias e a ordem de publicação prioritária, retirando
somente consultas que não alteram a decisão.

O teste `tests/manual/scheduler_readiness_test.py` extrai os corpos atuais
dessas duas funções e os compila com um modelo independente de conclusão.
Passaram 157.080 estados alcançáveis de timeline e quatro cenários de stream.
Dois controles negativos retiram cada otimização separadamente e são
rejeitados pela verificação correspondente. A fixture não contém uma cópia
dos corpos de produção.

Essa prova cobre fluxo host, estado dos watches e chamadas de espera e
publicação. Não executa Vulkan nem prova visibilidade de memória,
concorrência real ou gameplay. A suíte shader existente permanece na
versão publicada. A build Android 801 foi compilada, assinada, baixada e
verificada na revisão `251e6ea`. O conjunto nativo adicional concluiu com
falha no teste `shader_cfg`; `resource_materialization` e
`demons_souls_idle_arm64` passaram.

## Chave exata da SRT sem cópia temporária descartada

O novo `ExactMemoKey` calcula o mesmo hash e compara a mesma sequência
completa de palavras diretamente sobre os dados de entrada. Um hit, miss
recusado na admissão ou desvio por cooldown não precisa primeiro copiar
essa sequência para um vetor temporário.

Uma chave nova admitida continua sendo capturada antes do primeiro leitor.
Ao atualizar uma entrada stale já correspondente, sua chave armazenada
preserva essa identidade anterior aos callbacks. Isso importa porque um
callback pode alterar o conteúdo dos spans de entrada. Colisões continuam
exigindo comparação integral, e o caminho não exato conserva seu contrato.

O teste diferencial `exact_memo_key_test.cpp` passou 200.000 layouts contra
o serializador e hash anteriores, incluindo mutações nas palavras e nos
tamanhos. `ResourceMaterializationTests` passou com casos de miss, hit,
admissão, cooldown e callbacks que alteram a entrada em miss e stale.
Esses resultados comprovam o contrato local; não medem ganho no aparelho.

## Referências públicas de PC

- [Jetsku `df11870b9`](https://github.com/Jetsku/KytyPS5/commit/df11870b900b99815ef925d57df64d5cc820781d): walk compartilhado. O Android já reaproveita a avaliação da geração corrente entre refresh e descritores.
- [Jetsku `b89af7e8`](https://github.com/Jetsku/KytyPS5/commit/b89af7e8ce6fb17155a9a506de3cacf901250ae5): trace plano de avaliações e requisições. O replay Android atual evita reconstruir controle e receitas, mas ainda avalia expressões recursivamente. O fallback PC permite repetir leitores; os leitores Android podem publicar backing GPU e esperar. A adaptação precisa preservar o prefixo e a ordem dos callbacks ou limitar o trace a operações puras.
- [Erlou `c238fd5e1`](https://github.com/Erlou93/KytyPS5-Erlou/commit/c238fd5e1beb9fccf52f7cde17dff0ff72f710b9) e [extensão `e068b4d3d`](https://github.com/Erlou93/KytyPS5-Erlou/commit/e068b4d3d65740731db416e29653668fcbf5b794): delegação à GPU de palavras SRT que a CPU não usa para descritores, seletores, condições, fills ou endereços. Exige plano completo, ausência de escritas por endereço e integração IR/SPIR-V/binding/residência. BDA já existente no Android não equivale à implementação desse caminho.
- [Chen `31119bdfd`](https://github.com/chenxiao07/KytyPS5/commit/31119bdfd80690634491c81eafe0c90376f36a2b): adia flush dispensável enquanto há dois submits pendentes. O Android já tem coalescência e o comportamento de [Jetsku `5052fbbb5`](https://github.com/Jetsku/KytyPS5/commit/5052fbbb55b5201fb30cc73b6f38b0da17fb3080) para alimentar a GPU quando ela esgota o trabalho entregue. Alterações adicionais precisam preservar waits e interrupções.
- [Jetsku `55f68357a7`](https://github.com/Jetsku/KytyPS5/commit/55f68357a73f1e360302d2b609cbabceca75a72d): pipeline inicial rápido e otimização em background. Seu efeito diz respeito à criação de pipelines e precisa ser distinguido do custo de execução aquecida.

## Validação e entrega

Nenhum novo ramo visual é eliminado por esses testes. Ganho de desempenho
no aparelho exige comparação no mesmo save, câmera, driver e resolução,
com equivalência visual e redução do tempo total por flip. Não há previsão
de FPS derivada dos testes unitários.

As otimizações foram publicadas separadamente em `029c9b0` (prontidão,
`[skip ci]`) e `251e6ea` (chave exata e integração final). O primeiro push
não iniciou workflows. O segundo iniciou a
[build Android 801](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46524518528).

O fast gate e o job do APK passaram. O arquivo entregue tem revisão nativa
`251e6eaa3081ccadd6184a2e4fbc089363d4f06a`, pacote `com.kytyps5.plus`,
versão `0.1.0` e versionCode `901`. A assinatura APK v2 foi verificada
com a biblioteca oficial ApkVerifier e o certificado esperado do projeto.
O digest do arquivo baixado coincide com o registrado pelo job.

O conjunto nativo adicional concluiu com falha no teste `shader_cfg`:
`material selection accepted an inclusive induction bound`. Os testes
`resource_materialization` e `demons_souls_idle_arm64` passaram. Os comandos
`--compile-only` e `--compile-only-fast-paths` seguintes não executaram, pois
o passo parou nessa falha. A reprodução com o tradutor da revisão `251e6ea`
mostrou que o matcher de limites rejeita corretamente `<=`: com BDA
desativado, a tradução recusa o store; com BDA habilitado, usa
`IndirectBuffer`, sem criar um plano de enumeração. O teste antigo exigia
rejeição total apesar desse fallback válido. O ajuste de teste precisa
verificar ambos os modos, preservando a recusa do plano limitado e as
flags de escrita/ownership do caminho BDA. A aceitação de
desempenho e equivalência visual exige comparação pareada no aparelho; os
testes sintéticos e a auditoria do APK não a substituem.

## Continuidade após a #801

O lote seguinte está documentado em
[avaliação serial de expressões e coerência](DEMONS_SERIAL_EVALUATION_REVIEW.md).
As revisões individuais `e4f3c63`, `77d98fa` e `005de6a` preservam builds
apenas na integração final. O ganho de cada operação no aparelho permanece
separado de sua prova host e do resultado de compilação.

A integração `8862100` gerou a
[build #802](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46535218939),
concluída com sucesso no fast gate, na suíte nativa adicional e no job do APK.
O caso de CFG passou com recusa de enumeração inclusiva e fallback BDA
verificados separadamente, incluindo SPIR-V. O APK foi assinado, baixado e
auditado no core completo `886210088950725f4a21d782559660bf167a45c2`,
versionCode `902`. Esse resultado certifica a integração e a integridade;
o custo agregado e a equivalência no aparelho orientam o lote seguinte.
