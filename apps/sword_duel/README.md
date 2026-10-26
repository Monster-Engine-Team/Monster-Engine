# Duelo de Espadas

Duelo de espadas em terceira pessoa no estilo The Witcher 3, feito na Monster Engine
(renderer OpenGL). O jogador enfrenta um mercenário numa arena em ruínas. Nenhuma
animação vem de arquivo: todo o movimento do corpo é calculado a cada quadro.

## Como rodar

```bat
scripts\run_sword_duel.bat
```

O script configura o CMake em `build_gl/`, compila o alvo `sword_duel` e abre o jogo
com a pasta de trabalho certa (o jogo procura `assets/` na pasta onde roda).

## Controles

| Ação | Teclado e mouse | Controle (layout Xbox) |
|---|---|---|
| Mover | WASD | Analógico esquerdo |
| Correr | Shift | L3 |
| Câmera | Mouse | Analógico direito |
| Ataque rápido | Botão esquerdo | X |
| Ataque forte | Shift + botão esquerdo | Y |
| Bloquear / aparar | Botão direito (segurar) | LT |
| Esquiva | Alt ou Ctrl | B |
| Rolamento | Espaço | A |
| Travar alvo | Botão do meio ou Z | R3 |
| Novo duelo | R | Start |
| Ajuda | H | Back |
| Soltar o mouse | Esc ou Tab | |

Aparo perfeito: apertar o bloqueio até 0,25 s antes do golpe acertar. O inimigo fica
desequilibrado e um ataque rápido logo em seguida vira contra-ataque.

## Como a animação procedural funciona

- `anim/HumanoidRig` lê a pose de ligação direto das matrizes de offset dos ossos,
  converte para um espaço do personagem (Y para cima, Z para frente, pés em y = 0) e
  monta a pose a partir de alvos: pélvis, rotação distribuída pela coluna e pescoço,
  IK de dois ossos nos braços e pernas, orientação das mãos e dos pés, dedos fechados
  no punho. Funciona com nomes de ossos do UE5 e do Mixamo.
- `anim/SwordMoves` descreve cada golpe como trajetória da espada (ponto da empunhadura,
  direção da lâmina, direção do fio) mais torção, inclinação e agachamento do tronco.
  Os braços alcançam a espada por IK; ponta e empunhadura passam por splines
  Catmull-Rom, o que transforma poucas chaves em arcos redondos.
- `anim/ProceduralAnimator` cuida do resto: pés presos ao chão que só dão passo quando
  o corpo se afasta demais (com arco, ponta do pé e calcanhar), balanço e transferência
  de peso da pélvis, molas para inclinação na aceleração e reação a golpes, respiração,
  cabeça olhando o oponente, rolamento do corpo inteiro e ragdoll por Verlet na morte.

## Ferramentas de teste

Variáveis de ambiente (veja `src/dev/DevTools.h`):

- `SWORD_DUEL_AUTOPLAY=1`: a IA também controla o jogador.
- `SWORD_DUEL_SCRIPT=1`: o jogador executa uma sequência fixa de golpes.
- `SWORD_DUEL_CAPTURE=<pasta>` e `SWORD_DUEL_CAPTURE_TIMES=2.5,4`: salva PNGs nesses instantes.
- `SWORD_DUEL_TIMESCALE=0.25`: câmera lenta para inspecionar poses.
- `SWORD_DUEL_CAMERA=side|front|back`: câmera fixa ao redor do jogador.

F1 abre o painel de debug (cápsulas de acerto, lâmina, estados e ajustes da IA) e F12 salva
uma captura de tela.
