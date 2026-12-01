# Leitura SRT de bytes GPU concluídos

## Operação e limite do contrato

`TryReadShaderBytesBeforePagePublication` atende uma leitura explícita da SRT de 1–64 bytes
quando seu último escritor GPU já terminou e a publicação normal da página
esperaria por outro escritor de bytes diferentes. A saída é copiada diretamente
da alocação nativa coerente para o chamador. O backing guest, os intervalos dirty,
os escritores pendentes e a proteção da página permanecem intactos.

A operação substituída é a leitura desses mesmos bytes na mesma preparação
serial. O teste compara sua saída com o caminho original de publicação da página
e verifica a convergência quando ocorre posteriormente um fault guest ou uma
escrita CPU. Não é uma prova de desempenho no Android, de visibilidade de um
driver Vulkan real ou de cobertura em uma captura de gameplay.

O ponto de integração é o ramo `image_sync` de `TryReadShaderResourceBacking`
que já escolheu um buffer GPU-dirty e recebeu `ShaderResourceRead::OrdinaryScalar`.
O checkpoint anterior chamava a otimização antes de distinguir os leitores do
mesmo gateway. O opt-in explícito do leitor escalar separa a operação das
leituras de branch, especialização, reconciliação de material e diagnósticos do
processador de comandos. Esses chamadores conservam a publicação anterior.

## Condições necessárias

| Condição | Motivo e fonte |
|---|---|
| Configuração DS habilitada, com opt-out `KYTY_DS_SRT_COMPLETED_READ=0` | O padrão deriva de `KYTY_DS_BVH_SRT_COHERENCE`; a integração fica restrita à leitura SRT explícita. |
| `m_targeted_readback` e `ShaderWriteRetickEnabled()` | Exige a barreira host no submit e a correção que atribui ao produtor shader o tick final de emissão. |
| GPU thread, pipeline desabilitado e nenhum `RecordThread` criado | Preserva a serialização dos índices, escritores e inserções de callbacks. A consulta `BackIfCreated()` também recusa um recorder antigo após desligar o live knob. |
| Pedido não vazio, no máximo 64 bytes, sem wrap/fold descontínuo e dentro de uma página | Evita ampliar implicitamente a unidade de autoridade. A dobra do endereço usa `AddressFold::FoldSpan`. |
| Buffer residente válido, contendo o pedido e `HOST_COHERENT` | Não cria, migra, carrega ou invalida alocações. A invalidação não coerente poderia alcançar átomos com outros escritores. |
| A página ainda é GPU-owned e `RangeSet::Contains` cobre todo o pedido | Não mistura bytes CPU e GPU nem libera uma página protegida parcialmente. |
| `WriterTick(request)` é diferente de zero | Entradas ausentes ou podadas recusam a otimização. No modo padrão, a leitura usa apenas progresso já observado. |
| Nenhuma publicação de backing nem callback de prioridade pendente | Impede ultrapassar callbacks antigos ou depender de uma fila de publicação cuja instrumentação pode estar desligada. |
| Algum intervalo dirty da página tem writer posterior ao progresso conhecido | Só mantém a página dirty quando a publicação original exigiria essa espera adicional. Se todos terminaram, a publicação original limpa a página normalmente. |

Qualquer recusa devolve `false` e mantém o readback original. A obtenção de uma
vista host pode mapear uma alocação existente; não muda a autoridade dos bytes.

Com `KYTY_DS_SRT_WAIT_EXACT_WRITER=1`, o caminho também admite um escritor
ainda em execução cujo command buffer já fechou. A publicação da página precisa
depender de um tick estritamente posterior a esse escritor. O scheduler espera
pelo escritor exato sem submeter o command buffer aberto. É indispensável provar
a alocação coerente e obter a vista host antes da espera. Se um byte do pedido
depende do tick corrente, a operação segue pelo readback completo. A opção
permanece desligada até haver resultado de gameplay.

## Escritores, visibilidade e threads

`WriterTick` examina primeiro `m_pending_writes`: um write ainda sem stamp que
intersecta o pedido exige o tick corrente. Depois seleciona o maior tick dos
intervalos registrados. `StampPendingWritesSlow` atribui o tick da emissão;
`RetagShaderWrite` corrige a mudança de tick durante a preparação.

`JoinOverlap` também chama `MarkWritten` para toda a região copiada ao substituir
um buffer. Portanto, o tick antigo de um produtor não permite ler antes da cópia
de migração. O controle `pending_buffer_migration` reproduz essa dependência de
buffer inteiro, além do controle de write pendente exato.

Com targeted readback, `CommandScheduler::Submit` termina cada command buffer
com uma barreira `AllCommands/MemoryWrite → Host/HostRead`, antes de sinalizar seu
tick. `KnownGpuTick` é publicado com release e lido com acquire após a observação
da conclusão. A alocação coerente dispensa invalidação host; o novo caminho só
lê os bytes do escritor concluído. Essa justificativa usa o mesmo mecanismo de
visibilidade que o readback in-place existente. Os testes host não executam
essas operações Vulkan.

O accessor `HasOutstandingPriorityOperations` lê com acquire o contador que é
incrementado ao enfileirar callbacks e decrementado com release somente depois
de sua execução. Como a leitura só ocorre na GPU thread serial, ela não pode
intercalar uma nova inserção feita por essa própria thread. A recusa de qualquer
callback pendente é conservadora e também cobre callbacks de imagem. O ledger
de publicação por intervalo permanece como uma segunda recusa.

O memcpy conserva backing, intervalos dirty, proteção e fila de publicação.
O modo opcional chama apenas `Wait` com um tick anterior. Nessa condição o
scheduler espera pelo sinal e conserva o command buffer aberto, sem chamar
`Submit` ou `BeginNext`. Um fault CPU posterior continua
encontrando a página protegida. O caminho original publica todos os bytes GPU e,
em um write fault, transfere a página para CPU por `TakeGpuPagesForCpu` antes de a
escrita CPU prosseguir. Os controles preservam o valor do vizinho GPU nessa
transição.

Fontes: [BufferCache](../../src/graphics/host_gpu/renderer/cache/bufferCache.cpp),
[CommandScheduler](../../src/graphics/host_gpu/renderer/commandScheduler.cpp),
[MasterSemaphore](../../src/graphics/host_gpu/renderer/masterSemaphore.h),
[MemoryTracker](../../src/graphics/host_gpu/memoryTracker.h),
[leitores da SRT](../../src/kernel/memory.cpp).

## Desempenho: o que ainda depende de execução real

**Preservar dirty pode aumentar revalidação ou rematerialização da ResourceMemo
até a publicação normal.** `TryReadCleanShaderResourceBacking` continua recusando
esses bytes. Isso pode trocar parte da espera eliminada por custo adicional de
CPU. O teste do método isolado não mede esse saldo, nem permite projetar FPS.
Não relaxar clean ou strict para compensar esse custo.

O guard do escritor posterior evita manter dirty quando a página inteira já
pode ser publicada sem aquela espera. Mesmo assim, é necessário comparar o
tempo total por flip, as esperas de download e os hits/misses/uncached da memo na
mesma cena e configuração. A redução de uma chamada ou de um contador isolado
não comprova melhora líquida. Um ganho de latência não é atribuído ao caminho
antes de verificar sua cobertura e esse saldo.

Os contadores usam a mesma amostra de pacotes do `DS_COST`; não são timers nem
estimativas de milissegundos economizados:

| Contador `UfcPerf::FastPath` | Significado |
|---|---|
| `SrtCompletedTry` | Pedido SRT dirty que passou pelos guards de configuração, thread e endereço. |
| `SrtCompletedWriter` | Buffer coerente/dirty válido com escritor exato não zero e concluído. |
| `SrtCompletedPageWait` | A publicação da página encontraria outro escritor dirty ainda pendente. |
| `SrtCompletedRead` | Pedido efetivamente atendido na vista nativa, incluindo os da espera antecipada opcional. |
| `SrtCompletedBytes` | Bytes desses pedidos atendidos. |
| `SrtExactWriterWait` | Subconjunto atendido depois da espera exclusiva pelo escritor anterior. |

## Teste reprodutível

```sh
python3 tests/manual/completed_shader_read_test.py
```

São necessários Python 3, um compilador Linux C++20 e os headers fmt do checkout.
Em um worktree sem submódulos inicializados, `--fmt-include` permite indicar os
headers já existentes. `--output-dir` conserva os resultados, logs e hashes de
origem; sem a opção, o teste usa e remove um diretório temporário. O runner não
usa capturas nem qualquer arquivo privado.

O teste extrai os corpos atuais de `TryReadShaderBytesBeforePagePublication`, `SetWriteTick`,
`WriterTick`, `ReadBackInPlace` e da coleta de páginas de `DownloadBufferMemory`.
Usa as implementações reais de `MemoryTracker`, `RegionManager`, `PageManager`,
`RangeSet`, `MultiLevelPageTable` e `AddressFold`. A troca do nome da classe é a
única alteração nos corpos completos extraídos. GPU, scheduler, buffer nativo,
backing, slots e chamadas de proteção são modelos controlados. Não há fault
real do sistema operacional nem medição Android.

### Quarenta controles de produção

| Nome | Verificação |
|---|---|
| `completed_exact_0_direct` | Zero válido devolvido sem espera ou publicação. |
| `completed_exact_0_cpu_overwrite` | Zero seguido de write fault preserva o vizinho GPU. |
| `completed_exact_0_guest_fault` | Zero seguido de read fault converge ao backing original. |
| `completed_exact_305419896_direct` | DWORD ordinário devolvido sem efeitos de autoridade. |
| `completed_exact_305419896_cpu_overwrite` | DWORD ordinário seguido de sobrescrita CPU correta. |
| `completed_exact_305419896_guest_fault` | DWORD ordinário seguido de publicação equivalente. |
| `completed_exact_4294967295_direct` | `0xffffffff` tratado como dado válido. |
| `completed_exact_4294967295_cpu_overwrite` | Sobrescrita CPU após `0xffffffff` preserva vizinho. |
| `completed_exact_4294967295_guest_fault` | Fault posterior publica os mesmos intervalos. |
| `own_writer_unfinished` | Recusa escritor exato ainda em voo. |
| `own_write_unstamped` | Recusa write exato pendente de stamp. |
| `noncoherent_allocation` | Recusa memória que exigiria invalidação. |
| `unmappable_allocation` | Recusa ausência de vista host. |
| `pending_buffer_publication` | Recusa publicação antiga e preserva sua ordem no fallback. |
| `partial_gpu_ownership` | Recusa pedido parcialmente dirty. |
| `guest_fault_excluded` | Chamador de fault conserva o caminho original. |
| `cross_page_request` | Recusa pedido cruzando página. |
| `missing_or_pruned_writer` | Recusa writer zero/ausente. |
| `priority_callback_outstanding` | Recusa callback global pendente mesmo sem ledger de publicação. |
| `deleted_buffer` | Recusa proprietário retirado. |
| `missing_owner` | Recusa entrada vazia no índice. |
| `targeted_disabled` | Exige o modo com barreira host. |
| `shader_retick_disabled` | Exige correção de stamp do shader. |
| `non_gpu_thread` | Recusa outro contexto de execução. |
| `pipeline_enabled` | Recusa pipeline paralelo. |
| `page_not_gpu_owned` | Não usa ledger de bytes sem a propriedade correspondente da página. |
| `null_destination` | Recusa destino nulo. |
| `empty_request` | Recusa zero bytes. |
| `oversized_request` | Recusa mais de 64 bytes. |
| `nonresident_page` | Não materializa uma página ausente. |
| `recorder_created` | Recusa recorder prévio mesmo com live knob desligado. |
| `page_already_complete` | Preserva publicação normal quando não existe espera extra. |
| `folded_and_invalid_spans` | Atende alias dobrado válido; recusa wrap e fronteira de dobra. |
| `repeated_then_complete` | Leituras repetidas não mudam dirty; conclusão posterior restaura publicação normal. |
| `completed_64_bytes` | Compara todos os 64 bytes com a publicação original. |
| `clean_neighbor_writer_excluded` | Writer de bytes clean da página não cria elegibilidade. |
| `pending_neighbor_retained` | Mantém o stamp pendente do vizinho e atende só os bytes concluídos. |
| `pending_buffer_migration` | Cópia de migração pendente impede a leitura da nova alocação. |
| `configuration_opt_out` | Opção explícita zero desabilita o candidato. |
| `configuration_other_title` | Sem flag DS, o caminho permanece desabilitado. |

Os dez controles adicionais exercitam o roteamento do leitor comum e do
padrão, a espera pelo tick 41 em vez de 42 com o vizinho aberto ou já submetido,
publicação posterior, escritor corrente, datas de escrita iguais, publicação
pendente, pedido com parte ainda em voo, vista ausente e escrita corrente sem
stamp. O comparador verifica os bytes de saída, a sequência de ticks, o estado
do command buffer e o backing final após a publicação posterior.

Quatro variantes temporárias inseguras devem falhar no comparador:
`incomplete_writer` omite o tratamento de escritor em voo,
`pending_publication` ignora a fase de publicação, `lost_dirty_bytes` descarta
dirty sem publicar, e `skip_exact_wait` deixa a leitura avançar antes do tick
do escritor. O runner recompila a fixture usando o corpo de produção.
O teste modela os ticks e preserva a mesma política de contenção, mas a
cobertura, a latência e a execução Vulkan dependem do aparelho.
