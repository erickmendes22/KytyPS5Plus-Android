# Materialização serial e intervalos limpos limitados

Base executável: #802 (`8862100`), restaurada em `5905c3e`. O checkpoint de
restauração não gerou APK. As novas mudanças foram publicadas individualmente
com `[skip ci]`, e somente a integração gerou a build #806.

## 1. Receitas escalares seriais — `5cd7899`

A estrutura de avaliação imutável já existente passa a atravessar cargas
escalares aninhadas, userdata, shader base e extrações suportadas. Os valores
são obtidos a cada materialização. A ordem dos callbacks e o memo por refresh
continuam iguais; um acesso que falha conserva o prefixo já concluído. Não
há reinício que repita leitores após uma falha de trace. Select, Phi, EXEC e
operações não cobertas conservam suas fronteiras no avaliador original.

O orçamento permanece em 1.024 nós de 80 bytes e 4.096 índices de dois bytes.
Se a extensão exceder o limite, a preparação retorna ao conjunto puramente
aritmético anterior, em vez de desativar uma otimização que cabia na #802.
Planos somente de cargas diretas já pré-decodificadas não recebem receitas
redundantes.

A referência de replay dos forks de PC ajudou a identificar trabalho serial
repetido; a implementação conserva a semântica específica dos leitores Android.
Testes comparam o materializador real e o cache exato: valores, eventos,
falhas, especialização, mudanças de userdata e ponteiros, ciclos e branches.
O cenário frio de preparar e usar uma única vez também é medido: o custo
adicional observado nas fixtures aninhadas é de aproximadamente 2,7–8,4 µs
por plano, amortizado após cerca de quatro a cinco usos nessas fixtures.
Isso não estabelece a população nem a amortização dos planos do jogo.

## 2. Replay estrutural do log exato — `f6c0f08`

Uma entrada admitida pode compilar a ordem de suas validações em intervalos.
A estrutura retém endereços, offsets e tipos; não retém uma autorização para
usar bytes antigos. O leitor amplo repete a prova de ownership e copia o
backing atual. Uma diferença de conteúdo rejeita o hit imediatamente.

Cada intervalo cabe em uma página de 4 KiB e admite no máximo 64 bytes
vazios entre fragmentos consecutivos. Fragmentos de tipos ou páginas
diferentes não se misturam. O limite de gap impede que dois DWORDs nos
extremos da página provoquem uma cópia de 4 KiB. A ausência de imagens deve
ser provada para o intervalo inteiro, na geração correspondente.

A cópia ampla recusa GPU dirty, imagem sobreposta, publicação de backing
pendente, endereço fora do domínio, mudança de geração ou mapping inválido.
A recusa não publica, espera nem altera ownership: o matcher usa os
fragmentos originais. O caminho narrow de 64 bytes foi preservado.

Limite de escopo: o fallback conserva a semântica anterior, inclusive a
limitação de publicação que existia na #802 quando o ledger GPU dirty está
vazio. O novo caminho não é apresentado como correção universal desse caso.

## 3. Intervalos limpos no miss — `564fe38`

A preparação identifica sequências de cargas ordinárias diretas,
independentes, sobre o mesmo par de userdata. Na execução serial, verifica
os slots alcançáveis, o memo e o limite da página antes de tentar uma cópia
ampla. A estrutura admite no máximo 128 campos e passos de 4–64 bytes.

Só uma prova limpa bem-sucedida preenche os valores atuais do memo/flat.
Strict, branch e captura não recebem essa capacidade. Uma recusa mantém o
leitor narrow/ordinário e não repete a mesma prova a cada campo do intervalo.
O temporary de 4 KiB fica numa função separada do refresh comum.

O log registra os campos originais em ordem e exclui gaps. Campos contíguos
mantêm agrupamento de até 64 bytes: 1.024 DWORDs contíguos continuam em 128
entradas, com 4.096 bytes e log completo, preservando a admissibilidade.

## Verificação do conjunto

Os testes usam produção real com fixtures de memória controladas. A
comparação de desempenho usa executáveis separados, headers correspondentes,
referência #802 congelada, afinidade de CPU e alternância de execução.
As receitas são exercitadas em planos aninhados; os intervalos, em hits,
misses, churn, recusa de ownership e stale inicial/intermediário/final.

Os controles verificam snapshot e especialização, decisão de validade,
admissão/capacidade, endereço e conteúdo dos acessos. O número de provas e
cópias pode diminuir quando a capacidade ampla é explicitamente oferecida.
Leitores com estado continuam exigindo sua sequência original. O teste
escalares contém 6.480 comparações de formas/endereço/ownership, controles
de log grande e uma sequência de 256 operações de memo.

Tempos host quantificam somente as formas exercitadas; não se somam
percentuais de patches que eliminam o mesmo trabalho. Esses testes não
executam o driver Vulkan nem certificam FPS, ausência de regressão visual,
concorrência de publicação no aparelho ou cobertura das formas no jogo.

## Cobertura e espera na build integrada

`DS_COST` conserva a amostragem por pacote. Contadores TLS distinguem
receitas, tentativas/cópias amplas do memo e tentativas/cópias amplas no miss.
Os campos `*_copy_words` incluem os espaços copiados; `srt_miss_wide_fields`
conta somente os campos úteis. Não há relógios nem atomics adicionais por
campo; os totais são transferidos ao final da amostra já existente.

`DS_WAIT` particiona cada família de espera por seu chamador. Timeline,
Finish e Priority podem se sobrepor e não devem ser somados. A espera por
tick corrente é um subconjunto, marcado no ramo de submit que já existia.
Timeline e Finish reaproveitam os timestamps originais. Priority mede apenas
quando há trabalho pendente, depois do retorno rápido. O teste de relógio
controlado cobre a contagem de timestamps, causas, nesting, reset, modo
desligado e inserções concorrentes. As fronteiras dos atomics de contagem e
tempo podem distribuir um evento entre janelas, como na telemetria anterior.

Nenhuma política de submits, espera, ring ou frames em voo foi alterada.
Nenhum novo ramo visual foi eliminado. Compilação, assinatura e testes host
são etapas necessárias; a aceitação de desempenho usa o tempo total por
flip e equivalência visual no aparelho com entradas comparáveis.

## Resultado local da composição

Na matriz com mutex, 120.000 draws por caso e ordem ABBA repetida três vezes, a redução mediana do caminho completo foi de cerca de 42% no hit contíguo, 82–84% nos hits espaçados, 82% no churn de 17 chaves e 68–72% com conteúdo mudando em todos os draws (primeiro/meio/último campo). O controle de imagem somente no gap conserva o fallback e não sustenta uma alegação de economia significativa. Bytes copiados podem aumentar em grupos espaçados; os limites restringem essa amplificação.

A comparação de 416 snapshots e especializações entre binários independentes passou. As decisões do memo e publicações coincidiram. A mudança de ponteiro não permite copiar a página do alvo anterior.

O subset CMake com as declarações reais passou os cinco casos de materialização, clean batch, scalar run e espera ligada/desligada. Os quatro executáveis também foram religados sem eliminação de seções e executados. O Scoped antigo liga somente contra Add(Site, ns) e conserva seu tamanho. Essas verificações host não substituem CI Android nem execução no aparelho.

O fixture híbrido, com cargas diretas espaçadas e cadeias aninhadas no mesmo
plano, mediu reduções do caminho completo de 69,0% no cache estável, 57,6%
na mudança de chaves/endereços, 59,4% com alteração periódica da última
folha e 53,3% com dirty periódico. São resultados x86 de memória modelada,
com mutex real, e não estimativas de milissegundos ou FPS Android. Esses
tempos precedem o guard final que conserva o matcher antigo quando não há
agrupamento útil. Após o guard, os TUs correspondentes foram recompilados
e os seis executáveis religados; cinco suítes, 256 comparações híbridas e
48 passos de cache passaram. Essa rodada final verifica equivalência,
sem apresentar os tempos incidentais como novo benchmark.

ASan/UBSan passaram nas fontes finais, incluindo a matriz de 6.480 casos,
log de 1.024 campos e 256 operações de memo. A detecção de vazamentos
permaneceu desligada por limitação do ambiente; esse resultado não a
certifica.

## Entrega da build #806

[Execução de CI](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46560322427)
concluída com sucesso nos três jobs. Passaram 11 CTests de áudio/memória e
oito de shader. Os casos novos `srt_clean_batch`, `srt_scalar_run`,
`ufc_wait_attribution` e `ufc_wait_attribution_disabled` passaram; os dois
modos compile-only do recompiler também concluíram. O job Android compilou
o núcleo, executou seus testes, empacotou e auditou o APK.

| Identidade auditada | Valor |
|---|---|
| Core | `9ba659cd3bd389ac449168a1670e47f019c7086d` |
| Pacote / versionCode | `com.kytyps5.plus` / `906` |
| ABI | `arm64-v8a` |
| APK, bytes | `18.690.110` |
| SHA-256 do APK | `e970ee4ac56d638c8e59413bef1f9fdc339000562b0eaf5679a7de0880e0526f` |
| SHA-256 do certificado | `8f5f176fc9fc9654de485ac73a8d1873ceb2b61122fd93f9da95717aa1309ee0` |

A cópia baixada passou CRC, auditoria das dependências, identidade do core
no manifesto nativo e em `libmain.so`, e verificação criptográfica V2 pelo
apksig. Os hashes do cache nativo identificam os arquivos anteriores ao
strip do AGP; a auditoria distingue esse estágio dos bytes finais assinados.
O certificado é o mesmo das versões anteriores. A verificação não instala
nem executa o jogo. Ainda falta medir a cobertura dos caminhos, o tempo
total e a equivalência visual da #806 no aparelho.
