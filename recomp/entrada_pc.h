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
enum {
    PC_UI_UP = 1u << 16, PC_UI_DOWN = 1u << 17,
    PC_UI_LEFT = 1u << 18, PC_UI_RIGHT = 1u << 19,
    PC_UI_CONFIRM = 1u << 21, PC_UI_BACK = 1u << 22,
    PC_UI_MAP = 1u << 24, PC_UI_START = 1u << 25,
    PC_UI_DIRECTIONS = PC_UI_UP | PC_UI_DOWN | PC_UI_LEFT | PC_UI_RIGHT
};
extern volatile unsigned int g_pc_menu_held, g_pc_menu_pressed;
extern volatile unsigned int g_pc_abre_menu;
enum { PC_MOUSE_BUTTONS = 5 };
int pc_bind_mouse_set(int action,int button);
void pc_bind_mouse(unsigned por_botao[PC_MOUSE_BUTTONS]);
int pc_bind_le(int acao);
int pc_bind_muda(int acao, unsigned vk);
int pc_bind_restaura(void);
#ifdef __cplusplus
}
#endif
