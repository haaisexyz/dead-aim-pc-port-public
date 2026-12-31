# Hotfix (after 1.3.5)

## English

- **Shoulder camera (#29).** Fixed the view flickering between the shoulder camera and the original camera when a frame ran late, common in heavier spots or on slower PCs. The same fault could cancel a reload halfway.

## Português

- **Câmera de ombro (#29).** Corrigida a imagem que alternava entre a câmera de ombro e a original quando um quadro atrasava, comum em pontos pesados ou em PCs mais lentos. A mesma falha podia cancelar a recarga no meio.

# 1.3.5

## English

- **Morpheus (#20).** The renderer groups more body and reflection draws while preserving their order where faces overlap. The local chase test averaged 60 FPS at 4× internal resolution with dynamic resolution off. Results depend on hardware.
- **Shoulder camera (#27).** Smoothed the return to normal distance after walls or furniture push the camera forward. Improved mouse capture near window borders.
- **Advanced settings (#28).** Devices without a directional hat no longer send a phantom Up input. Controller selection now favors gamepads over keyboard receivers.
- **Fong Ling and frame pacing.** Improved render target selection during rifle bursts and moved video buffer swaps to native code.
- **Experimental graphics options.** F1 now offers NVIDIA DLSS Super Resolution on RTX with Direct3D 12 and a shoulder camera that can draw up to 120 views per second while turning. Restart after changing either option. The camera disables VSync and limits manual internal scale to 2×. Game logic stays at 60 Hz.

Use **UPDATE NOW** or extract **DeadAimPort-1.3.5.zip** into a new folder and select your USA disc image (SLUS-20669).

## Português

- **Morpheus (#20).** O renderizador agrupa mais desenhos do corpo e dos reflexos e preserva a ordem nas áreas de sobreposição. A perseguição teve média de 60 FPS no teste local em 4× com resolução dinâmica desligada. O resultado depende do hardware.
- **Câmera de ombro (#27).** A câmera volta suavemente à distância normal depois de se aproximar de paredes ou móveis. Melhoramos a captura do mouse nas bordas da janela.
- **Configurações avançadas (#28).** Dispositivos sem direcional não enviam mais o comando para cima em repouso. O jogo prioriza controles em vez de receptores de teclado.
- **Fong Ling e estabilidade dos quadros.** Melhoramos a seleção de superfícies de renderização durante rajadas de metralhadora e passamos a troca de buffers de vídeo para código nativo.
- **Opções gráficas experimentais.** O F1 oferece NVIDIA DLSS Super Resolution em placas RTX com Direct3D 12 e câmera de ombro de até 120 Hz durante giros. Reinicie o jogo após alterar essas opções. A câmera desliga o VSync e limita a escala manual a 2×. A lógica permanece em 60 Hz.

Use **UPDATE NOW** ou extraia **DeadAimPort-1.3.5.zip** em uma pasta nova e selecione a imagem do disco americano (SLUS-20669).

[Previous releases / Versões anteriores](https://github.com/haaisexyz/dead-aim-pc-port-public/releases)
