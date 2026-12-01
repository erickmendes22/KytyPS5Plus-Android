# Build #807 — contratos da materialização serial

## Escopo e revisões

O contrato de integração conserva snapshot, especialização, identidade da memo,
ordem semântica dos leitores e autoridade dos bytes da mesma operação. O lote
retira trabalho repetido e permite atender uma leitura SRT concluída sem publicar
prematuramente outros bytes da página. A preparação permanece serial.

Revisões publicadas sem build intermediária: `54799b7` (capture), `4b4743c`
(acessores IR inline), `c90941b` (readback concluído) e `2467ba5` (agrupamento
aninhado). O APK ativa o readback concluído e a disponibilização dos acessores inline. Mantém a comparação dos agrupamentos no mesmo binário.

## Quatro contratos locais

| Operação | Mudança e condição | Prova sintética e limite |
|---|---|---|
| Capacidades através de capture | `SrtReadCapture` encaminha os leitores puros narrow/wide com o `userdata` original. Após sucesso, os observadores conservam somente os campos semânticos, na ordem original, sem registrar gaps como leituras guest. | `ObservedFunctional` compara snapshot, especialização, publicações, intervalos e log exato; inclui ambas as ordens de wrappers, HostRead, leitores stateful e recusas. Clean/branch/strict conservam suas políticas. |
| Ponteiro aninhado já resolvido | Campos compartilham a identidade das expressões que formam o ponteiro. As duas metades precisam estar concluídas na geração e no contexto atuais; o agrupamento não avalia antecipadamente o ponteiro. | `NestedFunctional` e `MemoStateFunctional` comparam rotação de tabelas, dirty/imagem/unmapped, contexto de leitor, memo parcial/stale/Visiting/Unknown e callbacks que mudam userdata. Falta de prova retém o caminho escalar. |
| Acessores IR disponíveis para inline | Trinta definições de `Value`/`Inst` passam de `Value.cpp` para `Value.h`, com corpos idênticos e `inline`. O compilador pode otimizar chamadas entre unidades sem LTO. | A conferência das 30 definições não encontrou mudança de corpo ou layout. As regressões de materialização, programa aritmético e clean batch passaram em modos exatos desligado/ligado. Localização de assertions muda com o arquivo; efeito no código gerado depende do compilador. |
| Leitura SRT GPU concluída | Copia 1–64 bytes de buffer coerente residente quando o writer exato não zero já terminou, não há publicação pendente e outro intervalo dirty da página ainda requer espera. | Quarenta controles do corpo de produção e três mutações inseguras rejeitadas. Não publica backing, não remove dirty e não libera a página. A fixture não executa Vulkan nem mede cobertura no aparelho. |

Uma política de pausa entre provas recusadas foi testada e descartada: depois de respeitar integralmente os limites atuais de página e memo, ela aumentou o custo de cenários aninhados recusados. A integração conserva somente o reordenamento das consultas para depois da elegibilidade do grupo. Nenhum histórico adicional de recusa permanece em Scratch.

As duas primeiras operações estão em
[SrtScalarRunTests.cpp](../../tests/SrtScalarRunTests.cpp). As regressões da
terceira usam [ResourceMaterializationTests.cpp](../../tests/ResourceMaterializationTests.cpp),
[SrtArithmeticProgramTests.cpp](../../tests/SrtArithmeticProgramTests.cpp) e
[SrtCleanBatchTests.cpp](../../tests/SrtCleanBatchTests.cpp). O readback tem
[runner reproduzível](../../tests/manual/completed_shader_read_test.py) e
[fixture pública](../../tests/manual/completed_shader_read_fixture.cpp).
Sua prova de barreira, stamps, threads, controles e limitações está no
[contrato de leitura concluída](DEMONS_COMPLETED_SRT_READ_CONTRACT.md).

## Composição, contadores e decisão

`SrtCapturedFields` conta campos atendidos por agrupamento narrow/wide com
observadores de capture; `SrtNestedFields` conta campos agrupados a partir de
ponteiro aninhado já resolvido. **Podem contar o mesmo campo e não devem ser
somados.** Os contadores acompanham os sucessos reais, na amostra de pacotes do
`DS_COST`; não medem tempo economizado. Os cinco contadores `SrtCompleted*`
mostram o funil de elegibilidade e atendimento do readback.

**O readback conserva dirty e pode aumentar revalidação ou rematerialização da
ResourceMemo até a publicação normal.** Não relaxar clean/strict para compensar.
O guard do escritor posterior evita conservar dirty quando toda a página já
pode ser publicada sem essa espera. O saldo precisa considerar tempo total,
download, cobertura e hits/misses/uncached em conjunto.

Os certificados locais fecham apenas as operações exercitadas. Nenhum novo
ramo visual foi eliminado. Os testes combinados do host mostraram 19–32% de
redução em grupos diretos limpos e 24–33% em grupos com ponteiro já resolvido.
Com recusas repetidas, houve 6–9% de custo extra nos casos direto ou aninhado
com pai ainda indisponível. Falta cobertura real por classe no Android.
Por isso, o agrupamento adicional na captura e por ponteiro aninhado exige
`KYTY_DS_SRT_EXTENDED_BATCH=1`. Em modo padrão, os wrappers e os grupos
aninhados novos não tentam a prova. As capacidades diretas da 806 seguem ativas.
### Comparação no aparelho

Usar a mesma cena, save, câmera, driver, resolução, política de clocks e caches
aquecidos. A build padrão testa os bytes concluídos. Na mesma build,
`KYTY_DS_SRT_COMPLETED_READ=0` repõe o readback anterior como controle.
Uma repetição com `KYTY_DS_SRT_EXTENDED_BATCH=1` permite testar os agrupamentos
separadamente. As opções são variáveis de ambiente do jogo, uma por linha.
Deixar `KYTY_DS_READBACK_PROFILE` desligado durante as medições de tempo.
Em uma sessão curta à parte, `KYTY_DS_READBACK_PROFILE=1` chama o perfil
nativo existente e exporta `[perf-readback]` com opcode, página, bytes, modo
de readback e distância ao escritor.

A comparação decide se a nova leitura é usada, se cai o custo de download
no recorte e se o ganho se mantém no tempo total por flip, com iluminação,
geometria e estabilidade equivalentes. Se não houver cobertura ou se o ganho
migrar para custo da memo, usar o perfil do controle para localizar o leitor
dominante. Os valores dos testes de host não projetam FPS Android.
