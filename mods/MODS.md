# Optional mods preview

**Red laser overlay.** Open **F1 → Settings → Controls → Aiming** and enable **Red laser overlay**. The effect follows the aim point in the original first-person camera.

## Local 4K textures

1. Open `Capture Original Textures.cmd` in this folder. Select your original US ISO in the launcher and start the game.
2. Visit the areas you want to capture, then close the game. The port saves eligible textures as PNGs in `texture-source`, next to the launcher. Capture can momentarily pause rendering while it writes PNGs.
3. Open `Build Local 4K.cmd`. It uses `texture-source` automatically and adds the replacements under `mods\textures\000-Local 4K\replacements`.
4. Start the launcher normally with **HD textures** enabled. To remove the replacements, move their folder out of `mods\textures`.

The generator doubles the texture dimensions using bicubic interpolation, up to 4096 pixels on the longest side. It preserves aspect ratio and transparency. It selects PNGs with a longest side of at least 256 pixels and keeps files already converted. Additional areas can be captured and converted later. Keep the captured and generated textures local.

# Prévia dos mods opcionais

**Laser vermelho.** Abra **F1 → Settings → Controls → Aiming** e ative **Red laser overlay**. O efeito acompanha o ponto de mira na câmera original em primeira pessoa.

## Texturas 4K locais

1. Abra `Capture Original Textures.cmd` nesta pasta. Selecione sua ISO original americana no launcher e inicie o jogo.
2. Passe pelas áreas que você quer capturar e feche o jogo. O port grava as texturas elegíveis em PNG na pasta `texture-source`, ao lado do launcher. A gravação de PNGs pode pausar brevemente a renderização durante a captura.
3. Abra `Build Local 4K.cmd`. Ele usa a pasta `texture-source` automaticamente e grava as substituições em `mods\textures\000-Local 4K\replacements`.
4. Abra o launcher normalmente com **HD textures** ativado. Para remover as substituições, mova a pasta do pack para fora de `mods\textures`.

O gerador dobra as dimensões por interpolação bicúbica, até 4096 pixels no maior lado, preservando a proporção e a transparência. Ele processa PNGs com lado maior de pelo menos 256 pixels e conserva os arquivos já convertidos. Você pode repetir o processo para adicionar outras áreas. Mantenha as texturas capturadas e geradas no seu computador.
