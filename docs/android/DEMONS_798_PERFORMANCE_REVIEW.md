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
versão publicada; a compilação Android e os testes nativos selecionados
serão conferidos na build final.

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

Cada otimização é publicada separadamente. Os commits intermediários usam
`[skip ci]`; somente o push final do lote inicia a build combinada e solicita
os testes nativos com o marcador explícito `[native regressions]`.
