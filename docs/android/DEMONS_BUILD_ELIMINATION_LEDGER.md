# Demon's Souls — registro de eliminação causal por build

> **Diretriz vigente — confirmação explícita do usuário, 27/11/2026:** P8/P(8) foi descartado como modelo de investigação. O único método operacional é V4, por contratos causais locais. Não há obrigação de decidir uma divisão global nem reportar seu intervalo ou status. A documentação histórica abaixo conserva evidências e decisões anteriores, mas seus roteiros, prioridades e estados globais antigos não são instruções vigentes. Os identificadores P8_USE são apenas marcadores técnicos de captura.

Contrato normativo: [V4](DEMONS_V4_LOCAL_CONTRACT.md).

## Lote serial após a #798 — registro atual

Revisão pública de base: `aabb78e`; a otimização de prontidão foi publicada
em `029c9b0`. O lote acrescenta a eliminação da cópia temporária da chave
no memo exato da SRT, preservando o caminho serial.

- Operações locais: consulta de prontidão/reserva de stream e identidade da chave exata da SRT.
- Prova de prontidão: 157.080 estados alcançáveis, quatro cenários e dois controles negativos, compilando os corpos de produção com mocks independentes.
- Prova da chave: 200.000 layouts contra serializador/hash de referência; testes integrados de miss, hit, admissão, cooldown e callbacks que alteram os dados de entrada.
- Alcance: controle de fluxo host, igualdade da chave e materialização no harness. Não é validação Vulkan, concorrência real ou gameplay.
- Nenhum novo ramo visual foi eliminado. Os certificados visuais anteriores mantêm seu escopo no histórico fixado abaixo.
- APK e CI finais: pendentes nesta revisão da documentação.

Próxima decisão: aceitar a integração após compilação e regressões da build
final; a aceitação de desempenho no aparelho exige equivalência visual e
menor tempo total por flip em uma comparação pareada. Se a regressão local
falhar, corrigir a operação que divergiu antes da entrega.

[Revisão de código e referências PC](DEMONS_798_PERFORMANCE_REVIEW.md).

## Histórico preservado

[Versão histórica completa em `aabb78e`](https://github.com/erickmendes22/KytyPS5Plus-Android/blob/aabb78e4fe074bfc543651183632fd22e822235a/docs/android/DEMONS_BUILD_ELIMINATION_LEDGER.md).

A referência é imutável. As evidências, limites e decisões anteriores
continuam disponíveis nessa revisão; este resumo não os substitui nem
amplia seu alcance. Consulte essa versão antes de retomar uma aresta
histórica. O mesmo conteúdo pode ser recuperado no checkout com:

```sh
git show aabb78e4fe074bfc543651183632fd22e822235a:docs/android/DEMONS_BUILD_ELIMINATION_LEDGER.md
```
