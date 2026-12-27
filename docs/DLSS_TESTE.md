# Teste local de DLSS Super Resolution

Inicie Jogar_DLSS.cmd com graphics_api=d3d12. O executável de teste carrega bin/ngx/rda_dlss.dll e o runtime da NVIDIA. Confira em logs/rda_jogo.log se aparecem bridge=1 e eval=00000000 durante o jogo. O executável habitual permanece separado.

O módulo é opcional. Para recompilar, use o SDK NVIDIA DLSS em .build/nvidia_dlss (revisão 9981c6350dc58c0ce21f024fd65e31e851c31689) e tools/build_ngx.cmd com MSVC x64. A licença acompanha o runtime. O identificador NGX é local e experimental.

O GS mantém a resolução interna configurada. A ponte transporta a profundidade junto da imagem em uma área reservada da textura compartilhada. O shader usa amostras alternadas da composição, estima movimento em blocos e alimenta o DLSS em modo Performance. Em 1280 × 720 a entrada é 640 × 360. A interface também passa pela reconstrução. Podem aparecer rastros em cortes, elementos transparentes, mira e texto. O trabalho de renderização anterior à composição continua inteiro.

RDA_UNCAPPED=1 seleciona intervalo zero na apresentação e desativa quadros intermediários. O relógio de recomp/ee_rt.c permanece a 60 Hz. O laço 0x16ADC8 chama 0x185D90, 0x185E40 e 0x185EFC a cada ciclo. O desenho compartilha estado mutável com as tarefas. Aumentar esse relógio aceleraria a lógica. Ainda falta separar os dados da cena e amostrar a animação e a câmera fora do ciclo original para ultrapassar 60 FPS nativos.

## Validação local

Em .build/dltest1/logs, o cenário fongling chegou à sala 1/13. A contagem de frames.csv foi de 283 e 277 amostras nas janelas das duas rajadas. Execute python tools/medir_rajadas.py .build/dltest1/logs --check-scenario para medir as apresentações. A segunda execução .build/dlcap1 usou leitura do backbuffer para inspeção visual. O executável de teste distribuído localmente dispensa essa leitura.
