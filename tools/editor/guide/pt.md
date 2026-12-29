language: Português
title: Primeiros passos
copy: Copiar
copied: Copiado
next: Próximo:

# Seu primeiro projeto

1. Abra o **Monster Hub** e clique em *New project*.
2. Escolha um modelo. **Empty** tem uma luz e um chão, **Third person** tem um personagem que anda, **Crowd** tem centenas deles.
3. Dê um nome, escolha a pasta e clique em *Create and open*.

O editor abre e compila o código do jogo. Clique em *Play*, no topo, ou use Ctrl+P para rodar a cena. Ctrl+P de novo para: o Esc é do jogo. *Free aspect*, à direita, escolhe o tamanho da tela: HD, Full HD, 4K...

## O que fica onde

| Hierarchy | As entidades da cena. Arraste uma sobre outra para torná-la filha. |
| Viewport | A cena. Clique para selecionar, arraste as setas para mover. |
| UI | Os menus e o HUD do jogo. |
| Animation | O que move um personagem. Abre com um duplo clique em um grafo de animação. |
| Inspector | Os componentes da entidade selecionada, ou uma prévia do arquivo selecionado. |
| Content Browser | Os arquivos do projeto, cada um com sua imagem: `assets/` e o código em `src/`. |
| Console | Mensagens, erros e comandos. |

Arraste a aba de um painel para movê-lo, inclusive para fora da janela (um segundo monitor, por exemplo). *Layout > Default* põe os painéis de volta no lugar, e *Save this layout...* guarda a sua arrumação com um nome.

# Editar uma cena

1. *Create > Cube* põe um cubo na cena.
2. Arraste as setas dele. **W** move, **E** gira, **R** muda a escala.
3. Mude os valores no **Inspector**. *Add component* dá a ele mais funções.
4. Salve com Ctrl+S.

Para usar um modelo, clique em *Import* no **Content Browser** e arraste o arquivo para a **Viewport**. Clique em um arquivo para vê-lo no **Inspector**: gire um modelo, toque uma animação ou um som.

## A câmera do jogo

A entidade marcada *Game camera* na **Hierarchy** é o que o jogador vê. Para posicioná-la, voe até o lugar, selecione a câmera e aperte Ctrl+Shift+F. *Perspective > Look through the game's camera* mostra a imagem dela.

> O que você muda com o jogo rodando se perde ao parar. Pare primeiro, depois edite.

## Teclas

| Botão direito + W A S D | Voar. Com Shift é mais rápido. |
| Botão do meio, roda | Deslizar, aproximar |
| F | Olhar para a entidade selecionada |
| Ctrl+Shift+F | Mover a entidade selecionada para a vista |
| Q W E R | Selecionar, mover, girar, escalar |
| Ctrl+Z, Ctrl+Y | Desfazer, refazer |
| Ctrl+D, Del | Duplicar, apagar |
| Ctrl+P | Rodar, parar |
| Ctrl+B | Compilar o código do jogo |
| F1 | Este guia |

# Código do jogo

O código do jogo é C++, na pasta `src/` do projeto. Uma classe feita a partir de `se::Component` vira um componente do **Inspector**. O modelo **Empty** já vem com este em `src/Game.cpp`:

```
class Spin : public se::Component {
   public:
    float speed = 90.0f;  // degrees a second

    void Update(float dt) override {
        auto& transform = GetEntity().GetComponent<se::TransformComponent>();
        transform.SetRotation(transform.Rotation + se::Vector3(0.0f, speed * dt, 0.0f));
    }
};

SE_GAME_MODULE(registry) {
    registry.Register<Spin>("Spin").Field("speed", &Spin::speed).Range(-720, 720);
}
```

1. *Tools > Open the code project* abre o código no **VS Code**, pronto para completar os nomes da engine. Mude o código e salve.
2. Volte para o editor: ele compila o código novo sozinho e carrega, sem fechar. Na mão: *Compile game code*, ou Ctrl+B.
3. Selecione uma entidade, *Add component*, **Spin**. Rode.

Os erros vão para o **Console**, e o código que estava carregado continua.

Para ir ao código de um componente, dê um duplo clique no nome dele no **Inspector**. Outro editor ou IDE: *Tools > Code editor*.

# Animar um personagem

Um grafo de animação diz qual animação toca, e quando ela dá lugar a outra. O jogo só muda os parâmetros dele: uma velocidade, um pulo.

## Parar e andar

1. No **Content Browser**, clique com o botão direito em uma pasta de `assets/`, *New animation graph*. Dê um nome e um duplo clique nele.
2. No painel **Animation**, escolha o seu personagem em *Shown on*.
3. *Node > State machine*. O primeiro nó já vai para o *Output*; os outros, arraste do lado direito deles. Dê um duplo clique nele.
4. Solte ali uma animação para cada estado, como Idle e Walk. Em um arquivo com várias, escolha em *Which*.
5. Arraste do lado direito de Idle até Walk. Em *When*, escolha *New switch*. Faça o mesmo na volta, com o mesmo parâmetro, e escolha *Off* em *Is*.
6. Ligue e desligue o parâmetro em *Parameters*: a figura anda e para. O *...* ao lado muda o nome dele.
7. Salve com Ctrl+S. Selecione o personagem na cena e, no **Animator** dele, escolha o arquivo em *Graph*.

Um grafo salvo com o jogo rodando já passa a valer.

## Atacar, pular: uma vez, e voltar

1. Solte a animação entre os estados e desligue *Repeats*.
2. Arraste de *Any state* até ela. Em *When*, escolha *New trigger*.
3. Arraste dela de volta para Idle e deixe como está: ela volta no fim da animação.
4. Clique em *Set* ao lado do parâmetro para testar.

## De andar a correr, pela velocidade

1. *Node > Blend space 1D*, e arraste do lado direito dele até o *Output*. Em *By*, escolha *New number*.
2. Em *Ends*, escreva a menor e a maior velocidade, como 0 e 6.
3. Solte as animações na linha, cada uma na sua velocidade: parado em 0, andar em 2, correr em 6. Arraste uma para mudá-la de lugar.
4. Clique ao longo da linha para ver a mistura.

O *Blend space 2D* faz o mesmo com dois números, para passos em todas as direções.

## Duas animações ao mesmo tempo

Um *Layer* põe uma segunda pose sobre a primeira, de um osso para baixo: pernas que correm, braços que acenam. Ligue as duas e escolha o osso em *From the bone*, como o da coluna.

## No código do jogo

O código muda os parâmetros pelo nome. Este componente vai no modelo, a entidade com o **Animator**. O **Character** fica no pai dela, como no modelo de projeto **Third person**:

```
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/Component.h"
#include "engine/gameplay/Character.h"
#include "engine/input/InputManager.h"

class HeroAnimation : public se::Component {
   public:
    void Update(float) override {
        auto& animator = GetEntity().GetComponent<se::AnimatorComponent>();
        if (auto* character = GetEntity().GetParent().FindComponent<se::Character>())
            animator.SetFloat("speed", glm::length(character->GetVelocity()));
        if (se::InputManager::Get().IsKeyJustPressed(se::Key::F)) animator.SetTrigger("attack");
    }
};
```

Registre em `SE_GAME_MODULE` e compile com Ctrl+B. Para um parâmetro liga/desliga: `animator.SetBool("moving", true)`.

# Interface do jogo

Menus e HUDs são feitos com o mouse, na aba **UI**, ao lado da **Viewport**.

1. *Add > Button*. Um canvas é criado junto.
2. Arraste para o lugar. *Anchors*, no **Inspector**, prende o botão a um lado da tela.
3. Escreva `play` em `action`, no botão.

Um componente no botão, ou em qualquer coisa acima dele, recebe o clique:

```
#include "engine/ecs/Component.h"
#include "engine/ui/scene/SceneUI.h"

class MainMenu : public se::Component {
   public:
    void OnUIEvent(const se::UIEvent& event) override {
        if (event.action == "play") SE_LOG_WARN("The game starts");
    }
};
```

Registre em `SE_GAME_MODULE`, compile com Ctrl+B, adicione ao canvas e rode.

# Gerar a build do jogo

A build do jogo roda sozinha, em um computador sem a engine.

1. Salve a cena. O jogo abre a que está marcada em *File > Open this scene at start*.
2. *File > Build game...*, escolha a pasta e clique em *Build*. O código é compilado antes.
3. A pasta abre quando termina. Rode o `.exe` com o nome do seu projeto.

Para mandar a alguém, envie a pasta inteira, não só o `.exe`.

Para diminuir a build, use música em `.ogg` no lugar de `.wav` e apague de `assets/` o que o jogo não usa: tudo o que está lá vai junto.

> Uma build anterior na mesma pasta é substituída. Feche o jogo antes de gerar outra.

Os erros vão para o **Console**.

# Janelas próprias

Um projeto pode acrescentar janelas, menus e inspectors a este editor. Ponha isto em `src/Editor.cpp` e use Ctrl+B:

```
#include <imgui.h>

#include "engine/editor/EditorExtensions.h"

class Notes : public se::EditorWindow {
   public:
    void OnGUI(se::EditorContext& editor) override {
        ImGui::TextUnformatted("Hello from my window");
        if (ImGui::Button("New entity")) editor.Changed(editor.GetScene().CreateEntity("New"));
    }
};

SE_GAME_EDITOR(editor) {
    editor.Window<Notes>("Notes");
}
```

Ela abre em *View > Notes*.

# Servidor MCP

O `monster_mcp` deixa um cliente MCP trabalhar neste editor: montar cenas e interfaces, escrever e compilar código do jogo, rodar, tirar imagens. O que ele faz na cena aparece na hora, e Ctrl+Z desfaz. Os arquivos que ele escreve não têm desfazer.

## Conectar

1. Clique no botão. Ele copia a configuração.
2. Cole no arquivo de configuração do cliente MCP.
3. Abra o cliente de novo.

[Copiar configuração do MCP](action:mcp)

O mesmo está no menu do editor: *Tools > Copy MCP setup*. Um cliente que pede um comando em vez de um arquivo quer o caminho que está em `command`.

## Experimente

Peça ao cliente:

> Faça um menu principal com um título e um botão Jogar, escreva o componente que responde a ele, compile o código e me mostre uma imagem.

O editor não precisa estar aberto: o cliente pode abrir um projeto ou criar um novo. Com vários editores abertos, diga qual é o projeto.

## Quem pode usar

- Só programas do seu próprio usuário, neste computador.
- Ele lê e escreve arquivos só dentro do projeto.
- *Tools > MCP server* desliga, para todos os projetos.

# O que há de novo

| Atualizações | O hub avisa quando há uma Monster Engine mais nova, e a instala. Página *Atualizar a engine*. |
| Grafos de animação | Animações que seguem os valores do jogo, feitas no painel **Animation**. Página *Animar um personagem*. |
| Imagens dos arquivos | Modelos, texturas, materiais e sons aparecem no **Content Browser**, e tocam no **Inspector**. Página *Editar uma cena*. |
| Câmera do jogo | Posicione pela **Viewport** e veja por ela. Página *Editar uma cena*. |
| Código que recarrega | Salve o código do jogo e volte para o editor: ele compila e carrega sozinho. Página *Código do jogo*. |
| Jogos menores | A build do jogo ocupa menos espaço, e os sons podem ser `.ogg`. Página *Gerar a build do jogo*. |
| VS Code | Abre o código do jogo pronto para trabalhar, pelo menu ou por um componente. Página *Código do jogo*. |
| Build do jogo | Uma pasta com o jogo, para um computador sem a engine. Página *Gerar a build do jogo*. |
| Painéis para fora | Um painel vai para o segundo monitor, e as arrumações têm nome. Página *Seu primeiro projeto*. |
| Servidor MCP | Um cliente MCP trabalha no editor, também nos grafos de animação. Página *Servidor MCP*. |

# Atualizar a engine

Quando há uma versão mais nova, o hub a mostra acima dos seus projetos, com o que mudou.

1. Clique em *Update*. O hub baixa o instalador e confere se ele é o que foi publicado.
2. Salve o seu trabalho e feche o editor, se estiver aberto: a atualização espera por ele.
3. O hub fecha, a versão nova é instalada, e o hub abre de novo.

- *Later* esconde o aviso até você abrir o hub de novo.
- O botão **...**, ao lado de *New project*, desliga *Look for updates at start*.
- Um cliente MCP perde a conexão: reinicie-o depois da atualização.
- Os seus projetos ficam como estão. O código do jogo compila de novo quando você os abre.

> Só uma engine posta pelo instalador se atualiza assim, não uma compilada do repositório.

# Saiba mais

A pasta `docs/` da engine tem uma página, em inglês, para cada parte:

| Editor.md | Editor e hub, build do jogo, modelos próprios |
| GameCode.md | Componentes, compilação, uso de uma IDE |
| systems/GameUI.md | Todos os elementos de interface |
| systems/Animation.md | Grafos de animação, e animação por código |
| EditorExtensions.md | Janelas, menus e inspectors |
| Mcp.md | As ferramentas do servidor MCP |
| ecs/Scene.md | Entidades e componentes |
| Wiki.md | A lista de todas as páginas |

[Mostrar a pasta docs](action:docs)
