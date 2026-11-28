# #771 — resultado real e auditoria local do acervo (28/11/2026)

## Identificação
APK core 537ace6ea401e6191ce9d7cf888c65ee59dd0aeb; ZIP KytyPS5-Plus-diagnostics-20261128-203109.zip; 31.091.158 bytes, 982 membros, CRC íntegro, 75 entradas completas de manifesto verificadas. SHA-256 bc8a60d40a57cf4d449da4d0d5db1b2e8c8c2e3ea52b41c3e85a9d8c25af6505. O pedido do usuário anterior à entrega da #771 foi interromper a sequência de diagnósticos Android e auditar localmente caso não apareça correção.

## O que a #771 realmente provou
| Relight frame | Produtor frame/submit | Source VA | Physical | Inicial/pré-escrita | Backing/scatter |
|---|---|---|---:|---|---|
| 297 | 249/6729 | 0x3ae573800 | 7048017920 | 512 zeros / 512 zeros | 512/512 |
| 571 | 425/12871 | 0x3d7473800 | 7460960256 | 512 zeros / 512 zeros | 512/512 |
| 694 | 425/12871 | 0x3d7473800 | 7460960256 | 512 zeros / 512 zeros | 512/512 |

A primeira falha ocorre no início da página, 0x800 antes da linha. O contexto de CPU da primeira contém RIP 0x910004142, instruções VMOVNTDQ [rdi],xmm0 e [rdi+0x10],xmm1 etc. RSI 0x3abfa1620, RDI 0x3ae573000, candidato adquirido 0x3abfa1e20. Comparação original sem alinhamento: 200/512 iguais. Comparação deslocada: candidate[0:480] == ray_words[32:512], 480/480, 349 não nulos. Compatível com RSI já avançado em 128 bytes; faltam as primeiras 32 palavras e instruções anteriores para provar equivalência integral. Segunda falha não contém contexto guest. Identidade do backing preservada. Não há prova de corrupção de arquivo, HLE ou copy/scatter. Nenhum fix de produção decorre dessa evidência.

## Auditoria offline executada
53 ZIPs distintos por nome, 23/11 15:51 a 28/11 20:31, 890.113.035 bytes comprimidos, 26.829 membros. CRC de todos passou. 823 entradas completas verificadas por bytes/SHA-256, 0 divergências; 2 entradas budget_exceeded no ZIP 26/11 21:25:15 (capture-status.json e witness_trim_trigger.gfxr). Não equivale à inspeção de todos os 298+ nomes previamente inventariados, nem todos os bytes de manifesto de formatos anteriores. Script offline ds_v4_local_audit.py e inventário JSON entregues no chat. As 20 imagens de flip foram reconstruídas a partir do formato Vulkan 64, sem iluminação artificial.

386 registros de material: 43 bright, todos PS b631777eb4aee68c, stencil 68, colored_before = colored_after = 1.440.000. Onset/dark têm PS afd9334e8581cda2/e31a5473e9ee7503, stencil 86. Assim bright/dark não é controle positivo da mesma superfície. A classificação automática também selecionou neblina (27/11 21:50:42 f311) e menu (28/11 16:38:23 f291). 18/20 flips mostram gameplay escuro. Não usar rótulo de fase como prova de gameplay saudável.

18 capturas V4 de seis ZIPs, #766–771: position = [-16,-512,-16,16]; 12 dark_phase=true e seis false. Todas as 512 palavras da linha têm SHA-256 b1ca24a3f1866beb850bb37879533fa81fd3a7ead2021e382a21ba455fd292ca; os 768 campos RGB FP16 têm SHA-256 b5d235a1cf2ea00d9965b655857c867d604522a35bf45ad1fe211f1a86b1c537. Oito de 256 raios RGB não nulos, máximo 0,0001423358917. Não é testemunha discriminante da transição. Isto não prova que toda a radiância esteja correta.

## Cobertura material real: 20 comparações completas no mesmo frame/submit
Máscara do G-buffer layer0 (R32_UINT, VkFormat98, palavra & 0x00ffffff != 0) comparada pixel a pixel ao stencil 86, com extent/version estáveis. 28.800.000 pixels e zero diferenças. Nas 18 capturas de gameplay, material não preto varia de 436 a 33.451 de 1.440.000 pixels (0,0303% a 2,323%). As duas capturas não-gameplay têm zero. Em #771 f476, P8_FULL_26.bin layer0 owner 0x287ae0000 version 53028, P8_FULL_30.bin stencil: 580 pixels exatamente; 1.439.420 palavras ff000000/stencil 68. HDR Q0/Q8/Q33 (P8_FULL_31/41/50.bin): 5/532/562 pixels RGB !=0, zero fora da máscara, e 0/1/1 luminância >=0,006. Outros frames podem conter RGB residual mínimo fora da máscara; não extrapolar ausência fora da máscara para todos os frames. A cobertura limitada precede a iluminação. Isso não identifica a causa: geometria, emissão, classificação/material e seus produtores continuam sob investigação.

## Geometria e escopo dos certificados
A situação de NaN já fora observada na #737; é incorreto confundir replay do consumidor com validade do produtor. VS 868546d85ce5090a: 17 arquivos com a malha 2.624/2.624 POS0 NaN e os 7.872 floats XYZ já NaN; 16 arquivos com 2.516/2.636 POS0 NaN e 120 finitos. Na #771 prepass f475 draws 237/264, ranges 0x20d2a7940 (31.488 bytes) e 0x20d2818c0 (31.632 bytes), GPU dirty. Material f476 draws 661/691 consome os mesmos ranges, com o mesmo padrão de NaN. Nenhum binding marcado written sobreposto foi retido nos registros cut_use desses ranges nos recortes analisados. O produtor pode ter executado antes da janela; não é prova de que não houve escrita. A estabilidade em 17 arquivos é compatível tanto com descarte intencional quanto com um erro determinístico. Não forçar finitos.

O comparador PC e a revisão dos certificados anteriores não fornecem uma captura independente de gameplay saudável com os mesmos operandos. BVH e fórmulas de relight não são por si prova da emissão de malhas de mundo. O replay anterior de 7d5ad40fca3137e2 fechou condicionalmente a contagem de 28/44.980 primitivas, não todos os registros de trabalho/índices/posições. Prioridade local: rastrear malhas de mundo que deveriam produzir material, conferir dados e produtor/compactação antes de qualquer novo APK. Manter as provas de igualdade de operações locais, suspender inferência global indevida. Não eliminar nem modificar causas sem evidência.

## Decisão
Não houve correção fundamentada de produção na #771. Nenhuma #772 foi iniciada. Auditoria não integral: 53 ZIPs processados, acervo anterior restante, origem dos buffers e controle positivo equivalente ainda não fechados. O script reprodutível é de auditoria, não um reparo do renderer. Alteração deste commit exclusivamente documental; nenhuma build Android.
