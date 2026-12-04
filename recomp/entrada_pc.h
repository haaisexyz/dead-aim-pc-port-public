// entrada_pc.h — ações do teclado e do mouse do port de PC (entram direto como comandos do jogo; ver mods.c)
#pragma once
enum { PC_FRENTE, PC_TRAS, PC_ESQ, PC_DIR, PC_MIRAR, PC_ATIRAR, PC_RECARREGAR, PC_ACAO, PC_VIRAR, PC_CORRER, PC_MAPA, PC_MENU, PC_N };
#ifdef __cplusplus
extern "C" {
#endif
extern volatile unsigned int g_pc_seg;          // ações seguras agora (1 << PC_*)
extern volatile int g_pc_toques[PC_N];          // toques ainda não entregues ao jogo
extern volatile int g_pc_mdx, g_pc_mdy;         // movimento do mouse ainda não entregue (contagens)
extern volatile int g_pc_ativo;                 // janela em foco, sem menu aberto
extern volatile unsigned long g_pc_em_jogo_vs;  // VSync em que o jogo entregou comandos ao jogador pela última vez
#ifdef __cplusplus
}
#endif
