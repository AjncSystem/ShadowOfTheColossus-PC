# Changelog

## 0.81.7 — 2027-01-01
- 📦 **Aviso de arquivo do jogo incompleto**: antes de abrir o jogo, o lançador confere os pacotes `.psarc`. Se um estiver incompleto ou danificado no começo (ou faltar, na versão europeia), ele mostra o nome, pede para copiar de novo e pergunta se quer abrir mesmo assim. Antes, o jogo só fechava ao abrir, com código 3, sem dizer o motivo (#570). Ele não percebe um arquivo de tamanho certo com dados errados no meio.
- 🏆 **Som do troféu**: a escolha feita no menu do jogo (F1) agora fica guardada. O lançador a apagava ao gravar as configurações, e o som voltava (#574).

### English
- 📦 **Warning about an incomplete game file**: before the game starts, the launcher checks its `.psarc` archives. If one is incomplete or damaged at its start (or missing, in the European version), it shows the name, asks you to copy it again and asks whether to start anyway. Before, the game just closed at launch with code 3 and no reason (#570). It does not notice a file of the right size with wrong data in the middle.
- 🏆 **Trophy sound**: the choice made in the game's menu (F1) is now kept. The launcher erased it when it wrote the settings, and the sound came back (#574).

## 0.81.6 — 2026-12-29
- 🛡️ **Queda em algumas trocas de cena**: o jogo percorria a lista de luzes enquanto outra parte dele tirava luzes da mesma lista. Agora uma espera a outra. Pegamos essa queda uma vez nos nossos testes. Com o momento forçado, a lista mudou durante a leitura 31 vezes em cerca de 4.700 tentativas; com a correção, nenhuma em cerca de 4.800. `SOTC_PROBE_LOCK=0` volta ao antigo.
- 🛡️ **Queda depois dos créditos, na origem**: resultados antigos da placa de vídeo podiam ser copiados por cima de memória que o jogo já usava para outra coisa; a 0.81.3 só protegia parte dela. Agora o port confere se o jogo gravou algo ali depois e, se gravou, descarta o resultado antigo. Com a correção, o final completo passou 2 vezes em 2 sem queda e sem dado apagado; sem ela, uma rodada apagou cerca de 8 mil bytes. **Ainda não é prova**: o caso exato não se repetiu nas rodadas com a correção. `SOTC_STACK_DROP_GPU=0` volta ao antigo.
- 🛡️ **Queda "Not enough watchers"**: corrigidos dois erros na contagem das páginas de memória que o port vigia. Vimos essa queda nos testes; que esses dois erros a causaram é provável, não provado.
- ⚠️ **FPS**: com FPS ilimitado, o começo do final ficou cerca de 3% mais lento (de 63,5 para 61,4 FPS, média de 2 rodadas de cada). A 30 FPS não muda. Testado só em uma placa NVIDIA.

### English
- 🛡️ **Crash in some scene changes**: the game walked its list of lights while another part of it was removing lights from the same list. Now one waits for the other. We caught this crash once in our own tests. With the timing forced, the list changed during the reading 31 times in about 4,700 tries; with the fix, never in about 4,800. `SOTC_PROBE_LOCK=0` brings the old behaviour back.
- 🛡️ **Crash after the credits, at the source**: old results from the graphics card could be copied over memory the game was already using for something else; 0.81.3 only protected part of it. The port now checks whether the game has written there since, and drops the old result if so. With the fix, the complete ending passed 2 out of 2 times with no crash and no data overwritten; without it, one run overwrote about 8,000 bytes. **This is not proof yet**: the exact case did not come up again in the runs with the fix. `SOTC_STACK_DROP_GPU=0` brings the old behaviour back.
- 🛡️ **"Not enough watchers" crash**: two mistakes in how the port counts watched memory pages are fixed. We saw this crash in our tests; that these two mistakes caused it is likely, not proven.
- ⚠️ **FPS**: with unlimited FPS, the start of the ending was about 3% slower (from 63.5 to 61.4 FPS, average of 2 runs each). At 30 FPS nothing changes. Tested on one NVIDIA card only.

## 0.81.5 — 2026-12-29
- 🗿 **Luta final que não terminava**: em partidas iniciadas em 30 FPS e trocadas para 60 ou ilimitado durante o jogo, a última luta podia ficar presa: os guerreiros não faziam a cena seguinte e o final não começava. Com o FPS acima do alvo do jogo, alguns quadros não contavam tempo nenhum, e uma ordem dada ao personagem se perdia neles. Agora o tempo é dividido em partes menores. No teste, com o problema forçado, a luta prendeu em 2 de 4 rodadas; com a correção, em nenhuma de 4, e o final completo foi até o "FIM" em 3 de 3. `SOTC_STEP_TOLERANCE=0.5` volta ao antigo.
- 🎞️ **Sem quadros parados depois dessa troca**: de 8% a 31% dos quadros saíam sem movimento ao trocar de 30 para 60 ou ilimitado durante o jogo; agora nenhum, nas mesmas medidas. A velocidade do jogo não muda.
- ⚠️ **Ainda em aberto**: o jogo ainda pode fechar depois dos créditos ou em algumas trocas de cena. São outros problemas, em investigação.

### English
- 🗿 **Final fight that never ended**: in sessions started at 30 FPS and switched to 60 or unlimited during the game, the last fight could get stuck: the warriors did not play the next scene and the ending did not start. With the FPS above the game's target, some frames counted no time at all, and an order given to a character was lost in them. Time is now split into smaller parts. In testing, with the problem forced, the fight got stuck in 2 of 4 runs; with the fix in none of 4, and the complete ending reached "The End" in 3 of 3. `SOTC_STEP_TOLERANCE=0.5` brings the old behaviour back.
- 🎞️ **No more still frames after that switch**: 8% to 31% of the frames had no movement after switching from 30 to 60 or unlimited during the game; now none, in the same measurements. The game's speed does not change.
- ⚠️ **Still open**: the game can still close after the credits or in some scene changes. These are other problems, under investigation.

## 0.81.4 — 2026-12-29
- 📝 **Opção "Fechar o lançador quando o jogo abrir" removida**: com ela ligada, o registro da partida parava depois de cinco segundos. Se o jogo caísse, o relatório vinha vazio, e o backup dos saves ao fechar não era feito (#564). Quem a tinha ligada não precisa mudar nada.
- 📝 **Fechar o lançador durante o jogo não perde mais o registro**: a janela some, mas ele continua em segundo plano até o jogo terminar, grava o registro e o backup dos saves e só então sai.

### English
- 📝 **"Close the launcher when the game starts" removed**: with it on, the session's log stopped after five seconds. If the game crashed, the report came out empty, and the saves backup on exit was not made (#564). If you had it on, there is nothing to change.
- 📝 **Closing the launcher during the game no longer loses the log**: the window goes away, but it stays in the background until the game ends, writes the log and the saves backup, and only then exits.

## 0.81.3 — 2026-12-28
- 🛡️ **Proteção contra a queda depois dos créditos**: resultados da placa de vídeo, cheios de zeros, voltavam por cima das anotações que o jogo guarda sobre a própria memória, e ele fechava. O port já tinha uma proteção contra isso, mas ela só cobria a primeira parte dessa memória; agora cobre também as partes que o jogo acrescenta depois. No teste, o final inteiro caía em 2 de 4 rodadas; com a correção, nenhuma queda em 5, e o registro mostra a proteção agindo em 3 delas. **Ainda não é a correção final**: a proteção salva as anotações, mas a cópia velha ainda acontece e pode estragar outros dados (vimos um erro desses, sem queda, em 2 das 5 rodadas; a ligação é provável, não provada). A correção da origem está em teste. Sem perda de FPS no teste. `SOTC_GUARD_BY_PIECES=0` volta ao antigo.
- 🛡️ **Queda por falta de páginas de memória** (#558): um ajuste nosso no gerenciador de memória do jogo pedia páginas demais e não tentava a segunda reserva de memória. Um jogador caía nos créditos com esse erro. Se as duas reservas acabarem, o jogo ainda pode fechar.
- ⚙️ **"Leituras rápidas da GPU" desligadas de verdade**: quem atualizou de uma versão anterior à 0.72 continuava com elas ligadas. Esta versão desliga a opção mais uma vez para todos. **Se você a ligou de propósito, marque de novo.** O `events.log` agora diz se ela está ligada.

### English
- 🛡️ **Guard against the crash after the credits**: results from the graphics card, full of zeros, were copied back over the notes the game keeps about its own memory, and it closed. The port already had a guard against this, but it only covered the first part of that memory; it now also covers the parts the game adds later. In testing the whole ending crashed in 2 of 4 runs; with the fix, none in 5, and the log shows the guard acting in 3 of them. **This is not the final fix**: the guard saves the notes, but the stale copy still happens and can damage other data (we saw one such error, without a crash, in 2 of the 5 runs; the link is likely, not proven). The fix for the source is being tested. No FPS loss in testing. `SOTC_GUARD_BY_PIECES=0` brings the old behaviour back.
- 🛡️ **Crash when memory pages ran out** (#558): one of our changes to the game's memory manager asked for too many pages and did not try the second memory pool. One player crashed in the credits with this error. If both pools run out, the game can still close.
- ⚙️ **"Fast GPU readbacks" really off**: settings that came from a version before 0.72 kept them on. This version turns the option off once more for everyone. **If you turned it on on purpose, tick it again.** `events.log` now says whether it is on.

## 0.81.2 — 2026-12-23
- 💾 **"Ir direto para o save" abre o seu último save**: a opção que pula o filme e o menu começava um jogo novo, sem ler nenhum save. Agora o port passa sozinho pelo filme e pelo menu e escolhe Continuar. Qualquer botão devolve o controle a você; sem nenhum save, o menu aparece normalmente.
- 🌐 **Português (Brasil) corrigido**: em "Idioma do sistema", essa opção mandava ao jogo o código do norueguês. Quem já tinha escolhido é corrigido sozinho. Na versão europeia (CUSA08809) os menus aparecem em português de Portugal. No Linux, use `BB_LANGUAGE=17` (não 15).
- 🛟 **Importar saves não apaga mais os que estão em uso**: escolher a própria pasta de saves do jogo, ou a cópia `.bak` que o lançador faz, podia apagar o save. Agora a cópia fica pronta antes de qualquer troca, e a `.bak` pode ser restaurada.
- 🩺 **Relatório de queda mais completo**: quando o jogo fecha com erro, o port guarda também um pedaço pequeno da memória do jogo em volta do erro (cerca de 1 MB no máximo), em `user/crashes/*.mem`, para dar para ver o que estava estragado. O botão "Gerar relatório" do lançador inclui o arquivo mais recente. **O que vai nele**: só memória do jogo (dados e objetos, que podem conter textos como o nome do jogador). **O que não vai**: memória do lançador, variáveis de ambiente e o código do jogo. Nada é enviado sozinho. Não muda nada enquanto o jogo roda; `SOTC_CRASH_MEMORY=0` desliga. Vale no Windows e no Linux.

### English
- 💾 **"Straight into the save" opens your last save**: the option that skips the film and the menu used to start a new game without reading any save. The port now goes through the film and the menu by itself and picks Continue. Any button gives you back control; without a save the menu shows as usual.
- 🌐 **Portuguese (Brazil) fixed**: in "System language" this choice sent the game the code for Norwegian. Saved settings are corrected automatically. The European release (CUSA08809) shows its menus in European Portuguese. On Linux use `BB_LANGUAGE=17` (not 15).
- 🛟 **Importing saves no longer erases the ones in use**: picking the game's own saves folder, or the `.bak` copy the launcher makes, could delete the save. The copy is now complete before anything is swapped, and the `.bak` can be restored.
- 🩺 **More complete crash report**: when the game closes with an error, the port also keeps a small piece of the game's memory around the error (about 1 MB at most), in `user/crashes/*.mem`, so that what was damaged can be seen. The launcher's "Make a report" button includes the newest one. **What is in it**: only the game's memory (data and objects, which may contain texts such as the player name). **What is not**: the launcher's memory, environment variables and the game's code. Nothing is sent by itself. Nothing changes while the game runs; `SOTC_CRASH_MEMORY=0` turns it off. Works on Windows and Linux.

## 0.81.1 — 2026-12-22
- 🛡️ **Solução temporária: "Leituras rápidas da GPU" desligadas por padrão** (#551): com elas ligadas, o jogo fechava perto do 6º colosso, depois de vencer 5 (2 quedas em 2 partidas no teste; sem elas, nenhuma em 2 partidas e 42 carregamentos). **Isto reduz as quedas, mas talvez não acabe com todas**: a causa exata continua em aberto, e depois do lançamento vimos uma queda na mesma parte do jogo com elas desligadas. Vale também para quem atualiza. **É temporário**, até a causa ser encontrada. A opção continua no lançador e `SOTC_RB_HOT=1` religa; no teste não houve perda de FPS (65,4 com e sem).

### English
- 🛡️ **Temporary fix: "Fast GPU readbacks" off by default** (#551): with them on, the game closed near the 6th colossus after beating 5 (2 crashes in 2 test runs; without them none in 2 runs and 42 loads). **This reduces the crashes but may not end them all**: the exact cause is still open, and after the release we saw one crash in the same part of the game with them off. Also applies to updated settings. **This is temporary**, until the cause is found. The launcher option stays and `SOTC_RB_HOT=1` turns them back on; the test showed no FPS loss (65.4 with and without).

## 0.81 — 2026-12-21
- 🎞️ **30 FPS liso com V-Sync** (#549, #530): o ritmo dos quadros agora segue a frequência real do monitor (59,94, 60, 70, 75, 120, 144 Hz…), em vez de um relógio fixo de 60 Hz. Antes, a 30 FPS o jogo ficava liso por 10–20 s e de repente engasgava, sem cair o FPS. Em 70 e 75 Hz o 30 FPS nunca é 100% liso (a conta não fecha), mas fica estável. `SOTC_DISPLAY_PACING=0` volta ao antigo.
- 🖥️ **"Frequência do monitor" no lançador** (aba Gráficos): **Automático** detecta o monitor da janela e mostra se combina com o FPS escolhido ("60 Hz — 30 FPS = 2 atualizações por quadro ✓"). Também dá para escolher o valor à mão (59,94 a 240 Hz). O lançador nunca muda a frequência do Windows.
- 🌾 **Grama e mato até mais longe** (#548, análise do jogador): os controles de distância da grama e do mato no F1 agora também afastam o limite onde ela aparece, e o anel de grama surgindo em volta do Wander some. Em 1x (padrão) nada muda. `SOTC_GRASS_CULL=0` volta ao antigo.
- ⚠️ **Aviso do PS4 Pro com DLSS/FSR 4** (#531): com o modo PS4 Pro ligado, o DLSS e o FSR 4 não reduzem a resolução interna e podem ficar mais lentos que o nativo. O lançador agora avisa na aba Gráficos; nada muda sozinho.
- 🐧 **Steam Machine / Linux** (#544): aberto pelo modo de jogo da Steam, o lançador agora encontra a placa de vídeo para o perfil Auto de memória. O lançador explica que no Linux o upscaler é o FSR 1 (DLSS e FSR 4/3.1 só existem como DLL do Windows); a geração de quadros FSR 3 funciona.
- 🖼️ **Bordas do FSR 3 sem tremor** (#480, #533): com a geração de quadros FSR 3, a borda da tela tremia e se "soltava" ao girar a câmera, porque o quadro gerado inventava a cena que entrava pela borda. Agora o jogo desenha uma área 12% maior e mostra só o centro, 1:1: mesmo enquadramento de antes (sem zoom e sem corte), e a borda passa a ser cena de verdade. A interface continua do tamanho normal. Opção "Bordas do FSR 3 sem tremor" no lançador, ligada por padrão; vale com o FSR 3 escolhido antes de jogar (não pelo F8), com o upscaler FSR 1, DLSS ou FSR 4, em 16:9 a partir de 1080p, também com o modo PS4 Pro e com HDR (se não puder valer, um aviso em âmbar diz por quê, na aba rápida e na Gráficos); depois disso o F8 pode trocar entre desligado, DLSS-G e FSR 3 sem mudar o enquadramento. Custa ~28% a mais de pixels. `SOTC_FG_OVERSCAN=0` desliga.
- 📺 **FSR 3 em monitor de 144 Hz, opcional** (#480, #533): nova opção no lançador, desmarcada por padrão, "FSR 3: ritmo pela taxa do monitor". Marcada, o ritmo passa a ser a taxa do monitor dividida por um número par (36/72 FPS a 144 Hz), para cada quadro ficar o mesmo tempo na tela. Desmarcada, o botão manda: 30 é 30, 60 é 60, Ilimitado é ilimitado; a 144 Hz pode haver um pouco de tremor, e a 120 Hz não há.
- 🎯 **O FPS escolhido é o FPS do jogo**: o "FPS dinâmico (no modo 60)", que baixava 60 para 48 quando o jogo não segurava 60, agora vem desligado (também para quem atualiza). O painel de FPS mostra o alvo do modo escolhido, inclusive "ilimitado".

### English
- 🎞️ **Smooth 30 FPS with V-Sync** (#549, #530): frame pacing now follows the monitor's real refresh rate (59.94, 60, 70, 75, 120, 144 Hz…) instead of a fixed 60 Hz clock. At 30 FPS the game used to be smooth for 10–20 s and then stutter without an FPS drop. At 70 and 75 Hz 30 FPS can never be perfectly even, but it stays steady. `SOTC_DISPLAY_PACING=0` restores the old path.
- 🖥️ **"Monitor refresh" in the launcher** (Graphics tab): **Automatic** detects the window's monitor and shows whether it matches the chosen FPS. A value can also be picked by hand (59.94 to 240 Hz). The launcher never changes Windows' refresh rate.
- 🌾 **Grass and weeds reach farther** (#548, player's analysis): the F1 grass and weed distance sliders now also move the hard cut where grass appears, so the pop-in ring around Wander goes away. At 1x (default) nothing changes. `SOTC_GRASS_CULL=0` restores the old cut.
- ⚠️ **PS4 Pro warning with DLSS/FSR 4** (#531): with PS4 Pro mode on, DLSS and FSR 4 keep the full render size and can be slower than native. The launcher now warns in the Graphics tab; nothing changes by itself.
- 🐧 **Steam Machine / Linux** (#544): started from Steam's game mode, the launcher now finds the GPU for the Auto video memory profile. It explains that on Linux the upscaler is FSR 1 (DLSS and FSR 4/3.1 exist only as Windows DLLs); FSR 3 frame generation works.
- 🖼️ **FSR 3 edges without shimmer** (#480, #533): with FSR 3 frame generation the screen edges shook and "came loose" when turning the camera, because the generated frame made up the scene entering at the edge. The game now draws a 12% larger area and shows only the centre, 1:1: the same framing as before (no zoom, no crop), and the edge is real scene. The HUD keeps its normal size. Launcher option "FSR 3 edges without shimmer", on by default; it applies when FSR 3 is chosen before playing (not with F8), with the FSR 1, DLSS or FSR 4 upscaler, 16:9 from 1080p, also with PS4 Pro mode and HDR (when it cannot apply, an amber warning says why, in the quick and Graphics tabs); F8 can then switch between off, DLSS-G and FSR 3 without changing the framing. Costs ~28% more pixels. `SOTC_FG_OVERSCAN=0` turns it off.
- 📺 **FSR 3 on 144 Hz monitors, optional** (#480, #533): a new launcher option, unticked by default, "FSR 3: pace by the monitor's rate". Ticked, the game is paced at the monitor's refresh over an even number (36/72 FPS at 144 Hz) so each frame stays on screen the same time. Unticked, the button rules: 30 is 30, 60 is 60, Unlimited is unlimited; at 144 Hz there may be a little judder, at 120 Hz there is none.
- 🎯 **The FPS you pick is the game's FPS**: "Dynamic FPS (60 mode)", which lowered 60 to 48 when the game could not hold 60, is now off by default (also when updating). The FPS panel shows the chosen mode's target, "unlimited" included.

## 0.80.2 — 2026-12-16
Correções trazidas do fork de **Oussama268** (v0.79.1-opt19), com o crédito do autor:
- 🟦 **Intel Arc: o jogo não fecha mais dentro do driver ao salvar o cache de pipelines** (#491, #505): no driver da Intel para Windows o cache do driver passa a ser salvo só ao fechar a janela; nas outras placas nada muda.
- 🟥 **RX 570 e outras AMD antigas: muito menos travadas ao entrar em áreas novas**: em placas sem "vertex input dynamic state" os pipelines e shaders passam a ser montados em segundo plano (no teste, quadros acima de 50 ms caíram de 19 para 3). Placas com essa extensão não mudam.
- 🖼️ **Texturas que o jogo escreve no meio de um quadro**: os desenhos que reaproveitam a ligação anterior agora as veem (verificado com 0 diferenças, sem custo de FPS). `SOTC_TEX_EPOCH=0` volta ao antigo.
- 🩺 **Logs que explicam quedas**: bloco de "device lost" com a memória de vídeo e os últimos envios à GPU, aviso de espera longa da GPU e medidores de memória na linha PERF.

### English
Fixes brought from **Oussama268**'s fork (v0.79.1-opt19), credited to the author:
- 🟦 **Intel Arc: no more crash inside the driver while saving the pipeline cache** (#491, #505): on Intel's Windows driver the driver cache is saved only when the window closes; other cards are unchanged.
- 🟥 **RX 570 and other older AMD: far fewer stalls when entering new areas**: on cards without "vertex input dynamic state", pipelines and shaders are now built in the background (in testing, frames over 50 ms dropped from 19 to 3). Cards with that extension are unchanged.
- 🖼️ **Textures the game writes in the middle of a frame**: draws that reuse the previous binding now see them (verified with 0 mismatches, no FPS cost). `SOTC_TEX_EPOCH=0` restores the old path.
- 🩺 **Logs that explain crashes**: a "device lost" block with video memory and the last GPU submits, a long GPU wait warning, and memory gauges on the PERF line.

## 0.80.1 — 2026-12-14
- 🖥️ **Telas mais altas que 16:9 (16:10, 4:3, tablets, portáteis) sem esticar** (simonwjackson, #515): a câmera mantém a largura de visão do 16:9 e mostra mais em cima e embaixo (Vert+), como as telas largas já mostram mais dos lados. Só vale para essas telas; 16:9 e as largas não mudam. `SOTC_VERT_PLUS=0` desliga.
- 🪟 **Saída "Tamanho da janela"** (#515): uma opção nova (não é o padrão) para o jogo renderizar no tamanho da própria janela, em vez do tamanho mais próximo da lista. Vale ao abrir o jogo.
- ⚠️ **Aviso no FPS "Ilimitado"** (#534): acima de 60 FPS a física de alguns colossos quebra (o 5º, Avion, voa para o céu). O lançador e o F1 agora avisam e sugerem 60 FPS ou a geração de quadros.
- 🎞️ **"Geração de quadros sem a interface" sempre ligada** (#533): ela segura o HUD e as letras durante a geração de quadros e sai do experimental ("recomendado"). Quem atualiza tem a opção ligada de novo. `SOTC_FG_HUDLESS=0` desliga.

### English
- 🖥️ **Screens taller than 16:9 (16:10, 4:3, tablets, handhelds) no longer squeezed** (simonwjackson, #515): the camera keeps the 16:9 horizontal view and shows more above and below (Vert+), the way wide screens already show more at the sides. Only for those screens; 16:9 and wide ones are unchanged. `SOTC_VERT_PLUS=0` turns it off.
- 🪟 **"Window size" output** (#515): a new choice (not the default) to render at the size of the game window instead of the nearest preset. Applies when the game starts.
- ⚠️ **Warning on "Unlimited" FPS** (#534): above 60 FPS some colossi's physics breaks (the 5th, Avion, flies away). The launcher and F1 now warn and suggest 60 FPS or frame generation.
- 🎞️ **"Frame generation without the interface" always on** (#533): it keeps the HUD and text steady during frame generation and is no longer experimental ("recommended"). Updating turns it back on. `SOTC_FG_HUDLESS=0` turns it off.

## 0.80 — 2026-12-09
Inclui tudo da 0.79.2 (que não chegou a ser publicada separadamente).

- 🖼️ **Retângulos cinza e brancos no céu, na poeira e nas partículas** (#488, #504, #526): a causa era a leitura de texturas direto da memória do jogo pela GPU (`SOTC_TEX_GATHER`, 0.77), ligada em PCs com 24 GB de RAM ou mais. A GPU lia as páginas quando executava o desenho, e em algumas sessões o jogo já as tinha reaproveitado. Agora vem desligada por padrão; o Silvestre002 confirmou que os retângulos somem assim. Custo: algumas travadas a mais na entrada de áreas novas nesses PCs, como antes da 0.77. `SOTC_TEX_GATHER=1` religa.
- ✨ **SotC Enhance** (novo, desligado por padrão): um passe de imagem do próprio port, depois do upscaler, com nitidez adaptativa e um ajuste suave de contraste, sem mudar as cores do jogo. Três níveis: **Leve**, **Suave** e **Agressivo**. A tecla **Home** troca na hora (Desligado → Leve → Suave → Agressivo), e também há a linha na aba Imagem do F1 e a opção no lançador. Custa cerca de 0,07 ms por quadro. `SOTC_ENHANCE=0/1/2/3`.
- 🏆 **Troféus** (Alexatre, #520; pedidos #483 e #517): os troféus que o jogo concede ficam gravados em `user/trophies` (só se acrescentam linhas, uma queda não apaga os anteriores), aparece um cartão na tela com ícone e som, há uma aba **Troféus** no F1 com o progresso e as datas, e a platina vem sozinha quando todos os outros forem ganhos. A aba mostra **os 38 troféus desde o começo**, com **o que fazer para ganhar cada um** (os ocultos só depois de ganhos), progresso por grau e filtros Todos / Ganhos / Faltando. Os nomes e as descrições são **escritos pelo projeto** (`trophy_guide.csv`), em português e inglês; quem tiver a chave de troféus do console vê os textos do próprio jogo, e uma lista em `user/trophy_list.csv` substitui os dois. **O port não traz textos nem imagens do jogo**: os ícones vêm do dump do jogador.
- 🧯 **Queda a cavalo depois de horas de jogo** (`0x494ab`, #523): ao liberar memória, o jogo achava danificado o cabeçalho de um bloco vizinho do seu heap e fechava. Agora segue pelo caminho que o próprio jogo usa quando não devolve páginas, e o log registra o desvio.
- ⚡ **Travadas depois de ~1 hora em placas de 12 GB ou mais** (#525): no uso de memória de vídeo "Normal", a limpeza forte de texturas começava a 60% da placa. Agora o "Normal" deixa 4 GB livres, nunca acima do "Alto" (75%). Placas de até 10 GB não mudam.
- 🐧 **Linux**: CPUs sem BMI1/LZCNT/MOVBE rodam o jogo (#528); o AppImage instala as atualizações sozinho (Gabriel-TwoBits, #532).

### English
Includes everything from 0.79.2 (never published on its own).

- 🖼️ **Grey and white rectangles over the sky, dust and particles** (#488, #504, #526): the cause was the GPU reading textures straight from the game's memory (`SOTC_TEX_GATHER`, 0.77), on PCs with 24 GB of RAM or more. The GPU read those pages when it ran the draw, and in some sessions the game had reused them by then. It is off by default now; Silvestre002 confirmed the rectangles go away. Cost: a few more hitches when entering new areas on those PCs, as before 0.77. `SOTC_TEX_GATHER=1` turns it back on.
- ✨ **SotC Enhance** (new, off by default): the port's own image pass after the upscaler, with adaptive sharpening and a gentle contrast touch that keeps the game's colours. Three strengths: **Light**, **Soft** and **Aggressive**. The **Home** key switches at once (Off → Light → Soft → Aggressive), with a row in the F1 Display tab and a launcher option. About 0.07 ms a frame. `SOTC_ENHANCE=0/1/2/3`.
- 🏆 **Trophies** (Alexatre, #520; asked in #483 and #517): trophies the game awards are kept in `user/trophies` (append-only, a crash cannot lose earlier ones), a card with icon and sound shows on screen, a **Trophies** tab in F1 lists progress and dates, and the platinum comes by itself once every other trophy is earned. The tab lists **all 38 trophies from the start**, with **what to do to earn each one** (hidden ones only once earned), progress by grade and All / Earned / Missing filters. Names and descriptions are **written by the project** (`trophy_guide.csv`), in English and Portuguese; with the console's trophy key the game's own texts show instead, and a `user/trophy_list.csv` overrides both. **The port ships no game text or images**: the icons come from the player's dump.
- 🧯 **Crash on horseback after hours of play** (`0x494ab`, #523): freeing memory, the game found the header of a neighbouring block of its heap damaged and closed. It now takes the path the game itself uses when it returns no pages, and the log records it.
- ⚡ **Hitches after about an hour on 12 GB+ cards** (#525): with video memory use "Normal", aggressive texture cleanup started at 60% of the card. "Normal" now keeps 4 GB free, never above "High" (75%). Cards up to 10 GB are unchanged.
- 🐧 **Linux**: CPUs without BMI1/LZCNT/MOVBE run the game (#528); the AppImage installs updates by itself (Gabriel-TwoBits, #532).

## 0.79.2 — 2026-12-08
- 🧯 **Queda a cavalo depois de horas de jogo** (`0x494ab`, #523): ao liberar memória, o jogo encontrava danificado o cabeçalho de um bloco vizinho do seu heap e fechava. Agora ele segue pelo caminho que o próprio jogo usa quando não devolve páginas (o bloco ainda vai para a lista de livres) e o log registra o desvio. Mesmo padrão da proteção da `0x499cc` (0.78).
- ⚡ **Travadas depois de ~1 hora de jogo em placas de 12 GB ou mais** (#525): no uso de memória de vídeo "Normal", a limpeza forte de texturas começava a 60% da placa (9,6 GB numa de 16 GB) e jogava fora texturas ainda em uso depois de uma troca de área. Agora o "Normal" deixa 4 GB livres, nunca acima do "Alto" (75%). Placas de até 10 GB não mudam. O `events.log` mostra onde a limpeza começa.
- 🐧 **Linux: CPUs sem BMI1/LZCNT/MOVBE** rodam o jogo, com a mesma emulação do Windows (#528).

### English
- 🧯 **Crash on horseback after hours of play** (`0x494ab`, #523): when freeing memory, the game found the header of a neighbouring block of its heap damaged and closed. It now takes the path the game itself uses when it returns no pages (the block still goes to the free list), and the log records it. Same pattern as the `0x499cc` guard (0.78).
- ⚡ **Hitches after about an hour of play on 12 GB cards and up** (#525): with video memory use "Normal", the aggressive texture cleanup started at 60% of the card (9.6 GB on a 16 GB one) and threw out textures still in use after an area change. "Normal" now keeps 4 GB free, never above "High" (75%). Cards up to 10 GB are unchanged. `events.log` shows where the cleanup starts.
- 🐧 **Linux: CPUs without BMI1/LZCNT/MOVBE** run the game, with the same emulation as on Windows (#528).

## 0.79.1 — 2026-12-03
- 🖼️ **Retângulos cinza e brancos no céu, na poeira e nas partículas** (#488, #504): em algumas sessões (vistos em placas RTX 30 e, de vez em quando, em outras; sair e entrar de novo fazia sumir), o jogo desenhava blocos sem textura sobre o céu, a poeira e as partículas. O atalho de reaproveitamento da thread de desenho da 0.78 (DrawReplay) volta a vir desligado por padrão, e com ele desligado os retângulos sumiram para quem relatou. Custa cerca de 1 ms por quadro só nas cenas mais pesadas. `SOTC_DRAWREPLAY=1` (Avançado → Variáveis extras) religa.
- 🐧 **Linux**: os ícones de botão de Xbox vão no AppImage (#481); as threads da placa de vídeo em núcleos próprios também no Linux (SOTC_PIN, como o #464 no Windows); só a geração de quadros FSR 3 é oferecida, sem DLSS, DLSS-G e FSR 4, que dependem de DLLs do Windows (#513). Nada muda no Windows.

### English
- 🖼️ **Grey and white rectangles over the sky, dust and particles** (#488, #504): in some sessions (seen on RTX 30 cards and now and then on others; restarting the game cleared them), untextured blocks were drawn over the sky, dust and particles. v0.78's draw-thread reuse shortcut (DrawReplay) is off by default again; with it off the rectangles went away for the reporter. It costs about 1 ms a frame, only in the heaviest scenes. `SOTC_DRAWREPLAY=1` (Advanced → Extra variables) turns it back on.
- 🐧 **Linux**: the Xbox button icons ship in the AppImage (#481); GPU threads on their own cores on Linux too (SOTC_PIN, like #464 on Windows); only FSR 3 frame generation is offered, without DLSS, DLSS-G and FSR 4, which need Windows DLLs (#513). Nothing changes on Windows.

## 0.79 — 2026-11-30
- 🖼️ **Intel Arc A-series (A380/A580/A750/A770): modelos 3D pretos corrigidos** (#491): essas placas não têm o recurso de interpolação que o jogo usa (fragment shader barycentrics), como as GTX 10xx. A emulação por geometry shader, que só ligava no driver da NVIDIA, agora liga também no driver da Intel no Windows e no Mesa (ANV) no Linux, só quando o driver não tem o recurso. NVIDIA, AMD e Arc B-series sem mudança. `SOTC_BARYCENTRIC_GS=0` desliga, `=1` força em outro driver.
- ⚙️ **Menu F1 salva as opções quando o jogo abre pelo RecompLauncher** (#507): aberto direto (`--play`) antes de o lançador do port ter sido aberto alguma vez, o arquivo de configurações ainda não existia e o menu F1 descartava as mudanças sem avisar. Agora o arquivo é criado ao abrir o jogo, e o F1 cria um se ainda faltar.
- 🧰 **Mensagem clara quando a preparação não consegue gravar o `boot.bin`** (#495): o log diz para fechar o jogo se ainda estiver aberto e conferir arquivo somente leitura, OneDrive, Arquivos de Programas ou antivírus.
- 📦 **Pacote de 149 para 95 MB**: o FFmpeg completo do MSYS2 (mais de 90 DLLs de codificadores, TLS, SVG que o jogo nunca carrega) deu lugar a um FFmpeg mínimo, e o lançador não leva mais o numpy.

### English
- 🖼️ **Intel Arc A-series (A380/A580/A750/A770): black 3D models fixed** (#491): these cards lack fragment shader barycentrics, the interpolation feature the game relies on, like GTX 10xx. The geometry-shader emulation, which only turned on with NVIDIA's driver, now also turns on with Intel's Windows driver and Mesa (ANV) on Linux, only when the driver lacks the feature. No change on NVIDIA, AMD or Arc B-series. `SOTC_BARYCENTRIC_GS=0` turns it off, `=1` forces it on another driver.
- ⚙️ **The F1 menu keeps its changes when the game starts from RecompLauncher** (#507): started directly (`--play`) before the port's launcher had ever been opened, the settings file did not exist and F1 dropped every change silently. The file is now created when the game starts, and F1 creates one if it is still missing.
- 🧰 **A clear message when preparing the game cannot write `boot.bin`** (#495): the log says to close the game if it is still open and to check for a read-only file, OneDrive, Program Files or the antivirus.
- 📦 **Package from 149 to 95 MB**: MSYS2's full FFmpeg (over 90 DLLs of encoders, TLS, SVG the game never loads) is replaced by a minimal one, and the launcher no longer carries numpy.

## Não lançado
- 🧰 **Mensagem clara quando a preparação não consegue gravar o `boot.bin`** (#495): em vez de só `[Errno 13] Permission denied`, o log diz para fechar o jogo se ainda estiver aberto e conferir se o arquivo é somente leitura ou se a pasta está no OneDrive, em Arquivos de Programas ou bloqueada pelo antivírus.

### English
- 🧰 **A clear message when preparing the game cannot write `boot.bin`** (#495): instead of a bare `[Errno 13] Permission denied`, the log says to close the game if it is still open and to check for a read-only file or a port folder inside OneDrive, Program Files or one the antivirus blocks.

## 0.78 — 2026-11-25
- ⚡ **Threads da GPU em núcleos próprios em processadores com SMT** (#464, SotC-Work): em CPUs com SMT e 6 ou mais núcleos (Ryzen 5 5600X, i5-12400F...), o draw, o processador de comandos e o gravador ficam cada um num núcleo físico só deles, longe dos workers do jogo (+6–11% no 5600X do autor). Desligado em CPUs híbridas (Intel 12ª geração e acima com núcleos E); `SOTC_PIN=0` desliga, `=1` força. Também: queda rara no alocador do jogo (`0x499cc`) evitada, e o jogo não fecha mais quando o Windows recusa criar uma thread.
- ⚡ **Thread de desenho mais leve** (Lukto02, do fork do Lucas-blip-png): desenhos que repetem o mesmo estado não calculam mais um hash nem copiam os dados do shader a cada operação (`SOTC_DRAWREPLAY=0` volta o antigo). Junto, a revisão do reaproveitamento de descritores (`SOTC_FAST_BIND`): ele não reaproveita mais um bind quando a memória mudou durante o bind ou quando um passo auxiliar trocou os descritores. Conferido em 45 milhões de comparações sem nenhuma diferença.
- 🧯 **Memória de vídeo esgotada não fecha mais o jogo de cara** (#293, Lucas-blip-png): quando o driver diz que falta memória para um buffer, o port tenta de novo sem memória dedicada e, por último, na RAM do sistema (mais lento, mas sem queda).

### English
- ⚡ **GPU threads on their own cores on SMT CPUs** (#464, SotC-Work): on CPUs with SMT and 6 or more cores (Ryzen 5 5600X, i5-12400F...), the draw thread, the command processor and the recorder each get a physical core of their own, away from the game's workers (+6-11% on the author's 5600X). Off on hybrid CPUs (Intel 12th gen and later with E-cores); `SOTC_PIN=0` turns it off, `=1` forces it. Also: a rare crash in the game's allocator (`0x499cc`) is avoided, and the game no longer closes when Windows refuses to create a thread.
- ⚡ **Lighter draw thread** (Lukto02, from Lucas-blip-png's fork): draws that repeat the same state no longer hash their bind key or copy the shader data on every operation (`SOTC_DRAWREPLAY=0` restores the old path). Together with the review of descriptor reuse (`SOTC_FAST_BIND`): a bind is no longer reused when memory changed during the bind or a helper pass replaced the descriptors. Checked over 45 million comparisons with no difference.
- 🧯 **Running out of video memory no longer closes the game right away** (#293, Lucas-blip-png): when the driver reports no memory for a buffer, the port tries again without dedicated memory and, last, in system RAM (slower, but no crash).

## 0.77 — 2026-11-23
- ⚡ **Sem as travadas longas logo depois de carregar o save (PCs com SSD)**: a leitura antecipada dos arquivos do jogo (13,7 GB) corria por cima da carga do save e deixava quadros de 150–320 ms. Agora ela só liga quando a pasta do jogo está num HD mecânico (`SOTC_PREFETCH=1` força, `=0` desliga). Na rota de teste o menor FPS logo após a carga subiu de 30 para ~43.
- 🌑 **Sombras suaves e oclusão em volta do Wander piscando ou faltando em placas AMD** (#461, marko0905): o tradutor de shaders lia o endereço errado para os dados das cápsulas dos personagens. Conferido sem diferença na NVIDIA. **O cache de shaders é refeito na primeira abertura.**
- ⚙️ **Configurações que voltavam ao padrão** (#467): com a pasta do port somente leitura (Program Files, OneDrive, aberto de dentro do .zip), o lançador salvava num arquivo e lia de outro, e o menu F1 não salvava. Agora os dois usam o mesmo arquivo (o da pasta `user` ou, se ela não aceita gravação, o de `%APPDATA%`), e o menu F1 avisa no log se não conseguir salvar.
- ⚡ **Menos travadas na troca de área**:
  - **Texturas juntadas pela GPU** (`SOTC_TEX_GATHER`, PCs com 24 GB de RAM ou mais, junto da leitura direta): as texturas guardadas em vários pedaços de memória ou cruzando dois blocos (~13 GB por sessão) eram copiadas pela CPU no meio do desenho. Agora a GPU junta os pedaços. Na rota de teste, a entrada de área caiu de 7–9 quadros acima de 50 ms para 1.
  - **Shaders de compute traduzidos antes** (`SOTC_COMPUTE_PREFETCH`): um shader novo vai para as threads de tradução antes de o quadro precisar dele, em vez de travar o processador de comandos. Com o cache vazio, quadros acima de 50 ms de 94 para 67.
  - **O cache de shaders não é mais apagado a cada atualização**: só quando a tradução dos shaders muda. Antes, cada atualização fazia todo mundo recompilar tudo e travar em cada área nova. `SOTC_CACHE_CLEAR_EVERY_UPDATE=1` volta ao antigo.
  - **FPS dinâmico**: só desce para o degrau depois de 5 s abaixo de 50 FPS (era 1,5 s) e tenta 60 de novo depois de 4 s (era 10 s), dobrando a cada tentativa até 10 s. A queda curta de uma troca de área não vira mais 10–15 s presos em 48.
- 🖥️ **FPS dinâmico em telas de 75/100/165 Hz** (#454): o degrau agora divide a taxa da tela (75 Hz → 37,5, 100 Hz → 50, 165 Hz → 41,25; 60/120/144/240 Hz iguais). Antes caía para 30, com ritmo irregular.
- 🖼️ **Texturas em 21:9 e acima de 1080p** (#455): a reserva do reservatório de texturas fica em 0 em qualquer resolução acima de 1920×1080 (era só acima de 4,2 milhões de pixels). Em 2560×1080 as texturas chegam ao detalhe máximo.
- Diagnóstico (desligado por padrão): `SOTC SCREEN FPS` (o menor FPS da tela a cada segundo), `SOTC_GPU_TIMES`, `SOTC_TICKWATCH`, `SOTC_SYNC_COMPILE_LOG`, `SOTC_PROFILE_TRIGGER_FPS`. Testes sem ganho ficam desligados atrás das chaves (`SOTC_CULL_QUEUE`, `SOTC_RB_GROUP`, `SOTC_RB_PUSH`, `SOTC_RB_SAFEPOINT`, `SOTC_IDLE_FLUSH`).

### English
- ⚡ **No more long hitches right after loading a save (PCs with an SSD)**: the read-ahead of the game archives (13.7 GB) ran on top of the save's load and left frames of 150-320 ms. It now starts only when the game folder is on a hard disk (`SOTC_PREFETCH=1` forces it, `=0` turns it off). On the test route the lowest FPS right after the load went from 30 to ~43.
- 🌑 **Soft shadows and ambient occlusion around Wander flickering or missing on AMD cards** (#461, marko0905): the shader translator read the wrong address for the characters' capsule records. Checked with no difference on NVIDIA. **The shader cache is rebuilt on the first start.**
- ⚙️ **Settings that went back to their defaults** (#467): with a read-only port folder (Program Files, OneDrive, started from inside the .zip), the launcher saved to one file and loaded another, and the F1 menu could not save. Both now use the same file (the `user` folder, or `%APPDATA%` when it cannot be written), and the F1 menu logs it if a save fails.
- ⚡ **Fewer hitches at area changes**:
  - **Textures gathered by the GPU** (`SOTC_TEX_GATHER`, PCs with 24 GB of RAM or more, with direct reads): textures stored in several memory pieces or across two blocks (~13 GB a session) were copied by the CPU in the middle of drawing. The GPU now gathers the pieces. On the test route, an area entry went from 7-9 frames over 50 ms to 1.
  - **Compute shaders translated ahead** (`SOTC_COMPUTE_PREFETCH`): a new shader goes to the translation threads before the frame needs it, instead of stalling the command processor. With an empty cache, frames over 50 ms went from 94 to 67.
  - **The shader cache is no longer cleared by every update**: only when shader translation changes. Before, every update made everyone translate every shader again and stutter at each new area. `SOTC_CACHE_CLEAR_EVERY_UPDATE=1` restores the old behaviour.
  - **Dynamic FPS**: it steps down only after 5 s under 50 FPS (was 1.5 s) and tries 60 again after 4 s (was 10 s), doubled after each try up to 10 s. A short area-change dip no longer turns into 10-15 s held at 48.
- 🖥️ **Dynamic FPS on 75/100/165 Hz screens** (#454): the step now divides the refresh rate (75 Hz → 37.5, 100 Hz → 50, 165 Hz → 41.25; 60/120/144/240 Hz unchanged). It used to fall to 30, with uneven pacing.
- 🖼️ **Textures at 21:9 and above 1080p** (#455): the texture pool reserve is 0 at any render size above 1920×1080 (it was only above 4.2 million pixels). At 2560×1080 textures reach the finest level.
- Diagnostics (off by default): `SOTC SCREEN FPS` (the lowest on-screen FPS each second), `SOTC_GPU_TIMES`, `SOTC_TICKWATCH`, `SOTC_SYNC_COMPILE_LOG`, `SOTC_PROFILE_TRIGGER_FPS`. Tests without a gain stay off behind their switches (`SOTC_CULL_QUEUE`, `SOTC_RB_GROUP`, `SOTC_RB_PUSH`, `SOTC_RB_SAFEPOINT`, `SOTC_IDLE_FLUSH`).

## 0.76.2 — 2026-11-17
- 🛠️ **Processadores Intel: o herói caindo através do chão e a queda na tela de título corrigidos** (desde a 0.76). Na preparação do jogo, a lista de funções das bibliotecas lidas pela emulação de BMI1/LZCNT/MOVBE apagava a lista de funções do próprio jogo (55.790 viravam 731). Sem ela, a emulação de SSE4a (todo processador Intel) entrava sem a proteção da pilha em 3 funções do jogo: física quebrada e, com a geração de quadros desligada, o jogo fechava ~10 s depois de abrir (guest 0xf42ce0). Agora as listas se somam. Não é preciso preparar o jogo de novo.

### English
- 🛠️ **Intel CPUs: the hero falling through the floor and the crash at the title screen fixed** (since 0.76). When the game is prepared, the function list of the linked modules (read for the BMI1/LZCNT/MOVBE emulation) replaced the game's own (55,790 functions became 731). Without it, SSE4a emulation (every Intel CPU) went in without the stack protection of 3 game functions: broken physics and, with frame generation off, the game closed ~10 s after starting (guest 0xf42ce0). The lists now add up. The game does not need to be prepared again.
## Linux (não lançado)
- **Port nativo para Linux** (sem Wine/Proton). **Testado numa placa AMD** (Fedora): o jogo abre e
  renderiza a abertura. **NVIDIA e Intel ainda precisam de teste.**
- Loader: imagem abaixo de 2 GiB também no Linux (ponteiros de 31 bits do jogo); guarda do heap
  BPE com `int3`/passo único via `SIGTRAP`; janela de leitura das threads auxiliares com leituras
  precisas (a proteção volta pelo estado do rastreador de páginas); SSE4a interpretado no
  `SIGILL`; pilha alternativa de sinal de 512 KiB por thread (pilhas das fibras sem página de
  guarda); watchdog de diagnóstico desligado por padrão (`BB_TIMEOUT`).
- Arquivos do jogo achados sem diferenciar maiúsculas e minúsculas (o jogo pede em minúsculas, o
  dump tem nomes mistos). DLCs lidas com `opendir`. Leituras limpas dos *walkers* no Linux.
- Build: `build.sh` com LF (`.gitattributes`), correções de portabilidade (GCC 14), xbyak em todas
  as plataformas, FFmpeg mínimo em `out/ffmpeg` (`packaging/linux/build_ffmpeg.sh`).
- `sotc.py` multiplataforma e com `SOTC_DATA_DIR`; `sotc.sh`; AppImage
  (`packaging/linux/build_appimage.sh`) que pede a pasta do jogo na primeira abertura e acha os
  módulos de som do shadPS4. Opções: `docs/sotc/LINUX.md`.
- **Lançador na AppImage:** a AppImage abre o mesmo lançador do Windows (FPS, modo PS4 Pro,
  upscaler, texturas, controles, saves...), com Python e Tk próprios dentro dela, sem instalar
  nada. Na primeira abertura ele lê o `sotc.ini` que já existir. `--play` joga com os ajustes
  salvos sem abrir a janela (opções de inicialização da Steam).
- **Só no Windows:** o AMD FSR 4.1 (a AMD distribui o upscaler do SDK apenas como DLLs do Windows; a
  opção não aparece no lançador do Linux), a pré-leitura de páginas nas cópias de textura
  (`SOTC_COPY_PREFETCH`), a cópia pelo endereço do jogo (`SOTC_COPY_GUEST_VIEW`; no Linux a cópia
  segue pela segunda visão da memória, como antes) e as prioridades de thread em CPUs com 4 threads
  ou menos (`SOTC_JOB_PRIORITY`).
- **Quedas da 0.73 corrigidas também no Linux:** os objetos zerados que o jogo usa (`0x564d24`,
  `0x144c60`, `0x14934f`, `0x14cce7`) são pulados pelo tratador de sinais do Linux como pelo do
  Windows (`SOTC_FIX_NULL_OBJECTS=0` desliga).
- **Lançador sem textos cortados com fontes aumentadas:** uma regra de DPI ou escala do fontconfig
  (`fonts.conf`) aumentava as fontes do Tk sem mudar o DPI dele, e as caixas de largura fixa
  cortavam o texto. O lançador mede o tamanho real da fonte e dimensiona as caixas por ele.
- **Módulos de som opcionais** (0.75): sem `libSceNgs2.sprx`/`libSceUlt.sprx` o mixer embutido toca
  o som; a AppImage sem o lançador também avisa isso em vez de "sem som".

## 0.76.1 — 2026-11-17
- 🌌 **Linhas tracejadas no céu em placas AMD Radeon corrigidas** (#432, #433): um shader do céu trocava valores entre pixels vizinhos de um jeito que o driver da AMD não garante nas arestas dos triângulos, e desenhava uma grade de linhas sobre o céu (tela de título e jogo). Agora usa operações de quad, que todo driver garante. NVIDIA sem mudança. O cache de shaders é refeito na primeira abertura. `SOTC_QUAD_SWIZZLE=0` volta ao antigo.

### English
- 🌌 **Dashed lines in the sky on AMD Radeon cards fixed** (#432, #433): one sky shader read values from neighbouring pixels in a way AMD's driver does not guarantee at triangle edges, and drew a grid of lines over the sky (title screen and in game). It now uses quad operations, which every driver guarantees. No change on NVIDIA. The shader cache is rebuilt on the first start. `SOTC_QUAD_SWIZZLE=0` restores the old behaviour.

## 0.76 — 2026-11-16
- 🎮 **Menu F1 novo**, organizado como o do ZooT-PC: abas Imagem, Desempenho, Grama, Som, Controles, Jogo e Debug (Q/E ou L1/R1), valor entre setas, ajuda da opção à direita e as cores do jogo. O que dá para mudar jogando muda na hora; o que só vale no próximo início (marcado com ◆) fica salvo nas configurações do lançador e uma faixa pede para reiniciar. Textos nos idiomas do lançador.
- 🖥️ **CPUs antigas sem BMI1/LZCNT/MOVBE agora rodam o jogo** (Oussama268 e Lucas-blip-png, #49, #88, #200): essas instruções são emuladas no carregamento (Intel Sandy/Ivy Bridge, Xeon E5 v1/v2). Ainda é preciso AVX. FPS em mundo aberto é menor nessas CPUs.
- 🔊 **Música no volume certo** (Oussama268, #426): o mixer embutido tocava a música e os sons 5.1 até 20–30 dB baixos. Comparado canal a canal com o módulo do console, agora fica a ~1 dB dele (filtros do som anterior presos na voz, side chain somado, efeitos do jogo desligados, LFE em dobro).
- 🔊 **Volume acima de 100% sem esmagar o som**: um limitador de verdade (desce em ~1 ms, volta em ~250 ms) no lugar do corte amostra a amostra; nas lutas a música não some mais atrás dos impactos. `SOTC_AUDIO_LIMITER=0` volta ao antigo.
- 🦅 **5º colosso (Avion) voando para cima sem parar** (#421, #425): em PS4 Pro + 60 FPS com o modo gráfico Cinematic o jogo rodava com o relógio de 30 FPS e a física dobrava. Agora o modo 60 FPS vale nesse caminho também.
- ⚡ **Menos travadas na troca de área** (Oussama268): 768 MB de área temporária guardados em PCs com 12 GB de RAM ou mais (#435); envios grandes de buffer nas threads de cópia (#437); a comparação de memória ao devolver buffers frios numa thread própria (~40 ms a menos na chegada ao Santuário). Na demo: quadros > 50 ms de 7 para 2, pior quadro de 566 para 70 ms.
- 🎨 **Cores em áreas escuras com brilho alto** (joaobatista235, #427): curva de gama contínua, sem o vermelho/verde nas sombras.
- Correção de validação Vulkan na cópia de depth do colosso 6 (Oussama268, #436).
- **RecompLauncher** (elripalda, #439): o port pode ser instalado e atualizado pelo RecompLauncher; o lançador aceita a pasta do jogo que ele passa.
- Diagnóstico (desligado por padrão): motivos das cópias de textura, `SOTC_SLOW_OPS` com os comandos de outras threads, `BB_AUDIO_STATS` com os níveis de som.

### English
- 🎮 **New F1 menu**, laid out like ZooT-PC's: Display, Performance, Grass, Sound, Controls, Game and Debug tabs (Q/E or L1/R1), values between arrows, help for the chosen option on the right, in the game's colours. What can change while playing changes at once; what only applies on the next start (marked ◆) is saved in the launcher's settings and a band asks for a restart. Texts in the launcher's languages.
- 🖥️ **Older CPUs without BMI1/LZCNT/MOVBE now run the game** (Oussama268 and Lucas-blip-png, #49, #88, #200): those instructions are emulated at load time (Intel Sandy/Ivy Bridge, Xeon E5 v1/v2). AVX is still required. Open-world FPS is lower on these CPUs.
- 🔊 **Music at the right volume** (Oussama268, #426): the built-in mixer played music and 5.1 sounds up to 20-30 dB too quiet. Compared channel by channel with the console's module, it is now within ~1 dB (filters left over from the previous sound, side chain summed in, the game's effects off, LFE twice).
- 🔊 **Volume above 100% no longer squashes the sound**: a real limiter (down in ~1 ms, back in ~250 ms) instead of clipping each sample; in fights the music no longer disappears behind the impacts. `SOTC_AUDIO_LIMITER=0` restores the old one.
- 🦅 **5th colossus (Avion) flying up forever** (#421, #425): in PS4 Pro mode at 60 FPS with the Cinematic graphics mode the game ran on a 30 FPS clock and physics ran twice as fast. The 60 FPS mode now covers that path too.
- ⚡ **Fewer hitches when an area loads** (Oussama268): 768 MB of staging buffers kept on PCs with 12 GB of RAM or more (#435); large buffer uploads on the copy threads (#437); the memory comparison when cold buffers are given back on its own thread (~40 ms less at the Shrine approach). On the demo: frames > 50 ms from 7 to 2, worst frame from 566 to 70 ms.
- 🎨 **Colours in dark areas at high brightness** (joaobatista235, #427): a continuous gamma curve, no red/green in the shadows.
- Vulkan validation fix in colossus 6's depth copy (Oussama268, #436).
- **RecompLauncher** (elripalda, #439): the port can be installed and updated from RecompLauncher; the launcher takes the game folder it hands over.
- Diagnostics (off by default): texture copy reasons, `SOTC_SLOW_OPS` with other threads' commands, `BB_AUDIO_STATS` with sound levels.

## 0.75 — 2026-11-12
- 🔊 **Som sem os módulos do console: os arquivos do PS4 deixam de ser obrigatórios** (Oussama268, a partir do HayatoG/tlg_pc, GPL-2.0): quando faltam o `libSceNgs2.sprx` e o `libSceUlt.sprx`, um mixer NGS2 embutido toca o som do jogo (ATRAC9 pela LibAtrac9). **Ele é o padrão para todos**; quem preferir o som do firmware marca "Usar os módulos de som do meu console" em Jogo e saves. No teste, som normal e o mesmo FPS nos dois casos (69,7 com o mixer, 69,5 com os módulos). `SOTC_NGS2=native` volta ao comportamento antigo.
- 🎧 **Aba Som no lançador:** saída em **Estéreo 2.0**, **Surround 5.1**, **Surround 7.1** ou Automático (o jogo mistura em 7.1; no 2.0 e no 5.1 o próprio port faz a mistura, coeficientes ITU, sem estourar), graves do subwoofer no estéreo, escolha do **dispositivo de som** (fone, TV, caixas) sem mudar o padrão do Windows, **volume até 500%** (também no menu do jogo, F10; picos suavizados) e o motor de som. `SOTC_AUDIO_CHANNELS`, `SOTC_AUDIO_LFE`, `SOTC_AUDIO_DEVICE`.
- **Tela "Novidades" em inglês** nos outros idiomas (#410): um `### English` dentro da versão no CHANGELOG traz os itens em inglês.

### English
- 🔊 **Sound without the console's modules: the PS4 files are no longer required** (Oussama268, from HayatoG/tlg_pc, GPL-2.0): when libSceNgs2.sprx and libSceUlt.sprx are missing, a built-in NGS2 mixer plays the game's sound (ATRAC9 through LibAtrac9). **It is the default for everyone**; to use the firmware's sound instead, tick "Use my console's sound modules" under Game & saves. Tested: normal sound and the same FPS either way (69.7 with the mixer, 69.5 with the modules). `SOTC_NGS2=native` restores the old behaviour.
- 🎧 **Sound page in the launcher:** output in **Stereo 2.0**, **Surround 5.1**, **Surround 7.1** or Automatic (the game mixes in 7.1; for 2.0 and 5.1 the port mixes down itself, ITU coefficients, no clipping), subwoofer bass in stereo, the **sound device** (headset, TV, speakers) without changing the Windows default, **volume up to 500%** (also in the in-game menu, F10; peaks softened) and the sound engine.
- **"What's new" in English** for launchers in other languages than Portuguese (#410).

## 0.74.2 — 2026-11-12
- **Quedas nas AMD Radeon corrigidas** (Oussama268, #413): um pipeline gráfico que o driver recusa não fecha mais o jogo; os desenhos dele são pulados (`SOTC PIPELINE FAILED` no log). Era a queda das RX 6600/6700 XT/6750 XT perto da arena do 4º colosso e na ponte do 9º (#397, #408, #393). Duas causas da recusa achadas com as camadas de validação do Vulkan: uma variante de shader criada com um binding a menos que o seu layout (o buffer do LOD feedback das texturas Alta/Máxima) e bytes do jogo enviados para um buffer de profundidade guardado em outro formato.
- **Cores aleatórias nas AMD GCN** (RX 470–590, Vega) corrigidas (marko0905, #411): um shader de compute lia uma "lane" que não existe em placas de 64 lanes. `SOTC_WAVE64_ABSENT_LANES=0` desliga.
- **Queda silenciosa da guarda do heap** corrigida (mrgroeff, #409): os campos do heap do jogo passam a ser lidos pela vista de apoio, que nunca fica protegida.
- **Jogo fechando ao carregar com o Control Flow Guard** do Windows ligado (Oussama268, #414, #322): as fibras do jogo levam os limites de pilha do TEB. `SOTC_FIBER_TEB=0` desliga.
- **Atualizador blindado** (Oussama268, #415): o repositório de atualização fica num arquivo do pacote, então nenhuma fusão troca mais o endereço.
- O cache de shaders é refeito uma vez (versão 40). Teste lado a lado no mapa aberto (mesmo trajeto, cache vazio nas duas): FPS igual à 0.74.1 (57,0 contra 57,8) e menos travadas (18 quadros acima de 50 ms contra 29).

## 0.74.1 — 2026-11-10
- **Atualização pelo lançador corrigida:** na fusão da 0.72.1-opt13 do Oussama268 (v0.73) o endereço das releases do atualizador (`launcher/sotc_update.py`) passou a ser o do fork dele, então os lançadores da v0.73 e da v0.74 procuravam atualização lá e nunca ofereciam a versão nova. Volta a ser este repositório, com um teste (`tests/test_update_repo.py`) que impede a troca de novo. Quem está na v0.73 ou na v0.74 precisa baixar a v0.74.1 à mão uma vez.

## 0.74 — 2026-11-10
- **Thread de desenho mais leve: caminhos rápidos do Lukto02 (#308)** para os desenhos só de profundidade e os de G-buffer: quando nenhum registro de renderização, imagem ou estado mudou desde o último desenho, o preparo dos alvos, o início da renderização e o estado dinâmico são reaproveitados (99% de acerto no mapa aberto). Verificação: 0 diferenças em mais de 45 milhões de checagens. Demonstração com texturas Máximas e PS4 Pro: 83,0 → 85,4 FPS, mínimo 62,6 → 66,2; no mapa aberto o jogo fica em 60 FPS 40–50% do tempo (antes 23–32%). Desligáveis pelos bits 28 e 29 de `BB_TOGGLE_FILE`.
- **Geração de quadros DLSS-G 3x, 4x, 6x e Dinâmica** (Lucas-blip-png, #314): opção "Multiplicador do DLSS-G" no lançador (padrão 2x, como antes); limitada ao que a placa aceita (RTX 50 até 6x, RTX 40 fica em 2x). `SOTC_DLSSG_FRAMES` / `SOTC_DLSSG_MODE=dynamic`.
- **Prioridade de threads em CPUs com 4 threads ou menos** (Lucas-blip-png, #312, #267): workers do jogo abaixo do normal, som no máximo, leitura de arquivos acima do normal. CPUs maiores não mudam. `SOTC_JOB_PRIORITY=0` desliga.

## 0.73 — 2026-11-09
- **Final do jogo sem quedas:** os dois atalhos da guarda do heap (`SOTC_GUARD_STALE`, `SOTC_GUARD_USER_POINTER`), religados na 0.72, estragavam a memória do jogo no final (objetos zerados, alocador em `0x499cc`), como o T49 já suspeitava para a `0x49800`. Voltam a ficar desligados; com eles desligados o final e o pulo da intro passaram sem nenhuma queda e sem nada a reparar.
- **Quedas no final do jogo (tela "Fim" e passagem para a intro) corrigidas do mesmo jeito que a `0x564d24`:** o jogo ia destruir um objeto cuja memória já estava zerada (`0x144c60`, `0x14934f`) ou soltar uma referência de um objeto inexistente (`0x14cce7`); o port pula esse objeto como o jogo faz quando ele não existe (`SOTC_FIX_NULL_OBJECTS=0` desliga).
- **Mosaico no Time Attack corrigido** (vinha da correção do final, `SOTC_POOL_FREEZE`): ao entrar numa arena o jogo põe texturas novas onde estavam as antigas, e a correção mantinha o conteúdo antigo por 400 quadros. Agora um carregamento (save, área, arena) solta tudo o que ela segurava e ela não age nos 90 s seguintes; no final do jogo, onde ela é necessária, não há carregamento no meio.
- **Jogo congelado na mesma imagem (FPS normal) corrigido:** o ponteiro de leitura da fila de compute, que fica na memória do jogo, era movido com escrita direta; quando o rastreamento de páginas da GPU protegia a página de novo antes da escrita repetir, ela falhava sem fim (`SOTC FAULT LOOP` em `ProcessCompute`), a fila de compute parava e o jogo congelava. Agora é escrito como os rótulos de fim de pipe, direto na memória do jogo (`SOTC_RPTR_BACKING=0` volta ao antigo).
- **Queda `0x564d24` corrigida** (a mais frequente: 4 vezes desde 03/11, sempre 30–40 s depois de carregar um save): o jogo percorre uma lista de objetos e pede a cada um uma peça (eboot 0x660fc0), que vem vazia para um objeto apagado ou de outro tipo, e lia essa peça sem conferir. O item é pulado como o jogo pula um objeto que não existe (`SOTC_FIX_564D24=0` desliga).
- **Exe compilado com ThinLTO e PGO, como o do Oussama268:** o perfil de uso foi gravado em duas voltas pelo mapa aberto (câmera girando, 60 FPS) e o compilador otimizou o que mais roda ali. O código era o mesmo e o FPS do nosso ficava abaixo do dele por isso; no teste do usuário ficou "igual ou melhor". (O perfil fica em `pgo/`, fora do repositório; `tools/pgo_train.sh` refaz.)
- **FPS dinâmico (ligado por padrão no modo 60 FPS; caixa nos Ajustes rápidos):** quando o jogo fica abaixo de 50 FPS por 1,5 s o limite cai para um degrau que combina com a tela (48 em 144 Hz, 40 em 120 Hz, 30 em 60 Hz) e fica estável em vez de oscilar; a cada 10 s tenta 60 de novo. A lógica do jogo segue o tempo real, então não fica em câmera lenta.
- **Junta a 0.72.1-opt13 do Oussama268:** muito menos engasgos ao percorrer o mundo (menos travas de memória na thread de desenho, guarda do heap do jogo e tabelas de memória em blocos), alvos de renderização temporários reaproveitados nos colossos pesados (`SOTC_RT_STASH`), leitura suja da GPU refeita pela própria thread do jogo (`SOTC_RB_REQUEUE`, no lugar do nosso `SOTC_RB_DIRTY_RETRY` experimental), limite de envio de texturas desligado (texturas pretas), quadros que não se acumulam atrás do limitador (atraso de controle a 30 FPS, #128), nova tentativa no erro 487 ao abrir (#110), DLAA no lançador e quedas raras corrigidas (formato SnormNz, falha aninhada no tratador de exceções). Nossa consulta de memória sem trava (`SOTC_CLAMP_GAP`) foi trocada pela dele (`SOTC_CLAMP_FAST`).
- **Modo Extremo nítido de novo:** a 0.72.2 tinha posto Alta e Máxima no mip 2 e a Máxima (texturas do modo Extremo) ficou borrada. Voltam a Alta no mip 1 e a Máxima no mip 0 (perfil leve: Máxima 1, Alta 2), agora sem os 3 s de bancos mantidos e com a proteção do reservatório de páginas, que causavam as cópias de até 1,1 GB num quadro na floresta.

## 0.72.2 — 2026-11-05
- **Título da janela com a versão do port e o tempo de jogo:** `SHADOW OF THE COLOSSUS™ · v01.01 · Port v0.72.2 · 60 FPS · 0:12:34`.
- **Atualizar o port limpa o cache de shaders uma vez** (o lançador guarda a versão que montou o cache em `user/cache/port_version.txt`): shaders montados pela versão anterior podiam conflitar com a nova. A primeira partida depois da atualização engasga um pouco enquanto o cache é refeito. O botão "Limpar cache de shaders" continua nas configurações.
- **A queda forte de FPS na troca de área voltou na 0.72; corrigido.** As texturas mais finas que a 0.72
  ligou (Alta no mip 1, Máxima no mip 0 com os bancos mantidos 3 s e sem a proteção do pool) faziam o jogo
  copiar até 1,1 GB de texturas num quadro ao entrar numa área nova: pior quadro de 134–293 ms na entrada da
  floresta, contra 58–75 ms na 0.70. Com o mip 1 sozinho o tranco continuava. Alta e Máxima voltam ao
  comportamento da 0.71 (mip 2, sem os 3 s, com a proteção do pool): "muito mais suave, queda de 2–3 FPS por
  2 s" no teste do usuário. Quem quiser as texturas mais finas pode usar `SOTC_LOD_LEVEL=1` ou `0` nas
  variáveis extras.
- **Troca de área: consulta da tabela de memória sem trava** para buffers que passam da área mapeada
  (`SOTC_CLAMP_GAP=0` desliga) e **teto de 128 MB por quadro** para as texturas cujo adiamento venceu, que antes
  subiam todas no mesmo quadro (`SOTC_UPLOAD_EXPIRED_MB`, 0 = sem teto).
- **Diagnóstico (desligados):** `SOTC_DRAW_SPLIT=1` separa os binds (clamp, busca de buffer, decodificação,
  busca de imagem e de view) e as leituras do jogo feitas na thread de desenho; `SOTC_RB_DIRTY_RETRY=1` devolve
  à thread do jogo a releitura de uma leitura suja (experimental: uma queda em `0x94c71` numa das duas rodadas).
- **Experimental (desligado): mapa de visibilidade direto na memória do jogo** (`SOTC_VIS_DIRECT=1` com `SOTC_PC_MEMORY=1`): os shaders que reescrevem o mapa que o jogo varre a cada quadro escrevem na memória do jogo, sem a leitura de volta da GPU. Com `SOTC_VIS_PROGRAMS=0x2e0f474b,0xf94d23d4,0x93aec24b,0x729c541e,0x4defcf7f` a entrada da floresta caiu de 31 para 14 quadros acima de 50 ms no teste do usuário. Diagnósticos `SOTC_SLOW_OPS=1` (shaders mais caros dos quadros lentos) e `tools/entry_report.py` (resumo do log por trecho).
- **Experimental (desligado): texturas lidas pela GPU direto na memória do jogo** (`SOTC_TEX_DIRECT=1`, com `SOTC_PC_MEMORY=1` e `SOTC_PC_MEMORY_PREIMPORT=1`, que importa os 10 GB da memória do jogo no boot em ~2,6 s): sem a cópia pela CPU na primeira entrada de uma área. Entrada da floresta no teste do usuário: 14 → 9 quadros acima de 50 ms.
- **Experimental (desligado): liberação de memória do unmap sem esperar a GPU inteira** (`SOTC_RELEASE_DEFER=1`): na troca de área cada liberação esperava todo o trabalho da GPU, 28–63 vezes por quadro (10–20 ms por quadro). **Corrigido também** o travamento ao carregar um save com `SOTC_VIS_DIRECT=1` (rótulos de fim de pipe escritos fora de ordem).
- **Final do jogo sem texturas esticadas e sem fechar na passagem para a intro (ligado por padrão)** (`SOTC_POOL_FREEZE=1`, T51): no fim do jogo o jogo devolve a memória de texturas que ainda desenha; quando outra textura pega essa memória o port recarregava o conteúdo novo na textura ainda em uso (texturas esticadas, piscadas e a queda na passagem do final para a intro). Agora essas texturas ficam como estavam por 400 quadros.
- **Menos memória de vídeo presa depois das trocas de área (ligado por padrão):** texturas de 2048×2048 ou mais têm memória própria e voltam ao driver quando saem; antes até 1,8 GB ficava reservado e vazio, passando do limite em placas de 8 GB (`SOTC_IMAGE_DEDICATED=0` desliga).
- **Liberação de memória sem espera na troca de área e texturas lidas direto pela placa (ligados por padrão; as texturas diretas só com 24 GB de RAM ou mais).**

## 0.72.1 — 2026-11-03
- **Placas com menos de 8 GB de memória de vídeo: perfil leve automático.** As melhorias de textura da 0.72
  (Máxima no mip 0 com os bancos mantidos 3 s e sem a proteção de emergência do pool, Alta no mip 1) usavam
  5–7 GB numa placa de 8 GB e estouravam as de 6 GB. Agora, com menos de 8 GB, a Máxima fica no mip 1 (sem os
  3 s, com a proteção), a Alta volta ao mip 2 (como na 0.71), "Uso de memória de vídeo" Alto/Máximo (o do modo
  Extremo) vira Padrão e não há reserva da área temporária na memória de vídeo. Placas de 8 GB ou mais
  continuam com tudo.
- **Lançador: "Memória da placa" nos Ajustes rápidos** (aba Jogar): Automático (pela placa, padrão), Leve ou
  Completo, com uma linha dizendo o que vale para a placa encontrada. O registro da sessão mostra o perfil.

## 0.72 — 2026-11-03
- **Melhorias que a correção do T38 liberou, agora ligadas por padrão** (testadas em todos os colossos do
  Time Attack, na Máxima com o modo PS4 Pro, sem queda e sem mosaico). Elas ficavam desligadas porque
  derrubavam o jogo ou punham mosaico, e a causa era a mesma liberação dupla de páginas:
  - **Leituras rápidas da GPU** (`rb_hot`): cerca de 25% mais FPS no Santuário (a atualização liga
    também em instalações antigas).
  - **Texturas mais nítidas:** os mips medidos na tela (`SOTC_LOD_FEEDBACK`) e mips mais finos,
    mip 1 na Alta e mip 0 na Máxima (antes, 2 nas duas).
  - **Máxima:** os bancos de textura ficam 3 s amostrados antes de sair (`SOTC_LOD_LINGER=180`).
  - **Atalhos do guarda do heap** de volta (`SOTC_GUARD_STALE`, `SOTC_GUARD_USER_POINTER`).
- **Upscaler novo: AMD FSR 4.1 (experimental).** Pelo SDK oficial da AMD (FSR SDK 2.4.0, Vulkan), com as
  DLLs assinadas da AMD junto do `bb-probe.exe` (`amd_fidelityfx_loader_vk.dll`,
  `amd_fidelityfx_upscaler_vk.dll`; licença em `bin/licenses-amd`). O SDK escolhe a versão que a placa
  roda: **FSR 4.1** (inteligência artificial) nas Radeon RX 6000, 7000 e 9000 e nos Ryzen AI recentes;
  **FSR 3.1.6** nas outras placas (NVIDIA, Intel, Radeon antigas). Usa as mesmas entradas do DLSS (cena
  antes do HUD, profundidade, vetores de movimento, câmera), os mesmos modos de resolução e a mesma
  nitidez. Lançador: Upscaler > "AMD FSR 4.1". Testado na RTX 2060 Super (FSR 3.1.6, 1280×720 → 1080p,
  ~57 FPS no Santuário, sem erros); falta testar numa Radeon RX 6000 ou mais nova. `SOTC_FSR_VERSION=3`
  força o FSR 3.1 numa Radeon (comparação); `SOTC_FSR_JITTER` e `SOTC_FSR_DEBUG=1` para testes.
- **Troca de área: menos um travamento.** A área temporária de envio para a GPU agora guarda uma reserva
  (128 MB na memória do sistema, 64 MB na de vídeo), criada aos poucos no início do jogo. Antes ela era
  liberada depois de alguns segundos sem uso e recriada no meio da troca de área: com a memória de vídeo
  perto do limite, isso custou 95 ms num quadro. `SOTC_STAGING_KEEP_MB` / `SOTC_STAGING_KEEP_VRAM_MB` (0 =
  como antes).
- **Troca de área: cópias de textura com menos faltas de página.** Antes de copiar um bloco grande de textura,
  o port pede ao Windows as páginas de uma vez (`PrefetchVirtualMemory`) em vez de uma falta por página de
  4 KiB. Na entrada da floresta, 311 MB passaram com 6,5 mil faltas (antes 175 MB com 59 mil). Melhora
  pequena. `SOTC_COPY_PREFETCH=0` desliga.
- **Modos de jogo deixam a grama como no PS4.** Pro e Extremo não mudam mais a grama, o mato e as
  sombras da grama (agora isso fica só para o Personalizado). A atualização volta a grama de quem já tinha
  a configuração gravada para "Como no PS4".
- **GPU integrada (AMD/Intel): orçamento de memória de vídeo certo.** Antes ficava em 2 GB (a fórmula das
  placas dedicadas); agora é pelo menos a memória local que o driver anuncia (`SOTC_IGPU_BUDGET_MB` define à
  mão). Num Ryzen 7 5700U: 3,9 GB em vez de 2 GB, sem as limpezas de texturas a cada carga.
- **Lançador:** os botões da aba Avançado ficam em duas linhas ("Limpar cache de shaders" sumia numa janela
  estreita); variável extra escrita com `=` na frente ainda vale; "Limpar cache" avisa se o jogo está aberto.
- **Diagnóstico (desligados por padrão):** `SOTC_FORMAT_LOG=1` (formatos não suportados pela placa),
  `SOTC_FORMAT_FALLBACK=1`, `SOTC_NAN_GUARD=1`, `SOTC_AMD_AS_NV=1` e suas partes (cada chave de teste de
  shader ganha uma pasta de cache própria, sem precisar limpar o cache), `SOTC_RB_AGE=1` (quais instruções do
  jogo esperam leituras da GPU e quem escreveu a página), `SOTC_CLEAN_GUEST_READS=1` (leituras simples do jogo
  em bytes que a GPU não escreveu saem direto da memória, sem esperar a GPU; experimental).

## 0.71 — 2026-11-02
- **Texturas em mosaico colorido e quedas depois das cargas (T38, corrigido):** o problema existia em todas
  as versões e era muito pior no **Time Attack**, onde o jogo sempre fechava por volta do 5º colosso. Causa:
  o reservatório de páginas de 64 KiB do jogo liberava algumas páginas duas vezes. Ao encolher uma textura
  (descartar mips), o jogo devolve as páginas sem tirá-las do endereço dela; outra textura (ou o heap) as
  pega; quando a primeira textura é descartada inteira, o jogo pergunta ao sistema (`sceKernelVirtualQuery`)
  que página está em cada endereço e libera de novo as que já são da outra. Cada página dessas ficava com
  dois donos: pedaços de outras texturas na tela, heap estourado (quedas `0x490a0`, `0x490e0`, `0x1d8bf`,
  `0x5fc064`), descritores de textura lixo (`data_fmt` 36/54) e a contagem de páginas livres subindo a cada
  carga. Agora o port lembra o último endereço em que cada página física foi mapeada, e a liberação pula as
  páginas que já foram para outro bloco. Teste: todos os colossos do Time Attack na Máxima, sem mosaico e
  sem queda. `SOTC_POOL_OWNER=0` desliga. Ferramentas novas de diagnóstico (desligadas):
  `SOTC_POOL_FREE_TRACE=1`, `SOTC_WRITE_TRACE=1`, `SOTC_ALIAS_LOG=1`, `SOTC_VIEW_CHECK=1`.
- **Lançador: atualizar liga as melhorias também em instalações antigas.** Antes, uma opção que
  passou a vir ligada (como "Geração de quadros sem a interface", que tira o tremido do HUD e das
  letras) continuava desligada para quem já tinha a configuração gravada. Agora cada versão liga uma
  vez as melhorias dela: nesta, HUD sem tremer na geração de quadros, motion blur desligado (sem rastro
  da sombra em áreas escuras) e logotipos de abertura pulados.
- **Lançador: "Modo de jogo" na aba Jogar.** Quatro modos: **Normal** (como no PS4: 30 FPS, texturas
  altas, grama e sombras do console, sem o modo Pro), **Pro** (modo PS4 Pro a 30 FPS, texturas altas,
  filtro 16x, grama mais cheia), **Extremo** (modo Pro a 60 FPS, texturas máximas, sombras e grama até
  mais longe, memória de vídeo no máximo, DLSS na RTX e FSR 1 nas outras placas; pede uma placa forte)
  e **Personalizado** (tudo como você deixar). Mudar à mão um ajuste do modo passa para Personalizado.
- **Lançador com visual novo**, no estilo do lançador do bloodborne_pc e com a cara de Shadow of the
  Colossus: pedra escura, títulos dourados em Cinzel, o azul da luz da espada no que está ativo, chaves
  no lugar das caixas de marcar, campos arredondados, ícones no menu e o banner do jogo com degradê suave.
- **Lançador: aba Saves.** Lista os saves com o progresso (área, colossos derrotados, tempo de jogo) e a
  data; exporta os escolhidos ou todos para um .zip (para guardar ou levar a outro PC); importa de .zip,
  de uma pasta (um save, a pasta savedata de outra instalação) ou do shadPS4; faz backup com um clique em
  `user/backups` (ficam os 10 mais novos), e sempre antes de substituir um save na importação. A antiga
  aba "Jogo e saves" virou "Jogo".
- **Lançador: backup automático dos saves quando o jogo fecha**, também depois de uma queda (aba Saves,
  ligado por padrão; os 10 mais novos ficam em `user/backups`).
- **Lançador: botão "Relatório"** na barra de baixo: um .zip com os registros das últimas sessões, as últimas
  quedas (com o dump), as configurações (sem o nome do jogador) e um resumo do PC, para anexar numa issue.
- **Lançador: janela "Novidades"** na primeira abertura de cada versão nova, com o que mudou.
- **Lançador: busca (Ctrl+F)** no topo do menu lateral: acha qualquer opção pelo nome, pela explicação ou
  por palavras do dia a dia ("hud tremendo", "sem som", "vsync"), abre a página, rola até ela e a destaca.
- **Lançador: barra de título própria** no tema, com os botões de minimizar, maximizar e fechar (o Windows
  continua movendo, encaixando e redimensionando a janela).
- **Lançador: "Visão avançada"** no menu lateral: desligada, as abas Avançado e Debug ficam escondidas (a
  busca continua achando as opções delas).
- **Lançador: aba Ajuda** com os problemas mais comuns e o que fazer, em cartões: pedir ajuda (relatório
  e issues), jogo que não abre, tela preta, sem som, travadas, FPS baixo, HUD tremendo, texturas coloridas
  ou borradas, controle, saves e atualização. Cada tópico tem botões que levam direto à opção certa, e a
  busca (Ctrl+F) acha os tópicos.
- **Lançador: configuração inicial em cinco etapas** (I O Despertar, II O Santuário, III A Espada Antiga,
  IV Agro, V A Terra Proibida), no estilo do assistente do bloodborne_pc: idioma e o que é preciso, o jogo
  (achado sozinho, com atualização, DLC, saves e som), **a verificação do PC** (processador, memória, placa
  de vídeo e se o jogo está num NVMe, SSD ou HD) que **escolhe o Modo de jogo** que o PC aguenta, controles
  e o resumo. "Configurar de novo" no menu lateral abre o assistente.
- **Lançador: teste do controle** na aba Controles: o desenho do controle (PlayStation, Xbox ou Switch) com
  os botões acendendo, os gatilhos enchendo e os analógicos mexendo, lido pelo mesmo SDL do jogo.
- **Monitor do jogo** (Imagem e FPS > Tela, com dois monitores ou mais): a janela e a tela cheia abrem no
  monitor escolhido (`SOTC_MONITOR_AT`), e o ritmo de quadros segue a taxa dele.
- **Lançador: minimizar para a bandeja do Windows** (Avançado): um ícone perto do relógio, com Abrir e Sair.
- **Memória flexível:** ao dividir um mapeamento flexível, a metade direita apontava para o armazenamento
  da metade esquerda (não acontecia neste jogo nos testes, mas estava errado).
- **Lançador: logotipos de abertura pulados por padrão** (instalações novas).
- **Lançador: motion blur agora vem desligado por padrão** (Efeitos > "Motion blur", dá para religar). Era a
  causa da sombra do personagem deixando rastro ao mover em áreas escuras; a correção só existia na
  configuração local e não ia no pacote. Equivale a `r_motionBlurEnable=0`.
- **Lançador: geração de quadros sem a interface agora vem ligada por padrão** (`fg_hudless`), para letras e
  ícones não tremerem com o FSR 3 (F8). Antes só valia para quem marcava a opção, então o pacote novo
  não levava a correção. Opção "HDR (experimental)" na seção Tela.
- **Menos travadas ao trocar de área (do fork Oussama268, opt12):** o pacote de cache de shaders do v0.70
  não vence mais os arquivos novos (milhares de shaders eram traduzidos de novo a cada sessão, ~900 ms de
  travada), texturas pequenas escritas pela CPU passam a ser verificadas inteiras (texturas velhas/coloridas),
  mutexes do jogo giram 20 µs antes de dormir (`SOTC_MUTEX_SPIN_US=0` desliga) e buffers de staging grandes
  ficam guardados entre quadros (`SOTC_STAGING_LARGE_POW2=0` desliga). O cache de shaders é refeito na
  primeira abertura.
- **DLSS: viés de cor atual na cena toda (`SOTC_DLSS_BIAS`, padrão 0,4; 0 desliga).** A sombra do
  personagem não tem vetor de movimento, então o DLSS a mantinha no histórico e deixava rastro em
  áreas escuras, mesmo com o preset E. O DLSS agora favorece mais o quadro atual. Se ainda houver
  rastro, teste `SOTC_DLSS_BIAS=0.7`; se a imagem ficar granulada, use um valor menor.
- **DLSS: preset E por padrão (`SOTC_DLSS_PRESET`)**. Letras E a O forçam um preset do modelo do DLSS
  em todos os modos; `default` volta ao preset padrão da NVIDIA por modo. Sem a chave, o jogo usa o
  preset E.
- **Sombra/personagem com rastro em áreas escuras (corrigido):** há duas causas. (1) O **motion blur do
  próprio jogo**, visível em cenas escuras e com 60 FPS: desligado por padrão (`fx_motionblur`).
  (2) O **modelo padrão do DLSS** deixava ghosting em cenas escuras, também em Qualidade; com o preset E
  (modelo CNN) o rastro some e o DLSS segue ativo. Os presets K e J (transformer) não resolveram.
  O modo DLSS padrão do lançador passou de Ultra Desempenho para Qualidade.

- **HDR10 para o jogo SDR (#347), experimental:** `SOTC_HDR=1` mostra o jogo numa tela HDR10 (PQ,
  Rec.2020), expandindo o SDR no passe final: o branco SDR fica em `SOTC_HDR_PAPER` nits (padrão 200)
  e os realces ganham até `SOTC_HDR_GAIN` vezes (padrão 1,5; 1 = sem ganho). `SOTC_HDR_WHITE` é
  aceito como outro nome de `SOTC_HDR_PAPER` (igual ao fork do Oussama). Precisa do HDR ligado
  no Windows e de um monitor HDR; sem isso o jogo avisa no log e segue em SDR. **Ainda não testado em
  tela HDR** (o monitor de desenvolvimento não tem HDR). No lançador: Vídeo > Tela > "HDR (experimental)".
  O cache de shaders é refeito na primeira abertura.
- **Docs: remapear teclas e botões do mouse (#333):** `key.<entrada>=` e `mouse.<entrada>=` no
  `sotc.ini` já funcionavam (inclusive L1/R1); agora estão documentados com exemplos. Um menu de
  remapeamento dentro do jogo não existe (o menu é do próprio jogo).

## 0.70-opt12 — 2026-11-01 (fork do Oussama268)
Tudo da 0.70, mais o trabalho contra as travadinhas (stutter):
- **Quadros num ritmo regular (tabnul):** os quadros saem no ritmo em que o jogo os entrega, em
  vez de esperar o próximo vblank. A variação entre quadros caiu de 5,2 ms para 1,2–1,8 ms e as
  travadas acima de 100 ms de 15 para 2 por demo de 5 min. Também do tabnul: a varredura de
  memória `SOTC MEM` saiu da thread de apresentação, leituras da GPU terminadas em partes e uma
  swapchain mais funda contra a pausa periódica do driver NVIDIA.
- **Modo 60 FPS com o mesmo ritmo:** abaixo de 60 os quadros alternavam 16,7 / 25 ms. Agora saem
  quando estão prontos, sem passar de 60. Demo em 60 FPS: quadros acima de 50 ms 23 → 12, pior
  quadro 194 → 113 ms, 1% low 22,3 → 26,3 FPS.
- **Sem congelamentos de ~900 ms do cache de shaders da 0.70:** o pacote do cache ganhava dos
  arquivos mais novos, e milhares de shaders eram traduzidos de novo a cada sessão. O arquivo
  mais novo vence agora (correção do HiddenUserHere, PR #339 do repositório principal).
- **Texturas pequenas velhas ou com manchas coloridas:** a textura inteira é conferida, não só os
  primeiros 8x8 pixels; e o limite de envio de texturas por quadro não deixa mais texturas
  pretas para trás (PR #339).
- Travas do jogo esperam 20 µs antes de dormir (`SOTC_MUTEX_SPIN_US`, `0` desliga) e os buffers
  grandes de envio ficam guardados entre quadros (`SOTC_STAGING_LARGE_POW2=0` desliga), do PR #339.
- Santuário: 40,1 → 43,5 FPS. Sessão de 45 min sem falhas.
- O cache de shaders é refeito na primeira abertura.

## 0.70 — 2026-10-29
> ⚠️ **Atenção: instale o jogo num SSD (de preferência NVMe).** Cada área nova lê centenas de MB
> de texturas e modelos da pasta do jogo; num HD as trocas de área travam muito mais e podem
> parar por segundos. Coloque a pasta do jogo (o dump) e, se puder, a pasta do port num SSD.

- **Trocas de área sem o FPS cair perto de zero.** Antes, cada troca de área derrubava o FPS e às
  vezes forçava telas de carregamento de 1–3 s; o pior quadro passava de meio segundo (534 ms).
  Agora o pior fica em 58–75 ms, sem tela de carregamento forçada, e o final do jogo vai até os
  créditos. Ainda se perdem 1–6 quadros em cada troca: é o próximo trabalho. As causas eram a
  trava da tabela de memória do jogo, cópias de memória remapeando gigabytes, a busca de regiões
  da GPU refeita a cada escrita, a proteção da memória do jogo percorrendo o mesmo trecho
  milhares de vezes e muitas texturas novas num quadro só. Agora entram no máximo 32 MB de
  texturas novas grandes por quadro, e as que ficam para o quadro seguinte aparecem pretas por
  um instante. Cada correção tem uma chave para desligar (`SOTC_LOCK_WAKE=0`,
  `SOTC_VIEW_CHUNK_MB=0`, `SOTC_REGION_LOG=0`, `SOTC_REGION_FAST=0`, `SOTC_PROTECT_FAST=0`,
  `SOTC_WRITE_FAST=0`, `SOTC_BATCH_SPLIT=0`, `SOTC_GUARD_DEDUP=0`, `SOTC_UPLOAD_BUDGET_MB=0`).
- **Queda rara no alocador do jogo depois de uma carga** (`0x49800`): dois atalhos da proteção da
  memória do jogo podiam deixar a GPU escrever num bloco que o jogo acabava de liberar. Saem
  desligados (`SOTC_GUARD_STALE=1` e `SOTC_GUARD_USER_POINTER=1` ligam). Uma sessão de 36 min com
  6 carregamentos sem queda; se cair, mande o log.
- **DLSS no modo PS4 Pro a 30 FPS sem a imagem tremer:** o quadro repetido mostrava a imagem sem
  DLSS.
- **Geração de quadros (F8) com FSR 1: o HUD fica parado.**
- **LOD feedback** (`SOTC_LOD_FEEDBACK=1`, experimental) não custa mais ~7 FPS.
- Diagnóstico: `SOTC_DRAW_SPLIT=1` (com o FPS na tela) mostra no log onde vai o tempo da thread
  de desenho.

## 0.60.6-C3 — 2026-10-27
- **Barra de stamina com DLSS (correção da C2):** a área da barra passou a usar a largura de uma
  tela de 1080 linhas na proporção da saída (1080 × L/A) em vez da largura de renderização. Com
  DLSS a renderização é menor (1704x720 em 2560x1080) e a barra amarela voltava a parar longe do
  círculo; em 16:9 com DLSS sem o modo PS4 Pro a C2 também a quebrava.
- **Limite de 30 FPS:** "30" (menu F1 ou F7) segura 30 FPS mesmo quando o jogo pede para não
  limitar (modo PS4 Pro); antes ficava em ~42.

## 0.60.6-C2 — 2026-10-26
- **Tela larga (21:9, 32:9): barras de vida e stamina certas (#301, #202).** A barra de vida
  tinha um pedaço cinza a mais e a amarela da stamina parava longe do círculo e enchia ao
  contrário. O aspecto do objeto de tela do jogo fica 16:9 (o jogo desenha a barra de vida com
  ele) e dois retângulos de 1920 de largura da interface passam a usar a largura da tela.
- **Vibração do controle pode ser desligada (#292, Lucas-blip-png):** no lançador (Controles) e
  no menu F1 (seção Controle), na hora.
- **Mais FPS no Santuário (Lucas-blip-png):** a barreira de imagens de armazenamento GENERAL é
  feita uma vez por fence em vez de antes de cada desenho (cada uma encerrava o passe de
  renderização, ~20 mil por segundo), e o buffer de profundidade lido enquanto o stencil é escrito
  fica num layout só. `SOTC_GENERAL_SYNC=0` / `SOTC_DEPTH_RO=0` desligam.
- **Geração de quadros sem a interface (opção do Lucas-blip-png, experimental):** Imagem e FPS →
  "Geração de quadros sem a interface". As letras e as barras não tremem mais com o FSR 3
  (funciona também no modo PS4 Pro). Pode desbotar o logo da tela de título.
- **DLSS Ultra Desempenho (3×) (#306)**; o DLSS só amplia 2× + FSR 1 quando nenhum modo aceita a
  escala (modo Pro em 4K).
- Testes: `SOTC_RENDER_KEEP`, `SOTC_RENDER_EXTRA` e `SOTC_WIDE_ASPECT` (achar valores de tamanho
  de tela do jogo).

## 0.60.6-C1 — 2026-10-26
Versão da comunidade: correções e recursos do tabnul, do Oussama268, do NathanMBR e do
JihedMrouki, testados com texturas **Máxima + modo PS4 Pro + 60 FPS** (RTX 2060 SUPER).

- **Correção do alocador de páginas do jogo (tabnul, PR #288 / fork #112):** o contador de
  páginas livres do jogo se descolava do mapa real e o jogo lia antes do início do mapa (queda
  `0x1a371`). Com a correção e a reserva de memória de texturas em 0 (também no modo PS4 Pro), o
  streamer não derruba mais todas as texturas para o nível 3 a cada segundo. Resultado: **uma
  hora em Máxima + Pro sem queda** e quase todo o lixo colorido depois dos carregamentos sumiu.
- **Textura Máxima no modo PS4 Pro (experimental):** voltou a valer (o lançador trocava por Alta).
  `SOTC_MAX_IN_PRO=0` volta ao comportamento antigo.
- **NVIDIA DLSS (RTX 20 ou mais nova), do tabnul (fork PR #81):** o jogo renderiza menor e o
  DLSS amplia; a interface é desenhada na resolução de saída, TAA do jogo desligado, vinheta
  depois da ampliação. Novo aqui: **funciona no modo PS4 Pro** (a composição final do Pro tem a
  cena e a interface em outra ordem e tamanho) e **em 4K** (o DLSS amplia 2x e o FSR 1 completa;
  antes a tela ficava preta). No menu F1 o upscaler aparece como "NVIDIA DLSS" e só troca no
  lançador (antes gravava "fsr1" por cima). Arquivos `sl.dlss.dll` e `nvngx_dlss.dll` (NVIDIA
  Streamline 2.14.16) incluídos.
- **Grama (tabnul):** distância, altura e detalhe da grama e do mato mudam na hora no menu F1;
  sombras e esmaecimento da grama no lançador; buffers de grama 4x maiores (a grama distante não
  some em faixas).
- **Mais FPS: leituras rápidas da GPU (experimental),** nova opção nos Ajustes rápidos, com a
  checagem final e o travamento por página do Oussama268 (`SOTC_RB_HOT=1`). Desligada por padrão.
- **Reutilização de binds** ligada de novo por padrão (Oussama268; a correção do chão de areia
  foi conferida). Do Oussama268 também: o processador de comandos não espera filas vazias e a
  memória fria das arenas volta sem esperar a GPU.
- **Versão americana CUSA08034 (NathanMBR, PR #270)** — detalhes abaixo.
- **CPUs fracas e GTX 10xx (JihedMrouki, PR #258):** posição invariante nos pipelines com
  emulação de baricêntricas (diferença de textura/profundidade no chão) e o cache de shaders não lê
  do disco arquivos que não existem. O cache de shaders é refeito na primeira abertura.
- **F7** passa por **30 → 60 → ilimitado** (antes só ligava/desligava o limite de 30).
- **Aba Debug do lançador:** menu de debug da Bluepoint (**F6 ou Start+Select** no controle; o
  Select sozinho continua abrindo o mapa), **pular os logotipos de abertura**, **ir direto para o
  jogo** (`+nointro`, pula também a tela Start), vigia da memória de texturas, F5 (captura das
  texturas do quadro, limitada a 1 GB) e F9 (recarrega as texturas; com "Comparar DLSS" ligado,
  troca DLSS / FSR 1).
- Menu F1: sombras e esmaecimento da grama mostram o valor do jogo quando ainda não foram salvos.

### Versão americana (CUSA08034), NathanMBR
- **O dump americano CUSA08034 (1.00, a única versão americana) funciona.** O executável é o
  mesmo da versão europeia 1.01 (código e dados idênticos byte a byte; os arquivos `.psarc`
  também), então todas as correções, os modos de patch (60 FPS, filtro 16x, tamanho de
  renderização) e a proteção da red zone valem para os dois. Só os logos e telas legais mudam
  (o jogo escolhe a região pelo `gameversion.txt`). Testado até o segundo colosso.
- As correções da GPU antes restritas ao CUSA08809 (barreiras LDS, wave64, tabelas de T#,
  testes de profundidade antecipados dos decalques, flush periódico) agora valem para os dois
  seriais (`IsSotc()`). Sem os testes antecipados, os decalques atrás de um objeto pintavam a
  caixa inteira por cima dele (bordas e texturas do fundo na frente). O log mostra
  `SOTC early fragment tests: on`.
- **Saves separados por versão** (`user/savedata/1/CUSA08034`) e cache de shaders próprio
  (`user/cache/CUSA08034`). **DLCs só da mesma região** (pasta `addcont/CUSA08034`, content ID
  `UP9000-CUSA08034_00-...`).
- **Lançador:** acha o dump americano pelo `TITLE_ID` do `param.sfo`, com qualquer nome de pasta
  (como `CUSA08034-app`), mostra "✓ CUSA08034 versão 01.00: todos os modos disponíveis" e não
  marca mais o dump como não suportado. Com os dois dumps, o europeu vem primeiro.
- Ferramentas (`tools/`) e o modelo de save dos benchmarks aceitam os dois seriais. Testes novos
  (`tests/test_games.py`) falham se algum código voltar a testar um serial só.
- A versão americana não tem os 3 textos em árabe da atualização europeia 1.01.

## 0.60.6-opt11 — 2026-10-24 (fork do Oussama268)
- **+25% de FPS no Santuário e quadros mais estáveis:** as leituras antecipadas da GPU
  ("hot readbacks", da fusão de 8/10) voltam ligadas por padrão (`SOTC_RB_HOT=1`; `=0` desliga).
  Antes de escrever, cada página é conferida sob a trava da sua região: se o jogo já escreveu
  nela, a cópia é pulada. Era a corrida que deixava o arco-íris nas texturas na 0.60.5.
  Santuário 34,6 → 43,3 FPS, demonstração da tela título 54 → 60,7.
- Descritores reaproveitados ligados por padrão (`SOTC_FAST_BIND`, `=0` desliga).
- Correções do tabnul: grama, HDR, menu do DLSS, pular os logos (#91, #92, #94, #96).
- Lançador: aviso de pouca memória (#95).
- Do upstream #258 (JihedMrouki): o cache de shaders confere se o arquivo existe, dica de
  trabalho na fila do Liverpool, posição invariante nos shaders de vértice (GTX 10xx).
  **O cache de shaders é refeito na primeira abertura.**
- Diagnóstico: `SOTC_PROFILE_SLOW_MS=<ms>` só guarda amostras dos quadros mais longos que isso.
- A travada ao cavalgar continua: nos quadros lentos as threads do jogo esperam umas pelas
  outras (mutex e event flags do próprio jogo) e há cópias de ~200 MB nas trocas de cena.

## 0.60.6 — 2026-10-22
- **Fim do ruído arco-íris nas texturas e das quedas "do nada" (`0x49500`).** A causa eram as
  leituras "quentes" da GPU (`SOTC_RB_HOT`): junto com cada leitura, o port escrevia na memória do
  jogo, por especulação, regiões lidas antes; depois de carregar um save ou uma área nova o jogo já
  tinha reaproveitado essa memória para texturas novas e para os seus heaps, e o desenho antigo da
  GPU caía por cima. Agora vêm desligadas (o FPS médio do demo cai ~4%). Achado com a receita do
  usuário: área nova → esperar → sair → recarregar o save.
- **Pontos pretos em grade no chão de areia** (0.60.5): a otimização de binds da PR #232 sai
  desligada por padrão (`SOTC_FAST_BIND=1` liga; a correção dela aguarda teste).
- **PR #219 (vazamento de memória) desligada por padrão**: com ela, ruído colorido e polígonos
  pretos gigantes ("explosão de vértices") apareciam com muito mais frequência
  (`SOTC_CP_FREE_TASKS=1` liga).
- **Menu do jogo (F1):** só o que funciona no SotC (as opções de upscaler, preset, resolução e
  efeitos herdadas do Bloodborne não faziam nada); **FPS (30/60/ilimitado), Upscaler e Nitidez**
  mudam na hora; textura **Máxima** desativada no modo PS4 Pro (fechava em minutos); dica explica
  o que vale na hora.
- **Disco rígido:** depois que o jogo carrega, os arquivos do jogo (13,7 GB) são lidos uma vez em
  ordem e ficam na RAM: lugares novos não travam mais esperando o HD (`SOTC_PREFETCH=0` desliga).
- **Carregamentos:** a cada save ou área nova, as texturas sem uso são descartadas
  (`SOTC_LOAD_FLUSH=0` desliga).
- **Log de eventos `user/events.log`:** configuração por extenso, sistema (CPU, RAM, HD/SSD), menu,
  teclas, controle, carregamentos, texturas, desempenho por minuto, erros explicados; idioma do
  lançador; as 5 últimas sessões e uma cópia em `user/crashes` após uma queda.
- PRs: #215 (pré-carga de pipelines nos workers: driver novo 106 s → 7 s), #198 (CPUs de 4
  threads), #205 (barreiras LDS na AMD GCN), #207, #212.
- Revisão de código: guarda dos heaps do mundo, vigia de travamento, memória em PC com pouca RAM,
  "Ilimitado" do lançador preservado, tela de carregamento translúcida em engasgos curtos.

## 0.60.5 — 2026-10-21
- **Seletor de qualidade das texturas: Desligada / Alta / Máxima** (#235), no lançador
  (Ajustes rápidos → Texturas) e no menu do jogo (muda na hora). **Alta (estável)**, o padrão,
  mantém a proteção da 0.60.3/0.60.4 (texturas um nível mais grossas quando a memória de texturas
  do jogo está acabando); como essa memória fica quase sempre cheia nas áreas grandes, a 0.60.4
  ficava menos nítida que a 0.60.3. **Máxima (nítida)** tira a proteção: sempre o nível mais fino,
  mas **pode fechar em vistas muito amplas** (espada contra o sol, Santuário, área do último
  colosso; `0x1a371`, #186), principalmente no modo PS4 Pro; se acontecer, volte para Alta.
  **Desligada** = só as versões 256×256 do jogo. A antiga caixa "Texturas em alta qualidade" vira
  Alta (ou Desligada).
- **Vazamento de memória** (~60 MB por minuto, mais de 7 GB em meia hora; engasgos em sessões
  longas): cada buffer de comandos aninhado deixava a sua corrotina na memória (PR #219,
  Oussama268).
- **Mais FPS:** os descritores do desenho anterior são reaproveitados quando o desenho seguinte usa
  o mesmo pipeline e os mesmos recursos (PR #232, Tadomikaari312-Hy): demo +3,3% na média, +12% na
  mínima (72,8 / 37,1 → 75,2 / 41,7). `SOTC_FAST_BIND=0` desliga.
- **Carregamento depois de atualizar o driver da placa: 106 s → 7 s** (os pipelines guardados são
  montados pelas threads auxiliares; PR #215, Oussama268). `SOTC_ASYNC_PRELOAD=0` volta ao antigo.
- **AMD GCN** (RX 470–590, Vega, APUs): barreiras de memória compartilhada que essas placas não
  recebiam, provável correção dos personagens e da fumaça brancos (PR #205, Lucas-blip-png; teste
  em placas GCN pelos jogadores). `SOTC_AMD64_LDS=0` desliga.
- **CPUs com 4 threads:** o gravador de comandos e o processador de comandos não ocupam mais um
  núcleo inteiro esperando (preso no carregamento → 73 FPS; PR #198, Lucas-blip-png).
- **Lançador:** não para quando o console recusa escrita (#104, PR #207); dump ou módulos ainda
  criptografados dizem qual arquivo é (PR #212).
- **Tela de carregamento:** engasgos curtos no jogo só escurecem a imagem; fica opaca depois de 3 s
  sem quadro (antes piscava preto em travadas de 1 s).
- **Vigia de travamento:** depois de 15 s sem quadro do jogo, as pilhas das threads vão para o log
  (`SOTC_WATCHDOG=0` desliga), para achar o "fechou do nada".
- **Revisão de código:** a proteção dos heaps do mundo pulava a guarda nas peças seguintes do heap
  e deixava peças novas sem guarda por até 2 s; PCs com pouca RAM recebiam o tamanho da memória
  antes da redução; o botão 60 FPS do menu trocava "Ilimitado" por "60".
- Menu do jogo e atalhos (F1, F7, F8, F10, F11) explicados no README, com imagem.

## 0.60.4 — 2026-10-20
- **Blocos ciano nas pedras e flores piscando** (com "Texturas em alta qualidade"): o ajuste da
  0.60.3 que evita a queda trocava o nível de detalhe das texturas a cada um ou dois segundos nas
  áreas grandes (4, 3, 2, 3, 2…), e cada troca fazia o jogo descartar ou recarregar texturas que
  estavam sendo desenhadas. Agora ele só baixa o detalhe com menos de 8% de memória livre e só
  volta acima de 16%. Testado do Novo Jogo+ até o 2º colosso: 3 trocas em vez de ~8, sem blocos
  ciano, sem flores piscando e sem quedas.

## 0.60.3 — 2026-10-20
**O jogo é zerável do início ao fim.** Jogado do save antes do último colosso até a luta com o
Malus, as cenas finais e os créditos, com "Texturas em alta qualidade", modo PS4 Pro e 60 FPS
ligados. Obrigado a **Lucas-blip-png**.

- **Queda com "Texturas em alta qualidade" em vistas amplas** (espada erguida contra o sol, área
  do último colosso; `0x1a371`, #186): quando a memória de texturas do jogo começa a acabar, as
  texturas vistas pedem um nível de detalhe a menos (dois quando está quase cheia) e o jogo libera
  espaço antes de travar. Continua mais nítido que com a opção desligada (PR #191, Lucas-blip-png).
- **Queda no carregamento depois dos créditos** (`0x49500`): a proteção da memória do jogo não
  enxergava os reservatórios que o mundo cria, porque eles crescem em pedaços de 1 MB espalhados;
  agora cada um é protegido onde estão os seus blocos livres (#146).
- **+2,7% de FPS no templo:** leituras da GPU em janelas de 64 KB (PR #196, Lucas-blip-png).

## 0.60.2 — 2026-10-20
- **Ajuste rápido dentro do jogo:** no menu (Insert, F1 ou L3+R3), sem sair do jogo: 60 FPS,
  geração de quadros (desligada / DLSS-G / FSR 3), texturas em alta qualidade, reaproveitar
  sombras distantes e volume. Valem na hora e ficam salvos no lançador para a próxima vez. AF 16x,
  modo PS4 Pro, resolução e uso de memória de vídeo continuam no lançador (precisam reiniciar).
- **Mouse no menu:** com o menu aberto o mouse fica solto e visível para clicar; ao fechar, volta
  a controlar a câmera.
- **Tela de carregamento animada também na montagem dos shaders** ao abrir o jogo (antes a janela
  ficava parada, às vezes por minutos depois de atualizar o driver), com fundo preto opaco e
  animação no centro (círculo girando, título pulsando, "Carregando…").
- Menu com título e Ajuste rápido no idioma do lançador.

## 0.60.1 — 2026-10-20
Obrigado a **nosekefik, Oussama268, plassardewen-cpu e lunar-me**.

- **Menu dentro do jogo** (Insert, F1 ou L3+R3): FPS, placa e memória de vídeo, tela cheia,
  resolução, escala e nitidez, câmera e mouse, efeitos (névoa, vinheta, oclusão, reflexos da
  água). Era o menu do Bloodborne, escondido no port; agora é do SotC e vem ligado
  (`BB_OVERLAY_MENU=0` desliga). Textos em inglês (PR #94, nosekefik).
- **Sobras do Bloodborne removidas** (~11.700 linhas: lançador antigo, patches e mods do
  Bloodborne, ícones, documentos), a partir da PR #60 do Oussama268. O executável do jogo
  (`bb-probe.exe`) passa a ter o ícone do SotC.
- A busca pelo jogo ignora a pasta `WpSystem` do Windows (PR #110, plassardewen-cpu).
- Página do GitHub só em inglês.

## 0.60 — 2026-10-20
Obrigado a **Lucas-blip-png, Einar e KingJhoss**.

**Correções**
- **Texturas nas GTX 1060/1070/1080 (Pascal):** superfícies sem textura, cores chapadas ou quase
  pretas (#57, #68, #102). A Pascal não tem o recurso de interpolação que o jogo usa; ele é
  imitado com um geometry shader (PR #169, Lucas-blip-png).
- **Jogo travando ou fechando na tela de título** em alguns PCs (núcleos da CPU com relógios
  diferentes): o relógio do jogo passa a vir do Windows (PR #174, Einar).
- **Não abria em PCs com pouca memória** (regressão da 0.59): se o Windows recusar os 9152 MB,
  o jogo usa o tamanho do console e avisa no registro.
- **FSR 3: quadrados pretos nos quadros gerados** em AMD RX 7000 (PR #177, KingJhoss).
- **Botão JOGAR cortado** com escala do Windows acima de 100% (PR #171).
- Correção no código herdado do shadPS4: mínimo/máximo atômico com decimais em placas sem
  `VK_EXT_shader_atomic_float2` executava duas operações em vez de uma.

**Novidades**
- **Modo 60 FPS usando o modo Desempenho do próprio jogo** (o do PS4 Pro): o jogo passa a mirar
  60 FPS, então o tempo dele acompanha. Deve corrigir física errada em 60 FPS (#100, #120); ainda
  em teste nesses colossos (PR #183, Lucas-blip-png). `SOTC_MODES=af16` volta ao modo antigo.
- **Cada cópia do port tem a própria pasta `user`** (saves, cache, registros e configurações do
  lançador em `user\launcher_settings.json`). Antes todas usavam a pasta da primeira cópia. Na
  primeira vez, a cópia nova herda as configurações e **copia** os saves e módulos de som.
- **+6% de FPS no templo:** a proteção da memória do jogo não é mais refeita a cada quadro
  (PR #168, Lucas-blip-png).
- Geração de quadros sem a interface (barra de vida sem tremer), **experimental e desligada**:
  `SOTC_FG_HUDLESS=1` (PR #154, Lucas-blip-png).
- Jogando pelo `SotC.bat` o registro também vai para `user\last_run.log` (PR #175, Einar);
  ferramentas de medição corrigidas (PR #181, Einar).

**Conhecido:** "Texturas em alta qualidade" ainda pode fechar o jogo em vistas muito amplas
(espada erguida contra o sol, área do último colosso; #186): desligue-a se acontecer. Personagens
brancos em AMD GCN (RX 470–590, Vega, APUs): em investigação.

## 0.59.1 — 2026-10-20
Obrigado a **Lucas-blip-png e Oussama268**.

- **Sombras distantes piscando** (#178, #157, #163; AMD e NVIDIA GTX 1080, RTX 40/50): a
  reutilização de sombras (desde a 0.58) redesenhava as sombras distantes só a cada dois quadros e
  o jogo não guarda a do quadro pulado. Agora vem desligada (PR #170, Lucas-blip-png). Medido no
  demo inteiro: desligada 61,8 FPS de média / 37,2 de mínima, ligada 59,5 / 35,6, ou seja não
  ganhava FPS. Nova opção **Sombras distantes** no lançador (Desligado / Ligado / Automático).
- **AMD: listras nas sombras e na água** (fork do Oussama268, opt8): o acesso direto à memória
  vem desligado por padrão em placas AMD (dá para ligar no lançador).
- **Intel, correções parciais** (Oussama268): tamanhos de dispatch e layouts válidos, sem
  inteiros de 64 bits quando a GPU não tem, tamanho de subgroup fixo.
- **O registro mostra a placa de vídeo e o driver** (linha `GPU:`), para os relatos nas issues;
  `SOTC_GPU_VENDOR=10de|1002|8086` escolhe a GPU em notebooks com duas (Oussama268).
- Correções menores de revisão (Oussama268).

## 0.59 — 2026-10-20
Obrigado a **Oussama268, Lucas-blip-png e EdouardSence**.

**Desempenho**
- **Mais FPS e menos travadas** (fork do Oussama268, opt5–opt7): os desenhos são preparados numa
  thread própria (#99 Lucas-blip-png), a memória direta é enviada aos poucos e os shaders e
  pipelines de compute são traduzidos em threads auxiliares (o objeto espera alguns quadros em vez
  de a tela travar). Demo da tela de título: média 63 → 65–67 FPS, mínima 30 → 34–37, ponte
  30–32 → 37–40.

**Estabilidade**
- **Queda no final do jogo e ao carregar saves** (`0x1a371` / `0x49500`): a GPU às vezes devolvia
  dados velhos para memória que o jogo já tinha liberado, corrompendo o alocador. A proteção do
  Pink-shadPS4 cuidava de um só dos reservatórios de memória do jogo; agora cobre todos os do
  mesmo tipo, inclusive os criados quando o mundo carrega (área do último colosso). O jogo também
  recebe 9152 MB de memória direta em todos os modos (#146, #149). Causa achada com logs de
  quedas reais; a passagem completa até os créditos ainda está em teste.
- **Placas de 6 GB** fechando por falta de memória de vídeo: tenta o tamanho exato e a RAM do PC
  antes de desistir (#137).
- **Lançador em Windows chinês** quebrava com o "™" do título (#151).

**Novidades**
- **F11** alterna janela / tela cheia (#118, EdouardSence).
- **Uso de memória de vídeo:** Econômico, Padrão, Alto e Máximo (antes o jogo limpava texturas a
  partir de 60% da placa, o "limite de 6 GB" das placas de 8–16 GB) (#143).
- **Volume:** 100 a 300%, sem estourar (#95).
- **Atualização automática:** o lançador avisa quando sai versão nova e instala sozinho, mantendo
  saves, cache de shaders e sotc.ini (#136, Oussama268). Vale a partir desta versão.
- **Ultrawide com o modo PS4 Pro:** 21:9 e 32:9 ficavam com bordas pretas com o modo Pro ligado;
  agora a tela larga tem prioridade (#142, #145).

## 0.58.1 — 2026-10-19
- **Texturas em alta qualidade** (ligada por padrão nos Ajustes rápidos): desde a 0.0.13 o port
  nunca informava ao jogo quais texturas estavam em uso, e ele não carregava as versões de alta
  resolução (folhas da árvore da abertura e pedras borradas). Desligada, volta ao comportamento
  antigo, para placas com pouca memória de vídeo.
- **Ícone da janela do jogo:** um desenho do port (o menino erguendo a espada), para não ficar igual
  ao do lançador na barra de tarefas. Em Imagem e FPS: padrão, o ícone do jogo ou uma imagem sua.

## 0.58 — 2026-10-19
Versão da comunidade: junta as pull requests e forks de várias pessoas, revisados e testados juntos.
Obrigado a **Lucas-blip-png, Gabriell-os, Oussama268, jownatan, xeodeo, nakaionyt/y7ngboy e tabnul**.

**Estabilidade**
- **Quedas por falta de memória de vídeo** (`EnsureResident: Assertion Failed`, placas AMD e de
  4–6 GB): a memória dos buffers vem em blocos de 64 MB (antes milhares de alocações, acima do
  limite dos drivers) e a memória parada é devolvida com o uso, conferindo os dados antes
  (Gabriell-os #98, Oussama268 #59/#83/#103).
- **Jogo congelando** ("GPU hook queue overflow"): a fila de avisos de memória cresce sob demanda.
- **Queda depois do 1º e do 2º colosso no modo PS4 Pro** (`0x1a371`): o modo Pro recebe a
  memória de um PS4 Pro (Lucas-blip-png #106).
- Pacote de preenchimento na fila de compute que corrompia o pacote seguinte; arredondamento RTZ
  desligado na NVIDIA (o driver travava); trava de regiões sem deadlock no Windows (jownatan #81).

**Desempenho:** demo da tela de título 54–55 → **62 FPS de média**, mínima 26 → 31; memória de
vídeo ~4,3 → ~2,7 GB (cortes no processador de comandos, pipelines compilados em segundo plano,
caches lidos em paralelo, sombras distantes reaproveitadas).

**AMD:** bloco preto no canto da tela nas RDNA3/RDNA4 (#43) e texturas BC5/BC6H (xeodeo);
ramos uniformes de wave64 e envio periódico ligados na AMD (Gabriell-os #98). Ainda sem teste
numa AMD aqui: conte nas issues.

**Novidades**
- **Widescreen / ultrawide:** 16:10, 21:9 e 32:9 com imagem mais larga, sem esticar (tabnul #54).
- **FPS: 30 / 60 / ilimitado** no lançador.
- **Ícones dos botões Xbox** no jogo (A B X Y, RB, LT/RT, Menu, View), desenhados para o port;
  opção PlayStation / Xbox em Controles (mecanismo de troca de texturas do xeodeo).
- **Geração de quadros (experimental):** FSR 3 em qualquer placa e DLSS-G nas RTX 40/50 (runtime
  oficial da NVIDIA no pacote, com as licenças), com o jogo a 30 → 60 na tela (nakaionyt/y7ngboy).
  Só faz diferença com o FPS em 30, e a barra de vida/stamina pode tremer.
- Overlay de desempenho (F10), F7 liga/desliga o limite de 30, F8 troca a geração de quadros.
- **Lançador em espanhol, chinês, coreano e russo.**
- Janela com o ícone do jogo e, no título, a versão e o FPS.
- **Lista de saves com a imagem de cada save**, como no PS4 / shadPS4.
- **Tela de carregamento** com barra de porcentagem enquanto o cache de shaders é lido.
- Idioma escolhido já na primeira tela do lançador; Modo PS4 Pro e Nitidez (RCAS) nos Ajustes rápidos.
- O cache de shaders é refeito na primeira abertura.

## 0.57 — 2026-10-14
- **Placas AMD: correção das cores verdes/rosas** na névoa, no Wander e no Agro (issues #6, #7, #9,
  possivelmente #10). A AMD informa grupos de 64 threads, mas só deixa fixar esse tamanho nos
  shaders de compute; o port exigia 64 em todos os estágios e deixava de converter os shaders de
  compute. Agora as placas AMD usam o mesmo caminho de 32 threads da NVIDIA (compute fixado em 32,
  barreiras de memória compartilhada, sem a otimização de ramos uniformes que deixava os
  personagens pretos na sombra). Diagnóstico de raulbezerro-dev na issue #7. Na NVIDIA nada muda.
  **Ainda não testado numa placa AMD:** conte na issue se melhorou.
- **Opção nova no lançador:** "Reflexos completos da água (acesso direto à memória)", ligada por
  padrão. Desligada, ganha ~10% de FPS (demo da tela de título: 54 → 59), mas a água distante
  fica mais lisa. Cada modo tem a sua própria pasta de cache de shaders.
- O cache de shaders é refeito na primeira abertura.

## 0.56 — 2026-10-13
- **Água do mundo aberto com ondas:** lagos e rios abaixo das cascatas ficavam lisos como espelho,
  sem movimento. O shader dessa água guarda a máscara de threads ativas com `s_wqm_b64 vcc, exec`
  e depois decide por ela se aplica o mapa de fluxo (as ondas). O recompilador tratava
  `S_WQM_B64` como "não faça nada", o VCC ficava com lixo e o shader sempre escrevia uma normal
  reta para cima. Agora a instrução faz o que o hardware faz: expande a máscara para quads
  inteiros de 2×2 pixels. Uma simples cópia corrigia a água, mas deixava "lixo colorido" nas copas
  das árvores distantes, que usam a expansão no teste de transparência. Detalhes em
  `docs/sotc/AGUA.md`.
- **Acesso direto à memória (DMA) ligado por padrão,** como na configuração do Pink-shadPS4 para
  o SotC. Leituras de tabelas com índice calculado no shader (os registros de *probe* usados pelo
  reflexo em espaço de tela) liam sempre a posição 0; agora leem o endereço certo. Com isso o
  lago de cima ondula e reflete até longe. `BB_DIRECT_MEMORY_ACCESS=0` desliga.
- O cache de shaders é refeito na primeira abertura (o primeiro carregamento engasga).

## 0.0.13 — 2026-10-13
- **Correção de queda da 0.0.12:** o jogo podia fechar na abertura ou no menu (falha em `0x1a371`,
  1 em 3 testes). Causa: o port marcava cada textura vista como "ainda em uso" por ~3 segundos, e o
  jogo tentava carregar mais texturas do que cabe no seu pool. Agora só contam as texturas usadas
  desde o último pedido (como no Pink-shadPS4). Testado: 0 quedas em 5 rodadas da abertura e uma
  sessão de quase 40 minutos andando pelo mapa, com dois carregamentos de save.
- **Reflexos da água bem maiores:** o lago agora reflete paredões, templos e vegetação em quase
  toda a superfície, com ondulação. Um limite de segurança de laços nos shaders cortava os raios
  do reflexo em espaço de tela; agora o limite é por laço.
- Em investigação: onde a água deveria refletir o céu, ela ainda fica escura e lisa.

## 0.0.12 — 2026-10-13
- **Texturas nítidas de volta, sem o jogo fechar:** a corrupção de memória que fazia o jogo fechar
  logo depois de carregar um save (falha em `0x1a371`) e deixava texturas com "lixo colorido" vinha
  do emulador copiando dados da GPU para a memória que o jogo estava liberando. Isso foi corrigido,
  e o streaming de texturas voltou ligado no nível 2 (texturas de 2048 até 512×512): pedras e
  paredes bem mais nítidas. Testado por mais de 25 minutos perto da cascata, sem queda.
- **Água:** respingos, anéis e espuma em volta do Wander ao nadar; o lago reflete o céu e o
  brilho do sol. Os reflexos de ambiente (passada de IBL local) agora usam o *cubemap* certo de
  cada *probe* — correção trazida do Pink-shadPS4 (`dynamic_tsharp_array_size`).
- Em investigação: a água perto da câmera ainda fica sem ondulação.
- Opções para teste: `SOTC_LOD_STATS=0` (streaming desligado), `SOTC_LOD_LEVEL`,
  `SOTC_UNMAP_READBACK=1`, `SOTC_TSHARP_ARRAY=0`.

## 0.0.11 — 2026-10-13
- **Correção da 0.0.10 — grama com textura de "lixo colorido":** no nível 3 do streaming o
  jogo liberava mips que a GPU ainda usava (visto na grama perto da cascata). O streaming de
  texturas agora vem **desligado**, como na 0.0.9: grama normal, cortinas das cascatas visíveis e
  sem as quedas ao carregar um save. Para testar o streaming: `SOTC_LOD_STATS=1` (com
  `SOTC_LOD_LEVEL=2` fica mais nítido, mas pode fechar o jogo).
- Em investigação: a água parada (lago como espelho, sem ondas) e o borrifo das cascatas.

## 0.0.10 — 2026-10-13
- **Gravação corrigida:** o jogo nunca conseguia gravar ("sem espaço livre"); agora grava.
- **Lista de saves na tela:** "Carregar jogo" e "Gravação manual" mostram os saves (região,
  tempo jogado, data) para escolher, com "+ Nova gravação" ao gravar. Setas/direcional para
  escolher, Enter/X para confirmar, Esc/O para voltar, duplo clique com o mouse.
- **Excluir save:** na lista, Delete (teclado) ou Triângulo/Y (controle), com confirmação.
- **Texturas de alta resolução (streaming):** o port passou a responder ao comando de
  estatísticas de textura da GPU (`GET_LOD_STATS`) que o jogo usa para decidir o que carregar.
  No nível 2 as texturas de 2048 chegavam a 512×512 e as cascatas ganhavam as cortinas de água.
- **Jogo fechando sozinho depois de carregar um save:** o streaming no nível 2 corrompia a
  memória do jogo (3 quedas em 4 testes perto da cascata). O padrão agora é o nível 3, que rodou
  4 de 4 testes sem queda; nele as texturas de 2048 ficam em 256×256, como antes do streaming
  (as cortinas das cascatas ainda não foram conferidas neste nível). `SOTC_LOD_LEVEL=2` volta ao
  nível mais nítido, com o risco de queda.
- **Sombras pretas corrigidas:** grama, pedras e paredes em sombra ficavam pretas. Três correções
  do recompilador de shaders trazidas do Pink-shadPS4 (constantes 1.0 do fetch shader que eram
  ignoradas, `V_ALIGNBIT`/`V_ALIGNBYTE` com deslocamento 0, `V_CVT_PK_U8_F32`).
- **Partículas da GPU:** barreiras de memória compartilhada em grupos menores que uma wave; um
  sistema de partículas que nunca aparecia voltou. O borrifo e a espuma das cascatas ainda não
  aparecem (em investigação).
- O lançador grava o registro do jogo em `user/last_run.log`, com o código de saída.
- Ferramentas de diagnóstico: F12 captura um quadro quando o jogo roda sob o RenderDoc.
- Ícone novo (rosto de um colosso).
- **Atenção:** se trocar de save na mesma sessão fechar o jogo, reinicie antes de carregar outro.
- Revisão completa do projeto em `docs/sotc/REVISAO-DO-PROJETO.md`.

## 0.0.9 — 2026-10-12
- **Configuração inicial automática:** na primeira vez o `SotC.exe` abre numa tela de boas-vindas
  que só pede a pasta do jogo (ou já oferece a que encontrou no PC). Depois ele configura sozinho
  as DLCs (dentro da pasta do jogo e ao lado dela), os saves (copia um save do shadPS4 se o port
  ainda não tiver) e o som, e mostra o resultado. **Configurar de novo** repete o processo.
- **Pasta principal como no shadPS4:** você aponta a pasta principal do jogo e ele acha as
  subpastas do jogo base (CUSA08809), da atualização e das DLCs.
- **Atualização:** a pasta `CUSA08809-UPDATE` ou `CUSA08809-patch` ao lado do jogo é usada como no
  shadPS4: os arquivos dela têm prioridade sobre os do jogo base (`SOTC_UPDATE_DIR`). Se ela tiver
  `eboot.bin`, é ele que roda.
- Tela principal mais limpa: o registro do jogo virou um link discreto; a verificação mostra as DLCs.
- **Pasta de DLC** no lançador (Jogo e saves), como no shadPS4. Também é encontrada na busca
  automática: a pasta `addcont` do shadPS4 ou uma pasta com uma subpasta por DLC.
- O runtime lista ao jogo as DLCs instaladas (`sceAppContentGetAddcontInfoList`), lendo o
  `CONTENT_ID` do `param.sfo` de cada uma (`SOTC_DLC_DIR`).
- **DLC em .pkg sem instalar:** os pacotes de DLC (tipo `0x1b`) são lidos direto do cabeçalho,
  sem extrair. Isso basta para as DLCs do jogo, que só desbloqueiam itens (arco antigo, capa,
  espada, cavalos). A busca olha na pasta escolhida, na pasta do jogo e nas pastas vizinhas.
- **Modo PS4 Pro:** o registro do jogo mostra se ele foi aberto como PS4 Pro
  (`sceKernelIsNeoMode -> 1`). A opção só libera o Modo Grafismo do PS4 Pro: é preciso escolher
  **Cinematográfico** ou **Desempenho** no jogo, em Opções > Apresentação.

## 0.0.8 — 2026-10-12

Primeira versão pública.

### Lançador (`SotC.exe`)
- **Busca automática** ao abrir: encontra nos discos do PC o jogo (CUSA08809), os módulos de som
  do usuário num shadPS4 instalado (copiados para a pasta de dados do port) e saves do shadPS4
  (pergunta antes de importar). **Procurar no PC** repete a busca.
- **Biblioteca de jogos** como a do shadPS4: pastas de jogos, lista com ícone, título, ID e versão.
- **Troca de teclas:** clique na ação e aperte a tecla nova (gravado como `key.<entrada>=` no
  `sotc.ini`).
- **Ícone novo** (arte original). A janela e o atalho na área de trabalho usam o `icon0.png` do
  seu dump.
- **Envio de trabalho à GPU:** Automático (NVIDIA), Ligado em qualquer placa (AMD/Intel,
  experimental) ou Desligado.

### Desempenho
Demo da tela de título, modo 60 FPS, i9-13900K + RTX 2060 SUPER: média de 37–45 → **~67 FPS**,
trecho mais pesado ~17 → **29–34 FPS**.
- Comandos Vulkan gravados e enviados numa thread própria (`cp_record_thread` do Pink-shadPS4).
- Envio periódico de trabalho à GPU por tempo (a cada 0,5 ms), em vez de por número de comandos.
- Draws indiretos com argumentos na CPU viram draws diretos.
- Caches: descrição de imagens por T#, buscas de imagens, informações de binário de shader e
  ponteiro de memória por thread.
- Verificação de sincronia de buffers sem trava quando nada mudou; `RangeSet::Add` não reinsere
  intervalos já marcados.
- Falhas de escrita: a página que falhou e as seguintes, sem dados da GPU, são liberadas juntas
  (~50 mil → ~4 mil falhas por segundo).
- Readbacks:
  - faixas lidas recentemente são baixadas juntas;
  - leituras "limpas" nas tabelas de recursos dos shaders, com o bitmap acompanhando a proteção
    real das páginas;
  - o preenchimento de tabelas de descritores (compute `0x50784801`) é feito na CPU;
  - leituras antecipadas.
- Do Pink-shadPS4: cvars `doIndexBufferCulling=0 doSunShadowIndexBufferCulling=0` e a proteção
  do heap BPE contra escritas da GPU.
- Opcionais, para teste: readback assíncrono (`SOTC_RB_ASYNC=1`) e marcador de espera
  (`SOTC_WAIT_MARKER=2`).

### Correções
- Travamento da fila da GPU com a gravação em thread própria: a apresentação espera o quadro
  chegar à fila.
- Morte silenciosa por proteção de página na pilha de uma fibra.
- Tela preta no boot; crash no modo PS4 Pro (`alt_tile` nos buffers de vídeo).

## Antes (desenvolvimento, 07–08/10/2026)
- Boot do jogo no carregador do bbport (imports por NID, fibras, SSE4a, imagem abaixo de 2 GiB).
- Núcleo de vídeo do fork shadPS4 SotC; som com os módulos do usuário.
- Modos 60 FPS e 16x AF como patches do carregador; lançador Tkinter congelado (`SotC.exe`).
- Teclado e controle juntos, câmera no mouse, saída 720p–4K, modo PS4 Pro, efeitos do motor.
