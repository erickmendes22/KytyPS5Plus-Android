# Demon's Souls — avaliação serial de expressões e coerência

Continuidade de implementação sobre a revisão pública `251e6ea`, APK #801.
A política serial do AGENTS.md permanece vigente. O contrato local deste
lote é conservar snapshots, especialização e sequência de leitores enquanto
se retira interpretação ou busca redundante. Não há novo certificado visual
nem previsão de FPS a partir dos testes host.

## Programa aritmético imutável da SRT

`ExtractResourcePlan` prepara os operandos de operações inteiras elegíveis
depois de atribuir os índices de avaliação. A preparação fica restrita à
política `KYTY_DS_SRT_EXACT=1` em modo Control. A execução requer o callback
`read_clean_memory` e contexto sem máscara ativa, como o caminho exato e
coerente de DS configurado pelo renderer.

O programa conserva o `EvaluationContext` original. Um resultado já conhecido
pula toda a subárvore; um nó em avaliação interrompe ciclos; unknowns só são
reconsiderados quando muda seu epoch. Leituras, `Select`, `Phi`, mudanças de
EXEC e operações com curto-circuito permanecem no avaliador original. Falhas
preservam o prefixo concluído e não reiniciam callbacks. O corpo das operações
é compartilhado por templates, evitando duas implementações da aritmética.

Os limites são 4.096 slots, 1.024 nós, 64 níveis por região e quatro programas
simultâneos. O orçamento de reentrada é compartilhado com o clean evaluator e
os walkers derivados. O caminho original é escolhido antes dos operandos ao
atingir o orçamento. Regiões triviais, incompatíveis, cíclicas ou excessivas
não recebem uma raiz compilada. O teto nominal de payload dinâmico é 90.112
bytes por plano; planos não preparados conservam apenas os vetores vazios.

A referência de construção é a parte de tapes aritméticas de
[Jetsku `b89af7e8`](https://github.com/Jetsku/KytyPS5/commit/b89af7e8ce6fb17155a9a506de3cacf901250ae5).
O Android mantém seu memo por nó e sua ordem de avaliação. O trace integral
de PC, cujo fallback pode repetir leituras já realizadas, não foi adotado.

### Evidência local

`SrtArithmeticProgramTests` compara planos com e sem programa, usando leitores
independentes que podem alterar os dados de entrada. Verifica snapshots,
especialização, ordem e conteúdo dos callbacks, prefixo de falha, unknown
epochs, memo compartilhado, reentrada, máscaras, bitfields e limites. Uma
cadeia com 12 fronteiras exercita o orçamento de quatro programas.

O teste focado passou com o limitador final. A revisão integrada da build
#802 também passou `shader_cfg`, `resource_materialization`,
`srt_arithmetic_program` e `demons_souls_idle_arm64`. Os dois comandos
compile-only executaram 707 casos cada, em defaults e fast paths.
A execução no aparelho permanece uma etapa separada dessas provas host.

Benchmark host GCC 14.2, `-O2`: medianas de sete rodadas alternadas, com
120.000 materializações por rodada, tabelas rotativas e callback sintético.

| Caso | Avaliador original | Programa | Payload dinâmico |
|---|---:|---:|---:|
| Cadeia curta de endereços | 44,592 ms | 39,520 ms | 586 bytes |
| Subnós compartilhados | 154,704 ms | 75,405 ms | 3.046 bytes |

O preparo médio foi 1,02 e 2,95 microssegundos, respectivamente. Essas medidas
demonstram redução local de interpretação; não reproduzem coerência GPU,
driver Android nem a distribuição de planos do jogo.

## Provas de ausência de imagens em intervalos pequenos

O cache de páginas vazias continua sendo consultado primeiro. A extensão
guarda a ausência geométrica de imagens em um intervalo exato de até 64 bytes,
mesmo quando há uma imagem vizinha na mesma página. A chave inclui objeto,
geração de registro, endereço dobrado e tamanho. A tabela TLS possui 64
entradas e ocupa 2 KiB no host de 64 bits.

`HasCachedImageOverlap` aproveita sua varredura obrigatória para produzir a
prova. `PublishGpuImageForIndirectArgs` exige repetição antes de procurar
também imagens limpas para admissão. Encontrar uma imagem impede nova
tentativa de admissão dessa chave na mesma geração, sem mudar o resultado
da consulta. Colisões substituem entradas normalmente.

Somente a ausência de qualquer imagem registrada sobreposta permite gravar
uma prova. Uma imagem limpa continua sendo uma imagem. O epoch é capturado
sob o lock antes da busca; registro, remoção e alterações da geometria de
stencil invalidam as provas pelo protocolo existente. Nenhum byte de recurso,
estado de sujeira ou conclusão de publicação fica retido nesse cache.

O teste `empty_image_range_cache_test.py` compila os corpos reais das duas
consultas e usa o índice e a lista inline de owners reais com imagens
simuladas. Passaram 640.000 comparações contra um oráculo por byte, com modo
rápido ligado e desligado. Casos determinísticos cobrem limites, mudanças de
geração e proprietário, aliases, writer mais recente, conflito de owners,
stencil, refresh e efeitos de publicação. Dois controles negativos rejeitam
prova baseada em imagem limpa e uso de um epoch posterior à consulta.

O benchmark host usa os mesmos corpos antigos e novos e os mesmos contêineres.
Há custo de miss; a extensão não é declarada um ganho universal.

| Consulta, um owner vizinho | Anterior | Nova |
|---|---:|---:|
| Has, acerto de intervalo | 16,78 ns | 5,89 ns |
| Has, chave fria | 15,97 ns | 19,25 ns |
| Publish, acerto de intervalo | 11,81 ns | 6,59 ns |
| Publish, chave fria | 11,07 ns | 21,23 ns |

Nesse modelo, compensar as consultas frias requer aproximadamente 23% de
acertos em Has e 66% em Publish. Com 128 owners, o ponto de equilíbrio do
modelo de Publish cai para aproximadamente 11%, pois um acerto evita uma
varredura maior. Esses limites não descrevem a distribuição real do jogo.
A próxima captura deve mostrar uso efetivo e melhora no tempo total por flip;
um resultado pior exige revisar ou retirar essa parte independentemente da SRT.

## Cobertura na captura seguinte

O relatório `DS_COST` acrescenta contagens dos mesmos pacotes já amostrados
em 1/128. As entradas `srt_generic_calls` e `srt_program_calls` registram
chamadas dos dois avaliadores. Não são percentuais de instruções, tempos por
plano ou totais de todas as leituras. Os incrementos são TLS; a acumulação
atômica ocorre ao concluir o pacote amostrado.

`image_page_hits`, `image_range_hits` e `image_searches` contam os caminhos
das duas consultas de imagem. São chamadas amostradas, não leituras únicas,
e não separam os tamanhos das listas de owners. Não converter esses totais
em ganho de FPS nem aplicar um ponto de equilíbrio sintético sem considerar
essa diferença de workload.

A aceitação no aparelho exige menor tempo total por flip, equivalência
visual e estabilidade no mesmo save, câmera, resolução e driver. Ausência
de uso do programa exige examinar a cobertura dos planos; regressão de
tempo exige revisar a operação modificada. Nenhuma dessas decisões autoriza
afrouxar coerência, alterar iluminação ou reativar preparação especulativa.

## Regressão de CFG da #801

O teste de material com limite inclusivo confundia recusa da enumeração
limitada com recusa total da tradução. O tracker já aceita gravações brutas
por BDA quando habilitado. A correção do teste mantém um filho com BDA=0
que exige rejeição e acrescenta outro com BDA=1 que verifica ausência de
enumeração, gravação indireta, flags de ownership, materialização e SPIR-V.
O matcher de produção não foi alterado. Os modos ficam isolados nos filhos,
preservando o ambiente dos demais testes.

## Integração e entrega da #802

As revisões `e4f3c63` (teste CFG), `77d98fa` (programa SRT) e `005de6a`
(intervalos sem imagem) foram publicadas separadamente com `[skip ci]`.
Nenhuma iniciou workflow. A integração `8862100` iniciou somente a
[build #802](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46535218939),
que terminou com sucesso nos três jobs: fast gate, regressões nativas e APK.
Além dos quatro CTests de shader acima, os 11 CTests de áudio, metadados e
memória passaram. O fast gate incluiu o teste de intervalos com contadores
Android compilados no host.

O APK foi compilado, assinado, baixado e auditado. O core empacotado é
`886210088950725f4a21d782559660bf167a45c2`, pacote `com.kytyps5.plus`,
versão `0.1.0`, versionCode `902`, ABI `arm64-v8a`.
A assinatura V2 foi verificada com ApkVerifier oficial e o certificado
esperado do projeto. O arquivo de 18.679.718 bytes tem SHA256
`09a374cfa5155786d738689dc042c18e61a0570cce2e14db0ba3229defac0215`,
coincidente com o registrado pelo job do APK. A auditoria distingue os
hashes do estágio nativo anterior ao strip das bibliotecas finais e confere
a transformação com o log real dessa build.

Compilação, testes e assinatura não certificam ganho de desempenho nem
equivalência visual. O próximo lote deve ser escolhido pelo custo agregado
das operações e sua cobertura observada, conservando os contratos locais.
