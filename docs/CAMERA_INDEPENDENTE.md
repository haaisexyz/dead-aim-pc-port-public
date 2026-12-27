# Câmera de ombro com atualização independente

A opção experimental RDA_LIVE_VIEW=1 habilita uma vista adicional quando existe entrada de câmera. O lançador usa Direct3D 12 conforme a configuração local, desliga o intervalo de sincronização e mantém o relógio original de 60 Hz. RDA_LIVE_SCALE2=1 limita escalas internas manuais acima de 2× durante a execução. O INI permanece com a escala escolhida pelo jogador.

## O que foi separado

O rastreamento de CTaskManager::DrawAll em 0x185E40 identificou a chamada virtual em 0x22004C na prioridade 32. Durante a segunda rajada, uma das chamadas avançou 406672 bytes no buffer de pacotes. Executá-la novamente alteraria memória compartilhada com as tarefas do original.

A rotina 0x22FCB4 chama 0x22FB6C, que passa os parâmetros de câmera para 0x108B10. A ponte publica a distância focal, o pivô do ombro e os coeficientes de profundidade. Com entrada do mouse ou analógico, a thread gráfica desenha outra vista usando os comandos do ciclo atual e a variação angular da câmera. A rotação usa uma aproximação de primeira ordem para ângulos pequenos. O caminho ignora a comparação entre poses e a mistura de vértices. Não escreve o deslocamento na simulação. Desenhos adicionais usam alvos temporários e não repetem uploads da memória de vídeo.

O DLSS Super Resolution é temporal e continua usando vetores estimados. O módulo recebe a profundidade da geometria, inclusive quando o antisserrilhamento desanexa o buffer da imagem final. Em caso de profundidade indisponível a imagem segue pela saída normal.

## Limites

A pose e a posição dos personagens, a visibilidade original e os efeitos continuam vinculados ao ciclo de 60 Hz. O código de 0x175B60 chama 0x185C38 na preparação da pose, e 0x1777B8 chama 0x179ECC na etapa seguinte. A matriz dos ossos já foi consumida quando os comandos chegam ao GS. Uma segunda vista não avança a animação. Em repouso o programa não cria vistas extras. Movimentos rápidos e objetos recém-revelados podem expor limites da geometria disponível.

Use tools/medir_camera.py com o diretório de logs para separar ciclos, quadros produzidos e apresentações DXGI. A contagem de apresentações bem-sucedidas não certifica que o monitor exibiu todos os quadros. Confira as rajadas também com tools/medir_rajadas.py e a opção --check-scenario.

## Resultado medido

O executável bin/rda_camera_dlss.exe foi verificado contra a cópia da execução .build/rate2x. Ambos têm SHA-256 A702448AF22BAD9BA95D436ADA7BF0D69A62A95452707EFF3520CFC92296E242. Use Jogar_Camera_DLSS.cmd para jogar. O lançador não injeta entradas de teste.

A regressão usa o cenário fongling, com RDA_DLSS=1, RDA_LIVE_VIEW=1, RDA_LIVE_SCALE2=1, RDA_UNCAPPED=1 e RDA_INTERP=0. Entre os ciclos 5200 e 5900, RDA_STICK alterna o eixo horizontal direito entre 86 e 170 a cada 50 ciclos. O restante dos eixos fica em 128. A janela de teste roda em segundo plano em 1280 × 720. O tempo entre apresentações foi medido incluindo o final dos efeitos.

| Sala 1/13 | Apresentações/s | Lógica/s | p99 | Máximo |
|---|---:|---:|---:|---:|
| 48 disparos | 120,01 | 60,00 | 10,90 ms | 11,75 ms |
| 47 disparos | 120,01 | 60,01 | 10,94 ms | 11,28 ms |

A versão anterior com escala 4× teve perdas de apresentação. O tempo máximo acima de 8,33 ms indica variação mesmo em 2×. O teste não cobre o jogo inteiro, nem comprova 120 poses diferentes por segundo.
## Controles no menu F1

Abra Display e procure Frame Pacing. A opção NVIDIA DLSS também aparece em Graphics. Ela seleciona o DLSS Super Resolution em placas RTX com Direct3D 12. O campo Frame rate permite selecionar Uncapped (VSync off), Standard VSync ou Match monitor (Auto). Esta última opção pode repetir quadros.

120 Hz camera ativa a segunda vista enquanto a câmera de ombro gira. A seleção desliga o VSync e limita a escala interna manual a 2×. A lógica e as poses permanecem a 60 Hz. Para voltar ao modo padrão, desligue 120 Hz camera e selecione Standard VSync.

As mudanças em NVIDIA DLSS e 120 Hz camera exigem fechar e reabrir o jogo. Os valores ficam nas chaves dlss e camera_120 em config/rda.ini. Os lançadores experimentais oferecem valores iniciais quando essas chaves ainda não existem. O menu grava as escolhas na mesma configuração que o executável principal usa.
