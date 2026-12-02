# PPSA01341 01.007.000 — causal matrix

> **Diretriz vigente — confirmação explícita do usuário, 27/11/2026:** P8/P(8) foi descartado como modelo de investigação. O único método operacional é V4, por contratos causais locais. Não há obrigação de decidir uma divisão global nem reportar seu intervalo ou status. A documentação histórica abaixo conserva evidências e decisões anteriores, mas seus roteiros, prioridades e estados globais antigos não são instruções vigentes. Os identificadores P8_USE são apenas marcadores técnicos de captura.

Contrato normativo: [V4](DEMONS_V4_LOCAL_CONTRACT.md).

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
