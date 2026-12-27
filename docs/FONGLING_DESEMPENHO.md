# Fong Ling no corredor do navio

O teste usa a ISO local e uma cópia do cartão com o terceiro slot do navio. O programa de teste fica em `bin/rda_fongling_test.exe`. O launcher continua usando a versão anterior.

## Reprodução

Na raiz do projeto, os comandos abaixo criam pastas isoladas em `.build`. O primeiro mede a versão nativa. O segundo ativa o teste de poses no mesmo executável. Para comparar imagens, acrescente `--reference` seguido da pasta de logs da execução de referência.

```powershell
python tools/testar_fongling.py bin/rda_fongling_test.exe
python tools/testar_fongling.py bin/rda_fongling_test.exe --poses
python tests/test_medir_rajadas.py
```

O cenário `tests/cenarios/fongling.json` leva Bruce ao depósito, coleta a válvula, aciona a cena pelo lado do diário e pula o filme. O próprio jogo troca o personagem. O teste reposiciona Fong Ling na entrada 1 do corredor 13 para evitar agarrões. A personagem fica invulnerável. A câmera sobre o ombro está ligada, a resolução interna é 4x, a resolução dinâmica está desligada e o VSync está ligado. A janela de teste roda sem som. O monitor foi detectado a 240 Hz.

A contagem vem do consumo de munição no inventário ativo. O intervalo medido é entre chamadas bem-sucedidas de apresentação da janela, a partir dos timestamps QPC de `apresenta.csv`. A confirmação de Present não mede o instante em que o painel emite a imagem. `frames.csv` delimita o intervalo de cada rajada pelo VSync do jogo. Os testes exigem as duas rajadas completas e reprovam intervalos acima de 25 ms. Esse limiar detecta travamentos mais longos e não garante 16,67 ms por quadro.

## Resultados na RTX 4060

| Execução | Tiros | Apresentações/s | P99 (ms) | Máximo (ms) |
|---|---:|---:|---:|---:|
| Nativa | 48 | 60,00 | 18,19 | 18,70 |
| Nativa | 47 | 60,00 | 17,93 | 18,18 |
| Poses interpoladas | 48 | 118,78 | 16,71 | 20,21 |
| Poses interpoladas | 47 | 118,54 | 16,70 | 20,19 |

Logs locais em `.build/fong_candidate/logs` e `.build/fong_pose_clean/logs`. O executável testado nos dois modos e a cópia em in têm o mesmo SHA-256.

```
58D13C4801C93365F7F668A36956B99DF782AD8295B20E9B86553D8070435E80
```

Os BMPs nos VSyncs 3790 e 4500 coincidiram em RGB entre essas duas execuções. Em 5090, 5540 e 5940, mudaram respectivamente 32, 43 e 45 pixels, com diferença máxima de 2 níveis em 255. O redesenho em t=1 também coincidiu com o original na amostra após o VSync 5960. O BMP interno desse teste usa a orientação do framebuffer e pode aparecer invertido verticalmente. Comparada com a execução anterior em `.build/fong_base`, a captura do filme em 4500 variou 0,5954% dos pixels acima do limiar de 8 níveis, ultrapassando a tolerância de 0,5%. As demais passaram. O log ainda registra leitura em alvo parcialmente sobrescrito em FBP 180. A cobertura visual é parcial.

## Limites técnicos

O fluxo de main em 0x16ADC8 chama ExecuteAll, DrawAll e Update. CTaskVSync::Execute em 0x1880CC faz a troca de buffers. CTaskGame::Draw em 0x22004C altera memória do jogo. Duplicar essa chamada sem separar as escritas pode mudar a simulação. A tradução de dez rotinas do executável local ficou em `.build/native_review.c`, sem inclusão no Git.

O relógio segue a 60 Hz. O modo opcional `RDA_POSE_120=1` usa o mecanismo de reprodução do GS para interpolar vértices compatíveis e desenhar até uma pose adicional. O desenho original tem prioridade se houver atraso. Existe risco de artefatos e de latência extra. Não há DLSS ou Frame Generation da NVIDIA. O modo nativo continua sendo o padrão. O teste das poses exige que `RDA_INTERP` não esteja definido.

A gravação automática de BMPs a cada dez segundos coincidiu com picos na primeira rajada. `RDA_NO_PERIODIC_BMP=1` suprime apenas essas fotos durante o teste, mantendo as capturas agendadas fora das rajadas. Os picos variaram entre execuções, portanto os dados não isolam uma causa única para quedas durante o jogo normal.

## Ponto original da personagem

O cenário fongling_corredor mantém a posição original após o filme, com VSync desligado, invulnerabilidade e resolução 4x. As duas rajadas de 48 e 47 tiros ficaram em 60,00 e 59,99 apresentações/s. P99 de 17,51 e 17,73 ms, máximos de 18,68 e 19,60 ms. Logs em .build/fong_spawn_test/logs. A captura não demonstra combate contra uma multidão.
## Atualização de buffers nativos e texturas sobrepostas

No rastreamento da sequência da válvula, uma superfície antiga em FBP 0 com largura de 12 páginas também continha a página 80, pedida com largura 10. O diagnóstico anterior já marcava um conflito durante a busca, mesmo quando havia uma fonte válida. FBP 180 aparecia no aviso agregado. A busca passa a comparar separadamente as fontes válidas e as invalidadas por transferência. Primeiro considera a largura e depois a ordem do desenho. Se a fonte correta foi invalidada e só resta uma superfície de outra largura, o renderizador consulta a memória do GS. O primeiro conflito sem fonte em cena cheia é registrado, e a captura de diagnóstico continua disponível na ocorrência 120. O teste em tests/native_cache.c inverte a ordem dos alvos e exige que o conflito verdadeiro permaneça visível.

O arquivo src/nativo/vsync.cpp implementa em C++ SetBuffer em 0x188444 e SwapBuffer em 0x18846C. A comparação com as rotinas traduzidas registrou uma chamada igual de SetBuffer e três de SwapBuffer, sem divergência. O teste tests/vsync_buffers.cpp exercita mil trocas nos dois bancos e verifica os 54 endereços e os limites da tabela.

A tradução local de 13 rotinas para análise ficou em .build/render_review.c. O laço em 0x16ADC8 chama ExecuteAll, DrawAll e Update uma vez por iteração. Em 0x188284, Execute de CTaskVSync publica o passo inteiro em 0x294350. O gerenciador repassa esse valor às tarefas. A troca de buffers apenas escolhe a área de pacotes e atualiza a tabela em 0x287070. Duplicá-la não cria uma segunda amostra do movimento. O executável mantém a frequência original. O teste foi feito com RDA_INTERP=0 e sem RDA_POSE_120.
A regressão final em .build/fong_pk4mmqoh/logs passou nos cinco BMPs. A maior diferença foi 0,0707% em 5540. As duas rajadas ficaram em 60,00 apresentações/s e os máximos foram 18,62 e 18,57 ms. Executável em bin/rda_vsync_rt_test.exe.
