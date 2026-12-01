# Materialização serial e intervalos limpos limitados

Base executável: #802 (`8862100`), restaurada em `5905c3e`. O checkpoint de
restauração não gerou APK. As novas mudanças são publicadas individualmente
com `[skip ci]`, e a integração gera uma única build.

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
