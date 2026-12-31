# Resident Evil: Dead Aim PC Port

**[English](#english) · [Português](#português) · [Version 1.3.6](https://github.com/haaisexyz/dead-aim-pc-port-public/releases/tag/v1.3.6)**

> **✅ VERSION 1.3.6 — SHOULDER CAMERA HOTFIX**
>
> The game is playable from start to finish and has been tested by several players. Bugs can still happen: please report them in [Issues](https://github.com/haaisexyz/dead-aim-pc-port-public/issues).
>
> **✅ VERSÃO 1.3.6 — HOTFIX DA CÂMERA DE OMBRO**
>
> O jogo é jogável do começo ao fim e foi testado por vários jogadores. Ainda podem aparecer bugs: relate em [Issues](https://github.com/haaisexyz/dead-aim-pc-port-public/issues).

### Official video / Vídeo oficial

[![Resident Evil: Dead Aim — native PC port (official video)](https://img.youtube.com/vi/WnAQ0ga6G9c/maxresdefault.jpg)](https://www.youtube.com/watch?v=WnAQ0ga6G9c)

▶ https://www.youtube.com/watch?v=WnAQ0ga6G9c

## English

Fan-made native Windows port of Resident Evil: Dead Aim (PS2). Requires your own original disc image. No game data included.

### Installing version 1.3.6

1. Download [**DeadAimPort-1.3.6.zip**](https://github.com/haaisexyz/dead-aim-pc-port-public/releases/download/v1.3.6/DeadAimPort-1.3.6.zip) and extract it into a new, empty folder.
2. Open **Resident Evil Dead Aim.exe** in the extracted folder.
3. Select **Select your ISO** or drop your own USA disc image (**SLUS-20669**) onto the window. If **Prepare the game** appears, select it to start setup.
4. Wait for setup to finish, then select **Board**. In game, press **F1** to open settings.

When you select **Prepare the game**, the launcher downloads any missing build tools from official sources (about 290 MB on first setup), verifies them with SHA-256, and builds the game locally from your ISO. Downloads require internet access. The game still reads the ISO after setup. Build tools are stored in `%LOCALAPPDATA%\DeadAimPort\tools`.

**Windows SmartScreen warning (normal):** the first time you open **Resident Evil Dead Aim.exe**, Windows will show **"Windows protected your PC"**. This is expected: the launcher is not signed with a paid code-signing certificate and is a new download, so Windows does not recognise it yet. It is not a virus detection. Click **More info → Run anyway**. Or, before extracting, right-click the ZIP → **Properties** → tick **Unblock** → **OK**. Only do this with the ZIP from this repository's releases, and compare its SHA-256 with the one in the release notes.

If Microsoft Defender flags a file, keep protection enabled and leave the file quarantined. Report the filename and detection name from **Windows Security → Virus & threat protection → Protection history**.

If you are upgrading, copy `saves\` and, to keep your settings, `config\rda.ini` into the new folder. Use **Change ISO** if the image has moved.

### Optional No-Interlacing patch

The **No-Interlacing** patch comes from the PCSX2 community. The original file is maintained in the [PCSX2 patch collection](https://github.com/PCSX2/pcsx2_patches/blob/main/patches/SLUS-20669_FBB5290C.pnach). Its history records that [stenzek](https://github.com/PCSX2/pcsx2_patches/commit/0e479ab0cd69dd1cbe19acd61b120b8b33eb952e) added it to the collection.

Download the original file with the **Raw** button, save it as **SLUS-20669_FBB5290C.pnach** under **mods**, and restart the game. The port applies the **No-Interlacing** section from the local file. To disable it, remove the file from **mods** and restart. The patch file is available separately.

### Requirements

- 64-bit Windows 10 or 11 and a GPU with OpenGL 3.3 or newer.
- An ISO made from your own original USA disc (**SLUS-20669**).
- About 2 GB of free disk space for the tools and build, in addition to your ISO.

### What's new in version 1.3.6

- **Shoulder camera (#29).** Fixed the view flickering between the shoulder camera and the original camera when a frame ran late, common in heavier spots or on slower PCs. The same fault could cancel a reload halfway.

### What's new in version 1.3.5

- **Morpheus (#20).** The renderer groups more body and reflection draws while preserving their order where faces overlap. The local chase test averaged 60 FPS at 4× internal resolution with dynamic resolution off. Results depend on hardware.
- **Shoulder camera (#27).** Smoothed the return to normal distance after walls or furniture push the camera forward. Improved mouse capture near window borders.
- **Advanced settings (#28).** Devices without a directional hat no longer send a phantom Up input. Controller selection now favors gamepads over keyboard receivers.
- **Fong Ling and frame pacing.** Improved render target selection during rifle bursts and moved video buffer swaps to native code.
- **Experimental graphics options.** F1 now offers NVIDIA DLSS Super Resolution on RTX with Direct3D 12 and a shoulder camera that can draw up to 120 views per second while turning. Restart after changing either option. The camera disables VSync and limits manual internal scale to 2×. Game logic stays at 60 Hz.

### What's new in version 1.3.4

- **Movie playback (#25).** Fixed a timing issue that could drop movies to 15 FPS. The player now uses the current display field when a frame is ready on time. Faster MPEG-2 decoding reduces CPU work. The opening movie runs at its original rate of about 30 FPS.
- **Captions.** With Movie Caption enabled, Zoom fits the picture and caption area inside the window. Turning captions off restores the selected zoom.
- **HD movie packs.** If a replacement clip ends early or a frame cannot be read, playback returns to the original video instead of holding the last HD frame.

### What's new in version 1.3.3

- **Windows installation (#23).** Fixed the build failure at 93% for Windows profiles with parentheses, such as Alexyz(aes).
- **Movement and stairs (#24).** Hold W through doors and stair transitions to keep moving when control returns. The shoulder camera stops steering the character during scripted sequences.
- **Aiming (#24).** Pressing aim again while drawing the weapon cancels a pending request to lower it. Moving while holding aim no longer triggers the same holster command.

### What's new in version 1.3.2

- Fixed redundant rendering work during the Morpheus chase in the cargo room ([#20](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/20)).

### What's new in version 1.3.1

Players on version 1.3.0 get this version from the launcher's **UPDATE NOW** button.

- **Smoother room entry.** The game no longer waits an extra frame after each finished frame, and common room textures are prepared during the logos.
- **Faster GPU frame copies** on graphics cards with OpenGL 4.3 or newer. If you see image problems, `RDA_LEGACY_BLIT=1` restores the old method.
- **Steadier dynamic resolution.** It counts only frames the game actually lost and reacts faster to room changes.
- **Inventory mouse fixes.** The highlight follows the pointer, MAIN MENU stays selected while it opens and hovering no longer overrides a pending click.

### What's new in version 1.3

Players on version 1.2 get this version from the launcher's **UPDATE NOW** button.

- **Redesigned modern menus.** New title screen, options, inventory and in-game menus with mouse support, grouped settings and a consistent look.
- **Key and mouse rebinding.** A new KEYBINDS screen lets you assign keyboard keys and mouse buttons to movement, combat and interaction actions, clear them or restore the defaults. Changes are saved automatically.
- **Title confirm sound.** Starting from the title now fires an original, synthesized pistol shot (`tools/tiro_titulo.py`). It contains no game data.
- Achievements, campaign statistics and the developer diagnostics were extended.

### What's new in version 1.2

- **38 local achievements.** Open Achievements from the title screen or F1 to filter goals, check progress and see unlock dates and lifetime stats. Notifications queue during play. Cheats and developer mode disable new unlocks for the session.
- **Campaign tracking.** Each save slot keeps its own challenge history. Enable the campaign timer in F1 → Achievements to show elapsed time at the bottom left. The port keeps four rotating memory card backups.
- **Menus and controls.** Fixed pointer alignment, title and difficulty selection, rapid clicks and stale clicks after moving or resizing the window. Adjust horizontal and vertical mouse sensitivity separately, invert horizontal movement or tune the XInput deadzone.
- **HUD and audio.** Change modern HUD size and opacity, mute audio in the background and reset audio, input or HUD settings independently.
- **ReShade shortcut.** After preparing the game, select ReShade in the launcher and choose the installer from [reshade.me](https://reshade.me/). The launcher selects the game executable and DXGI. ReShade is optional and downloaded separately.
- **Performance and diagnostics.** F1 → Achievements now offers a graph of the last 96 frame intervals, highlighting those over 33.33 ms. Small textures reuse decoding memory. Added developer diagnostics and fixed incremental builds that could retain outdated menus.

**Testing limits.** Some campaign challenges still need full playthrough testing. Local measurements averaged about 60 FPS, with longer delays in the slowest frames than the baseline. No overall FPS gain was confirmed.

### What's new in version 1.1

**Light guns and crosshairs** ([#18](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/18))

- With `lightgun=1` in `config/rda.ini`, open **Options → Aim Adjustment** from the title screen or **F1 → Gameplay → Light Gun → Calibrate**. Shoot the upper-left target, then the lower-right one. The port saves the offset and scale for each axis. Press Esc or right-click to cancel. **Reset** removes the correction.
- Choose **Green**, **Original** (the game's own sight) or **Off** independently of the mouse crosshair. This calibration is for devices that move the Windows pointer. Tested with simulated input. Physical Gun4IR accuracy still needs confirmation.

**Costumes**

- Open **Options → Costumes** at the title screen or **F1 → Costumes**. Choose **Bloodied** for Bruce and **Zombie** for Fongling independently, or keep either character's original look. The choices are saved and apply during gameplay. Pre-rendered movies keep the original outfits.

**Movies, graphics and diagnostics**

- Improved the readability of English movie captions and corrected cue timing. Tests checked 116 timing entries across 21 movies.
- Fixed mirrored edges during gameplay while keeping the center pixel-aligned. Menus and movies keep the full image.
- Improved texture cache reuse when identical data is uploaded again. HD texture replacements now respect alternate costumes.
- **F9** now appends frame-time and audio underrun measurements to `logs/f9.log` so they survive restarts.

### What's new in version 1.0

The port leaves alpha. Players on Alpha 1.1.0 or newer get it from the launcher's **UPDATE NOW** button.

- **High refresh rate monitors (144, 165, 240 Hz).** **F1 → Display → VSync** now offers **Off**, **Standard** and **Match monitor (Auto)**. Match monitor presents an image on every refresh of your monitor and repeats the newest game frame in between; the game logic stays at 60. Needs the Direct3D 12 output.
- **Smoother shoulder-camera animations.** Turns ease in and out, feet stay planted instead of sliding, the torso sways and leans into turns while the head stays steady, walking into a wall slows the walk cycle, Fongling's rifle walk follows her real speed, and drawing a weapon moves the hands in an arc through the chest.
- **Fewer FPS drops.** Faster texture lookups, fewer hitches when entering a room for the first time, and dynamic resolution that reacts to bursts of heavy frames within a quarter of a second.
- **"Apply performance preset"** button in **F1 → Graphics** for weaker PCs.
- **1920×1080 movie replacements** in `mods\movies` are placed correctly (`tools\filmes_hd.py --full-hd` creates them).
- The launcher shows version 1.0.0 and never offers to go back to an alpha release.

### What's new in Alpha 1.4.4

- **Movies no longer end on their own after a hitch.** Even after 1.4.3, some movies stopped after about a second with nothing pressed. The real cause was the movie's sound: if the game paused for a moment, the sound and the picture waited for each other and the movie gave up. Now the sound skips ahead after 40 ms, and the movie keeps going. Reported in [#13](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/13).
- **Dynamic resolution for weaker graphics cards.** When the graphics card can't keep up, the game itself used to slow down. Now the port lowers the internal resolution one step at a time and raises it again when the load drops. The scale chosen in **F1** is the ceiling. Turn it off with **F1 → Graphics → Dynamic resolution** or `resolucao_dinamica=0` in `rda.ini`. Reported in [#17](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/17).
- **Faster texture uploads** in busy rooms (about a third less time for the GS work each frame).
- **Full-screen movies and 16:9 menus.** New option **F1 → Display → Movies** (`filmes_tela_cheia=` 0 original, 1 fill the screen, 2 zoom); subtitles keep their bar. In 16:9, inventory icons and menu text are no longer stretched. Requested in [#16](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/16).
- **Sharper movies.** The movie picture is enlarged with a smooth filter plus edge sharpening (strength with `RDA_FILME_NITIDEZ`, 0 to 1).
- **The launcher no longer updates over a development folder** (a folder with `.git`), which could overwrite work in progress. Players' folders are not affected.

### What's new in Alpha 1.4.3

- **Fewer FPS drops in busy rooms and fights.** The work that draws the 3D models (the PS2's VU1 unit) takes about half the time it did. In the heaviest room tested, that thread went from 81% to 40% busy, and the frames that took two screen refreshes went from 13–44 per 10 seconds to none. The image is the same: every room of stages 1–4 was checked against the old code, bit for bit.
- **Movies no longer skip on their own.** The game ends a movie about a second in if any button counts as held down. A controller trigger or button that reports a press at rest, or a stuck key, skipped every movie. Now a button that is already down does not count. To skip a movie, press twice: the first press shows **PRESS AGAIN TO SKIP** in the bottom-right corner, and a second press within 3 seconds skips it. Reported in [#13](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/13).
- **Light gun mode (`lightgun=1`): the Windows cursor is hidden and the crosshair shows.** The cursor stayed visible and blinked over the game, and the game draws no sight of its own in GunCon mode. Now the cursor hides while the game window is in front, and the port draws the crosshair where the gun points, with the style, color and size from **F1**. **Original** draws a cross, and **Off** leaves the screen clean for guns with their own sight. Reported in [#14](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/14).

### What's new in Alpha 1.4.2

The game is fully playable from start to finish and has been tested by more than one person. **Some bugs remain**, and fixes keep coming.

- **Mouse turns the pages of documents picked up from the floor** (modern mode). Clicks used to aim or fire there, so the pages never turned. Left click, the wheel and right click now work as in the inventory's FILE reader. Reported in [#12](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/12).
- **Keyboard works on the game's own screens in Classic mode (PS2).** E, Space and Enter did nothing on GET ITEM (YES / NO), the document reader and the floor map. Now they confirm, **A/D** or the arrow keys choose, and **Esc** backs out. Reported in [#12](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/12).
- **GET ITEM keeps the new look until it closes** (modern mode). After taking a weapon, key, key item or ammo, the old wooden screen flashed while the screen closed or the item's model loaded.
- **The typewriter's save screen keeps the new look when it opens and closes.** The old "Save Games / Now checking memory card" screen showed for a few frames at both ends.

### What's new in Alpha 1.4.1

- **Keyboard works again on the item pickup screen.** Since 1.4.0, E, Space and Enter did nothing on the GET ITEM screen (for example the map in the first room). Now E, Space and Enter confirm, **A/D** or the arrow keys switch between YES and NO, and **Esc** backs out.
- **Keyboard skips movies and cutscenes again** (E, Space or Enter), as before 1.4.0.
- **Fixed the installation stopping at 6% on Windows set to another language** (Russian, Greek, Chinese and others): the build failed at "Translating the game code to C" with `UnicodeEncodeError`.
- Players on 1.1.0 or newer get this update from the launcher's **UPDATE NOW** button.

### What's new in Alpha 1.4.0

- **New F1 menu.** Drag it anywhere, change its size and text size, and pick a different shortcut in the Interface tab. The game shows a brief reminder at startup.
- **Options on the title screen.** Open **Options → Keybinds** to remap keyboard controls. The cursor stays visible when you leave Keybinds. **Mouse1** fires and **Mouse2** aims by default.
- **New Windows icon.** The infected eye appears on the game and launcher.

### What's new in Alpha 1.3.3

- **AMD Radeon: fixed "Could not initialize Direct3D output".** On AMD graphics the game could stop at start-up with this message, mostly with **Borderless fullscreen** on. The game's OpenGL renderer now works on a hidden window of its own, so the AMD driver no longer takes over the game window, and if Direct3D is still refused the game retries on a separate window before giving up.
- **AMD Radeon: Direct3D 11 output.** Players reported the Direct3D 12 output closing the game on AMD cards, so on AMD the game now uses Direct3D 11 (same image and features). Other cards are unchanged.
- **Clearer log when Direct3D fails:** `logs\rda_jogo.log` now names the exact step and error code.
- Players on 1.1.0 or newer get this update from the launcher's **UPDATE NOW** button.

### What's new in Alpha 1.3.2

- **Raw 1:1 mouse in the original (PS2) camera.** Every mouse movement now turns Bruce by the same angle in the very next frame, with no acceleration and no steps (before, it felt like an emulated right stick). While aiming, the crosshair still moves freely; past the screen edge the rest of the movement turns the view by the same amount. **F1 → Controls → Raw mouse (1:1)**, on by default. The shoulder camera was already 1:1.
- **The laser sight now turns off in the shoulder camera** (the **Laser sight** option was ignored there).
- Players on 1.1.0 or newer get this update from the launcher's **UPDATE NOW** button.

### What's new in Alpha 1.3.1

- **The build no longer fails at "Linking" when your Windows user name has a space** (for example `C:\Users\First Last`): the log ended with `ld.exe: cannot find C:/Users/First`. No new download is needed: after updating, the launcher builds the game again.
- Players on 1.1.0 or newer get this update from the launcher's **UPDATE NOW** button.

### What's new in Alpha 1.3.0

- **Installation no longer seems to freeze at 93%.** At "Compiling (57 of 58)" the launcher was building one huge last file (the translated vector-unit code), which alone took several minutes and over 2 GB of memory, with nothing moving on screen. It is now split into parts that compile in parallel, and the number of compilers running at once follows your free memory. A clean build now takes about a minute and a half on a fast PC.
- **New Classic mode (PS2)**: tick **Classic mode (PS2)** in the launcher, or turn it on in **F1 → Gameplay**, to play the game as it was on the PS2: its own menus, HUD, crosshair, fixed cameras and aiming, with no modern post-processing. Your modern settings are kept and come back when you turn it off.
- **Controller fixes:** with the original camera the **right stick now moves the crosshair** across the screen, like the mouse (before, pushing it sideways turned Bruce); held against the edge it turns him. **DualShock 4, DualSense and other DirectInput controllers** now work on their own, without Steam Input.
- Players on 1.1.0 or newer get this update from the launcher's **UPDATE NOW** button.

### What's new in Alpha 1.2.0

- **The end of the game no longer crashes.** The game used to close right after the ending credits. The ending movie, the credits, RESULTS, the clear-data save and the return to the title screen now all work.
- **Saving finishes on the port's screen:** **SAVING...** while the card is written, then **SAVE COMPLETE**; X, Enter, back or a left click continue (before, the game's misaligned art showed and only START left the screen). The same at every save point.
- **Fongling's shoulder-camera animations for all 8 weapons**: aim pose, two-handed grip, laser from the muzzle, shots and recoil, reloads and walking while aiming now fit her skeleton.
- **New GET ITEM screen** when picking items up: the port's frame instead of the wooden art, **LIMIT n / 6** for ammo boxes, and mouse support for YES / NO.
- **Sound options** (since 1.1.0): in-game music, with separate **Music** and **Sound effects** volumes in **F1 → Audio** and in the game's OPTION screen.
- Players on 1.1.0 get this update from the launcher's **UPDATE NOW** button.

### What's new in Alpha 1.1.0 (MAJOR UPDATE)

- **Shoulder-camera weapon animations redone:** the shotgun and the Magnum have new aim, shot and reload animations (the shotgun is loaded shell by shell and pumped after every shot). The Magnum is no longer mistaken for the grenade launcher. The shotgun, grenade launcher and assault rifle line up with the crosshair (the laser starts at the muzzle) and each has its own recoil.
- **The assault rifle reloads with R** even with rounds left in the magazine.
- **New save screen** at save points: centred, in the same style as LOAD GAME, with mouse support.
- **S on stairs** no longer leaves Bruce stuck or spinning.
- **The in-game music plays**, with separate Music and Effects volumes in **F1 → Audio** and in the game's OPTION screen.
- **Analog sticks** move Bruce relative to the camera and turn the view in shoulder mode.
- **Developer mode** (off by default, `dev_cheats=1` in `config/rda.ini`): weapons, ammo, items, teleport, untouchable, frozen enemies and more from an F1 tab.
- Long guns stay visible while reloading. Experimental GunCon 2 over USB (off by default).
- **One-click updates in the launcher:** when a newer version is released, a banner appears under the boarding pass with an **UPDATE NOW** button. The launcher downloads it, checks its SHA-256, installs it (your settings, saves and ISO are never touched; a failed update puts everything back) and restarts to rebuild the game.

### Highlights

- Optional over-the-shoulder camera with mouse look, camera-relative **WASD**, side-stepping while aiming, and adjustable field of view.
- **R** requests a reload in shoulder mode. The combat HUD shows when reloading is in progress.
- Mouse support in menus and the **Tab** inventory, settings via **F1**, and a confirmation dialog when selecting **Restart** during play.
- Borderless 16:9 display, Direct3D 12 or Direct3D 11 presentation, FSR 1.0, and NVIDIA Image Scaling.
- Local preparation of vector-unit programs during the first build.

GunCon 2 support is experimental: set `lightgun=1` in `config/rda.ini` for devices that move the Windows pointer (left click is the trigger, right click A, middle click B, side button C). With **VSync → Match monitor**, the image is presented at your monitor's refresh rate while the game runs at 60. If preparation fails, check `.build\build.log`. For in-game issues, check `logs\rda_jogo.log`.

### Source and credits

The ZIP includes the launcher, port source code, and documentation. The ISO, PS2 executable, models, textures, audio, video, and code generated from the disc stay on your computer. To build the launcher from source, run `launcher\build.cmd` from the project root.

Fan project by **haaisexyz**. It is unaffiliated with Capcom or Sony. Trademarks identify the compatible game. The project's own code is under the [MIT license](LICENSE). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for third-party licenses. Rights holders can contact the maintainer through the [maintainer's profile](https://github.com/haaisexyz).

---

## Português

Port nativo de fãs para Windows de *Resident Evil: Dead Aim* (PS2). Requer uma imagem ISO feita do seu próprio disco original da edição americana (**SLUS-20669**).

### Instalação da versão 1.3.6

1. Baixe [**DeadAimPort-1.3.6.zip**](https://github.com/haaisexyz/dead-aim-pc-port-public/releases/download/v1.3.6/DeadAimPort-1.3.6.zip) e extraia o pacote em uma pasta nova e vazia.
2. Abra **Resident Evil Dead Aim.exe** na pasta extraída.
3. Clique em **Select your ISO** ou arraste a sua ISO para a janela. Se aparecer **Prepare the game**, clique para iniciar a preparação.
4. Aguarde a preparação e clique em **Board**. Durante o jogo, pressione **F1** para abrir as configurações.

Ao clicar em **Prepare the game**, o launcher baixa as ferramentas que faltam de fontes oficiais (cerca de 290 MB na primeira preparação), verifica os arquivos por SHA-256 e compila o jogo localmente a partir da sua ISO. O download precisa de internet. O jogo continua usando a ISO depois da instalação. As ferramentas ficam em `%LOCALAPPDATA%\DeadAimPort\tools`.

**Aviso do Windows SmartScreen (normal):** na primeira vez que você abrir o **Resident Evil Dead Aim.exe**, o Windows vai mostrar **"O Windows protegeu o computador"**. Isso é esperado: o launcher não tem um certificado pago de assinatura de código e é um download novo, então o Windows ainda não o reconhece. Não é uma detecção de vírus. Clique em **Mais informações → Executar assim mesmo**. Ou, antes de extrair, clique com o botão direito no ZIP → **Propriedades** → marque **Desbloquear** → **OK**. Faça isso só com o ZIP das releases deste repositório e confira o SHA-256 dele com o das notas da release.

Se o Microsoft Defender sinalizar um arquivo, mantenha a proteção ativa e o arquivo em quarentena. Informe o nome do arquivo e o nome da detecção em **Segurança do Windows → Proteção contra vírus e ameaças → Histórico de proteção**.

Se você já jogava uma versão anterior, copie `saves\` e, se quiser preservar as configurações, `config\rda.ini` para a pasta nova. Use **Change ISO** se o caminho da imagem tiver mudado.

### Patch No-Interlacing (opcional)

O patch **No-Interlacing** vem da comunidade do PCSX2. O arquivo original é mantido na [coleção de patches do PCSX2](https://github.com/PCSX2/pcsx2_patches/blob/main/patches/SLUS-20669_FBB5290C.pnach). O histórico registra a inclusão na coleção por [stenzek](https://github.com/PCSX2/pcsx2_patches/commit/0e479ab0cd69dd1cbe19acd61b120b8b33eb952e).

Baixe o arquivo original pelo botão **Raw**, salve-o como **SLUS-20669_FBB5290C.pnach** na pasta **mods** e reinicie o jogo. O port aplica a seção **No-Interlacing** do arquivo local. Para desativar, remova o arquivo da pasta **mods** e reinicie. O arquivo do patch é obtido separadamente.

### Requisitos

- Windows 10 ou 11 de 64 bits e GPU com OpenGL 3.3 ou superior.
- ISO do seu disco original americano (**SLUS-20669**).
- Cerca de 2 GB de espaço livre para as ferramentas e a compilação, além do espaço ocupado pela sua ISO.

### Novidades da versão 1.3.6

- **Câmera de ombro (#29).** Corrigida a imagem que alternava entre a câmera de ombro e a original quando um quadro atrasava, comum em pontos pesados ou em PCs mais lentos. A mesma falha podia cancelar a recarga no meio.

### Novidades da versão 1.3.5

- **Morpheus (#20).** O renderizador agrupa mais desenhos do corpo e dos reflexos e preserva a ordem nas áreas de sobreposição. A perseguição teve média de 60 FPS no teste local em 4× com resolução dinâmica desligada. O resultado depende do hardware.
- **Câmera de ombro (#27).** A câmera volta suavemente à distância normal depois de se aproximar de paredes ou móveis. Melhoramos a captura do mouse nas bordas da janela.
- **Configurações avançadas (#28).** Dispositivos sem direcional não enviam mais o comando para cima em repouso. O jogo prioriza controles em vez de receptores de teclado.
- **Fong Ling e estabilidade dos quadros.** Melhoramos a seleção de superfícies de renderização durante rajadas de metralhadora e passamos a troca de buffers de vídeo para código nativo.
- **Opções gráficas experimentais.** O F1 oferece NVIDIA DLSS Super Resolution em placas RTX com Direct3D 12 e câmera de ombro de até 120 Hz durante giros. Reinicie o jogo após alterar essas opções. A câmera desliga o VSync e limita a escala manual a 2×. A lógica permanece em 60 Hz.

### Novidades da versão 1.3.4

- **Reprodução dos vídeos (#25).** Corrigida uma espera que podia reduzir os vídeos a 15 FPS. O player aproveita o ciclo de tela atual quando a imagem fica pronta a tempo. A decodificação MPEG-2 exige menos da CPU. A abertura roda na taxa original de aproximadamente 30 FPS.
- **Legendas.** Com Movie Caption ativado, o modo Zoom mantém a imagem e a faixa de legendas dentro da janela. Desativar as legendas restaura o zoom escolhido.
- **Pacotes de vídeos HD.** Se um vídeo HD terminar antes da hora ou um quadro não puder ser lido, o jogo volta ao vídeo original em vez de congelar na última imagem HD.

### Novidades da versão 1.3.3

- **Instalação no Windows (#23).** Corrigida a falha aos 93% em perfis com parênteses no nome, como Alexyz(aes).
- **Movimento e escadas (#24).** Mantenha W pressionado ao passar por portas e escadas para continuar andando quando o controle voltar. A câmera de ombro deixa de girar o personagem durante sequências automáticas.
- **Mira (#24).** Voltar a mirar enquanto o personagem saca a arma cancela a ordem pendente de guardá-la. O movimento com a mira pressionada também deixa de acionar essa ordem.

### Novidades da versão 1.3.1

Quem está na versão 1.3.0 recebe esta versão pelo botão **UPDATE NOW** do launcher.

- **Entrada de sala mais suave.** O jogo não espera mais um quadro extra depois de cada quadro pronto, e as texturas mais comuns das salas são preparadas durante os logos.
- **Cópias de imagem mais rápidas** em placas com OpenGL 4.3 ou mais novo. Se aparecer algum problema de imagem, `RDA_LEGACY_BLIT=1` volta ao método antigo.
- **Resolução dinâmica mais estável.** Conta só os quadros que o jogo realmente perdeu e reage mais rápido à troca de sala.
- **Mouse no inventário.** O destaque segue o ponteiro, MAIN MENU continua selecionado enquanto abre e passar o mouse não atropela mais um clique pendente.

### Novidades da versão 1.3

Quem está na versão 1.2 recebe esta versão pelo botão **UPDATE NOW** do launcher.

- **Menus modernos redesenhados.** Nova tela de título, opções, inventário e menus do jogo com mouse, ajustes agrupados e visual unificado.
- **Teclas e botões do mouse configuráveis.** A nova tela KEYBINDS permite trocar as teclas e os botões do mouse de movimento, combate e interação, limpar ou restaurar o padrão. Tudo é salvo automaticamente.
- **Som de confirmação no título.** Começar pelo título agora dispara um tiro de pistola original, sintetizado (`tools/tiro_titulo.py`). Não contém dados do jogo.
- Conquistas, estatísticas da campanha e diagnósticos do modo dev foram ampliados.

### Novidades da versão 1.2

- **38 conquistas locais.** Abra Achievements no menu principal ou pelo F1 para filtrar objetivos, acompanhar o progresso e consultar datas e estatísticas gerais. As notificações aparecem em sequência. Cheats e modo de desenvolvimento bloqueiam novos desbloqueios na sessão.
- **Campanha.** Cada slot mantém seu próprio histórico de desafios. Ative o cronômetro em F1 → Achievements para acompanhar o tempo no canto inferior esquerdo. O port mantém quatro backups rotativos do cartão de memória.
- **Menus e controles.** Corrigimos o alinhamento do ponteiro, a seleção no título e na dificuldade, os cliques rápidos e os cliques pendentes após mover ou redimensionar a janela. Agora você pode ajustar a sensibilidade do mouse por eixo, inverter o movimento horizontal e configurar a zona morta do XInput.
- **HUD e áudio.** Ajuste o tamanho e a opacidade do HUD moderno, silencie o jogo em segundo plano e restaure os padrões de áudio, controles ou HUD separadamente.
- **Atalho do ReShade.** Depois de preparar o jogo, selecione ReShade no launcher e escolha o instalador obtido em [reshade.me](https://reshade.me/). O launcher seleciona o executável do jogo e o DXGI. O ReShade é opcional e baixado à parte.
- **Desempenho e diagnóstico.** Em F1 → Achievements, o gráfico mostra os últimos 96 intervalos entre quadros e destaca os que passam de 33,33 ms. A decodificação de texturas pequenas reaproveita memória. Ampliamos o diagnóstico para desenvolvedores e corrigimos a recompilação que podia manter menus desatualizados.

**Limites dos testes.** Alguns desafios ainda precisam de validação em uma campanha completa. A média local ficou perto de 60 FPS, com atrasos maiores nos quadros mais lentos em relação à referência. Os testes não confirmaram ganho geral de FPS.

### Novidades da versão 1.1

**Light guns e miras** ([#18](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/18))

- Com `lightgun=1` em `config/rda.ini`, abra **Options → Aim Adjustment** no menu principal ou **F1 → Gameplay → Light Gun → Calibrate**. Acerte o alvo superior esquerdo e depois o inferior direito. O port salva o deslocamento e a escala de cada eixo. Esc ou clique direito cancela. **Reset** remove a correção.
- Escolha **Green** (verde), **Original** (a mira do próprio jogo) ou **Off** (sem mira), sem mudar a configuração do mouse. A calibração é para dispositivos que movem o cursor do Windows. Os testes usaram entradas simuladas. A precisão com uma Gun4IR física ainda precisa de confirmação.

**Roupas**

- Abra **Options → Costumes** no menu principal ou **F1 → Costumes**. Escolha **Bloodied** para Bruce e **Zombie** para Fongling de forma independente ou mantenha o visual original de cada personagem. As escolhas ficam salvas e valem durante a partida. Os filmes pré-renderizados mantêm as roupas originais.

**Filmes, gráficos e diagnóstico**

- Melhoramos a legibilidade das legendas em inglês e corrigimos a sincronização das falas. Os testes verificaram 116 entradas de temporização em 21 filmes.
- Corrigimos o espelhamento das bordas durante a partida e preservamos o alinhamento dos pixels no centro. Menus e filmes mantêm a imagem inteira.
- O cache de texturas reaproveita dados idênticos enviados de novo. Os pacotes HD agora respeitam as roupas alternativas.
- **F9** agora registra o tempo dos quadros e as interrupções na fila de áudio em `logs/f9.log`. O histórico permanece depois de reiniciar o jogo.

### Novidades da versão 1.0

O port sai do alpha. Quem está na Alpha 1.1.0 ou mais nova recebe pelo botão **UPDATE NOW** do launcher.

- **Monitores de alta taxa de atualização (144, 165, 240 Hz).** **F1 → Display → VSync** agora oferece **Off**, **Standard** e **Match monitor (Auto)**. Match monitor mostra uma imagem a cada atualização do monitor e repete o quadro mais novo do jogo entre elas; a lógica continua a 60. Precisa da saída Direct3D 12.
- **Animações mais suaves na câmera de ombro.** As viradas aceleram e desaceleram, os pés ficam plantados em vez de deslizar, o tronco balança e se inclina nas curvas com a cabeça estável, andar contra a parede desacelera a caminhada, a caminhada da Fongling com o rifle segue a velocidade real dela, e sacar a arma leva as mãos num arco pela frente do peito.
- **Menos quedas de FPS.** Busca de texturas mais rápida, menos travadas ao entrar numa sala pela primeira vez e resolução dinâmica que reage a rajadas de quadros pesados em um quarto de segundo.
- Botão **"Apply performance preset"** em **F1 → Graphics** para PCs mais fracos.
- **Filmes de substituição em 1920×1080** em `mods\movies` ficam na posição certa (o `tools\filmes_hd.py --full-hd` gera esses filmes).
- O launcher mostra a versão 1.0.0 e nunca oferece voltar para uma versão alpha.

### Novidades da Alpha 1.4.4

- **Os filmes não acabam mais sozinhos depois de uma travadinha.** Mesmo na 1.4.3, alguns filmes paravam depois de cerca de um segundo sem nada apertado. A causa real era o som do filme: se o jogo parava por um instante, o som e a imagem ficavam esperando um pelo outro e o filme desistia. Agora o som avança depois de 40 ms e o filme continua. Relatado no [#13](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/13).
- **Resolução dinâmica para placas de vídeo mais fracas.** Quando a placa não dava conta, o próprio jogo ficava lento. Agora o port baixa a resolução interna um degrau por vez e volta a subir quando a carga diminui. A escala escolhida no **F1** é o teto. Para desligar: **F1 → Gráficos → Resolução dinâmica** ou `resolucao_dinamica=0` no `rda.ini`. Relatado no [#17](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/17).
- **Envio de texturas mais rápido** em salas cheias (cerca de um terço a menos de tempo no trabalho do GS a cada quadro).
- **Filmes em tela cheia e menus em 16:9.** Nova opção **F1 → Tela → Filmes** (`filmes_tela_cheia=` 0 original, 1 preencher a tela, 2 zoom); as legendas mantêm a faixa delas. Em 16:9, ícones do inventário e textos dos menus não ficam mais esticados. Pedido no [#16](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/16).
- **Filmes mais nítidos.** A imagem dos filmes é ampliada com filtro suave e realce de bordas (força com `RDA_FILME_NITIDEZ`, de 0 a 1).
- **O launcher não atualiza mais por cima de uma pasta de desenvolvimento** (pasta com `.git`), o que podia apagar trabalho em andamento. Pastas de jogadores não são afetadas.

### Novidades da Alpha 1.4.3

- **Menos quedas de FPS em salas cheias e lutas.** O trabalho que desenha os modelos 3D (a unidade VU1 do PS2) leva cerca de metade do tempo de antes. Na sala mais pesada testada, essa thread caiu de 81% para 40% de ocupação, e os quadros que levavam duas atualizações da tela caíram de 13–44 a cada 10 segundos para nenhum. A imagem é a mesma: todas as salas dos estágios 1 a 4 foram comparadas com o código antigo, bit a bit.
- **Os filmes não pulam mais sozinhos.** O jogo encerra um filme cerca de um segundo depois de começar se algum botão contar como apertado. Um gatilho ou botão de controle que acusa aperto em repouso, ou uma tecla presa, pulava todos os filmes. Agora um botão que já estava apertado não conta. Para pular um filme, aperte duas vezes: o primeiro aperto mostra **PRESS AGAIN TO SKIP** no canto inferior direito, e um segundo aperto em até 3 segundos pula. Relatado no [#13](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/13).
- **Modo de light gun (`lightgun=1`): o cursor do Windows some e a mira aparece.** O cursor ficava visível e piscando sobre o jogo, e o próprio jogo não desenha mira no modo GunCon. Agora o cursor some enquanto a janela do jogo está na frente, e o port desenha a mira onde a arma aponta, com o estilo, a cor e o tamanho do **F1**. **Original** desenha uma cruz, e **Off** deixa a tela limpa para armas com mira própria. Relatado no [#14](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/14).

### Novidades da Alpha 1.4.2

O jogo já é inteiramente jogável do começo ao fim e foi testado por mais de uma pessoa. **Ainda há alguns bugs**, e as correções continuam.

- **O mouse vira as páginas dos documentos pegos do chão** (modo moderno). Ali os cliques miravam ou atiravam, e as páginas não viravam. Clique esquerdo, roda e clique direito agora funcionam como no leitor FILE do inventário. Relatado no [#12](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/12).
- **O teclado funciona nas telas do próprio jogo no modo Clássico (PS2).** E, Espaço e Enter não faziam nada no GET ITEM (YES / NO), no leitor de documentos e no mapa. Agora confirmam, **A/D** ou as setas escolhem, e **Esc** volta. Relatado no [#12](https://github.com/haaisexyz/dead-aim-pc-port-public/issues/12).
- **O GET ITEM mantém o visual novo até fechar** (modo moderno). Depois de pegar uma arma, chave, item-chave ou munição, a tela antiga de madeira aparecia enquanto a tela fechava ou o modelo do item carregava.
- **A tela de salvar da máquina de escrever mantém o visual novo ao abrir e ao fechar.** A tela antiga "Save Games / Now checking memory card" aparecia por alguns quadros nas duas pontas.

### Novidades da Alpha 1.4.1

- **O teclado voltou a funcionar na tela de pegar item.** Desde a 1.4.0, E, Espaço e Enter não faziam nada na tela GET ITEM (por exemplo, o mapa da primeira sala). Agora E, Espaço e Enter confirmam, **A/D** ou as setas trocam entre YES e NO, e **Esc** volta.
- **O teclado volta a pular filmes e cenas** (E, Espaço ou Enter), como antes da 1.4.0.
- **A instalação não para mais em 6% em Windows de outro idioma** (russo, grego, chinês e outros): o build falhava em "Translating the game code to C" com `UnicodeEncodeError`.
- Quem está na 1.1.0 ou mais nova recebe esta atualização pelo botão **UPDATE NOW** do launcher.

### Novidades da Alpha 1.4.0

- **Novo menu F1.** Arraste o painel, ajuste o tamanho da janela e da fonte ou escolha outro atalho na aba Interface. Um aviso rápido aparece na abertura.
- **Options na tela inicial.** Abra **Options → Keybinds** para remapear o teclado. O cursor continua visível ao sair de Keybinds. **Mouse1** atira e **Mouse2** mira por padrão.
- **Novo ícone no Windows.** O olho infectado aparece no jogo e no launcher.

### Novidades da Alpha 1.3.3

- **AMD Radeon: corrigido "Could not initialize Direct3D output".** Em placas AMD o jogo podia parar na abertura com essa mensagem, principalmente com **Tela cheia sem bordas** ligada. O renderizador OpenGL do jogo agora trabalha numa janela oculta só dele, então o driver da AMD não toma mais a janela do jogo, e se o Direct3D ainda for recusado o jogo tenta de novo numa janela separada antes de desistir.
- **AMD Radeon: saída Direct3D 11.** Jogadores relataram que a saída Direct3D 12 fechava o jogo em placas AMD, então na AMD o jogo agora usa Direct3D 11 (mesma imagem e recursos). As outras placas não mudam.
- **Log mais claro quando o Direct3D falha:** o `logs\rda_jogo.log` agora diz a etapa exata e o código de erro.
- Quem está na 1.1.0 ou mais nova recebe esta atualização pelo botão **UPDATE NOW** do launcher.

### Novidades da Alpha 1.3.2

- **Mouse 1:1 de verdade na câmera original (PS2).** Cada movimento do mouse agora vira o Bruce no mesmo ângulo já no quadro seguinte, sem aceleração nem degraus (antes parecia um analógico direito emulado). Mirando, a mira continua solta; passando da borda da tela, o resto do movimento gira a visão na mesma proporção. **F1 → Controls → Raw mouse (1:1)**, ligado por padrão. A câmera de ombro já era 1:1.
- **O laser da mira agora desliga na câmera de ombro** (a opção **Laser sight** era ignorada ali).
- Quem está na 1.1.0 ou mais nova recebe esta atualização pelo botão **UPDATE NOW** do launcher.

### Novidades da Alpha 1.3.1

- **O build não falha mais em "Linking" quando o seu nome de usuário do Windows tem espaço** (por exemplo `C:\Users\Nome Sobrenome`): o log terminava em `ld.exe: cannot find C:/Users/Nome`. Não precisa baixar nada de novo: depois de atualizar, o launcher monta o jogo de novo.
- Quem está na 1.1.0 ou mais nova recebe esta atualização pelo botão **UPDATE NOW** do launcher.

### Novidades da Alpha 1.3.0

- **A instalação não parece mais travar em 93%.** Em "Compiling (57 of 58)" o launcher compilava um último arquivo enorme (o código traduzido das unidades de vetor), que sozinho levava vários minutos e mais de 2 GB de memória, sem nada mexer na tela. Agora ele é dividido em partes que compilam em paralelo, e o número de compiladores ao mesmo tempo segue a memória livre. O build limpo leva cerca de um minuto e meio num PC rápido.
- **Novo Modo clássico (PS2)**: marque **Classic mode (PS2)** no launcher, ou ligue em **F1 → Gameplay**, para jogar como no PS2: menus, HUD, mira, câmeras fixas e mira originais do jogo, sem o pós-processamento moderno. Suas configurações modernas ficam guardadas e voltam ao desligar.
- **Controles corrigidos:** na câmera original o **analógico direito agora move a mira** pela tela, como o mouse (antes, para os lados ele girava o Bruce); encostado na borda, gira o Bruce. **DualShock 4, DualSense e outros controles DirectInput** funcionam sozinhos, sem o Steam Input.
- Quem está na 1.1.0 ou mais nova recebe esta atualização pelo botão **UPDATE NOW** do launcher.

### Novidades da Alpha 1.2.0

- **O final do jogo não crasha mais.** O jogo fechava logo depois dos créditos finais. Agora o filme final, os créditos, RESULTS, o save de jogo zerado e a volta à tela título funcionam.
- **Salvar termina na tela do port:** **SAVING...** enquanto grava, depois **SAVE COMPLETE**; X, Enter, voltar ou clique esquerdo continuam (antes aparecia a arte do jogo desalinhada e só o START saía da tela). Vale para todas as máquinas de escrever.
- **Animações da Fongling na câmera de ombro nas 8 armas**: pose de mira, as duas mãos na arma, laser saindo do cano, tiros e recuo, recargas e andar mirando agora seguem o esqueleto dela.
- **Nova tela GET ITEM** ao pegar itens: a moldura do port no lugar da arte de madeira, **LIMIT n / 6** para as caixas de munição e mouse no YES / NO.
- **Opções de som** (desde a 1.1.0): música do jogo, com volumes separados de **Música** e **Efeitos** em **F1 → Audio** e na tela OPTION do jogo.
- Quem está na 1.1.0 recebe esta atualização pelo botão **UPDATE NOW** do launcher.

### Novidades da Alpha 1.1.0 (MAJOR UPDATE)

- **Animações das armas na câmera de ombro refeitas:** a shotgun e a Magnum têm mira, tiro e recarga novos (a shotgun é carregada cartucho a cartucho e bombeada depois de cada tiro). A Magnum não é mais confundida com o lança-granadas. A shotgun, o lança-granadas e o rifle de assalto ficam alinhados com a mira (o laser sai do cano) e cada um tem seu próprio recuo.
- **O rifle de assalto recarrega no R** mesmo com balas no pente.
- **Nova tela de salvar** na máquina de escrever: centralizada, no mesmo estilo da LOAD GAME, com mouse.
- **S na escada** não deixa mais o Bruce travado ou girando.
- **A música do jogo toca**, com volumes separados de Música e Efeitos em **F1 → Audio** e na tela OPTION do jogo.
- **Analógicos** movem o Bruce em relação à câmera e giram a visão no modo sobre o ombro.
- **Modo de desenvolvedor** (desligado por padrão, `dev_cheats=1` no `config/rda.ini`): armas, munição, itens, teleporte, intocável, inimigos congelados e mais numa aba do F1.
- As armas longas aparecem durante a recarga. GunCon 2 por USB experimental (desligada por padrão).
- **Atualização com um clique no launcher:** quando sair uma versão nova, aparece um banner embaixo do bilhete com o botão **UPDATE NOW**. O launcher baixa, confere o SHA-256, instala (configurações, saves e ISO nunca são tocados; se falhar, tudo volta como estava) e reabre para recompilar o jogo.

### Destaques

- Câmera sobre o ombro opcional, com mouse, movimento **WASD** relativo à câmera, passos laterais ao mirar e campo de visão ajustável.
- **R** solicita recarga no modo sobre o ombro. A HUD indica a recarga em andamento.
- Mouse nos menus e no inventário (**Tab**), configurações em **F1** e confirmação ao escolher **Restart** nas opções durante o jogo.
- Tela cheia sem bordas em 16:9, apresentação por Direct3D 12 ou Direct3D 11, FSR 1.0 e NVIDIA Image Scaling.
- Preparação local dos programas das unidades vetoriais na primeira compilação.

O suporte à GunCon 2 é experimental: adicione `lightgun=1` ao `config/rda.ini` para dispositivos que movem o ponteiro do Windows (clique esquerdo é o gatilho, direito é A, central é B e lateral é C). Com **VSync → Match monitor**, a imagem é apresentada na taxa do monitor enquanto o jogo roda a 60. Se a preparação falhar, consulte `.build\build.log`. Para problemas durante o jogo, consulte `logs\rda_jogo.log`.

### Código-fonte e créditos

O ZIP inclui o launcher, o código-fonte do port e a documentação. A ISO, o executável de PS2, os modelos, as texturas, o áudio, os vídeos e o código gerado a partir do disco ficam no seu computador. Para compilar o launcher a partir do código-fonte, execute `launcher\build.cmd` na raiz do projeto.

Projeto de fãs por **haaisexyz**, sem vínculo com Capcom ou Sony. As marcas identificam o jogo compatível. O código próprio usa a [licença MIT](LICENSE). Os componentes de terceiros têm as licenças listadas em [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Titulares de direitos podem entrar em contato pelo [perfil do mantenedor](https://github.com/haaisexyz).
