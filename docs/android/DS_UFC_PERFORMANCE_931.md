# Preparação gráfica após a build 930

O perfil de Demon’s Souls conserva os controles independentes de SRT e de envios opcionais. As duas capturas variaram ambos ao mesmo tempo. A correção compartilhada com UFC pré-calcula a mesma tabela de formatos de alvo de cor usada na preparação de desenhos. A comparação com a implementação anterior cobriu 65.536 pares de layout e tipo, inclusive valores inválidos, conferindo formato, componentes e suporte à ordem de canais. Nenhuma causa de perda de FPS em gameplay foi eliminada por esse teste.

No UFC, desconsiderar o preset de timeline inclusive em seleções antigas. A medição das etapas de preparação usa a mesma decisão de amostragem dos draws indexados. As conclusões de flip por janela permitem comparar a luta e relacionar tempo de CPU a quadros entregues. Manter câmera, cenário, opções e driver fixos na comparação.
