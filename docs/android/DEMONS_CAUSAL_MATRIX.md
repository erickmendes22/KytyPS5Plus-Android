# PPSA01341 01.007.000 — causal matrix

> **Diretriz vigente — confirmação explícita do usuário, 27/11/2026:** P8/P(8) foi descartado como modelo de investigação. O único método operacional é V4, por contratos causais locais. Não há obrigação de decidir uma divisão global nem reportar seu intervalo ou status. A documentação histórica abaixo conserva evidências e decisões anteriores, mas seus roteiros, prioridades e estados globais antigos não são instruções vigentes. Os identificadores P8_USE são apenas marcadores técnicos de captura.

Contrato normativo: [V4](DEMONS_V4_LOCAL_CONTRACT.md).

## Lote serial após a #798 — matriz local de validação

A continuidade sobre `aabb78e` preserva a preparação serial e a coerência.
As operações de desempenho abaixo não reinterpretam os contratos visuais
ou certificados anteriores, preservados no histórico fixado.

| Operação | Contrato | Prova local | Pendente |
|---|---|---|---|
| Prontidão de timeline | Tick aberto não é publicado como concluído; espera obrigatória e ordem de publicação permanecem | Corpos de produção, 157.080 estados, quatro cenários, dois controles negativos | CI e execução no aparelho |
| Chave do memo exato | Mesma sequência de palavras, hash e igualdade integral; captura anterior ao primeiro callback preservada | 200.000 layouts diferenciais e ResourceMaterializationTests, incluindo callbacks que alteram a entrada | CI e efeito em gameplay |

O contrato ativo de integração deste lote é preservar as saídas dessas
operações enquanto se elimina trabalho serial redundante. O teste host
não certifica comportamento de driver, visibilidade de memória ou races.
Nenhum corte visual novo. APK final ainda pendente.

Próxima decisão: falha nas regressões exige reparar a operação divergente;
regressões aprovadas permitem entregar a build para comparação pareada de
estabilidade, equivalência visual e tempo total por flip.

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
