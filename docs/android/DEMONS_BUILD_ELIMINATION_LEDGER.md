# Demon's Souls — registro de eliminação causal por build

> **Diretriz vigente — confirmação explícita do usuário, 27/11/2026:** P8/P(8) foi descartado como modelo de investigação. O único método operacional é V4, por contratos causais locais. Não há obrigação de decidir uma divisão global nem reportar seu intervalo ou status. A documentação histórica abaixo conserva evidências e decisões anteriores, mas seus roteiros, prioridades e estados globais antigos não são instruções vigentes. Os identificadores P8_USE são apenas marcadores técnicos de captura.

Contrato normativo: [V4](DEMONS_V4_LOCAL_CONTRACT.md).

## Build #801 — registro atual do lote serial

Revisão pública de base: `aabb78e`; a otimização de prontidão foi publicada
em `029c9b0`. O lote acrescenta a eliminação da cópia temporária da chave
no memo exato da SRT, preservando o caminho serial.

- Operações locais: consulta de prontidão/reserva de stream e identidade da chave exata da SRT.
- Prova de prontidão: 157.080 estados alcançáveis, quatro cenários e dois controles negativos, compilando os corpos de produção com mocks independentes.
- Prova da chave: 200.000 layouts contra serializador/hash de referência; testes integrados de miss, hit, admissão, cooldown e callbacks que alteram os dados de entrada.
- Alcance: controle de fluxo host, igualdade da chave e materialização no harness. Não é validação Vulkan, concorrência real ou gameplay.
- Nenhum novo ramo visual foi eliminado. Os certificados visuais anteriores mantêm seu escopo no histórico fixado abaixo.
- APK 801: compilado, assinado, baixado e verificado no core `251e6ea`; arquivo entregue.
- Fast gate e job do APK: aprovados. No conjunto nativo adicional, `resource_materialization` e `demons_souls_idle_arm64` passaram; `shader_cfg` falhou na recusa de limite inclusivo de indução. Os testes compile-only subsequentes não executaram.
- [Execução da build e testes](https://github.com/erickmendes22/KytyPS5Plus-Android/actions/runs/46524518528).

Próxima decisão: corrigir o oráculo antigo de `shader_cfg`, distinguindo
a recusa do plano limitado e o fallback BDA válido. O matcher rejeita
corretamente o limite inclusivo; a reprodução nos dois modos não exige
mudar produção. A continuidade de desempenho exige
provar equivalência das operações seriais modificadas; aceitação no
aparelho exige equivalência visual e menor tempo total por flip em
comparação pareada.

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
