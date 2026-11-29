# KytyPS5 Plus #773 — Demon’s Souls

Captura `KytyPS5-Plus-diagnostics-20261129-100125.zip`, SHA-256 `5d2a7f773147a50f3d4bd94f9065d1ee7d6fe9ac7fce113ca2d0956484610cbc`. O ZIP passou na verificação de integridade. O log atual identifica o core `9b97e01` e o título PPSA01341.

## Da memória do guest à emissão de geometria

| Etapa | Resultado local |
| --- | --- |
| Vetores e comprimentos | 32 despachos de fb18 e 558 lanes completas. O replay conferiu nas 3.348 componentes das transformações e nos 1.116 comprimentos. Os carregamentos das matrizes bateram com os registros de objeto nas comparações gravadas. |
| Origem do zero | Nas 518 lanes sem projeção, o DWORD em `s[24:25]+0x1f9c` já era zero na memória do guest. O SRT[65] e os predicados nativos dos dois ramos conferiram. Os dois comprimentos observados eram zero e nenhuma lane chegou ao atômico. |
| Descritor de imagem | O backing contém um descritor nos dois caminhos. Despachos inativos publicam o descritor vazio e pulam as duas amostragens, conforme o tratamento de recursos fora dos blocos alcançáveis em `SrtWalker.cpp` e `ResourceMaterialization.cpp`. O descritor ativo bate com o backing em f386, f410 e f466. |
| Controle positivo | f410/s12118 usou SRT[65]=1, com `+0x1f9c` em `0x3c521f66c`. Os 80 testes de projeção passaram e as 80 amostras nativas retornaram 1,0. Nas 40 lanes os comprimentos foram não zero. Vinte lanes dos objetos 2 e 4 alcançaram o atômico. Os DWORDs 0 e 21 no endereço `0x2093634c0` passaram de 34 para 54. O draw registrado no início de f411 consumiu 54 instâncias em `0x20934d2a0`, com writer `f0c140ea8df8f532` no tick 35067, três ticks após a captura pós-despacho de fb18. |

Os cinco trechos de backing de projeção bateram com o SRT nos 32 despachos. Nenhum candidato de escrita compute foi registrado no DWORD de ativação. Esse resultado confirma o que o shader recebeu e como reagiu. O ZIP não traz o último store da CPU guest nem uma referência da mesma câmera e objeto em que o valor deveria ser outro.

## Relação com o G-buffer

Em f409, o log registra um draw indireto com 8.907 índices e 48 instâncias. Os dois draws de material examinados posteriormente nesse frame mantiveram as 64 amostras pretas no grid do G-buffer, com 190 e 308 pixels alterados nas capturas da camada inteira. O ZIP não liga o conteúdo daquele argumento às posições e à cobertura desse draw de 48 instâncias. A coexistência de emissão indireta e G-buffer predominantemente escuro derruba a interpretação de que a ausência de qualquer emissão explique a captura inteira.

A janela ligada à perda em f506 tem o alvo de material `0x287ae0000` em versão 39740, submit 15029. Os campos `native_index_count` e `instances` dos arquivos de entrada guardam valores da estrutura local. Os comandos efetivos estão no diário `ds_prelight_events_0.jsonl`. O join de `draw_prepared.command` com `indirect_source`, `indirect_fixed` e a consulta de oclusão resolve os três draws de material da mesma janela.

| Draw em f506/s15026 | Arg guest | Índices e instâncias na origem e após fixup | Amostras | Pixels coloridos antes e depois |
| --- | --- | --- | --- | --- |
| 734 | `0x20934d2a0` | 8.907 índices, 0 instâncias | 0 | 678 → 678 |
| 746 | `0x20934d540` | 9 índices, 0 instâncias | 0 | 678 → 678 |
| 758 | `0x20934dd20` | 12 índices, 0 instâncias | 0 | 678 → 678 |

Além da contagem, o hash do G-buffer é idêntico antes e depois de cada um dos três draws. Os três draws de depth em f505, usando os mesmos endereços, também receberam instância zero. O diário associa os seis argumentos ao writer `f0c140ea8df8f532`, tick 45826. Dos 15 pares de snapshots de argumentos existentes no diário, os 15 são iguais antes e após fixup. No draw de céu que se segue à janela de material, o número de pixels coloridos mudou de 678 para 596, então o material já era escasso quando o céu chegou.

O oráculo independente de posições conferiu 39 registros e 239.976 componentes, incluindo 41.120 NaNs reproduzidos. No par sky/depth do f506, o modelo de rasterização a partir das posições capturadas reproduziu a máscara dos 1.439.404 pixels com depth alterado, sem divergência de máscara. Isso valida operações locais e mantém aberta a identidade do draw que deveria preencher o material de cenário.

## Próxima comparação causal

O replay fecha localmente fixup e a ausência de cobertura dos três draws em f506. A versão do slot 2 consumida por `f0c140` no tick 45826 não está no ZIP. O controle positivo f410→f411 prova emissão para o endereço `0x20934d2a0`, mas o diário de cobertura contém apenas f505 e f506. A comparação seguinte precisa ligar, na mesma captura, os bytes escritos pelo produtor de `f0c140` aos argumentos usados nos passes de depth e material, incluindo a cobertura de pelo menos uma versão com contagem positiva. Só uma diferença que sobreviva a essa associação sustenta alterar o renderer.

## Recuperação dos arquivos do aparelho

Em f361/s10176, o despacho de preenchimento a5cc usou 44 grupos de 64, com um descritor de 2.816 DWORDs. Todos os 2.816 valores pós-despacho eram zero, incluindo as posições 0, 22 e 88. O slot 2 de f0c140 no mesmo submit contém os mesmos 2.816 valores. Isso certifica o estado após o preenchimento. O snapshot não mede quantos DWORDs já estavam zerados antes.

Em f410/s12118, slot 7 de 3b7e começou inteiramente zerado. Os índices 0 e 21 passaram para 34, com 17 nos contadores dos objetos 2 e 4 no slot 5. Todos os 2.816 DWORDs do slot 7 após 3b7e (tick 35044) conferem com o slot 7 antes de fb18 (35045). Após fb18, os índices 0 e 21 chegaram a 54. Os slots 8, 9 e 10 também conferem integralmente entre os despachos. Os slots 4 e 5 diferem entre eles e têm outros candidatos a escrita registrados. A associação do draw seguinte de 54 instâncias vale para o índice 0.

Nos pacotes guest, f505/s15002 (IDs 4277–5293) e f506/s15025 (10500–11516) contêm a mesma sequência de 112 despachos em endereço de programa, opcode e operandos do pacote de dispatch. São 94 diretos e 18 indiretos em cada intervalo. Na segunda janela, os 112 despachos têm marcador nativo associado. Os marcadores 545 e 656 ligam o preenchimento e a montagem ao mesmo buffer nativo, offset 111808 e extensão 11264. Entre eles, nenhum dos 110 shaders é 3b7e ou fb18 e nenhum descritor marcado para escrita se sobrepõe ao intervalo. Os pacotes indiretos dão os endereços dos argumentos, sem certificar seu conteúdo. A enumeração não cobre todos os possíveis escritores da memória.

Os draws de material 734/746/758 são anteriores no registro aos marcadores 545–656 e identificam o writer tick 45826. A captura do frame 506 demonstra repetição do padrão de comandos, sem substituir os operandos da geração usada por esses três draws. O diário ainda registra uma nova versão com contagem zero no comando 872, tick de escrita 46436. O motivo pelo qual o jogo selecionou uma sequência sem os dois produtores do controle positivo continua aberto. A seleção pode ser legítima. Uma comparação de visibilidade precisa identificar o objeto e o passe de material esperados para a câmera.
