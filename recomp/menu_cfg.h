// menu_cfg.h — ponte entre a janela (win_main.c, em C) e o menu F1 (menu_imgui.cpp, Dear ImGui em C++).
// Port nativo do Dead Aim por haaisexyz.
#pragma once
#include <math.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct
{
    // configurações (o menu muda direto; depois chama aplicou(item))
    float* mouse_sens; int *mouse_inv, *mouse_on, *bot_esq, *bot_dir;   // bot_*: índice em bot_nomes
    int *dlss, *live_view;
    int dlss_started,live_started,dlss_ready;
    int *volume, *fps_on, *ws, *fs, *escala, *nitidez, *aa, *vsync, *threads, *vu1par, *entrel;
    int *res_int, *aa_r, *dith, *brilho, *contraste, *gama, *texturas_hd;
    int *res_dinamica;               // lower the internal resolution while the GPU cannot keep up (gs_gl.c port_drs_fim)
    int *aim_laser;
    int *filmes;                     // movies: 0 original, 1 fill the screen, 2 zoom (win_main.c filme_cheio)
    int *gun_style, gun_action;
    int *crosshair_style, *crosshair_color, *crosshair_size;
    int *modern_look, *dx_sharpen;   // saída Direct3D: pós-processamento moderno e nitidez
    int *interp;                     // quadros intermediários (acima de 60 FPS)
    int *camera_ombro;               // câmera de ombro (config; vale ao reiniciar)
    int ombro_ativo;                 // câmera de ombro em uso agora
    int *cam_fov, *cam_moveis; float (*cam_fov_base)(void);   // câmera de ombro: FOV vertical (0 = do jogo), recuo em móveis
    int *ui_sons;                    // sons da interface
    int *vol_musica, *vol_efeitos;   // volume da música e dos efeitos/ambiente (0..100), sob o geral
    int *mouse_separado, *mira_moderna, *mouse_girar, *mouse_nativo; float* mira_sens;   // mira pelo mouse (mods.c)
    float* stick_sens; int *stick_inv, *stick_camera;   // controle: câmera do analógico direito, analógico esquerdo relativo à câmera
    int *stick_mira;                 // câmera clássica: o analógico direito move a mira
    int *classico; int classico_ativo;   // modo clássico (menus, HUD, mira e câmera originais; vale ao reiniciar)
    const char* const* bot_nomes; int n_bot;
    // estado (só leitura)
    int aa_ok, W, H, fw, fh, n_trab; float fps; const char* gpu; const char* output;
    const char* scaling_active;
    int gl_ok, escala_atual;   // renderizador gsgl ligado; resolução interna em uso
    void (*aplicou)(int item);   // item: ver MENU_* abaixo
    unsigned (*cheats)(void);
    void (*set_cheats)(unsigned flags);
    int (*move_speed)(void);
    void (*set_move_speed)(int percent);
    void (*fechar)(void);
} MenuCfg;
enum { CHEAT_HEALTH = 1, CHEAT_AMMO = 2 };
enum { CROSSHAIR_FOCUS, CROSSHAIR_CROSS, CROSSHAIR_DOT, CROSSHAIR_ORIGINAL, CROSSHAIR_OFF, CROSSHAIR_STYLES };
enum { CROSSHAIR_COLORS = 6 };
enum { MENU_SENS, MENU_INV, MENU_MOUSE, MENU_BESQ, MENU_BDIR, MENU_VOL, MENU_FPS, MENU_TELA, MENU_FS, MENU_FILTRO,
       MENU_NITIDEZ, MENU_AA, MENU_VSYNC, MENU_THREADS, MENU_VU1, MENU_ENTREL, MENU_RENDER, MENU_MIRA, MENU_INTERP, MENU_OMBRO, MENU_SONS, MENU_CAMERA };
int  imgui_inicia(void* hwnd);                    // depois do OpenGL pronto; 0 se não deu (usa o menu antigo)
int  imgui_wndproc(void* hwnd, unsigned msg, unsigned long long wp, long long lp);   // 1 = o menu usou a mensagem
void imgui_desenha(MenuCfg* c);                   // desenha o menu por cima do jogo (no OpenGL atual)
void imgui_f1_inicia_prefs(const char* raiz, int tecla_launcher, const char* nome_launcher);
int  imgui_f1_usa_tecla(unsigned tecla, int menu_aberto);
void imgui_f1_overlay(int w, int h, int menu_aberto);
void imgui_keybinds(int w, int h);
int imgui_keybinds_wndproc(void* hwnd, unsigned msg, unsigned long long wp, long long lp);
int imgui_keybinds_tecla(unsigned tecla);
void imgui_keybinds_reinicia(void);
void menu_keybinds_fecha(void);
void imgui_pede_sair(int do_jogo);                // abre a caixa no próximo quadro do menu F1
void ui_som(int tipo);                            // som da interface: 0 mover, 1 confirmar, 2 voltar
// ---- the title's menus, drawn by the port (mods.c titulo_*: state of the game's title task) ----
enum { TITULO_SOBRE = 1, TITULO_DECIDE = 2, TITULO_VOLTA = 3 };
extern volatile int g_titulo_estado, g_titulo_pronto, g_titulo_cursor, g_titulo_min, g_titulo_max, g_titulo_cmd;
void imgui_skip(int w,int h,int right,int bottom,float remaining);
int titulo_nativo(void);                          // 1 while the port draws the title's menu (the game's text hidden)
extern volatile int title_extra;
extern unsigned long long pointer_debug_sample;
void imgui_titulo(int W, int H, float ix, float iy, float iw, float ih);   // over the game image (window pixels)
// where the entries sit, in game-screen coordinates (640x480): the main list is anchored to the left edge
#define TITLE_JOURNAL 3
#define TITLE_QUIT 4
#define TITLE_Y(i) (TITULO_MENU_Y0+(i)*TITULO_MENU_DY)
static inline float menu_y(float client_y,float top,float height,float lines){
    return (client_y-top)*lines/height;
}
#define TITULO_MENU_X 130.0f
#define TITULO_MENU_Y0 288.0f                     // LOAD GAME, then every TITULO_MENU_DY
#define TITULO_MENU_DY 34.0f

#define TITULO_DIF_Y 366.0f                       // EASY / NORMAL / HARD, centred on TITULO_DIF_X0 + i * TITULO_DIF_DX
#define TITULO_DIF_X0 220.0f
#define TITULO_DIF_DX 100.0f
// the title's x scale on the picture: 1 on 4:3, less on a wider one (difficulty stays centered)
static inline float titulo_k(float iw, float ih) { const float k = ih * (4.0f / 3.0f) / iw; return k < 1.0f ? k : 1.0f; }
// Load Games (mods.c carga_*): the list's state and the pointer's commands (same kinds as the title)
extern volatile int g_carga_cursor, g_carga_prompt, g_carga_sim, g_carga_max, g_carga_slots, g_carga_cmd;
int carga_nativa(void);
int carga_ocupada(void);                          // Load Games checking the card / loading (the port's panel, a message)
int titulo_saindo(void);
int opt_saindo(void);
int inv_saindo(void);
int inv_visivel(void);
int mv_visivel(void);                             // the detailed map / the reader on screen (or fading out)
int fv_visivel(void);                            // the port's inventory on screen (updating, or fading out)
int ui_transicao(void);                           // between two port screens: the pointer stays, clicks do nothing
extern volatile int g_carga_viu_lista;
extern volatile int g_carga_modo;   // 0x10 LOAD GAME (title), 8 SAVE GAME (a save point in play)
extern volatile float g_gs_escuro;                // the game's own fade to black this frame (0..1, gs_gl.c)
void imgui_carga(int W, int H, float ix, float iy, float iw, float ih);
// layout (game-screen coordinates): slot i is the row y CARGA_Y0 + i * CARGA_DY .. + CARGA_DY over x CARGA_X0..CARGA_X1
#define CARGA_X0 30.0f
#define CARGA_X1 612.0f
#define CARGA_Y0 76.0f
#define CARGA_DY 30.0f
#define CARGA_SIM_X 282.0f                        // YES and NO buttons: centres, y CARGA_BOTAO_Y, half sizes
#define CARGA_NAO_X 358.0f
#define CARGA_BOTAO_Y 404.0f
#define CARGA_BOTAO_W 32.0f
#define CARGA_BOTAO_H 12.0f
typedef struct { float x0,y0,x1,y1; } MenuBox;
static inline int menu_contains(MenuBox b,float x,float y) {
    return x>=b.x0 && x<b.x1 && y>=b.y0 && y<b.y1;
}
static inline MenuBox menu_row(float x0,float x1,float center,float stride) {
    float half=stride*.5f-2;
    MenuBox b={x0,center-half,x1,center+half};
    return b;
}
static inline MenuBox menu_answer(int yes,float y) {
    float x=yes?CARGA_SIM_X:CARGA_NAO_X;
    MenuBox b={x-CARGA_BOTAO_W,y-CARGA_BOTAO_H,x+CARGA_BOTAO_W,y+CARGA_BOTAO_H};
    return b;
}
static inline int menu_answer_at(float x,float y,float center,int yes,int no) {
    return menu_contains(menu_answer(1,center),x,y)?yes:
           menu_contains(menu_answer(0,center),x,y)?no:-1;
}
static inline int carga_item_em(int prompt, float gx, float gy)
{   // a slot (0..6) or YES (0x11) / NO (0x10) under the point; -1 none
    if (prompt) return menu_answer_at(gx,gy,CARGA_BOTAO_Y,0x11,0x10);
    if (gx < CARGA_X0 || gx > CARGA_X1 || gy < CARGA_Y0 || gy >= CARGA_Y0 + 7 * CARGA_DY) return -1;
    return (int)((gy - CARGA_Y0) / CARGA_DY);
}
// The memory card check at boot (mods.c cartao_*): "checking", then "no save data, start anyway?" with YES / NO
extern volatile int g_cartao_fase, g_cartao_modo, g_cartao_sim, g_cartao_cmd;
int cartao_nativo(void);
// The pickup question (GET ITEM, mods.c pega_*): the game draws it, the pointer chooses YES / NO on the game's answer
extern volatile int g_pega_sim, g_pega_cmd;   // 1 YES / 0 NO chosen; (kind << 8) | 1 YES / 0 NO
extern volatile int g_pega_caixas, g_pega_item;   // ammo boxes carried (LIMIT), the item's id
int pega_pergunta(void), pega_visivel(void);
// where YES / NO are on screen (game-screen coordinates, win_main.c pega_em: [0] NO, [1] YES) and what the pointer is on
extern volatile float g_pega_ret[2][4]; extern volatile int g_pega_ret_ok, g_pega_mouse;
extern volatile unsigned long g_pega_limite_v;   // gs_gl.c: the last VSync the game drew its LIMIT box (ammo only)
void imgui_pega(int W, int H, float ix, float iy, float iw, float ih);
void imgui_cartao(int W, int H, float ix, float iy, float iw, float ih);
#define CARTAO_X0 130.0f                          // the box
#define CARTAO_X1 510.0f
#define CARTAO_Y0 166.0f
#define CARTAO_Y1 334.0f
#define CARTAO_BOTAO_Y 302.0f                     // YES / NO: centres CARGA_SIM_X / CARGA_NAO_X, half sizes CARGA_BOTAO_W / H
static inline int cartao_em(float gx, float gy)
{   // 1 YES, 0 NO under the point, -1 none
    return menu_answer_at(gx,gy,CARTAO_BOTAO_Y,1,0);
}
// OPTION (mods.c opt_*): entry ids in screen order, the chosen id, the three values; pointer commands
enum { OPT_ESQ = 4, OPT_DIR = 5 };
extern volatile int g_opt_ids[16], g_opt_n, g_opt_atual, g_opt_som, g_opt_vib, g_opt_leg, g_opt_cmd;
extern volatile int g_opt_tela, g_opt_tipo, g_opt_tipo_max, g_opt_sub_foco;
// ---- the inventory (STATUS, ITEM page; mods.c inv_*) ----
enum { INV_SOBRE_MENU = 1, INV_MENU = 2, INV_SOBRE_COL = 3, INV_CELULA = 4, INV_RODA = 5, INV_VOLTA = 6, INV_PISO = 7, INV_ABRE = 8 };
// MAP / FILE pages (mods.c inv_vista_gancho): the floor / file ring (selected = ring[0]); gs_gl.c records where the game
// drew the floor labels (their text and frame are the game's art) so the port can light and click them
extern volatile int g_inv_vsel, g_inv_vn, g_inv_vbase, g_inv_vtopo, g_inv_vanel[8], g_inv_vmapa;
extern volatile int g_inv_pisos_n; extern volatile float g_inv_pisos_y[8];
extern volatile int g_inv_foco, g_inv_pagina, g_inv_menu, g_inv_col, g_inv_anel[3][4], g_inv_n[3], g_inv_cmd;
extern volatile int g_inv_mouse;   // (column << 8) | row under the pointer, -1 none (win_main.c -> menu_imgui.cpp)
int inv_nativo(void);
void imgui_inv(int W, int H, float ix, float iy, float iw, float ih);
// the game's layout (640x480): Menu Select entries, and the three columns whose rows scroll under a fixed cursor
#define INV_MAIN_MENU 5
#define INV_MENU_X0 30.0f
#define INV_MENU_X1 107.0f
#define INV_MENU_Y0 90.0f
#define INV_MENU_DY 30.0f
#define INV_LINHA_Y0 82.0f
#define INV_LINHA_DY 76.0f
#define INV_LINHA_H 81.0f
#define INV_COL_Y1 324.0f
static const float inv_col_x0[3] = { 117.0f, 251.0f, 340.0f }, inv_col_x1[3] = { 246.0f, 336.0f, 425.0f };
// MAP / FILE: the viewer, its arrows, the open button and the floor column (game screen 640x480)
#define INV_VISTA_X0 118.0f
#define INV_VISTA_Y0 74.0f
#define INV_VISTA_X1 604.0f
#define INV_VISTA_Y1 330.0f
#define INV_SETA_X 354.0f
#define INV_SETA_CIMA_Y 86.0f
#define INV_SETA_BAIXO_Y 308.0f
#define INV_BOTAO_X0 128.0f
#define INV_BOTAO_Y0 300.0f
#define INV_BOTAO_X1 220.0f
#define INV_BOTAO_Y1 320.0f
#define INV_PISO_X0 540.0f
#define INV_PISO_X1 598.0f
enum { INV_V_CIMA = 0x200, INV_V_BAIXO = 0x201, INV_V_ABRE = 0x300 };
static inline int inv_piso_id(int i, int n)
{   // the i-th floor label from the top (the game draws them top = the top floor, one id down per row)
    (void)n; return g_inv_vtopo - i;
}
static inline int inv_vista_em(float gx, float gy, int mapa)
{   // 0x100 | floor id, INV_V_CIMA / INV_V_BAIXO (arrows), INV_V_ABRE (the button or the picture), or -1
    if (mapa)
    {
        const int n = g_inv_pisos_n;
        for (int i = 0; i < n && i < 8; i++)
            if (gx >= INV_PISO_X0 && gx <= INV_PISO_X1 && gy >= g_inv_pisos_y[i] - 4 && gy < g_inv_pisos_y[i] + 21) return 0x100 | (inv_piso_id(i, n) & 0xFF);
    }
    if (fabsf(gx - INV_SETA_X) <= 18 && fabsf(gy - INV_SETA_CIMA_Y) <= 11) return INV_V_CIMA;
    if (fabsf(gx - INV_SETA_X) <= 18 && fabsf(gy - INV_SETA_BAIXO_Y) <= 11) return INV_V_BAIXO;
    if (gx >= INV_BOTAO_X0 && gx <= INV_BOTAO_X1 && gy >= INV_BOTAO_Y0 && gy <= INV_BOTAO_Y1) return INV_V_ABRE;
    if (gx >= 150 && gx <= (mapa ? 530 : 560) && gy >= 104 && gy <= 290) return INV_V_ABRE;
    return -1;
}
// ---- the detailed floor map and the file reader (mods.c mv_* / fv_*) ----
enum { MV_VOLTA = 1, FV_PROX = 1, FV_ANT = 2, FV_VOLTA = 3 };
extern volatile int g_mv_x, g_mv_y, g_mv_x0, g_mv_x1, g_mv_y0, g_mv_y1, g_mv_dx, g_mv_dy, g_mv_cmd, g_mv_gx, g_mv_gy;
extern volatile int g_fv_pag, g_fv_max, g_fv_cmd;
extern volatile int g_vista_mouse;   // what the pointer is over on those screens (VISTA_*), -1 none
int mv_nativo(void);
int fv_nativo(void);
void imgui_vista(int W, int H, float ix, float iy, float iw, float ih);
// the map's window (game screen 640x480; the game's own frame had its hole here), the side arrows, BACK
#define MV_X0 108.0f
#define MV_Y0 40.0f
#define MV_X1 528.0f
#define MV_Y1 440.0f
#define MV_PASSO 96
enum { VISTA_ESQ = 1, VISTA_DIR = 2, VISTA_CIMA = 3, VISTA_BAIXO = 4, VISTA_VOLTA = 5, VISTA_AREA = 6 };
static inline int mv_pode(int dir)
{   // can the map still move that way (the corner's range: x [x0, x1], y [y0, y1]; the content moves with the corner)
    if (dir == VISTA_ESQ) return g_mv_x < g_mv_x1;      // see more on the left: the corner goes right
    if (dir == VISTA_DIR) return g_mv_x > g_mv_x0;
    if (dir == VISTA_CIMA) return g_mv_y < g_mv_y1;
    if (dir == VISTA_BAIXO) return g_mv_y > g_mv_y0;
    return 0;
}
static inline void vista_seta_pos(int mapa, int dir, float* x, float* y)
{
    const float x0 = mapa ? MV_X0 - 34 : 40, x1 = mapa ? MV_X1 + 34 : 600, ym = mapa ? (MV_Y0 + MV_Y1) * 0.5f : 245;
    *x = dir == VISTA_ESQ ? x0 : dir == VISTA_DIR ? x1 : (MV_X0 + MV_X1) * 0.5f;
    *y = dir == VISTA_CIMA ? MV_Y0 - 18 : dir == VISTA_BAIXO ? MV_Y1 + 18 : ym;
}
static const MenuBox viewer_back={556,8,628,30};
static inline MenuBox viewer_arrow(int map,int direction){
    float x,y;vista_seta_pos(map,direction,&x,&y);
    MenuBox b={x-16,y-16,x+16,y+16};
    return b;
}
static inline int vista_em(float gx, float gy, int mapa)
{   // VISTA_* under the pointer on the map / reader screen
    if (menu_contains(viewer_back,gx,gy)) return VISTA_VOLTA;
    for (int d = VISTA_ESQ; d <= (mapa ? VISTA_BAIXO : VISTA_DIR); d++)
    {
        if (menu_contains(viewer_arrow(mapa,d),gx,gy)) return d;
    }
    if (mapa ? (gx >= MV_X0 && gx <= MV_X1 && gy >= MV_Y0 && gy <= MV_Y1) : (gx >= 70 && gx <= 570 && gy >= 40 && gy <= 440)) return VISTA_AREA;
    return -1;
}
static inline MenuBox inventory_row(int row){
    return menu_row(INV_MENU_X0,INV_MENU_X1,INV_MENU_Y0+INV_MENU_DY*(row+.5f),INV_MENU_DY);
}
static inline MenuBox inventory_cell(int col,int row){
    float y=INV_LINHA_Y0+INV_LINHA_DY*row;
    // Adjacent frames used to overlap by one logical pixel.
    MenuBox b={inv_col_x0[col]+2,y+2,inv_col_x1[col]-2,
        fminf(y+INV_LINHA_H-2,fminf(INV_COL_Y1-2,y+INV_LINHA_DY+2))};
    return b;
}
static inline int inv_item_em(float x,float y){
    for(int i=0;i<=INV_MAIN_MENU;i++) if(menu_contains(inventory_row(i),x,y))return i;
    for(int c=0;c<3;c++)for(int r=0;r<3;r++)
        if(menu_contains(inventory_cell(c,r),x,y))return ((c+1)<<8)|r;
    return -1;
}
// GUNCON 2 / CONTROLLER: the button type between two arrows (centres x OPT_TIPO_X -+ OPT_TIPO_DX, y OPT_TIPO_Y) and the
// BACK button (centre OPT_VOLTA_X/Y, half sizes OPT_VOLTA_W/H)
#define OPT_TIPO_Y 410.0f
#define OPT_TIPO_X 320.0f
#define OPT_TIPO_DX 74.0f
#define OPT_VOLTA_X 320.0f
#define OPT_VOLTA_Y 448.0f
#define OPT_VOLTA_W 44.0f
#define OPT_VOLTA_H 11.0f
static inline MenuBox option_arrow(int direction){
    float cx=OPT_TIPO_X+direction*OPT_TIPO_DX;
    MenuBox b={cx-14,OPT_TIPO_Y-11,cx+14,OPT_TIPO_Y+11};
    return b;
}
static inline int opt_sub_em(float gx, float gy)
{   // -1 left arrow, 1 right arrow, 2 BACK, 0 nothing
    if(menu_contains(option_arrow(-1),gx,gy))return -1;
    if(menu_contains(option_arrow(1),gx,gy))return 1;
    if (gx >= OPT_VOLTA_X - OPT_VOLTA_W && gx <= OPT_VOLTA_X + OPT_VOLTA_W && gy >= OPT_VOLTA_Y - OPT_VOLTA_H && gy <= OPT_VOLTA_Y + OPT_VOLTA_H) return 2;
    return 0;
}
int opt_nativa(void);
void imgui_opt(int W, int H, float ix, float iy, float iw, float ih);
#define OPT_Y0 92.0f                              // entry i of the list: centre y OPT_Y0 + i * OPT_DY (EXIT: OPT_SAIR_Y)
#define OPT_DY (g_titulo_estado == 26 ? 25.0f : 27.0f)
#define OPT_SAIR_Y 384.0f
#define OPT_X0 150.0f                             // the rows span x OPT_X0..OPT_X1; the value arrows sit at their right end
#define OPT_X1 490.0f
#define OPT_SETA_W 34.0f
// (EXIT at the bottom; RESTART, in play only, just above it: the two that leave the screen sit apart from the settings)
// The port's rows after MOVIE CAPTIONS: MASTER VOLUME, MUSIC, SOUND EFFECTS (mods.c opt_vol_teclas; values 0..100)
#define OPT_GUN_ID 19
#define OPT_VOL_ID 20
#define OPT_KEYBINDS_ID 23
#define OPT_COSTUMES_ID 24
#define OPT_BRUCE_ID 25
#define OPT_FONG_ID 26
#define OPT_COSTUME_BACK 27
extern unsigned g_costume_toggle;
extern volatile int g_opt_keybinds_pedido, g_opt_pointer;
int opt_vol_le(int qual);   // win_main.c: 0 master, 1 music, 2 sound effects
static inline int opt_tem_valor(int id) { return id == OPT_BRUCE_ID || id == OPT_FONG_ID || id == 6 || id == 8 || id == 9 || (id >= OPT_VOL_ID && id < OPT_VOL_ID + 3); }
static inline float opt_linha_y(int i, int id)
{
    if (id == OPT_BRUCE_ID) return 168.0f;
    if (id == OPT_FONG_ID) return 205.0f;
    if (id == OPT_COSTUME_BACK) return 274.0f;
    return id == 13 ? OPT_SAIR_Y : id == 12 ? OPT_SAIR_Y - OPT_DY : OPT_Y0 + i * OPT_DY;
}
// RESTART's question (OPTION screen 6, in play): a box over the list, YES / NO side by side
extern volatile int g_opt_perg;                   // 0 YES / 1 NO chosen
#define OPT_PERG_X0 150.0f
#define OPT_PERG_X1 490.0f
#define OPT_PERG_Y0 176.0f
#define OPT_PERG_Y1 300.0f
#define OPT_PERG_BOTAO_Y 270.0f
static inline int opt_perg_em(float gx, float gy)
{   // 0 YES, 1 NO under the point, -1 none
    return menu_answer_at(gx,gy,OPT_PERG_BOTAO_Y,0,1);
}
static inline MenuBox opt_row(float y){
    MenuBox b={OPT_X0,y-OPT_DY*.5f,OPT_X1,y+OPT_DY*.5f};
    return b;
}
static inline float opt_arrow_x(int side){
    return side<0 ? OPT_X1-150.f+OPT_SETA_W*.5f : OPT_X1-OPT_SETA_W*.5f;
}
static inline int opt_item_em(float gx, float gy, int* parte)
{   // the id of the entry under the point (-1 none); *parte: -1 the left arrow, 1 the right one, 0 elsewhere
    if (parte) *parte = 0;
    if (gx < OPT_X0 || gx > OPT_X1) return -1;
    for (int i = 0; i < g_opt_n && i < 16; i++) {
        const int id = g_opt_ids[i]; const float y = opt_linha_y(i, id);
        if (menu_contains(opt_row(y),gx,gy)) {
            if (parte && opt_tem_valor(id)) {
                if (gx >= opt_arrow_x(1)-OPT_SETA_W*.5f) *parte = 1;
                else if (gx >= opt_arrow_x(-1)-OPT_SETA_W*.5f && gx < opt_arrow_x(-1)+OPT_SETA_W*.5f) *parte = -1;
            }
            return id;
        }
    }
    return -1;
}
typedef struct {float x,y,hw,hh;} TitleRect;
static inline TitleRect title_rect(int state,int i){
    TitleRect row={TITULO_MENU_X,TITLE_Y(i),110,TITULO_MENU_DY*.4f};
    TitleRect difficulty={TITULO_DIF_X0+i*TITULO_DIF_DX,TITULO_DIF_Y,TITULO_DIF_DX*.5f,16};
    return state==20?row:difficulty;
}
static inline int titulo_item_em(int estado, float gx, float gy)
{
    for(int i=0;i<(estado==20?TITLE_QUIT+1:estado==22?3:0);i++){
        TitleRect r=title_rect(estado,i);
        if(gx>=r.x-r.hw && gx<r.x+r.hw && gy>=r.y-r.hh && gy<r.y+r.hh)return i;
    }
    return -1;
}
#ifdef __cplusplus
}
#endif
