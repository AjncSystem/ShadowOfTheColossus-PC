# Shadow of the Colossus — PC (port nativo)

Port nativo do **Shadow of the Colossus** de PS4 (CUSA08809, versão EU 1.01, ou CUSA08034,
versão US 1.00) para Windows.
O código do jogo roda direto na CPU. Isto não é um emulador completo: há um carregador e as
funções de sistema de que o jogo precisa. A GPU usa o núcleo de vídeo Vulkan do fork
shadPS4 SotC. A base é o [bloodborne_pc](https://github.com/Supermedo/bloodborne_pc) (GPL-2.0).

Este pacote **não contém o jogo nem firmware da Sony**. Você precisa ter os seus.

## Requisitos

- Windows 10/11 64-bit e GPU com Vulkan 1.3.
- Python não é necessário para o `SotC.exe`; só o `SotC.bat` precisa de
  [Python 3](https://www.python.org/downloads/).
- O **seu dump** do jogo CUSA08809 ou CUSA08034 (pasta com `eboot.bin`, `sce_module`, `sce_sys`...).
- **Som:** desde a 0.75 o port tem um **mixer de som embutido**, e o jogo tem som sem nada do
  console. Opcional: `libSceNgs2.sprx` e `libSceUlt.sprx` do **seu próprio console**, decriptados
  (os mesmos da pasta `user/sys_modules` do shadPS4; num PS4 com GoldHEN ficam em
  `/system/common/lib/`, FTP na porta 2121). Com eles, o som é o do firmware.

## Como jogar

1. Abra `SotC.exe`, o lançador.
2. Na primeira vez ele **procura sozinho** nos discos do PC:
   - a pasta do jogo (CUSA08809 ou CUSA08034);
   - os dois `.sprx` de som de um shadPS4 instalado (pasta `user/sys_modules`), que ele copia
     para a pasta de dados do port;
   - um save do jogo no shadPS4, que ele oferece importar;
   - as DLCs do jogo (pasta `addcont` do shadPS4 ou uma pasta com uma subpasta por DLC).
3. Confira em **Jogo e saves**. A **biblioteca de jogos** funciona como no shadPS4: adicione as
   pastas onde ficam os seus jogos e escolha o jogo na lista (duplo clique). **Procurar no PC**
   repete a busca automática.
4. Clique em **JOGAR**.

A tela **Jogar** confere tudo antes: a versão do jogo, os módulos de som, os saves e a placa de vídeo.
Na primeira vez a imagem do jogo é preparada, o que leva alguns segundos. Isso só se repete
quando o jogo ou os módulos mudam. Os saves e o cache de shaders ficam em `user/`.

Sem o lançador, `SotC.bat` faz o mesmo lendo `sotc.ini`. `SotC.exe --play` abre o jogo direto
com as últimas opções do lançador, o que serve para atalhos e para o Steam. O botão "Atalho para
jogar direto" do lançador (Avançado) cria esse atalho na área de trabalho, que pode ser adicionado
ao Steam como jogo não-Steam.

O lançador procura versões novas no GitHub ao abrir. Se a conexão com o GitHub não puder ser
verificada (erro de certificado, comum com antivírus ou proxy que inspecionam HTTPS, ou com o
Windows sem os certificados raiz atualizados), ele avisa e mostra o endereço para baixar a versão
nova manualmente: https://github.com/AjncSystem/ShadowOfTheColossus-PC/releases

Ao procurar atualização, o lançador mostra as notas da versão do GitHub. Quem publica uma versão
pode incluir uma seção `## English` no texto: o lançador em português mostra só o que vem antes dela,
e em outros idiomas mostra só essa seção (até um `## Português`, se houver). Sem essa seção, o texto
aparece inteiro.

## Imagem e desempenho

Tudo isto está no lançador, na página **Imagem e FPS** (e os principais em **Jogar**):

- **Saída** 720p, 1080p, 1440p ou 4K. O jogo renderiza em 1080p, como no PS4, e a imagem é
  ampliada para a saída com **FSR 1** + nitidez (RCAS) ou bilinear. A janela nunca passa de 90%
  da tela; a tela cheia usa o monitor inteiro.
- **60 FPS** (experimental): tira o limite de 30 FPS do jogo (patch GoldHEN de illusion), com
  vblank a 120 Hz. Mediu 38 FPS no campo aberto e ~25 no templo.
- **Reutilização de binds** (ligada por padrão; `SOTC_FAST_BIND=0` desliga): pula
  a remontagem dos descritores quando o desenho seguinte usa o mesmo pipeline, recursos e
  uniforms. Medido no Santuário: ~25 → 30 FPS. Na 0.60.5 deixava pontos pretos em grade no chão de
  areia; com a correção o chão de areia do demo ficou limpo.
- **Texturas nítidas**: filtro anisotrópico 16x, quase sem custo.
- **HDR**: saída HDR10 com a renderização HDR do próprio jogo; o HDR do Windows precisa estar
  ligado. O branco fica em 200 nits (`SOTC_HDR_WHITE` muda). Funciona com FSR 1 e DLSS.
- **Modo PS4 Pro**: o jogo se vê num PS4 Pro e oferece no próprio menu (Opções > Apresentação)
  o Modo Grafismo **Cinematográfico** (1440p, mais detalhe) ou **Desempenho**. É mais pesado:
  ~25 FPS no campo aberto.
- **Efeitos**: vinheta, névoa atmosférica e oclusão ambiente (SSAO) podem ser desligados.
  O motion blur, o brilho e os filtros ficam no menu do próprio jogo.
- **Cvars do motor** (Avançado): variáveis do motor Bluepoint, `NOME=valor`, para quem quer
  experimentar.

Os modos de patch valem para a versão EU 1.01 e para a US 1.00 (o executável é o mesmo); em
outra versão eles não são aplicados. Cada versão tem os seus saves (`user/savedata/1/CUSA08809`
ou `CUSA08034`) e só usa DLCs da mesma região.

## Controles

**Mouse:** clique na janela do jogo para capturar o mouse, que passa a girar a câmera; Esc ou
trocar de janela solta o mouse. Botão esquerdo = R1 (agarrar), direito = □ (atacar),
meio = L1. Sensibilidade e inversão ficam em **Controles** no lançador. Para remapear os botões
do mouse, use `mouse.<entrada>=left,right,middle,x1,x2`.

**Remapear (`sotc.ini`):** uma linha por entrada, com várias opções separadas por vírgula (vazio =
sem tecla). `key.<entrada>=` troca as teclas (nomes do SDL, como `Q`, `Left Shift`, `Space`) e
`mouse.<entrada>=` os botões do mouse. Entradas: `cross circle square triangle l1 r1 l2 r2 l3 r3
options touchpad touchpad_right up down left right move_up move_down move_left move_right look_up
look_down look_left look_right`. Exemplos: atacar com o botão esquerdo e o raio da espada com o
direito: `mouse.square=left` e `mouse.l1=right` (e `mouse.r1=` para soltar o R1); L1/R1 em outras
teclas: `key.l1=Q` e `key.r1=E`.

Um controle (DualShock 4, DualSense, Xbox...) é usado automaticamente. Com vários conectados,
escolha um em **Controles** no lançador (ou `BB_GAMEPAD=` no `sotc.ini`). O teclado funciona
junto com o controle:

| Teclado | PS4 |
|---|---|
| W A S D | analógico esquerdo |
| setas | analógico direito (câmera) |
| Espaço | ✕ |
| Shift esquerdo | ○ |
| E | □ |
| Q | △ |
| 1 / 3 | L1 / R1 |
| R / F | L2 / R2 |
| Z / C | L3 / R3 |
| Enter | Options |
| I J K L | direcional |
| Tab / Backspace | touchpad (esquerda / direita) |

As teclas podem ser trocadas em **Controles** no lançador: clique na ação e aperte a nova tecla.
O controle e o mouse também podem ser remapeados no `sotc.ini`, por exemplo `pad.circle=b`.
As entradas são:

- botões: `cross circle square triangle l1 r1 l2 r2 l3 r3 options touchpad touchpad_right`;
- direcional: `up down left right`;
- no teclado, os analógicos: `move_up` `move_down` `move_left` `move_right` e
  `look_up` `look_down` `look_left` `look_right`.

## Estado

Funcionam: logos, abertura, menus com texto, carregar save, exploração a cavalo,
som (com os módulos do usuário).

Desempenho medido no demo da tela de título, modo 60 FPS, i9-13900K + RTX 2060 SUPER:
média de ~67 FPS; o trecho mais pesado (a ponte do cânion) fica em 29–34 FPS. No modo
normal o jogo roda travado em 30 FPS, como no PS4.

## Troféus

O port guarda os troféus que o jogo desbloqueia em `user/trophies/<TÍTULO>.txt` (uma linha
por troféu, com a data) e mostra um cartão no canto superior direito (ícone, nome, descrição,
categoria e quantos você já tem), com um som. O volume do som fica na aba **Troféus**
(Desligado, Baixo, Médio, Alto); para usar outro som, coloque um arquivo
`user/trophy_sound.wav`. A aba **Troféus** do
menu (Insert ou L3+R3) lista todos, com ícone e data. Quando todos os outros estão
desbloqueados, o port dá a platina, como o PS4.

Os ícones saem do `sce_sys/trophy/trophy00.trp` da sua cópia do jogo (não precisam de chave)
e são copiados para `user/trophies/icons/<TÍTULO>/`. Ícones seus nessa pasta (`TROP000.PNG`,
`TROP001.PNG`…) valem para troféus sem ícone no jogo. Para **trocar** o ícone de um troféu (a
platina é o `TROP000.PNG`), ponha o PNG na subpasta `custom/`: ele tem prioridade sobre o do
jogo e nunca é sobrescrito. Qualquer tamanho serve (o original é 240x240).

A aba **Troféus** mostra todos os troféus desde o começo, com o que fazer para ganhar cada um;
os bloqueados ficam apagados. Esses textos vêm de um guia escrito pelo próprio projeto
(`bin/trophy_guide.csv`, em português e inglês), não dos textos do jogo. Os troféus ocultos só
mostram o que pedem depois de ganhos. Os dois caminhos abaixo têm prioridade sobre o guia (a
lista sua vale mais que a chave):

1. **A chave de troféus do seu PS4** (a `ReleaseTrophyKey`, 32 dígitos hexadecimais): o port
   lê os textos do `trophy00.trp`, no idioma do jogo quando houver. Informe a chave por:
   - arquivo `user/trophy_key.txt` com os 32 dígitos (espaços e hífens são ignorados);
   - variável `SOTC_TROPHY_KEY=<32 dígitos>`;
   - variável `SOTC_TROPHY_KEYS=<caminho do keys.json do shadPS4>` (lê `ReleaseTrophyKey`).
2. **Uma lista dos troféus**, em `user/trophy_list.csv` (ou `.txt`, ou o arquivo da
   variável `SOTC_TROPHY_LIST`), escrita por você: o port não traz os textos do jogo. A primeira
   linha nomeia as colunas; separador `,` `;` ou tab:

   ```
   ID,Icone,Tipo,Nome_PT,Descricao_PT,Nome_EN,Descricao_EN
   001,TROP001.PNG,Ouro,"Nome do troféu","O que ele pede","Trophy name","What it asks"
   ```

   Só `ID` e `Nome` são obrigatórias. `Tipo`: Platina, Ouro, Prata ou Bronze (ou em inglês).
   Com colunas `_PT`, `_EN` etc., vale a do idioma do jogo; sem sufixo, vale para todos.
   `Oculto` (sim/não) e `Icone` (um PNG da pasta de ícones) são opcionais.

Para zerar os troféus, feche o jogo e apague `user/trophies/<TÍTULO>.txt` (ou só a linha de
um troféu). O jogo pode dar de novo, ao carregar um save, os troféus que ele já cumpre.

A chave, a lista e os arquivos do jogo são seus: não vêm com o port. Os troféus ganhos antes
de pôr a chave ou a lista continuam valendo.

## Perguntas comuns

- **DirectX 11/12?** Não. O núcleo de vídeo (shadPS4) traduz a GPU do PS4 para Vulkan; os
  shaders do jogo viram SPIR-V. Toda placa de vídeo com DirectX 12 recente também tem Vulkan
  1.3: atualize o driver. Um modo DirectX exigiria reescrever o núcleo de vídeo inteiro.
- **Placas AMD e Intel?** As otimizações valem para qualquer placa, menos duas que só ligam
  sozinhas na NVIDIA (o envio periódico de trabalho à GPU e as leituras antecipadas).
  Em **Imagem e FPS > Envio de trabalho à GPU**, escolha **Ligado** para testá-las na AMD ou
  Intel; se a tela ficar preta, volte para **Automático**.
- **Preciso de arquivos do console para ter som?** Não, desde a 0.75: o mixer embutido do port
  toca o som. `libSceNgs2.sprx` e `libSceUlt.sprx` (firmware da Sony, que não pode ser
  distribuído) continuam opcionais; com eles, o som é o do firmware.

## Créditos

- [bloodborne_pc](https://github.com/Supermedo/bloodborne_pc) (bbport, deadinside28 e forks): carregador,
  runtime nativo e lançador, base deste port.
- [shadPS4](https://github.com/shadps4-emu/shadPS4) e o fork shadPS4 SotC: núcleo de vídeo Vulkan.
- [Pink-shadPS4](https://github.com/luizgustavs/Pink-shadPS4) (luizgustavs): as cvars de culling, a proteção
  do heap do jogo contra leituras da GPU (`bpe_heap_guard`), o flush periódico, as leituras antecipadas,
  o marcador de espera e o gravador de comandos Vulkan em thread própria (`cp_record_thread`).

## Diagnóstico

Estas variáveis de ambiente ajudam a investigar problemas:

| Variável | Efeito |
|---|---|
| `SOTC_FPS=1` | taxa de quadros a cada 5 s |
| `SOTC_CRUMBS=0` | desliga o registro dos últimos 32 envios à GPU, o bloco "SOTC device lost" (memória de vídeo, heaps, envios) e o aviso de espera da GPU aos 1,5 s (ligados por padrão) |
| `BB_FAULT_RING=arquivo` | grava as últimas exceções (sobrevive a quedas) |
| `BB_STACKS_TRIGGER=arquivo` | criar o arquivo despeja as pilhas das threads |
| `BB_READBACKS=0/1/2` | leituras da GPU; o padrão 2 é o exigido pelo jogo |
| `SOTC_FAST_BIND=0` | desliga o reaproveitamento de binds de descritores entre desenhos iguais (padrão: ligado) |
| `SOTC_RECORD_THREAD=0` | grava os comandos Vulkan na própria thread de comandos (padrão: thread própria) |
| `SOTC_INDIRECT_DIRECT=0` | mantém indiretos os draws cujos argumentos estão na CPU |
| `SOTC_WAIT_MARKER=1/2` | esperas pela GPU consultam um marcador escrito por ela (experimental) |
| `SOTC_CMD_STATS=1/2` | draws e dispatches por quadro (2: shaders de compute mais usados) |
| `SOTC_TSC=qpc/native` | relógio do jogo: `qpc` sempre usa o QPC do Windows, `native` sempre o TSC do processador (padrão: QPC só quando os núcleos discordam no TSC) |
| `SOTC_HEAP_TRACK=arquivo` | só em builds com `-DBB_HEAP_TRACK=ON`: a cada minuto grava as pilhas de chamada que mais seguram memória do heap (vazamentos); `tools/heap_track_report.py` compara dois relatórios |
| `SOTC_WS_DIAG=1` | linha `SOTC WS` a cada 5 s: quanto as cópias de buffers da GPU copiaram, quantas páginas de origem/staging estavam fora do working set (falhas de página), falhas de página do processo, heap de memória do host do Vulkan e memória zerada ao liberar |
| `SOTC_AMD_WAVE32=1` | só AMD, para testar nas GCN (RX 470-590, Vega, integradas): os shaders são convertidos para 32 lanes, como faz a camada SotC-AMD-Fix (personagens piscando em branco). O cache de shaders é refeito; o log mostra `GPU: AMD wave32 on`. De Lucas-blip-png |
| `SOTC_SLOW_BUILD_MS=500` | o log mostra `SOTC SLOW BUILD` para cada pipeline construído em segundo plano (ou esperado pela gravação de comandos) que levou esse tempo ou mais; `SOTC SYNC PIPELINE` mostra os construídos na thread de comandos acima de 30 ms (`SOTC_SYNC_PIPELINE_MS`). Para as travadas longas nas placas Intel Arc |
| `SOTC_GPU_MARKERS=0/1` | diagnóstico da queda 0x17 (a placa parou de responder): cada desenho recebe um número gravado pela placa quando começa e quando termina, e o registro da queda lista os que começaram e não terminaram. Liga sozinho nas AMD antigas (RX 400/500, Vega); `1` liga em qualquer placa com `VK_AMD_buffer_marker`, `0` desliga |
| `SOTC_SKIP_SHADER=hash,hash` | só para teste: não desenha o que usa estes shaders (de pixel ou de vértice, com o nome que as linhas `SOTC gpu markers` mostram), para achar o que trava a placa. A imagem fica com partes faltando |
| `SOTC_COMPUTE_NO_OPT=1` | teste para a Intel Arc (#546, #566): pede ao driver para não otimizar os pipelines de compute (levavam de 16 a 31 s cada no compilador da Intel); pode custar FPS. Desligado por padrão. Os de 5 s ou mais aparecem no log como `SOTC SLOW COMPUTE`, com o nome do shader |
| `SOTC_DRIVER_CACHE_PERIODIC=0/1` | o cache de pipelines do driver (`sotc_vk_pipelines.bin`): `1` salva a cada minuto, `0` é o modo quieto, padrão no driver da Intel para Windows (travava dentro do `igvk64.dll` no salvamento periódico): só salva depois de 10 s sem pipelines novos (`SOTC_DRIVER_CACHE_IDLE_SAVE=segundos`, `0` = não salva durante o jogo) e ao fechar a janela (aí sem esperar os 10 s: só espera até 2 s por um pipeline que ainda esteja sendo criado; `not saved at exit (a pipeline is being built)` no log se não der). O log mostra `SOTC driver cache: quiet mode` e, em cada salvamento, quantos ms a leitura segurou a criação de pipelines (`read in N ms`). Se o processo morrer durante a leitura feita com o jogo aberto, o arquivo `sotc_vk_pipelines.saving` fica na pasta do cache contando as leituras seguidas que não terminaram: com uma só (processo encerrado pelo launcher ou pelo Gerenciador de Tarefas, falha em outra thread) a próxima abertura avisa no log e tenta de novo, e uma leitura que termina apaga o arquivo; com duas seguidas as próximas aberturas só salvam ao fechar a janela (o log avisa); `SOTC_DRIVER_CACHE_IDLE_SAVE=10` tenta de novo |
| `SOTC_BARYCENTRIC_GS_DIAG=0` | cala as linhas `SOTC BARYCENTRIC GS` do log (placas sem baricêntricas, GTX 10xx e Intel Arc série A): quantas saídas o geometry shader da emulação usa contra os limites da placa, e os pixel shaders cujo pipeline ficou sem ele (até 16 que precisam dele e até 4 lidos do cache, `may need it`, em que não dá para saber) |
| `SOTC_HDR_WHITE=nits` | com HDR: o branco do jogo em nits (padrão 200; a saída do próprio jogo tem ~100) |
| `SOTC_EVICT_ASYNC=0` | a devolução de memória fria das arenas espera a GPU no processador de comandos, como antes (~44 ms por vez) |
| `SOTC_UI_HIRES=0` | com DLSS, a interface (textos, logos, HUD) volta a ser desenhada na resolução de renderização e ampliada, em vez de na resolução de saída |
