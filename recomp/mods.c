// mods.c — entrada nativa de teclado e mouse + mira moderna.
// Port nativo do Dead Aim por haaisexyz.
//
// COMO O JOGO LÊ OS CONTROLES (SLUS_206.69, medido no código):
//   1. O objeto do controle (0x439380, func_001D3160) lê os botões do PS2 e os traduz em COMANDOS DO JOGO pela
//      tabela de configuração em 0x2A37C0 (func_001D2DC0: 2 tipos de controle, 12 comandos cada):
//        0x00010000 frente   0x00020000 trás   0x00040000 virar à esquerda   0x00080000 virar à direita
//        0x00100000 sacar/atirar          0x00200000 segurar (todos os botões de ação)
//        0x00400000 botão secundário      0x00800000 recarregar
//        0x01000000 mapa (SELECT)         0x02000000 menu (START)
//        0x04000000 e 0x08000000          ação/examinar e cancelar (trocam de lugar entre os tipos 0 e 1)
//   2. Uma vez por quadro de jogo, os comandos vão para 0x31C550 (seguros) e 0x31C554 (apertados), e
//      func_001D7904 os copia para o jogador (CActorPlayer + 4876 / + 4880).
//   3. Os menus (inventário, mapa, pausa, título) leem os botões do PS2 diretamente, sem comandos.
//
// POR ISSO: teclado e mouse NÃO viram botões de controle durante o jogo. Cada tecla é uma AÇÃO do PC que entra
// direto como comando do jogo, no ponto onde o jogo entrega os comandos ao jogador (gancho em 0x1D7904).
// O controle (XInput) continua pelo caminho do PS2, como no console. Nos menus, que não têm comandos,
// as teclas de menu (setas, Enter, Esc...) navegam pelo caminho dos menus.
//
// O que se sabe do jogador (símbolos de depuração do CActorPlayer):
//   + 5208 modo: 0 andando, 2 sacando, 1 mirando (primeira pessoa), 3 guardando a arma
//   + 4940/4944/4948/4952 "sentido" de frente/trás/esquerda/direita (func_001D5FF8: bit 0 = seguro)
//   Mirando (func_001D7C64, 0x1D7EE8): frente ou trás seguros (sem esquerda/direita) guardam a arma.
//   A mira na tela (func_002277D4): objeto + 856 = X (0..639), + 860 = Y (0..479), em pixels do PS2.
#include "ee.h"
#include "entrada_pc.h"
#include "menu_cfg.h"
#include "port_hud.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

uint32_t g_jogador;            // endereço do CActorPlayer (achado quando o jogo chama um método dele)
float g_mira_sens = 1.0f;     // sensibilidade do mouse com a mira aberta (config mira_sens)
int g_mira_moderna = 1;        // 1: W/S não guardam a arma durante a mira; 0: movimento clássico
int g_mouse_separado = 1;      // 1: direito mira e esquerdo atira (config mouse_tiro_separado)
int g_mouse_girar = 1;         // 1: o mouse vira o personagem andando (config mouse_girar)
volatile int g_mod_mirando;    // 1: o jogador está no modo de tiro (lido pela janela)
volatile uint32_t g_mod_cmd;   // comandos seguros do jogador no último quadro
volatile unsigned long g_pc_em_jogo_vs;   // VSync em que o jogo entregou comandos ao jogador pela última vez
static uint32_t g_aim_object, g_laser_point;
static unsigned long g_aim_update;
extern unsigned long g_vsync_count;
static void shoulder_expire_laser(unsigned long now);
static void shoulder_strafe_step(uint32_t player, uint32_t step);
static int shoulder_strafe_dir, shoulder_walk_dir;
// Left stick in the shoulder camera (2026-12-06): direction relative to the camera, like WASD, and the tilt
// (0..1, after the XInput dead zone) scales the speed. m = 0: no stick this frame. RDA_STICK_TANQUE=1: the old
// tank control (the game reads the stick itself).
static float shoulder_stick_x, shoulder_stick_z, shoulder_stick_m;
static float stick_rdf(uint32_t a) { const uint32_t u = rd32(a); float f; memcpy(&f, &u, 4); return f; }
float g_stick_sens = 1.0f; int g_stick_inv = 0, g_stick_camera = 1;   // right stick camera speed / invert, left stick mode (rda.ini)
int g_stick_mira = 1;   // classic camera: the right stick moves the crosshair while aiming (rda.ini stick_mira=)

uint32_t mod_laser_point(void) { return __atomic_load_n(&g_laser_point, __ATOMIC_RELAXED); }

// ---- estado do teclado e do mouse (escrito pela janela, lido aqui) ----
volatile uint32_t g_pc_seg;              // ações seguras agora (1 << PC_*)
volatile int g_pc_toques[PC_N];          // toques ainda não entregues ao jogo
volatile int g_pc_mdx, g_pc_mdy;         // movimento do mouse ainda não entregue (contagens)
volatile int g_pc_ativo;                 // janela em foco, sem menu aberto
float g_mouse_sens_pc = 1.0f;            // sensibilidade do mouse andando (config mouse_sens)
int g_mouse_inv_pc;                      // inverter o eixo vertical da mira (config mouse_inverter_y / mouse_invert_y)
int g_mouse_suave;                       // suavização do mouse na mira: 0 desligada, 1 leve, 2 forte (launcher: mouse_smooth)

static int ok_end(uint32_t a) { return a >= 0x00100000u && a < 0x01F00000u; }
static int toma_toques(int a) { return __atomic_exchange_n(&g_pc_toques[a], 0, __ATOMIC_ACQ_REL); }

// comandos do jogo
#define CMD_FRENTE   0x00010000u
#define CMD_TRAS     0x00020000u
#define CMD_ESQ      0x00040000u
#define CMD_DIR      0x00080000u
#define CMD_DIRECOES 0x000F0000u
#define CMD_TIRO     0x00100000u
#define CMD_SEGURAR  0x00200000u
#define CMD_SECUND   0x00400000u
#define CMD_RECARGA  0x00800000u
#define CMD_MAPA     0x01000000u
#define CMD_MENU     0x02000000u
#define CMD_B26      0x04000000u
#define CMD_B27      0x08000000u

// tipo de controle escolhido no jogo (0 ou 1: só trocam os comandos 26 e 27); obj. do controle + 172
static int tipo_controle(void) { uint32_t t = rd32(0x439380 + 172); return t == 1 ? 1 : 0; }
int mod_tipo_controle(void) { return tipo_controle(); }   // win_main.c: botão do PS2 da ação
// comandos de cada ação do PC = os comandos que o jogo gera para o botão daquela função (tabela 0x2A37C0)
static uint32_t cmd_da_acao(int a)
{
    int t = tipo_controle();
    switch (a)
    {
    case PC_FRENTE: return CMD_FRENTE;
    case PC_TRAS: return CMD_TRAS;
    case PC_ESQ: return CMD_ESQ;
    case PC_DIR: return CMD_DIR;
    case PC_RECARREGAR: return CMD_RECARGA | CMD_SECUND;               // R2 no console
    case PC_ACAO: return CMD_SEGURAR | (t ? CMD_B26 : CMD_B27);         // X no console (examinar, abrir portas, esquivar)
    case PC_VIRAR: return CMD_SEGURAR | (t ? CMD_B27 : CMD_B26);        // círculo no console (virar 180°)
    case PC_CORRER: return CMD_SECUND;                                  // quadrado/triângulo no console
    case PC_MAPA: return CMD_MAPA;                                      // SELECT
    case PC_MENU: return CMD_MENU;                                      // START (inventário / pausa)
    default: return 0;
    }
}

// chamado a cada VSync (thread do jogo), depois de ler o controle
void mod_tick(void)
{
    {   // proporção escolhida na janela (menu F1 ou rda.ini) -> projeção 3D do jogo
        extern volatile int g_ws_atual, g_ws_proj; extern void proj_tela_aplica(int);
        if (g_ws_proj >= 0 && g_ws_atual >= 0 && g_ws_atual != g_ws_proj) proj_tela_aplica(g_ws_atual);
    }
    if (getenv("RDA_CMDLOG"))
    {   // diagnóstico: palavras de comando do objeto do controle (0x439380)
        static uint32_t u[8]; uint32_t v[8] = { rd32(0x439380+72), rd32(0x439380+76), rd32(0x439380+80), rd32(0x439380+176), rd32(0x439380+180), rd32(0x439380+184), rd32(0x31C550), rd32(0x31C554) };
        extern volatile uint32_t g_host_pad; static uint32_t up;
        if (memcmp(u, v, sizeof v) || up != g_host_pad) { memcpy(u, v, sizeof v); up = g_host_pad; fprintf(stderr, "[cmd] pad %04X | %08X %08X %08X | %08X %08X %08X | %08X %08X\n", (unsigned)g_host_pad, v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]); }
    }
    { extern void dev_vsync(void); dev_vsync(); }   // developer mode (dev.inc): state, flag changes, pause
    {   // test (RDA_PEGA_TESTE=v): at VSync v Bruce's first handgun-round box is half emptied, so picking up handgun
        // rounds with the six boxes taken asks the pickup question "Throw away your ... and pick up this ammo?"
        static long tv = -2; if (tv == -2) { const char* e = getenv("RDA_PEGA_TESTE"); tv = e ? atol(e) : -1; }
        if (tv >= 0 && g_vsync_count == (unsigned long)tv)
        {
            fprintf(stderr, "[pega] teste: municao");
            for (int i = 0; i < 12; i++) fprintf(stderr, " %X", rd32(0x2DE048 + 0x24 + 4 * i));
            fprintf(stderr, "\n");
            // (the game asks when a box of that ammo is not full; its limit per box: 0x236FD0, table 0x2DD860 by id and difficulty 0x2DE14C)
            const uint32_t cheia = rd32(0x2DD860 + 4 * (3 * 0xA0 + rd32(0x2DE14C)));
            fprintf(stderr, "[pega] teste: caixa cheia = %u\n", cheia);
            if (rd32(0x2DE048 + 0x24) == 0xA0 && cheia > 1 && cheia < 1000) wr32(0x2DE048 + 0x28, cheia / 2);
        }
    }
    static int lg = -1; if (lg < 0) lg = getenv("RDA_SEM_MODLOG") ? 0 : 300;   // as primeiras mudanças vão para o log
    uint32_t j = g_jogador;
    unsigned long now = g_vsync_count;
    shoulder_expire_laser(now);
    uint32_t point = 0;
    if (ok_end(j) && rd32(j + 5208) == 1 && g_aim_object &&
        now - g_aim_update <= 2 && now - g_pc_em_jogo_vs <= 2)
    {
        uint32_t x = rd32(g_aim_object + 856), y = rd32(g_aim_object + 860);
        if (x < 640 && y < 480) point = (1u << 31) | (y << 10) | x;
    }
    __atomic_store_n(&g_laser_point, point, __ATOMIC_RELAXED);
    if (!ok_end(j)) { g_mod_mirando = 0; g_aim_object = 0; return; }
    uint32_t modo = rd32(j + 5208), seg = rd32(j + 4876), apert = rd32(j + 4880);
    g_mod_mirando = modo == 1 || modo == 2;
    g_mod_cmd = seg;
    if (lg)
    {
        static uint32_t ult_modo = 0xFFFFFFFF, ult_ap; extern volatile uint32_t g_host_pad;
        if ((modo != ult_modo || (apert && apert != ult_ap)) && lg-- > 0)
            fprintf(stderr, "[mod] modo %u comandos %08X apertados %08X | controle %04X | teclado/mouse %04X\n", modo, seg, apert, (unsigned)g_host_pad, (unsigned)g_pc_seg);
        ult_modo = modo; ult_ap = apert;
    }
}

// ---- mira ----
static int g_mira_pelo_pc;     // o modo de tiro foi aberto pelo teclado/mouse (só então eles o fecham)
static int g_guardar;          // pedido de guardar a arma, até o jogo sair do modo de tiro
static int g_guardar_q;        // quadros tentando guardar
static float g_borda;          // mouse empurrando a mira contra a borda da tela (pixels): vira a visão
static float g_giro;           // mouse andando: quanto falta virar (contagens)
static float g_resto_x, g_resto_y;   // frações de pixel da mira

// giro de 180° do Q (ver mod_antes_comandos): estado e valores originais da velocidade de giro do jogador
static int girando, quadros; static float feito, ult; static uint32_t s_min, s_max, s_acel, g_giro_obj;
static void giro_restaura(void)
{
    if (!girando) return;
    if (ok_end(g_giro_obj)) { wr32(g_giro_obj + 5276, s_min); wr32(g_giro_obj + 5280, s_max); wr32(g_giro_obj + 5284, s_acel); wr32(g_giro_obj + 5272, 0); }
    girando = 0;
}

// ---- native mouse turn (2026-12-07, a player: "raw mouse input 1:1, not an emulated right stick") ----
// Before, the mouse turned Bruce by tapping the game's own turn command in steps of 6 counts, at the game's
// turn speed (160 degrees/s, with its acceleration): it felt like a stick. Now every count turns him by a fixed
// angle, the frame it arrives: the same turn command (so the camera and the turn animation follow as in a
// normal turn) with the turn speed forced to exactly what is left to turn this frame (the Q turn's method). The
// angle is measured every frame and what the game did not turn yet stays owed (closed loop: never more, never
// less than the mouse moved). mouse_nativo=0 in rda.ini = the old stepped turn.
int g_mouse_nativo = 1;
#define GM_RAD_POR_CONTAGEM 0.0025f   // radians per mouse count at sensitivity 1 (~2500 counts per full turn)
#define GM_RAD_POR_PIXEL 0.0016f      // aiming: radians per PS2 pixel the crosshair is pushed past the screen edge
static int g_rato_teste;   // test: RDA_RATO="v1:v2:dx:dy;..." mouse counts added every game frame between two VSyncs
static void rato_teste(void)
{
    static const char* e = (const char*)1; if (e == (const char*)1) { e = getenv("RDA_RATO"); g_rato_teste = e != NULL;}
    if (!e) return;
    extern unsigned long g_vsync_count;
    for (const char* p = e; p && *p; p = strchr(p, ';'), p = p ? p + 1 : 0)
    {
        long v1, v2; int dx, dy;
        if (sscanf(p, "%ld:%ld:%d:%d", &v1, &v2, &dx, &dy) == 4 && (long)g_vsync_count >= v1 && (long)g_vsync_count < v2)
        { __atomic_add_fetch(&g_pc_mdx, dx, __ATOMIC_ACQ_REL); __atomic_add_fetch(&g_pc_mdy, dy, __ATOMIC_ACQ_REL); }
    }
}
static int gm_ativo; static uint32_t gm_obj, gm_min, gm_max, gm_acel; static float gm_falta, gm_ult;
static void gm_restaura(void)
{
    if (gm_ativo && ok_end(gm_obj)) { wr32(gm_obj + 5276, gm_min); wr32(gm_obj + 5280, gm_max); wr32(gm_obj + 5284, gm_acel); wr32(gm_obj + 5272, 0); }
    gm_ativo = 0;
}
// rad: radians the mouse asks for this frame (positive = to the right). Returns the turn command to send (0: none).
static uint32_t gm_quadro(float rad, int pode)
{
    const float ang = stick_rdf(g_jogador + 5332);
    if (gm_ativo && gm_obj != g_jogador) { gm_restaura(); gm_falta = 0; }
    if (gm_ativo)
    {   // what the game turned since the last frame
        float d = ang - gm_ult; if (d > (float)M_PI) d -= (float)(2.0 * M_PI); if (d < (float)-M_PI) d += (float)(2.0 * M_PI);
        gm_falta -= d;   // (measured: the angle grows to the right, as a positive speed / CMD_DIR)
    }
    gm_ult = ang;
    if (!pode) { gm_restaura(); gm_falta = 0; return 0; }
    gm_falta += rad;
    if (gm_falta > 1.5f) gm_falta = 1.5f; if (gm_falta < -1.5f) gm_falta = -1.5f;   // a stalled frame: no huge spin after
    if (fabsf(gm_falta) < 0.0004f) { gm_restaura(); if (!rad) gm_falta = 0; return 0; }
    if (!gm_ativo)
    {
        float vmax; uint32_t m = rd32(g_jogador + 5280); memcpy(&vmax, &m, 4);
        if (!(vmax > 0.5f && vmax < 10.f)) { gm_falta = 0; return 0; }   // only with the expected values (160 deg/s)
        gm_min = rd32(g_jogador + 5276); gm_max = m; gm_acel = rd32(g_jogador + 5284); gm_obj = g_jogador; gm_ativo = 1;
    }
    float v = gm_falta * 60.f;   // rad/s: the game turns v/60 in this frame
    if (v > 40.f) v = 40.f; if (v < -40.f) v = -40.f;
    uint32_t vb; memcpy(&vb, &v, 4);
    wr32(g_jogador + 5280, vb); wr32(g_jogador + 5276, vb); wr32(g_jogador + 5284, 0); wr32(g_jogador + 5272, vb);
    {   static int lg = -1; if (lg < 0) lg = getenv("RDA_RATO_LOG") != NULL;
        if (lg) fprintf(stderr, "[rato] falta %.4f v %.3f ang %.4f\n", gm_falta, v, ang); }
    return gm_falta < 0 ? CMD_ESQ : CMD_DIR;
}

// Entrada dos comandos do quadro (gancho na entrada de func_001D7904, antes de o jogo copiá-los ao jogador).
extern int g_shoulder_aim;

// ---- R with the weapon down (shoulder camera): the port's own reload ----
// The game only reloads inside the aim (func_002277D4 reads the R2 command there). Before, R raised the aim, sent
// the reload and lowered the weapon again. Now Bruce reloads with the weapon down: shoulder.inc draws the
// animation (magazine out, a new one from the belt, slide) and, at the frame the new magazine clicks in, the
// port calls the game's own reload: func_00227754(shot state 0x2D05D0) moves the rounds (func_00238134 on the
// inventory) and recomputes the reload state, the same call the aim makes. func_00238330(inventory) answers
// first whether a reload can happen (1: rounds in reserve and the magazine not full).
void f_00238330(Ctx* c); void f_00227754(Ctx* c); void f_0022772C(Ctx* c);
enum { RECARGA_SOM = 12, RECARGA_CLIQUE = 54, RECARGA_DURACAO = 104, RECARGA_FILA = 60 };
struct Recarga {
    int ativa, feita, som, pendente;
    unsigned long inicio, pedido_em;
    uint32_t arma, jogador, arma_pendente, jogador_pendente;
};
static struct Recarga g_recarga;
static Ctx* g_cmd_ctx;   // the game's context at func_001D7904 (for calling game functions from the commands)
static uint32_t guest_call(void (*fn)(Ctx*), uint32_t a0, uint32_t a1)
{
    Ctx q = *g_cmd_ctx;
    q.r[29].d = (int64_t)(int32_t)((g_cmd_ctx->r[29].uw - 512u) & ~15u);   // below the caller's frame
    q.r[4].d = (int64_t)(int32_t)a0; q.r[5].d = (int64_t)(int32_t)a1; q.r[31].d = 0;
    fn(&q);
    return q.r[2].uw;
}
// The reload sound, as the aim plays it (0x21D9E0): weapon data (0x2DE130 + 64) + 40 is the weapon's first sound
// (the shot), + 2 its reload. It goes into the player's sound queue (player + 7460, func_0016D31C: a1 sound,
// a2 -1 = a free slot, f12 volume), so it is positioned and mixed like every other sound of Bruce. The aim
// only plays it when weapon data + 44 has bit 4.
void f_0016D31C(Ctx* c);
static void recarga_som(void)
{
    const uint32_t arma = rd32(0x2DE130 + 64);
    if (!g_cmd_ctx || !ok_end(arma + 48) || !ok_end(g_jogador + 7460 + 16) || !(rd32(arma + 44) & 4)) return;
    Ctx q = *g_cmd_ctx;
    q.r[29].d = (int64_t)(int32_t)((g_cmd_ctx->r[29].uw - 512u) & ~15u);
    q.r[4].d = (int64_t)(int32_t)(g_jogador + 7460); q.r[5].d = (int64_t)(int32_t)(rd32(arma + 40) + 2);
    q.r[6].d = -1; q.r[31].d = 0;
    const float volume = 1.0f; memcpy(&q.fu[12], &volume, 4);
    f_0016D31C(&q);
}
static int recarga_possivel(void)
{
    const uint32_t inv = rd32(0x2DE16C), arma = rd32(0x2DE130 + 64);
    if (!g_cmd_ctx || !ok_end(inv + 100) || !ok_end(arma + 48)) return 0;
    if (guest_call(f_00238330, inv, 0xFFFFFFFFu) != 1) return 0;   // full, empty reserve, or no weapon
    // (The game's aim lets the assault rifle, weapon data + 8 bit 0x100000, reload only with an empty magazine:
    // 0x228070 asks 0x22772C "rounds left?". The port's R reloads it like every other gun: 0x238134 tops the
    // magazine up from the reserve whatever is left in it.)
    return 1;
}
// shoulder.inc: progress of the animation, 0..1, or -1 when none
float mod_recarga_progresso(void)
{
    if (!g_recarga.ativa || g_jogador != g_recarga.jogador) return -1;
    const float t = (float)(g_vsync_count - g_recarga.inicio) / RECARGA_DURACAO;
    return fminf(t, 1);
}
static void recarga_quadro(int pedido, unsigned modo, int girando_agora)
{
    struct Recarga* r = &g_recarga;
    const uint32_t inv = rd32(0x2DE16C), arma = ok_end(inv + 20) ? rd32(inv + 20) : 0xFFFFFFFFu;
    if (!g_shoulder_aim || modo > 3) {
        r->ativa = r->pendente = 0;
        return;
    }
    static int lg = -1; if (lg < 0) lg = getenv("RDA_SEM_MODLOG") == NULL;
    if (pedido && !r->ativa) {
        r->pendente = 1;
        r->pedido_em = g_vsync_count;
        r->arma_pendente = arma;
        r->jogador_pendente = g_jogador;
        if (lg && modo >= 2 && arma < 8)
            fprintf(stderr, "[recarga] pedido v%lu aguardando transição (modo %u, munição %u)\n",
                    g_vsync_count, modo, rd32(inv + 84 + 4 * arma));
    }
    if (r->pendente && (g_vsync_count - r->pedido_em >= RECARGA_FILA ||
                        g_jogador != r->jogador_pendente || arma != r->arma_pendente))
        r->pendente = 0;
    // Modes 2 and 3 last through draw and holster. Mode 1 is ready at the end of the draw.
    const int pronto = modo < 2;
    if (r->pendente && pronto && !girando_agora)
    {
        r->pendente = 0;
        if (arma >= 8 || !recarga_possivel()) return;
        // Timed to the game's reload sound (1.29 s; heard from frame RECARGA_SOM): magazine out at sound frame 6,
        // in at 42, slide back at 63-65 and forward at 71. shoulder.inc puts each move on those frames, so the
        // reload lasts 104 frames and the rounds move when the magazine clicks in (frame 54).
        r->ativa = 1; r->feita = 0; r->som = 0; r->inicio = g_vsync_count; r->arma = arma; r->jogador = g_jogador;
        if (lg) fprintf(stderr, "[recarga] início v%lu arma %u modo %u (pedido v%lu)\n",
                        g_vsync_count, arma, modo, r->pedido_em);
    }
    if (!r->ativa) return;
    // interrupted: dodge, aim drawn or put away halfway, room change, weapon changed. Before the click nothing
    // reloads. (Aiming and lowering the weapon wait for the reload: see below.)
    if (modo >= 2 || girando_agora || g_jogador != r->jogador || arma != r->arma) {
        if (lg) fprintf(stderr,"[recarga] cancelada v%lu arma %u modo %u\n",g_vsync_count,r->arma,modo);
        r->ativa = 0;
        return;
    }
    const unsigned long q = g_vsync_count - r->inicio;
    if (!r->som && q >= RECARGA_SOM) { r->som = 1; recarga_som(); }
    if (!r->feita && q >= RECARGA_CLIQUE)
    {
        r->feita = 1;
        if (recarga_possivel()) {
            const uint32_t carregador = inv + 84 + 4 * arma;
            const unsigned antes = rd32(carregador);
            guest_call(f_00227754, 0x2D05D0, 0);
            if (lg) fprintf(stderr, "[recarga] encaixe v%lu arma %u munição %u -> %u\n",
                            g_vsync_count, arma, antes, rd32(carregador));
        }
    }
    if (q >= RECARGA_DURACAO) r->ativa = 0;
}

static void journal_player(int control);
static int shoulder_has_control;
// A late frame makes the game run its logic twice (or more) before it draws: gp-18348 is the step being run, gp-18344
// how many there are. func_001D7904 clears the player's "takes commands" flag (+4864) in the first step and keeps the
// held commands for the others.
#define LOGIC_STEP 0x31C544u
void mod_antes_comandos(uint32_t jogador)
{
    const int had_control = shoulder_has_control && ok_end(jogador) && jogador == g_jogador;
    shoulder_has_control = 0;
    extern unsigned long g_vsync_count;
    if (ok_end(jogador)) g_jogador = jogador;
    if (!ok_end(g_jogador)) return;
    // Issue #29: that cleared flag read as "no control" in the extra steps, so the frame was drawn with the game's own
    // camera (and a turn or a reload stopped halfway). The player still has control: same directions, no new input.
    const int repeated_step = had_control && rd32(LOGIC_STEP) > 0 && rd32(g_jogador + 4864) == 0;
    if (!repeated_step) {
        shoulder_strafe_dir = 0;
        shoulder_walk_dir = 0;
        shoulder_stick_m = 0;
    }
    rato_teste();
    {   // test (RDA_INV_DUMP=<vsync>): the inventory block and the weapon data, once
        static long at = -2; if (at == -2) { const char* e = getenv("RDA_INV_DUMP"); at = e ? atol(e) : -1; }
        if (at >= 0 && (long)g_vsync_count >= at) {
            const uint32_t inv = rd32(0x2DE16C), wd = rd32(0x2DE130 + 64);
            fprintf(stderr, "[inv] inv %08X weapondata %08X\n", inv, wd);
            for (int i = 0; i < 64 && ok_end(inv + 4 * i); i += 8)
                fprintf(stderr, "[inv] +%03X %08X %08X %08X %08X %08X %08X %08X %08X\n", 4 * i, rd32(inv + 4 * i), rd32(inv + 4 * i + 4),
                        rd32(inv + 4 * i + 8), rd32(inv + 4 * i + 12), rd32(inv + 4 * i + 16), rd32(inv + 4 * i + 20), rd32(inv + 4 * i + 24), rd32(inv + 4 * i + 28));
            at = -1;
        }
    }
    {   // O jogo só entrega os comandos ao jogador quando ele está controlável (func_001D7904): fora disso
        // (caixa "pegar o item?", mensagens, portas, eventos) quem lê a entrada são os menus, pelos botões do PS2.
        // Antes o port achava que estava "no jogo" só porque esta função roda: na caixa de pegar munição o teclado
        // continuava indo como comando do personagem, que o jogo ignora ali, e nada respondia (parecia travado).
        uint32_t cena = rd32(0x2DE130 + 60), est = ok_end(cena) ? rd32(cena + 4) : 0;
        // 0x2DE188: 1 while the inventory/status screen is open. The game keeps handing commands to the player
        // there, so without this the keys stayed player actions and WASD/arrows could not move the cursor.
        // A file picked up from the floor opens the reader (file_view) outside the inventory: 0x2DE188 stays 0 and the
        // game keeps handing commands to the player, so clicks went to aim/fire and the pages never turned.
        extern int fv_nativo(void), mv_nativo(void), tela_classica(void);
        int controlavel = est != 3 && rd32(g_jogador + 5064) == 0 && (repeated_step || rd32(g_jogador + 4864) != 0) && rd32(g_jogador + 4868) != 0 &&
                          rd32(0x2DE188) == 0 && !fv_nativo() && !mv_nativo() && !tela_classica();
        journal_player(controlavel);
        shoulder_has_control = controlavel;
        if (controlavel) g_pc_em_jogo_vs = g_vsync_count;
        static int logged = -1, candidate = -1, logging = -1;
        static unsigned long changed_at;
        if (logging < 0) logging = getenv("RDA_SEM_MODLOG") == NULL;
        if (candidate != controlavel) { candidate = controlavel; changed_at = g_vsync_count; }
        if (logging && logged != candidate && g_vsync_count - changed_at >= 4) {
            fprintf(stderr, "[mod] jogador %s\n", candidate ? "controlável (teclado/mouse como ações)" : "em caixa/evento/menu (teclado/mouse como menu)");
            logged = candidate;
        }
        if (!controlavel) { giro_restaura(); gm_restaura(); gm_falta = 0; g_recarga.ativa = g_recarga.pendente = 0; return; }
        if (repeated_step) {
            // The forced turn speeds (Q and the native mouse) are the angle for one step: nothing more in this one.
            if (girando || gm_ativo) for (uint32_t f = 5272; f <= 5280; f += 4) wr32(g_jogador + f, 0);
            return;
        }
    }
    { extern void dev_comandos(void); dev_comandos(); }   // developer mode: queued commands (safe moment)
    uint32_t modo = rd32(g_jogador + 5208);
    int mirando = modo == 1 || modo == 2;
    uint32_t seg = rd32(0x31C550), ap = rd32(0x31C554), seg0 = seg, ap0 = ap;

    // toques de todas as ações (consumidos sempre, para não acumularem com a janela sem foco)
    int toq[PC_N]; for (int a = 0; a < PC_N; a++) toq[a] = toma_toques(a);
    extern uint32_t g_test_pc_actions;
    uint32_t pcs = (g_pc_ativo ? g_pc_seg : 0) | g_test_pc_actions;
    if (!g_pc_ativo) memset(toq, 0, sizeof toq);
    static uint32_t last_test_actions;
    for (int a = 0; a < PC_N; a++)
        if ((g_test_pc_actions & ~last_test_actions) & (1u << a)) toq[a]++;
    last_test_actions = g_test_pc_actions;
    // mouse: andando, vira o personagem (aqui); mirando, move a mira (mod_mira consome)
    int mdx = 0;
    if (!g_shoulder_aim && (!mirando || modo == 2)) { mdx = __atomic_exchange_n(&g_pc_mdx, 0, __ATOMIC_ACQ_REL); __atomic_exchange_n(&g_pc_mdy, 0, __ATOMIC_ACQ_REL); }
    if (modo == 2) mdx = 0;   // sacando a arma: o movimento do mouse não se acumula (a mira não pula quando aparece)
    {   // saiu do modo de tiro (por qualquer motivo): a próxima mira começa do zero
        static int ult; if (ult && !mirando) { g_mira_pelo_pc = 0; g_guardar = 0; g_guardar_q = 0; }
        ult = mirando;
    }

    // ações simples: seguro enquanto a tecla está apertada; apertado no quadro do toque
    // (um toque mais curto que um quadro também conta como seguro naquele quadro)
    static const int simples[] = { PC_FRENTE, PC_TRAS, PC_ESQ, PC_DIR, PC_RECARREGAR, PC_ACAO, PC_CORRER, PC_MAPA, PC_MENU };   // (Q: giro de 180°, abaixo)
    for (unsigned i = 0; i < sizeof simples / sizeof simples[0]; i++)
    {
        int a = simples[i]; uint32_t c = cmd_da_acao(a);
        const int pressed = ((pcs >> a) & 1) || toq[a];
        if (g_shoulder_aim && a <= PC_DIR) {
            if (a == PC_FRENTE || a == PC_TRAS) shoulder_walk_dir += pressed * (a == PC_FRENTE ? 1 : -1);
            else shoulder_strafe_dir += pressed * (a == PC_DIR ? 1 : -1);
            continue;
        }
        if (mirando && g_mira_moderna && (a == PC_FRENTE || a == PC_TRAS)) continue;
        // shoulder camera: R is the port's own reload (recarga_quadro), weapon down or aiming. Its console command (R2 =
        // reload + secondary) would also be the run button here.
        if (g_shoulder_aim && a == PC_RECARREGAR) continue;
        if (pressed) seg |= c;
        if (toq[a]) ap |= c;
    }

    if (g_shoulder_aim && g_stick_camera && !shoulder_walk_dir && !shoulder_strafe_dir)
    {   // left stick, camera-relative (WASD wins when both are used)
        static int tanque = -1; if (tanque < 0) tanque = getenv("RDA_STICK_TANQUE") != NULL;
        extern volatile int g_host_lx, g_host_ly;
        const float x = (g_host_lx - 128) / 127.0f, z = (128 - g_host_ly) / 127.0f, m = fminf(1.0f, hypotf(x, z));
        if (!tanque && m > 0.08f)
        {
            shoulder_stick_x = x / m; shoulder_stick_z = z / m; shoulder_stick_m = m;
            // 8 directions for the clip choice while aiming (22.5 degrees either side of each)
            shoulder_walk_dir = shoulder_stick_z > 0.383f ? 1 : shoulder_stick_z < -0.383f ? -1 : 0;
            shoulder_strafe_dir = shoulder_stick_x > 0.383f ? 1 : shoulder_stick_x < -0.383f ? -1 : 0;
            // the game turned the stick into tank commands (turn / forward / back): ours instead
            seg &= ~CMD_DIRECOES; ap &= ~CMD_DIRECOES;
            { static int lg = -1; if (lg < 0) lg = getenv("RDA_STICK_LOG") != NULL;
              if (lg && g_vsync_count % 10 == 0) fprintf(stderr, "[stick] v%lu x %.2f z %.2f m %.2f dir %d,%d modo %u pos %.2f %.2f\n", g_vsync_count, x, z, m,
                  shoulder_strafe_dir, shoulder_walk_dir, rd32(g_jogador + 5208), stick_rdf(g_jogador + 80), stick_rdf(g_jogador + 88)); }
        }
    }

    // Q: giro rápido de 180° andando. O Dead Aim não tem giro rápido próprio (a função ifBackwordTrigger do
    // jogador existe, mas nada a chama) e o comando do círculo que o Q mandava antes não gira. Escrever direto
    // no ângulo do jogador (+5332) vira o personagem mas não a câmera. Então o giro usa o comando de virar do
    // próprio jogo (a câmera acompanha como num giro normal), com a velocidade de giro do jogador mais alta só
    // durante ele: +5272 velocidade atual (rad/s), +5276/+5280 mínima/máxima (±2,79 = 160°/s), +5284 aceleração.
    // Durante o giro a velocidade fica fixa (aceleração 0) em 6x a máxima; o ângulo é medido a cada quadro e no
    // último a velocidade é só o que falta para 180°. No fim os valores do jogo voltam e a velocidade zera.
    {
        uint32_t b = rd32(g_jogador + 5332); float ang; memcpy(&ang, &b, 4);
        if (toq[PC_VIRAR] && !mirando && !girando)
        {
            gm_restaura(); gm_falta = 0;   // (the native mouse turn's forced speed out first)
            float vmax; s_max = rd32(g_jogador + 5280); memcpy(&vmax, &s_max, 4);
            if (vmax > 0.5f && vmax < 10.f)   // só com o valor esperado (160°/s)
            { s_min = rd32(g_jogador + 5276); s_acel = rd32(g_jogador + 5284); girando = 1; quadros = 0; feito = 0; ult = ang; g_giro_obj = g_jogador; }
        }
        if (girando && g_giro_obj != g_jogador) giro_restaura();   // (outro objeto de jogador: sala nova)
        if (girando)
        {
            float d = ang - ult; if (d > (float)M_PI) d -= (float)(2.0 * M_PI); if (d < (float)-M_PI) d += (float)(2.0 * M_PI);
            feito += fabsf(d); ult = ang;
            float falta = (float)M_PI - feito, vmax0; memcpy(&vmax0, &s_max, 4);
            if (mirando || falta < 0.003f || ++quadros > 45)
                giro_restaura();   // terminou (ou foi interrompido): valores do jogo de volta, sem sobra de velocidade
            else
            {
                float v = vmax0 * 6.f, lim = falta * 60.f; if (v > lim) v = lim;   // rad/s; o jogo anda v/60 por quadro
                uint32_t vb, nb; float nv = -v; memcpy(&vb, &v, 4); memcpy(&nb, &nv, 4);
                wr32(g_jogador + 5280, vb); wr32(g_jogador + 5276, nb); wr32(g_jogador + 5284, 0);   // sem aceleração:
                wr32(g_jogador + 5272, nb);                                                               // velocidade fixa
                seg = (seg & ~(CMD_ESQ | CMD_DIR | CMD_FRENTE | CMD_TRAS)) | CMD_ESQ;
                g_giro = 0; mdx = 0;   // o mouse não briga com o giro
            }
        }
    }

    // mouse andando: vira o personagem pelo comando de virar do próprio jogo (0,05 rad por quadro)
    if (g_mouse_nativo && !girando)
    {   // native: every count is an angle, this frame (aiming: what the crosshair pushes past the screen edge)
        const int pode = !g_shoulder_aim && (g_pc_ativo || g_rato_teste) && !(seg & (CMD_ESQ | CMD_DIR)) && modo != 2 &&
                         (mirando ? 1 : g_mouse_girar);
        float rad = 0;
        if (pode && !mirando) rad = (float)mdx * g_mouse_sens_pc * GM_RAD_POR_CONTAGEM;
        if (pode && mirando) { rad = g_borda * GM_RAD_POR_PIXEL; g_borda = 0; }
        seg |= gm_quadro(rad, pode);
        g_giro = 0;
    }
    else if (!g_shoulder_aim && !mirando && g_mouse_girar && g_pc_ativo)
    {
        g_giro += (float)mdx * g_mouse_sens_pc;
        if (g_giro > 60.f) g_giro = 60.f; if (g_giro < -60.f) g_giro = -60.f;
        const float passo = 6.f;
        if (!(seg & (CMD_ESQ | CMD_DIR)))
        {
            if (g_giro >= passo) { seg |= CMD_DIR; g_giro -= passo; }
            else if (g_giro <= -passo) { seg |= CMD_ESQ; g_giro += passo; }
            else g_giro *= 0.8f;   // sobras pequenas somem (não fica virando sozinho)
        }
    }
    else g_giro = 0;

    // mirando e a mira encostada na borda: o mouse continua girando a visão
    if (!g_shoulder_aim && mirando && !g_mouse_nativo)
    {
        const float passo = 10.f;   // pixels de mira por passo de giro do jogo
        if (!(seg & (CMD_ESQ | CMD_DIR)))
        {
            if (g_borda >= passo) { seg |= CMD_DIR; g_borda -= passo; }
            else if (g_borda <= -passo) { seg |= CMD_ESQ; g_borda += passo; }
        }
        if (g_borda > 80.f) g_borda = 80.f; if (g_borda < -80.f) g_borda = -80.f;
    }
    else if (!(g_mouse_nativo && mirando)) g_borda = 0;

    // ---- sacar, atirar e guardar (mouse direito/esquerdo ou teclas) ----
    if (g_mouse_separado)
    {
        const int quer_mira = ((pcs >> PC_MIRAR) & 1) || toq[PC_MIRAR];
        int tiro_seg = (pcs >> PC_ATIRAR) & 1, tiro_toq = toq[PC_ATIRAR];
        if (!mirando)
        {
            g_guardar = 0;
            if (modo == 0 && quer_mira && !g_mira_pelo_pc && !g_recarga.ativa)   // (held through a reload: drawn after it)
            {   // sacar: o mesmo comando que o jogo gera para o R1 (apertado: sacar; seguro: segurar)
                ap |= CMD_TIRO; seg |= CMD_TIRO | CMD_SEGURAR; g_mira_pelo_pc = 1;
            }
            else if (modo == 0 && !quer_mira) g_mira_pelo_pc = 0;
            if (modo == 3) g_mira_pelo_pc = 0;
            // fora da mira, o esquerdo e a tecla de tiro não fazem nada no jogo (não viram botão de ação)
        }
        else
        {
            if (quer_mira) {
                g_mira_pelo_pc = 1;
                g_guardar = 0;  // Re-press during draw cancels a pending holster.
            }
            if (tiro_toq) ap |= CMD_TIRO;                 // cada clique é um tiro (ifShootingTrigger)
            if (tiro_seg || tiro_toq) seg |= CMD_TIRO | CMD_SEGURAR;   // seguro, como o R1 seguro
            if (g_mira_pelo_pc && !quer_mira && !g_recarga.ativa) g_guardar = 1;   // (after a reload, if let go during it)
        }
    }

    // ---- reload (shoulder camera): the port's own animation, weapon down or aiming ----
    // R, the gamepad's reload (R2 sends the reload command) and a shot with an empty magazine all start it; the
    // game's own reload never runs in this mode (in third person it only lowered the pistol).
    {
        const int antes = g_recarga.ativa;
        int pedido = toq[PC_RECARREGAR] != 0;
        if (g_shoulder_aim)
        {
            if (ap & CMD_RECARGA) pedido = 1;
            if (seg & CMD_RECARGA) seg &= ~(CMD_RECARGA | CMD_SECUND);
            if (ap & CMD_RECARGA) ap &= ~(CMD_RECARGA | CMD_SECUND);
            if (modo == 1 && (ap & CMD_TIRO))
            {   // empty magazine: the trigger reloads (inventory + 84 + 4 * slot = rounds in the magazine)
                const uint32_t inv = rd32(0x2DE16C), slot = ok_end(inv + 20) ? rd32(inv + 20) : 99;
                if (slot < 8 && rd32(inv + 84 + 4 * slot) == 0 && !g_recarga.ativa) { pedido = 1; ap &= ~CMD_TIRO; }
            }
        }
        recarga_quadro(pedido, modo, girando);
        if (g_recarga.ativa && modo == 0)
        {   // the reload finishes first: the draw command (gamepad R1) waits; held through it, it draws afterwards
            seg &= ~CMD_TIRO; ap &= ~CMD_TIRO;
            g_mira_pelo_pc = 0;
        }
        else if (g_recarga.ativa && modo == 1)
        {   // aiming: no shots during it, and the aim stays up (let go during it: put away afterwards)
            ap &= ~CMD_TIRO;
        }
        else if (antes && !g_recarga.ativa && modo == 0 && (seg & CMD_TIRO)) ap |= CMD_TIRO;
    }

    if (g_recarga.ativa || g_recarga.pendente) g_guardar = 0;
    if (g_guardar && modo == 1)
    {   // Guarda a arma pelo comando do jogo: frente sem esquerda/direita (0x1D7F60).
        seg = (seg & ~(CMD_DIRECOES | CMD_TIRO)) | CMD_FRENTE; ap &= ~(CMD_DIRECOES | CMD_TIRO);
        if (++g_guardar_q > 60) { g_guardar = 0; g_guardar_q = 0; }
    }
    else if (!g_guardar) g_guardar_q = 0;

    if (girando || g_guardar || modo > 1 || (seg & (CMD_DIRECOES | CMD_MENU | CMD_MAPA)))
        shoulder_strafe_dir = shoulder_walk_dir = 0;
    if (modo == 0 && (seg & (CMD_TIRO | CMD_B26 | CMD_B27)))
        shoulder_strafe_dir = shoulder_walk_dir = 0;
    if (modo == 0 && (shoulder_walk_dir || shoulder_strafe_dir)) {
        // Controle moderno: W, A, S e D usam o mesmo andar/correr para frente do jogo; shoulder.inc gira o
        // passo e o corpo para a direção pedida em relação à câmera (S vira de frente para a câmera).
        seg |= CMD_FRENTE;
        if (toq[PC_FRENTE] || toq[PC_TRAS] || toq[PC_ESQ] || toq[PC_DIR]) ap |= CMD_FRENTE;
    } else if (modo == 1) {
        // Mirando: W/S andam para frente/trás e A/D usam os passos laterais de combate, sem guardar a arma.
        if (shoulder_walk_dir) {
            seg |= shoulder_walk_dir > 0 ? CMD_FRENTE : CMD_TRAS;
            if (toq[shoulder_walk_dir > 0 ? PC_FRENTE : PC_TRAS])
                ap |= shoulder_walk_dir > 0 ? CMD_FRENTE : CMD_TRAS;
        }
        // sideways only: the side-step clip; the diagonals walk (forward or back) with the legs turned (shoulder.inc)
        if (shoulder_strafe_dir && !shoulder_walk_dir) seg |= shoulder_strafe_dir > 0 ? CMD_DIR : CMD_ESQ;
    }

    if (seg != seg0) wr32(0x31C550, seg);
    if (ap != ap0) wr32(0x31C554, ap);
    {   // diagnóstico (RDA_DUMP_MIRA=1): a primeira vez que a mira abre, grava os quadros do GS (logs\abre_mira.gsd)
        static int ja, ult, pedir = -1; extern void gs_dump_pedir(int quadros);
        if (pedir < 0) pedir = getenv("RDA_DUMP_MIRA") != 0;   // só quando pedido (gravar trava o jogo por um instante)
        if (pedir && mirando && !ult && !ja) { ja = 1; gs_dump_pedir(10); }
        ult = mirando;
    }
}

int mod_keep_shoulder_aim(uint32_t player)
{
    return g_shoulder_aim && shoulder_has_control && player == g_jogador &&
           !g_guardar && (shoulder_walk_dir || g_mira_pelo_pc);
}

// Mira na tela (gancho na entrada de func_002277D4, a0 = objeto da mira): o mouse move a mira direto,
// em pixels da tela do PS2 (640x480), sem passar pelo analógico. O jogo continua somando o analógico
// direito do controle por cima, do jeito dele.
int g_lightgun, g_gun_request, g_gun_style;
static int gun_x = -1, gun_y;
static void mod_mira(uint32_t obj)
{
    if (!ok_end(obj)) return;
    g_aim_object = obj;
    g_aim_update = g_vsync_count;
    if (!g_mod_mirando) { g_resto_x = g_resto_y = 0; return; }   // andando: o mouse é do giro (mod_antes_comandos)
    int dx = __atomic_exchange_n(&g_pc_mdx, 0, __ATOMIC_ACQ_REL), dy = __atomic_exchange_n(&g_pc_mdy, 0, __ATOMIC_ACQ_REL);
    // Right stick (2026-12-07, a player on Steam: "the crosshair doesn't move, only the camera does"): with the
    // classic camera the right stick moves the crosshair on screen, like the mouse; the game does not see the stick
    // while aiming (iop_hle.c pad_write_frame, mod_stick_da_mira), so it does not turn the view as well.
    float sx = 0, sy = 0;
    if (g_stick_mira)
    {
        extern volatile int g_host_rx, g_host_ry;
        float rx = (g_host_rx - 128) / 127.0f, ry = (g_host_ry - 128) / 127.0f;
        rx = fabsf(rx) > 0.10f ? copysignf((fabsf(rx) - 0.10f) / 0.90f, rx) : 0;
        ry = fabsf(ry) > 0.10f ? copysignf((fabsf(ry) - 0.10f) / 0.90f, ry) : 0;
        // a curve: small tilts place the crosshair finely, a full tilt crosses the screen in about a second
        const float v = 10.0f * g_stick_sens;   // PS2 pixels per frame at full tilt
        sx = rx * fabsf(rx) * v; sy = ry * fabsf(ry) * v * (g_stick_inv ? -1 : 1);
    }
    {   static int lg = -1; if (lg < 0) lg = getenv("RDA_MIRA_LOG") != NULL; extern volatile int g_host_rx, g_host_ry;
        if (lg && g_vsync_count % 10 == 0) fprintf(stderr, "[mira] v%lu stick %d %d -> x %d y %d borda %.0f yaw %.3f\n", g_vsync_count, g_host_rx, g_host_ry, (int)rd32(obj + 856), (int)rd32(obj + 860), g_borda, ok_end(g_jogador) ? stick_rdf(g_jogador + 100) : 0.f); }
    if (!g_pc_ativo && !g_rato_teste && !sx && !sy) return;
    if (!g_pc_ativo && !g_rato_teste) dx = dy = 0;
    float k = 0.5f * g_mira_sens * g_mouse_sens_pc;   // 0,5 pixel do PS2 por contagem com sensibilidade 1
    float vx = dx * k + sx, vy = (g_mouse_inv_pc ? -dy : dy) * k + sy;
    if (g_mouse_suave)
    {   // suavização (opção do launcher): o movimento entra aos poucos nos quadros seguintes, sem se perder
        static float pend_x, pend_y; float a = g_mouse_suave == 2 ? 0.6f : 0.35f;   // fração que fica para depois
        pend_x += vx; pend_y += vy; vx = pend_x * (1 - a); vy = pend_y * (1 - a); pend_x -= vx; pend_y -= vy;
        if (pend_x > -0.05f && pend_x < 0.05f) { vx += pend_x; pend_x = 0; }
        if (pend_y > -0.05f && pend_y < 0.05f) { vy += pend_y; pend_y = 0; }
    }
    float fx = vx + g_resto_x, fy = vy + g_resto_y;
    int ix = (int)fx, iy = (int)fy; g_resto_x = fx - ix; g_resto_y = fy - iy;
    if (!ix && !iy) return;
    int x = (int)rd32(obj + 856) + ix, y = (int)rd32(obj + 860) + iy;
    if (x < 0) { g_borda += x; x = 0; } else if (x > 639) { g_borda += x - 639; x = 639; }
    else if ((ix > 0 && g_borda < 0) || (ix < 0 && g_borda > 0)) g_borda = 0;   // voltou da borda: para de girar
    if (y < 0) y = 0; if (y > 479) y = 479;
    wr32(obj + 856, (uint32_t)x); wr32(obj + 860, (uint32_t)y);
}

// the right stick is the crosshair's now: the game reads it centred (iop_hle.c pad_write_frame)
int mod_stick_da_mira(void) { return g_stick_mira && !g_shoulder_aim && g_mod_mirando && ok_end(g_jogador) && rd32(g_jogador + 5208) == 1; }

static int g_move_speed = 100;

int mod_move_speed(void) { return __atomic_load_n(&g_move_speed, __ATOMIC_RELAXED); }
void mod_set_move_speed(int percent)
{
    if (percent < 100 || percent > 300 || percent % 25 != 0) return;
    __atomic_store_n(&g_move_speed, percent, __ATOMIC_RELAXED);
}

void mod_scale_player_step(uint32_t player, uint32_t step)
{
    int speed = mod_move_speed();
    extern unsigned long g_vsync_count;
    if (!ok_end(player) || player != g_jogador ||
        !g_pc_em_jogo_vs || g_vsync_count - g_pc_em_jogo_vs >= 4 ||
        rd32(player + 5064) || rd32(player + 4984) || rd32(player + 4968)) return;

    if (g_shoulder_aim) shoulder_strafe_step(player, step);
    if (speed == 100 || (!(rd32(player + 4876) & (CMD_FRENTE | CMD_TRAS)) && !shoulder_strafe_dir)) return;

    // Scale X/Z only. The game still resolves the resulting movement and collisions.
    float factor = speed / 100.0f;
    for (uint32_t offset = 0; offset <= 8; offset += 8)
    {
        uint32_t bits = rd32(step + offset);
        float dist;
        memcpy(&dist, &bits, sizeof dist);
        dist *= factor;
        memcpy(&bits, &dist, sizeof bits);
        wr32(step + offset, bits);
    }
}

static unsigned g_cheats;
unsigned mod_cheats(void) { return __atomic_load_n(&g_cheats, __ATOMIC_RELAXED); }
void mod_set_cheats(unsigned flags) { __atomic_store_n(&g_cheats, flags, __ATOMIC_RELAXED); }

// SLUS-20669: this game-state object owns the active player's life and ammo.
static int player_inventory(uint32_t inventory)
{
    return ok_end(inventory) && rd32(0x002DE16C) == inventory;
}
int mod_keep_ammo(Ctx* c)
{
    uint32_t inventory = c->r[4].uw;
    if (!(mod_cheats() & CHEAT_AMMO) || !player_inventory(inventory)) return 0;
    unsigned weapon = rd32(inventory + 20);
    if (weapon >= 8 || (int32_t)rd32(inventory + 84 + 4 * weapon) <= 0) return 0;
    c->r[2].d = 1;
    return 1;
}

// ---- ganchos: funções do jogo que chamam o mod na entrada (g_cov = 2; ver EE_TRACE em ee.h) ----
#include "shoulder.inc"
#include "dev.inc"
#include "journal_events.inc"
int g_port_hud;
static uint64_t hud_word;
static unsigned long hud_tick, hud_menu_tick;

PortHud mod_hud_frame(void)
{
    PortHud hud = {0};
    const unsigned long menu_tick = __atomic_load_n(&hud_menu_tick, __ATOMIC_RELAXED);
    if (menu_tick && g_vsync_count - menu_tick <= 2) return hud;
    const unsigned long tick = __atomic_load_n(&hud_tick, __ATOMIC_ACQUIRE);
    if (g_vsync_count - tick <= 2) {
        const uint64_t word = __atomic_load_n(&hud_word, __ATOMIC_RELAXED);
        memcpy(&hud, &word, sizeof hud);
    }
    return hud;
}

int mod_replace_hud(Ctx* c, unsigned sprite)
{
    // The warnings and the Tyrant Buster's special indicators are independent of the ammo panel.
    if (!__atomic_load_n(&g_port_hud,__ATOMIC_RELAXED) || sprite == 0x14468C || sprite == 0x154A58 || sprite == 0x150D14 || sprite == 0x153A8C)
        return 0;
    // The menu draws the life meter and status with the same sprite classes as combat.
    const uint32_t caller = c->r[31].uw;
    if ((sprite == 0x151E30 && (caller == 0x1A51E4 || caller == 0x1A6738)) ||
        (sprite == 0x149548 && (caller == 0x1A51F0 || caller == 0x1A6740))) {
        __atomic_store_n(&hud_menu_tick, g_vsync_count, __ATOMIC_RELAXED);
        return 0;
    }
    const uint32_t obj = c->r[4].uw;
    const uint32_t inventory = rd32(0x2DE16C);
    if (!player_inventory(inventory) || !ok_end(obj) || !ok_end(g_jogador) || g_vsync_count - g_pc_em_jogo_vs > 3)
        return 0;
    const unsigned weapon = rd32(inventory + 20);
    if (weapon >= 8 || !rd32(obj) || !rd32(obj+4) || !rd32(obj+8) || !rd32(obj+12) || !rd32(obj+20))
        return 0;

    if (g_vsync_count != __atomic_load_n(&hud_tick, __ATOMIC_RELAXED)) {
        const float maximum = guest_float(inventory + 8);
        const float damage = guest_float(inventory + 12);
        if (!(maximum > 0) || !isfinite(maximum) || !isfinite(damage)) return 0;
        const uint32_t ammo_type = rd32(0x2DDFC0 + 4 * weapon);
        const uint32_t scenario = rd32(0x2DE170);
        const int unlimited = rd32(0x2DE148) || (ok_end(scenario) && (rd32(scenario + 8) & 0x400000));
        unsigned reserve = 0;
        for (unsigned i = 0; i < 6; ++i) {
            if (rd32(inventory + 36 + 8*i) == ammo_type) reserve += rd32(inventory + 40 + 8*i);
        }
        const unsigned loaded = rd32(inventory + 84 + 4*weapon);
        const int reloading = g_recarga.ativa && g_recarga.jogador == g_jogador && g_recarga.arma == weapon;
        PortHud hud = { (uint16_t)(loaded < 1000 ? loaded : 999), unlimited ? UINT16_MAX : (uint16_t)(reserve < 10000 ? reserve : 9999),
            (uint8_t)weapon, (uint8_t)rd32(inventory+4),
            (uint8_t)lroundf(fminf(1, fmaxf(0, 1 - damage / maximum))*100),
            HUD_VISIBLE | (reloading ? HUD_RELOADING : 0) };
        uint64_t word;
        _Static_assert(sizeof hud == sizeof word, "HUD snapshot must fit in one atomic store");
        memcpy(&word, &hud, sizeof word);
        __atomic_store_n(&hud_word, word, __ATOMIC_RELAXED);
        __atomic_store_n(&hud_tick, g_vsync_count, __ATOMIC_RELEASE);
    }
    return 1;
}

int g_crosshair_style = CROSSHAIR_FOCUS;
static uint32_t crosshair_frame;
static unsigned long crosshair_draw_tick, crosshair_focus_tick;

uint32_t mod_crosshair_frame(void)
{
    const unsigned long tick = __atomic_load_n(&crosshair_draw_tick, __ATOMIC_RELAXED);
    return g_vsync_count - tick <= 2 ? __atomic_load_n(&crosshair_frame, __ATOMIC_RELAXED) : 0;
}

int mod_replace_gunsight(Ctx* c)
{
    const uint32_t sight = c->r[4].uw;
    if (g_lightgun)
    {
        // CKzSprite_GunSight::draw is still called in GunCon mode, with visibility (+20)
        // cleared. Draw the original sprite once with temporary offsets, leaving aim logic alone.
        static int drawing;
        if (drawing) return 0;
        if (__atomic_load_n(&g_gun_style, __ATOMIC_RELAXED) != 1 || gun_x < 0 ||
            !ok_end(sight) || !ok_end(sight + 200) || !ok_end(rd32(sight)) ||
            !rd32(sight + 192) || g_vsync_count - g_pc_em_jogo_vs > 2) return 1;
        const uint32_t parent = rd32(sight);
        const uint32_t visible = rd32(sight + 20), dx = rd32(sight + 196), dy = rd32(sight + 200);
        wr32(sight + 20, 1);
        wr32(sight + 196, dx + gun_x - rd32(parent + 100));
        wr32(sight + 200, dy + gun_y - rd32(parent + 104));
        extern void f_001528A4(Ctx*);
        drawing = 1;
        f_001528A4(c);
        drawing = 0;
        wr32(sight + 20, visible);
        wr32(sight + 196, dx);
        wr32(sight + 200, dy);
        return 1;
    }
    const int style = __atomic_load_n(&g_crosshair_style, __ATOMIC_RELAXED);
    if (style == CROSSHAIR_ORIGINAL || !ok_end(g_jogador) || !ok_end(sight) ||
        rd32(g_jogador + 5208) != 1 || g_vsync_count - g_pc_em_jogo_vs > 2 ||
        !rd32(sight) || !rd32(sight + 4) || !rd32(sight + 8) || !rd32(sight + 12) || !rd32(sight + 20))
        return 0;
    if (style == CROSSHAIR_OFF) return 1;

    uint32_t x, y;
    if (g_shoulder_aim) {
        if (!shoulder_is_aiming()) return 0;
        x = SHOULDER_AIM_X;
        y = SHOULDER_AIM_Y;
    } else {
        if (!g_aim_object || g_vsync_count - g_aim_update > 2) return 0;
        x = rd32(g_aim_object + 856);
        y = rd32(g_aim_object + 860);
        if (x >= 640 || y >= 480) return 0;
    }

    // Widen on movement, a new aim or a shot. The visual focus has no gameplay effect.
    const unsigned long now = g_vsync_count;
    static uint32_t last_x, last_y, last_shot;
    static float last_yaw, last_pitch;
    const uint32_t shot = rd32(SHOULDER_SHOT_STATE + 808);
    if (now - __atomic_load_n(&crosshair_draw_tick, __ATOMIC_RELAXED) > 2 ||
        (g_mod_cmd & CMD_DIRECOES) || shoulder_strafe_dir || shot != last_shot ||
        (g_shoulder_aim && (shoulder_yaw != last_yaw || shoulder_pitch != last_pitch)) ||
        x != last_x || y != last_y)
        crosshair_focus_tick = now;
    last_x = x;
    last_y = y;
    last_yaw = shoulder_yaw;
    last_pitch = shoulder_pitch;
    last_shot = shot;
    const unsigned long focus = now - crosshair_focus_tick;
    __atomic_store_n(&crosshair_frame, (1u << 31) | x | (y << 10) | ((focus < 24 ? focus : 24) << 19), __ATOMIC_RELAXED);
    __atomic_store_n(&crosshair_draw_tick, now, __ATOMIC_RELAXED);
    return 1;
}

// ---- the title menus, drawn by the port (menu_imgui.cpp) and driven by the mouse ----
// open_game (the title task) updates at 0x1B7588 (vfunc_8, a0 = the task). Its screen is a selector at +0x79C
// (+0 value, +4 min, +8 max, +0xC changed, +0x10 previous), its fade phase one at +0x7B0 (input only at 1) and its
// cursor one at +0x7C4. Screens: 17 PRESS START, 20 LOAD GAME / NEW GAME / OPTION, 22 EASY / NORMAL / HARD.
// A click is not a pad press: the port does what the screen's own handler does when it reads a press
// (0x1B7B68, 0x1B7E80, 0x1B8190), with the same sounds (0x16FDA0 move, 0x16FDFC decide, 0x16FE58 back).
volatile int g_titulo_estado = -1, g_titulo_pronto, g_titulo_fase, g_titulo_cursor, g_titulo_min, g_titulo_max;
volatile unsigned long g_titulo_v;           // VSync of the title's last update
volatile int g_titulo_cmd;                   // pointer -> title: (kind << 8) | entry; kinds TITULO_*
volatile unsigned int g_pc_menu_held, g_pc_menu_pressed;
volatile unsigned int g_pc_abre_menu;

// The game dispatches menu commands as pressed, repeated and held words.
// Keyboard commands enter those words directly, after physical-pad decoding.
static void pc_menu_palavras(uint32_t palavras[3])
{
    static unsigned long quadro = (unsigned long)-1;
    static unsigned duracao[4];
    static uint32_t cache[3];
    if (quadro != g_vsync_count)
    {
        quadro = g_vsync_count;
        cache[2] = __atomic_load_n(&g_pc_menu_held, __ATOMIC_ACQUIRE);
        cache[0] = __atomic_exchange_n(&g_pc_menu_pressed, 0, __ATOMIC_ACQ_REL);
        cache[1] = cache[0];
        for (int i = 0; i < 4; ++i)
        {
            const uint32_t bit = PC_UI_UP << i;
            if (!(cache[2] & bit) || (cache[0] & bit)) duracao[i] = 0;
            else if (++duracao[i] >= 18 && (duracao[i] - 18) % 5 == 0) cache[1] |= bit;
        }
    }
    memcpy(palavras, cache, sizeof cache);
}

static void pc_menu_despacha(Ctx* c)
{
    uint32_t palavras[3];
    pc_menu_palavras(palavras);
    for (int i = 0; i < 3; ++i) c->r[5 + i].uw |= palavras[i];
}

unsigned pc_menu_abre_consume(void)
{
    return __atomic_exchange_n(&g_pc_abre_menu, 0, __ATOMIC_ACQ_REL);
}

void f_0016FDA0(Ctx* c); void f_0016FDFC(Ctx* c); void f_0016FE58(Ctx* c);
static void titulo_som(Ctx* c, void (*fn)(Ctx*))
{
    Ctx q = *c;
    q.r[29].d = (int64_t)(int32_t)((c->r[29].uw - 512u) & ~15u);
    q.r[31].d = 0;
    fn(&q);
}
static int titulo_sel(uint32_t s, int v)
{   // a selector set the way the game sets one (out of its range: left alone)
    if (v < (int)rd32(s + 4) || v > (int)rd32(s + 8)) return 0;
    const uint32_t antes = rd32(s);
    wr32(s + 0x10, antes); wr32(s + 0xC, antes != (uint32_t)v); wr32(s, (uint32_t)v);
    return 1;
}
// ---- The memory card check at boot (the title task's state 5, 0x1B5C94; a1 = &command word): +0x7D8 its phase
// (1 checking, 3 asking, 4 answered), +0x9E0 1 = the card holds no save of this game ("start anyway?"), +0x9DC the
// answer (0 NO, the default: check again / 1 YES: go on without the save). Decide reads bit 21 of a1's word.
volatile int g_cartao_fase, g_cartao_modo, g_cartao_sim;
volatile unsigned long g_cartao_v;
volatile int g_cartao_cmd;   // pointer -> the question: (kind << 8) | 1 YES / 0 NO
static void cartao_gancho(Ctx* c, uint32_t o)
{
    const uint32_t palavra = c->r[5].uw;
    const int fase = (int)rd32(o + 0x7D8);
    const int cmd = __atomic_exchange_n(&g_cartao_cmd, 0, __ATOMIC_ACQ_REL);
    if (cmd && fase == 3)
    {
        const int tipo = cmd >> 8, item = cmd & 1;
        if ((tipo == TITULO_SOBRE || tipo == TITULO_DECIDE) && (int)rd32(o + 0x9DC) != item)
        {   wr32(o + 0x9DC, (uint32_t)item); if (tipo == TITULO_SOBRE) titulo_som(c, f_0016FDA0); }
        if (tipo == TITULO_DECIDE && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 21);
    }
    g_cartao_fase = fase; g_cartao_modo = (int)rd32(o + 0x9E0); g_cartao_sim = rd32(o + 0x9DC) ? 1 : 0;
    __atomic_store_n(&g_cartao_v, g_vsync_count, __ATOMIC_RELEASE);
}
// the port draws the check and the question (gs_gl.c hides the game's screen, menu_imgui.cpp imgui_cartao); a question
// other than "no save data" (+0x9E0 0: not reachable with the port's card folder) keeps the game's screen
int cartao_nativo(void)
{
    if (g_titulo_estado != 5 || g_vsync_count - __atomic_load_n(&g_cartao_v, __ATOMIC_ACQUIRE) > 4) return 0;
    const int f = g_cartao_fase;
    return (f != 3 && f != 4) || g_cartao_modo == 1;
}
static void titulo_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw;
    if (!ok_end(o) || !ok_end(o + 0x9C0)) return;
    const int est = (int)rd32(o + 0x79C), fase = (int)rd32(o + 0x7B0);
    if (est != 26)
    {
        uint32_t palavras[3];
        pc_menu_palavras(palavras);
        // The title's arguments point to the dispatcher stack words.
        for (int i = 0; i < 3; ++i)
        {
            const uint32_t p = c->r[5 + i].uw;
            if (palavras[i] && ok_end(p)) wr32(p, rd32(p) | palavras[i]);
        }
    }
    int cmd = __atomic_exchange_n(&g_titulo_cmd, 0, __ATOMIC_ACQ_REL);
    if(est!=20)title_extra=0;
    if(est==20 && fase==0 && ok_end(c->r[5].uw) && ok_end(c->r[6].uw)){
        const uint32_t pressed=rd32(c->r[5].uw), repeat=rd32(c->r[6].uw);
        const unsigned arrows=(pressed|repeat)&(PC_UI_UP|PC_UI_DOWN);
        const int dir=arrows==PC_UI_DOWN?1:arrows==PC_UI_UP?-1:0;
        const int confirm=(pressed&(PC_UI_CONFIRM|PC_UI_START)) ? title_extra : 0;
        if(confirm || dir){
            for(int i=5;i<=7;i++){
                uint32_t p=c->r[i].uw;
                if(ok_end(p))wr32(p,rd32(p)&~(PC_UI_UP|PC_UI_DOWN|PC_UI_CONFIRM|PC_UI_START|CMD_TIRO));
            }
            wr32(o+0x96C,0);
            if(confirm){
                extern void title_open_extra(int item);
                cmd=0;
                titulo_som(c,f_0016FDFC);
                title_open_extra(confirm);
            }else{
                int first=(int)rd32(o+0x7C8),cur=(int)rd32(o+0x7C4);
                int next=(title_extra?title_extra:cur)+dir;
                if(next<first)next=TITLE_QUIT;
                if(next>TITLE_QUIT)next=first;
                int was=title_extra;
                title_extra=next>=TITLE_JOURNAL ? next : 0;
                cmd=title_extra?0:((TITULO_SOBRE<<8)|next);
                if(title_extra || (was && next==cur))titulo_som(c,f_0016FDA0);
            }
        }
    }
    const int pronto = (est == 17 && fase == 1) || (est == 20 && fase == 0) || est == 22;   // the phases that read the pad
    if (cmd && pronto)
    {
        const int tipo = cmd >> 8, item = cmd & 0xFF, cur = (int)rd32(o + 0x7C4);
        wr32(o + 0x96C, 0);   // the pointer counts as the player being there: no attract demo
        if (est == 17 && tipo == TITULO_DECIDE)
        {
            if (titulo_sel(o + 0x79C, 0x12))
            {
                titulo_som(c, f_0016FDFC);
            }
        }
        else if (est == 20 && (tipo == TITULO_SOBRE || tipo == TITULO_DECIDE))
        {
            const int alvo = item == 0xFF ? cur : item;
            if (alvo != cur && titulo_sel(o + 0x7C4, alvo) && tipo == TITULO_SOBRE) titulo_som(c, f_0016FDA0);
            if (tipo == TITULO_DECIDE && (int)rd32(o + 0x7C4) == alvo)
            {
                static const int prox[3] = { 0x17, 0x15, 0x19 };   // LOAD GAME, NEW GAME, OPTION
                titulo_som(c, f_0016FDFC);
                if (alvo >= 0 && alvo < 3) titulo_sel(o + 0x79C, prox[alvo]);
            }
        }
        else if (est == 22)
        {
            const int alvo = item == 0xFF ? cur : item;
            if ((tipo == TITULO_SOBRE || tipo == TITULO_DECIDE) && alvo != cur && titulo_sel(o + 0x7C4, alvo))
            {   wr32(o + 0x980, rd32(0x295258)); wr32(o + 0x984, 0); if (tipo == TITULO_SOBRE) titulo_som(c, f_0016FDA0); }
            if (tipo == TITULO_DECIDE && (int)rd32(o + 0x7C4) == alvo)
            {
                titulo_som(c, f_0016FDFC);
                wr32(o + 0x9A8, (uint32_t)alvo); wr32(0x2DE14C, (uint32_t)alvo);
                titulo_sel(o + 0x79C, 0x1B);
                for (int i = 0; i < 10; i++) wr32(0x29DB10 + 4 * i, 0xFFFFFFFFu);
                wr32(o + 0x9B8, 1);
            }
            else if (tipo == TITULO_VOLTA)
            {   titulo_som(c, f_0016FE58); titulo_sel(o + 0x79C, 0x12); }
        }
    }
    if (est == 5) cartao_gancho(c, o);
    // Observe the committed transition for both native pad and port input.
    if(g_titulo_estado==22 && rd32(o+0x79C)==27){
        extern void audio_title_confirm(void);
        audio_title_confirm();
    }
    g_titulo_estado = (int)rd32(o + 0x79C); g_titulo_fase = (int)rd32(o + 0x7B0);
    { extern volatile int g_carga_viu_lista; if (g_titulo_estado != 24) g_carga_viu_lista = 0; }
    { const int e2 = g_titulo_estado, f2 = g_titulo_fase; g_titulo_pronto = (e2 == 17 && f2 == 1) || (e2 == 20 && f2 == 0) || e2 == 22; }
    g_titulo_cursor = (int)rd32(o + 0x7C4); g_titulo_min = (int)rd32(o + 0x7C8); g_titulo_max = (int)rd32(o + 0x7CC);
    __atomic_store_n(&g_titulo_v, g_vsync_count, __ATOMIC_RELEASE);
    {   static int lg = -1, ant = -99, fant = -99; if (lg < 0) lg = getenv("RDA_TITULO_LOG") != NULL;
        if (lg && (g_titulo_estado != ant || g_titulo_fase != fant))
            fprintf(stderr, "[titulo] v%lu estado %d fase %d cursor %d (%d..%d)\n", g_vsync_count, g_titulo_estado, g_titulo_fase, g_titulo_cursor, g_titulo_min, g_titulo_max),
            ant = g_titulo_estado, fant = g_titulo_fase; }
}
// the port draws the title's menu (the game's text stays hidden): PRESS START, the main menu, the difficulty
int titulo_nativo(void)
{
    const int e = g_titulo_estado;
    if (g_vsync_count - __atomic_load_n(&g_titulo_v, __ATOMIC_ACQUIRE) > 4) return 0;
    return e == 17 || e == 18 || e == 19 || e == 20 || e == 21 || e == 22;
}

// ---- Load Games (the title's LOAD GAME list), drawn by the port ----
// menu_save (vtable 0x2F7628 at +0x798) updates at 0x1A9CD0 (vfunc_8: a0 = the menu, a1 = &the menu's command word for
// this call: bit 21 decide, 22 back, 16/17 up/down, 18/19 left/right, 25 start; 0x1C6A90 copies the words onto its
// stack, so a bit set here reaches this one call only). +0x97C mode (0x10 load, 8 save), +0x95C 1 = the list,
// +0x930 slot cursor (+4 min, +8 max = 6: seven slots; +0xC changed, +0x10 previous), +0x944 1 = "Will you load
// this data?" open, +0x948 1 YES / 0 NO. Slot i holds data when the word at 0x29DC80 + 0x130C + i * 12 is >= 0.
volatile int g_carga_viu_lista;   // since the title entered Load Games (24): 0 list not up yet (checking the card), 1 list up, 2 list up with YES chosen (loading)
volatile int g_carga_cursor, g_carga_prompt, g_carga_sim, g_carga_max, g_carga_slots;
volatile unsigned long g_carga_v;
volatile int g_carga_cmd;   // pointer -> list: (kind << 8) | entry (0..6 a slot, 0x10 | 1 YES, 0x10 | 0 NO)
volatile int g_carga_modo = 0x10;   // the list's mode: 0x10 load (the title), 8 save (a save point in play)
volatile unsigned long g_salvar_v;  // last VSync the save list (mode 8) ran, in any phase
static unsigned long g_salvar_entrada_v;   // the last VSync the list read its input (carga_gancho)
static void carga_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw;
    if (!ok_end(o) || !ok_end(o + 0x980)) return;
    {   // test (RDA_SALVAR_TESTE=1): the title's LOAD GAME list behaves as the save list (mode 8), to see the save screen
        static int t = -1; if (t < 0) t = getenv("RDA_SALVAR_TESTE") != NULL;
        if (t && rd32(o + 0x97C) == 0x10) wr32(o + 0x97C, 8);
    }
    const uint32_t modo = rd32(o + 0x97C);
    g_salvar_entrada_v = g_vsync_count;
    {   // RDA_CARGA_LOG=1: the list's state whenever it changes, and every command word with a button in it
        static int lg = -1; static uint32_t ant[6]; if (lg < 0) lg = getenv("RDA_CARGA_LOG") != NULL;
        const uint32_t ag[6] = { modo, rd32(o + 0x95C), rd32(o + 0x964), rd32(o + 0x930), rd32(o + 0x944), rd32(o + 0x948) };
        const uint32_t pw = ok_end(palavra) ? rd32(palavra) : 0;
        if (lg && (memcmp(ag, ant, sizeof ag) || (pw & 0x27F0000)))
            fprintf(stderr, "[carga] v%lu modo %X lista %u fase %d cursor %d prompt %u sim %u palavra %08X\n", g_vsync_count, ag[0], ag[1], (int)ag[2], (int)ag[3], ag[4], ag[5], pw),
            memcpy(ant, ag, sizeof ag);
    }
    const int salvar_agora = g_vsync_count - __atomic_load_n(&g_titulo_v, __ATOMIC_ACQUIRE) > 4;   // in play (not the title)
    if ((modo >= 8 && modo <= 0xC) || (modo >= 5 && modo <= 7 && salvar_agora))
    {   // saving (5..7: the card checked before the list) (a save point in play, or the clear data after the ending's RESULTS): 8 the list, 9-B writing, C
        // "Saving the data complete. Press START" -- the same list, drawn by the port as SAVE GAME. Stamped in every phase, so the
        // port's panel stays up while the card is checked and written (the game's own art never shows through).
        if (g_vsync_count - __atomic_load_n(&g_salvar_v, __ATOMIC_ACQUIRE) > 30) g_carga_viu_lista = 0;   // a new visit
        __atomic_store_n(&g_salvar_v, g_vsync_count, __ATOMIC_RELEASE);
        static int lg = -1; if (lg < 0) lg = getenv("RDA_SALVAR_LOG") != NULL;
        if (lg && g_vsync_count % 20 == 0)
            fprintf(stderr, "[salvar] v%lu lista %u fase %d cursor %d prompt %u sim %u\n", g_vsync_count, rd32(o + 0x95C),
                    (int)rd32(o + 0x964), (int)rd32(o + 0x930), rd32(o + 0x944), rd32(o + 0x948));
    }
    g_carga_modo = modo >= 5 && modo <= 7 && salvar_agora ? 8 : (int)modo;
    if (modo == 0xC && rd32(o + 0x95C) == 1)
    {   // saved: the game waits for START only; decide (cross, Enter, a click) leaves too
        const int cmd = __atomic_exchange_n(&g_carga_cmd, 0, __ATOMIC_ACQ_REL);
        if (ok_end(palavra) && ((rd32(palavra) & (1u << 21 | 1u << 22)) || (cmd >> 8) == TITULO_DECIDE || (cmd >> 8) == TITULO_VOLTA))
            wr32(palavra, rd32(palavra) | 1u << 25);
        g_carga_prompt = 0;
        __atomic_store_n(&g_carga_v, g_vsync_count, __ATOMIC_RELEASE);
        return;
    }
    if ((modo != 0x10 && modo != 8) || rd32(o + 0x95C) != 1 || (int)rd32(o + 0x964) >= 2) return;
    const int cmd = __atomic_exchange_n(&g_carga_cmd, 0, __ATOMIC_ACQ_REL);
    const int prompt = rd32(o + 0x944) == 1, cur = (int)rd32(o + 0x930);
    if (cmd)
    {
        const int tipo = cmd >> 8, item = cmd & 0xFF;
        const int sim_nao = (item & 0xF0) == 0x10, slot_ok = item >= 0 && item <= (int)rd32(o + 0x938) && item >= (int)rd32(o + 0x934);
        if (tipo == TITULO_SOBRE)
        {
            if (!prompt && !sim_nao && slot_ok && item != cur) { titulo_sel(o + 0x930, item); titulo_som(c, f_0016FDA0); }
            else if (prompt && sim_nao && (int)rd32(o + 0x948) != (item & 1)) { wr32(o + 0x948, item & 1); titulo_som(c, f_0016FDA0); }
        }
        else if (tipo == TITULO_DECIDE && ok_end(palavra))
        {
            int ok = 0;
            if (!prompt && !sim_nao && slot_ok) { if (item != cur) titulo_sel(o + 0x930, item); ok = 1; }
            else if (prompt && sim_nao) { wr32(o + 0x948, item & 1); ok = 1; }
            if (ok) wr32(palavra, rd32(palavra) | 1u << 21);
        }
        else if (tipo == TITULO_VOLTA && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 22);
    }
    int slots = 0;
    for (int i = 0; i < 7; i++) if ((int)rd32(0x29DC80 + 0x130C + i * 12) >= 0) slots |= 1 << i;
    g_carga_slots = slots; g_carga_max = (int)rd32(o + 0x938);
    g_carga_cursor = (int)rd32(o + 0x930); g_carga_prompt = rd32(o + 0x944) == 1; g_carga_sim = (int)rd32(o + 0x948);
    g_carga_viu_lista = rd32(o + 0x944) == 1 && rd32(o + 0x948) == 1 ? 2 : 1;   // 2: YES was up (the list ends by loading)
    __atomic_store_n(&g_carga_v, g_vsync_count, __ATOMIC_RELEASE);
}
// ---- The pickup question (GET ITEM: "Will you take ...?", "Throw away your handgun bullets and pick up this
// ammo?"): get_item (vtable 0x2F7B58) updates at 0x1C3F10 (vfunc_8: a0 = the screen, a1 = &the command word of this
// call; decide bit 21, back 22, left 18, right 19). +0xFB4 != 0 closing, +0xFB0 1 the item's model loading, +0x79C its
// state: 0 the question, 3 a message first (decide sets +0x10E4 = 1, then the question). +0x10E0 the answer: 1 YES
// (left), 0 NO (right, the default). Decide on YES takes the item (state 1), on NO leaves it (state 2); back leaves it.
// The screen's frame, headings and Menu Select are the port's (gs_gl.c draw_pega_panels, menu_imgui.cpp imgui_pega);
// the item's model, the message and YES / NO stay the game's (its YES in green), the pointer finds them (win_main.c
// pega_em). +0x10E8 the ammo boxes carried (LIMIT), +0x10F4 the item's id.
volatile int g_pega_sim, g_pega_caixas, g_pega_item;
volatile unsigned long g_pega_v, g_pega_tela_v;
static unsigned long g_pega_entrada_v;   // the last VSync get_item read its input (pega_gancho)
volatile int g_pega_cmd;   // pointer -> the screen: (kind << 8) | 1 YES / 0 NO (decide / back also answer its messages)
static void pega_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw;
    if (!ok_end(o) || !ok_end(o + 0x1100)) return;
    const int est = (int)rd32(o + 0x79C);
    const int pergunta = rd32(o + 0xFB4) == 0 && rd32(o + 0xFB0) != 1 && (est == 0 || (est == 3 && rd32(o + 0x10E4) == 1));
    {   static int lg = -1, ant = -99; if (lg < 0) lg = getenv("RDA_PEGA_LOG") != NULL;
        const int k = est << 12 | (int)rd32(o + 0x10E0) << 8 | (int)rd32(o + 0x10E4) << 4 | (int)rd32(o + 0xFB0) << 2 | pergunta;
        if (lg && k != ant) fprintf(stderr, "[pega] v%lu estado %d sim %u msg %u pergunta %d fb0 %u fb4 %u item %u\n", g_vsync_count, est,
                                    rd32(o + 0x10E0), rd32(o + 0x10E4), pergunta, rd32(o + 0xFB0), rd32(o + 0xFB4), rd32(o + 0x10F4)), ant = k; }
    g_pega_caixas = (int)rd32(o + 0x10E8); g_pega_item = (int)rd32(o + 0x10F4);
    __atomic_store_n(&g_pega_tela_v, g_vsync_count, __ATOMIC_RELEASE);
    g_pega_entrada_v = g_vsync_count;
    if (ok_end(palavra))
    {   // the keyboard (E / Space / Enter decide, Esc back, A / D or arrows YES / NO): get_item is not called through
        // the command dispatcher (0x1C6A90), so its word gets the keyboard's presses here
        uint32_t palavras[3];
        pc_menu_palavras(palavras);
        const uint32_t k = palavras[0] & (PC_UI_CONFIRM | PC_UI_BACK | PC_UI_LEFT | PC_UI_RIGHT);
        if (k) wr32(palavra, rd32(palavra) | k);
    }
    const int cmd = __atomic_exchange_n(&g_pega_cmd, 0, __ATOMIC_ACQ_REL);
    if (cmd && !pergunta && rd32(o + 0xFB4) == 0 && rd32(o + 0xFB0) != 1 && ok_end(palavra))
    {   // a message ("... taken.", "You cannot carry any more."): a click goes on, as the game's X
        const int tipo = cmd >> 8;
        if (tipo == TITULO_DECIDE) wr32(palavra, rd32(palavra) | 1u << 21);
        else if (tipo == TITULO_VOLTA) wr32(palavra, rd32(palavra) | 1u << 22);
    }
    if (!pergunta) return;
    if (cmd)
    {
        const int tipo = cmd >> 8, item = cmd & 1;
        if ((tipo == TITULO_SOBRE || tipo == TITULO_DECIDE) && (int)rd32(o + 0x10E0) != item)
        {   wr32(o + 0x10E0, (uint32_t)item); if (tipo == TITULO_SOBRE) titulo_som(c, f_0016FDA0); }
        if (tipo == TITULO_DECIDE && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 21);
        else if (tipo == TITULO_VOLTA && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 22);
    }
    g_pega_sim = rd32(o + 0x10E0) == 1;
    __atomic_store_n(&g_pega_v, g_vsync_count, __ATOMIC_RELEASE);
}
// classic mode: the game's own GET ITEM, file reader or floor map is up. The game still hands the player commands
// there, so without this the keys and clicks stayed player actions (E did not answer YES / NO, pages did not turn).
volatile unsigned long g_tela_classica_v;
int tela_classica(void) { const unsigned long v = __atomic_load_n(&g_tela_classica_v, __ATOMIC_ACQUIRE); return v && g_vsync_count - v <= 4; }
// get_item's other per-frame function (vfunc_4 0x1C43D4): it runs while the screen is up even when vfunc_8 (its
// input, pega_gancho) does not, e.g. while a weapon's or a key's model comes in and while the screen closes. Without
// it the port's frame went away and the game's wooden GET ITEM showed (weapons, keys, key items).
static void pega_tela_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw;
    if (!ok_end(o) || !ok_end(o + 0x1100) || rd32(o + 0x798) != 0x2F7B58u) return;
    {   static int lg = -1; static unsigned long ant; if (lg < 0) lg = getenv("RDA_PEGA_LOG") != NULL;
        if (lg && g_vsync_count - g_pega_entrada_v > 1 && g_vsync_count != ant)
            fprintf(stderr, "[pega] v%lu tela sem entrada: estado %u fb0 %u fb4 %u item %u\n", g_vsync_count, rd32(o + 0x79C), rd32(o + 0xFB0), rd32(o + 0xFB4), rd32(o + 0x10F4)), ant = g_vsync_count; }
    __atomic_store_n(&g_pega_tela_v, g_vsync_count, __ATOMIC_RELEASE);
}
int pega_pergunta(void) { const unsigned long v = __atomic_load_n(&g_pega_v, __ATOMIC_ACQUIRE); return v && g_vsync_count - v <= 4; }
// the GET ITEM screen is up (any state: the question, its messages, the model loading, closing)
int pega_visivel(void) { const unsigned long v = __atomic_load_n(&g_pega_tela_v, __ATOMIC_ACQUIRE); return v && g_vsync_count - v <= 4; }
// menu_save's per-frame function (vfunc_4 0x1AA7B8): it runs while the screen fades in and out, when its input
// (vfunc_8, carga_gancho) does not; without this the game's own Save Games art showed for a few frames at both ends.
static void salvar_tela_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw;
    if (!ok_end(o) || !ok_end(o + 0x980) || rd32(o + 0x798) != 0x2F7628u) return;
    const uint32_t modo = rd32(o + 0x97C);
    {   static int lg = -1; static unsigned long ant; if (lg < 0) lg = getenv("RDA_SALVAR_LOG") != NULL;
        if (lg && g_vsync_count - g_salvar_entrada_v > 1 && g_vsync_count != ant)
            fprintf(stderr, "[salvar] v%lu tela sem entrada: modo %X lista %u fase %d\n", g_vsync_count, modo, rd32(o + 0x95C), (int)rd32(o + 0x964)), ant = g_vsync_count; }
    // 5..7: the memory card checked before the list (in play only: the title's Load Games has its own rules)
    const int no_titulo = g_vsync_count - __atomic_load_n(&g_titulo_v, __ATOMIC_ACQUIRE) <= 4;
    if ((modo >= 8 && modo <= 0xC) || (modo >= 5 && modo <= 7 && !no_titulo))
    {
        if (g_vsync_count - __atomic_load_n(&g_salvar_v, __ATOMIC_ACQUIRE) > 30) g_carga_viu_lista = 0;   // a new visit
        if (modo < 8) g_carga_modo = 8;   // the panel says SAVE GAME / CHECKING SAVE DATA... (not the title's LOAD)
        __atomic_store_n(&g_salvar_v, g_vsync_count, __ATOMIC_RELEASE);
    }
}
static int salvar_ativo(void) { return g_vsync_count - __atomic_load_n(&g_salvar_v, __ATOMIC_ACQUIRE) <= 4; }
int carga_nativa(void)
{
    if (g_vsync_count - __atomic_load_n(&g_carga_v, __ATOMIC_ACQUIRE) > 4) return 0;
    if (salvar_ativo()) return 1;   // the save list, in play
    return g_titulo_estado == 24 && g_vsync_count - __atomic_load_n(&g_titulo_v, __ATOMIC_ACQUIRE) <= 4;
}
// Load Games before its list is up (the memory card check) or after it went (loading the save, the fade out): the
// game draws its own screen then, so the port keeps its panel up with a message (gs_gl.c, menu_imgui.cpp imgui_carga)
int carga_ocupada(void)
{
    if (salvar_ativo()) return !carga_nativa();   // saving: checking the card, asking, writing
    return g_titulo_estado == 24 && g_vsync_count - __atomic_load_n(&g_titulo_v, __ATOMIC_ACQUIRE) <= 4 && !carga_nativa();
}
// the title fading out after a choice (23 to Load Games, 25 to OPTION, 27 to a new game): its menu text stays hidden
int titulo_saindo(void)
{
    const int e = g_titulo_estado;
    // (the title task stops running once it hands over, so its last state counts for the fade's length, 1.5 s at most)
    return g_vsync_count - __atomic_load_n(&g_titulo_v, __ATOMIC_ACQUIRE) <= 90 && (e == 23 || e == 25 || e == 27);
}
// a screen change between two of the port's screens: the pointer stays, clicks do nothing
int opt_nativa(void);
// OPTION fading out after EXIT (its list stops updating): its screen stays the port's until the title is back
int opt_saindo(void)
{
    extern volatile unsigned long g_opt_v;
    const unsigned long d = g_vsync_count - __atomic_load_n(&g_opt_v, __ATOMIC_ACQUIRE);
    extern volatile int g_inventario_aberto;
    return (g_titulo_estado == 26 || g_inventario_aberto) && d > 4 && d <= 90;
}
int inv_saindo(void), mv_visivel(void), fv_visivel(void), mv_nativo(void), fv_nativo(void);
int ui_transicao(void)
{
    return titulo_saindo() || carga_ocupada() || opt_saindo() || inv_saindo() ||
           (mv_visivel() && !mv_nativo()) || (fv_visivel() && !fv_nativo());
}

// ---- OPTION (the title's options list), drawn by the port ----
// menu_opt (vtable 0x2F7918 at +0x798) updates at 0x1BB650 (vfunc_8: a0 = the menu, a1 = &command word of this call,
// copied to +0xADC; the same bits as menu_save). +0x79C its screen (0 = the list; the others are AIM ADJUSTMENT,
// GUNCON 2, CONTROLLER, MONITOR, SCREEN, which stay the game's). The list is a ring of entry ids at +0x7EC (+0x48
// count, +0x40 the top entry's id, +0x44 the bottom's): the chosen entry is the ring's first, up/down rotate it.
// Ids: 0 AIM ADJUSTMENT, 1 GUNCON 2 BUTTON SETTINGS, 2 CONTROLLER SETTINGS, 4 MONITOR TUNING, 5 SCREEN ADJUSTMENT,
// 8 SOUND (0x2DDFA0: 0 stereo, 1 mono), 6 VIBRATION (0x2DDFB4), 9 MOVIE CAPTION (0x2DDFB8), 13 EXIT. Left/right
// change the three values.
volatile int g_opt_ids[16], g_opt_n, g_opt_atual, g_opt_som, g_opt_vib, g_opt_leg;
volatile int g_opt_perg = 1;   // RESTART's question (screen 6): +0xAC4, 0 YES / 1 NO
volatile int g_opt_tela, g_opt_tipo, g_opt_tipo_max, g_opt_sub_foco;   // the screen (0 list, 1 GUNCON 2, 2 CONTROLLER, 4 MONITOR) and the button type shown
volatile unsigned long g_opt_v;
volatile int g_opt_cmd;   // (kind << 8) | id; kinds TITULO_SOBRE, TITULO_DECIDE, TITULO_VOLTA, OPT_ESQ, OPT_DIR
volatile int g_opt_keybinds_pedido;
static int opt_gira(uint32_t anel, int n, int id)
{   // rotate the ring until the entry id is first (the order stays the game's)
    for (int k = 0; k < n; k++)
    {
        if ((int)rd32(anel) == id) return 1;
        const uint32_t p = rd32(anel);
        for (int i = 0; i < n - 1; i++) wr32(anel + 4 * i, rd32(anel + 4 * i + 4));
        wr32(anel + 4 * (n - 1), p);
    }
    return (int)rd32(anel) == id;
}
// Replace the CRT-only AIM ADJUSTMENT with a virtual row even before the first gun report. Remove
// SCREEN ADJUSTMENT (moves the picture on a TV through the GS display offset, which the port's output does not use).
static void opt_poda(uint32_t anel)
{
    int n = (int)rd32(anel + 0x48);
    for (int i = 0; i < n; )
    {
        const int id = (int)rd32(anel + 4 * i);
        if (id != 0 && id != 5) { i++; continue; }
        if ((int)rd32(anel + 0x40) == id) wr32(anel + 0x40, rd32(anel + 4 * ((i + 1) % n)));   // the top entry: the next one
        if ((int)rd32(anel + 0x44) == id) wr32(anel + 0x44, rd32(anel + 4 * ((i + n - 1) % n)));   // the bottom one: the previous one
        for (int k = i; k < n - 1; k++) wr32(anel + 4 * k, rd32(anel + 4 * k + 4));
        n--; wr32(anel + 0x48, (uint32_t)n);
    }
}
static void opt_sub(Ctx* c, uint32_t o, uint32_t palavra, int tela)
{   // GUNCON 2 / CONTROLLER (a button type, left/right) and MONITOR TUNING: any decide leaves, as the game's any button
    // (the sub-screens read decide from a1's word but left / right from a2's, the held-with-repeat word)
    const int cmd = __atomic_exchange_n(&g_opt_cmd, 0, __ATOMIC_ACQ_REL);
    const uint32_t repete = c->r[6].uw;
    if (cmd)
    {
        const int tipo = cmd >> 8;
        if ((tipo == TITULO_DECIDE || tipo == TITULO_VOLTA) && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 21);
        else if (tela != 4 && (tipo == OPT_ESQ || tipo == OPT_DIR) && ok_end(repete))
            wr32(repete, rd32(repete) | (tipo == OPT_ESQ ? 1u << 18 : 1u << 19));
    }
    const uint32_t sel = tela == 1 ? o + 0x7C4 : o + 0x7D8;
    g_opt_tipo = (int)rd32(sel); g_opt_tipo_max = (int)rd32(sel + 8);
    g_opt_tela = tela;
    __atomic_store_n(&g_opt_v, g_vsync_count, __ATOMIC_RELEASE);
}
static void opt_pergunta(Ctx* c, uint32_t o, uint32_t palavra)
{   // RESTART (in play): "quit the game and go back to the title screen?" (0x1BF97C, a0 = the menu, reads a1's word):
    // +0xAC4 0 YES / 1 NO; decide on YES leaves to the title, on NO (or back) returns to the list
    const int cmd = __atomic_exchange_n(&g_opt_cmd, 0, __ATOMIC_ACQ_REL);
    if (cmd)
    {
        const int tipo = cmd >> 8, item = cmd & 0xFF, sel = (int)rd32(o + 0xAC4);
        if ((tipo == TITULO_SOBRE || tipo == TITULO_DECIDE) && (item == 0 || item == 1) && item != sel)
        {   wr32(o + 0xAC4, (uint32_t)item); if (tipo == TITULO_SOBRE) titulo_som(c, f_0016FDA0); }
        if (tipo == TITULO_DECIDE && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 21);
        else if (tipo == TITULO_VOLTA && ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 22);
    }
    g_opt_perg = (int)rd32(o + 0xAC4) ? 1 : 0;
    g_opt_tela = 6;
    __atomic_store_n(&g_opt_v, g_vsync_count, __ATOMIC_RELEASE);
}
// The port's own rows in the list, after MOVIE CAPTIONS: MASTER VOLUME, MUSIC, SOUND EFFECTS (ids OPT_VOL_ID + 0..2;
// the same values as F1 -> Audio, win_main.c). The game does not know them: while one is chosen (s_opt_vol) the ring
// stays on its entry and the port takes up / down / left / right / decide out of the command words and handles them;
// down on MOVIE CAPTIONS and up on the entry after it step into the rows. RDA_OPT_VOL_ANTIGO=1: without them.
int opt_vol_muda(int qual, int delta);   // win_main.c: 1 if the value changed
static int s_opt_vol;
static int costume_focus;
unsigned g_costume_toggle;

// Virtual list inside title Options. Keep the PS2 cursor on the parent menu.
static int costume_input(Ctx* c, uint32_t word, uint32_t repeat, int cmd)
{
    const unsigned pressed = ok_end(word) ? rd32(word) : 0;
    const unsigned held = ok_end(repeat) ? rd32(repeat) : 0;
    const unsigned consume = PC_UI_DIRECTIONS | PC_UI_CONFIRM | PC_UI_BACK | PC_UI_START;
    if (ok_end(word)) wr32(word, pressed & ~consume);
    if (ok_end(repeat)) wr32(repeat, held & ~consume);
    const int type = cmd >> 8, id = cmd & 255;
    const unsigned nav = pressed | held;
    const int old = costume_focus;
    if (id >= OPT_BRUCE_ID && id <= OPT_COSTUME_BACK) costume_focus = id;
    else if (nav & PC_UI_UP) costume_focus = old == OPT_BRUCE_ID ? OPT_COSTUME_BACK : old - 1;
    else if (nav & PC_UI_DOWN) costume_focus = old == OPT_COSTUME_BACK ? OPT_BRUCE_ID : old + 1;
    const int choose = (pressed & (PC_UI_CONFIRM | PC_UI_START)) || type == TITULO_DECIDE;
    if (type == TITULO_VOLTA || (pressed & PC_UI_BACK) || (choose && costume_focus == OPT_COSTUME_BACK)) {
        costume_focus = 0;
        titulo_som(c, f_0016FDA0);
        return 0;
    }
    if (costume_focus != OPT_COSTUME_BACK &&
        (choose || (pressed & (PC_UI_LEFT | PC_UI_RIGHT)) || type == OPT_ESQ || type == OPT_DIR)) {
        __atomic_fetch_xor(&g_costume_toggle, 1u << (costume_focus - OPT_BRUCE_ID), __ATOMIC_RELEASE);
        titulo_som(c, f_0016FDA0);
    } else if (old != costume_focus) titulo_som(c, f_0016FDA0);
    g_opt_ids[0] = OPT_BRUCE_ID;
    g_opt_ids[1] = OPT_FONG_ID;
    g_opt_ids[2] = OPT_COSTUME_BACK;
    g_opt_n = 3;
    g_opt_atual = costume_focus;
    g_opt_tela = 0;
    __atomic_store_n(&g_opt_v, g_vsync_count, __ATOMIC_RELEASE);
    return 1;
}
static int opt_vol_ligado(void) { static int v = -1; if (v < 0) v = getenv("RDA_OPT_VOL_ANTIGO") == NULL; return v; }
static void opt_extra_teclas(Ctx* c, uint32_t anel, int n, uint32_t palavra, uint32_t repete, int primeiro, int ultimo)
{
    if (!ok_end(palavra)) return;
    int k9 = -1; for (int i = 0; i < n; i++) if ((int)rd32(anel + 4 * i) == 9) k9 = i;
    if (k9 < 0) { s_opt_vol = 0; return; }
    const int depois = (int)rd32(anel + 4 * ((k9 + 1) % n));
    const uint32_t w = rd32(palavra), rw = ok_end(repete) ? rd32(repete) : 0, ev = w | rw;
    const uint32_t CIMA = 1u << 16, BAIXO = 1u << 17, ESQ = 1u << 18, DIR = 1u << 19, DECIDE = 1u << 21;
    uint32_t tira = 0;
    if (s_opt_vol)
    {
        tira = CIMA | BAIXO | ESQ | DIR | DECIDE;
        const int q = s_opt_vol - OPT_VOL_ID;
        if (ev & CIMA) { if (s_opt_vol == primeiro) { s_opt_vol = 0; opt_gira(anel, n, 9); } else s_opt_vol--; titulo_som(c, f_0016FDA0); }
        else if (ev & BAIXO) { if (s_opt_vol == ultimo) { s_opt_vol = 0; opt_gira(anel, n, depois); } else s_opt_vol++; titulo_som(c, f_0016FDA0); }
        else if (s_opt_vol == OPT_GUN_ID)
        {
            if (w & (DECIDE | PC_UI_START)) __atomic_store_n(&g_gun_request, 1, __ATOMIC_RELEASE);
            tira |= PC_UI_START;
        }
        else if (s_opt_vol == OPT_COSTUMES_ID)
        {
            if (w & (DECIDE | PC_UI_START)) { costume_focus = OPT_BRUCE_ID; titulo_som(c, f_0016FDFC); }
            tira |= PC_UI_START;
        }
        else if (s_opt_vol == OPT_KEYBINDS_ID)
        {
            if (w & (DECIDE | PC_UI_START)) __atomic_store_n(&g_opt_keybinds_pedido, 1, __ATOMIC_RELEASE);
            tira |= PC_UI_START;
        }
        else if (ev & (ESQ | DIR)) { if (opt_vol_muda(q, ev & ESQ ? -5 : 5)) titulo_som(c, f_0016FDA0); }
    }
    else if ((int)rd32(anel) == 9 && (ev & BAIXO)) { s_opt_vol = primeiro; tira = BAIXO; titulo_som(c, f_0016FDA0); }
    else if ((int)rd32(anel) == depois && depois != 9 && (ev & CIMA)) { s_opt_vol = ultimo; tira = CIMA; titulo_som(c, f_0016FDA0); }
    if (tira) { wr32(palavra, w & ~tira); if (ok_end(repete)) wr32(repete, rw & ~tira); }
}
// A shortcut into the native restart question. Never synthesize a YES.
static unsigned long inv_return_at;
static int inv_return_phase;
static void opt_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw, anel = o + 0x7EC;
    if (!ok_end(o) || !ok_end(o + 0xAE0)) return;
    const int tela = (int)rd32(o + 0x79C);
    { static int lg = -1; if (lg < 0) lg = getenv("RDA_OPT_LOG") != NULL;
      extern volatile float g_gs_escuro;
      if (lg && g_vsync_count % 10 == 0) fprintf(stderr, "[opt] esc %.2f v%lu tela %d\n", (double)g_gs_escuro, g_vsync_count, tela); }
    if (tela == 1 || tela == 2 || tela == 4) { opt_sub(c, o, palavra, tela); return; }
    if(g_titulo_estado==26 || g_vsync_count-inv_return_at>180)inv_return_phase=0;
    if (tela == 6) {
        if(inv_return_phase==2){
            inv_return_phase=3;
            wr32(o+0xAC4,1);
            if(ok_end(palavra))wr32(palavra,0);
            __atomic_store_n(&g_opt_cmd,0,__ATOMIC_RELEASE);
        }
        if(inv_return_phase==3)inv_return_at=g_vsync_count;
        opt_pergunta(c, o, palavra); return;
    }
    if (tela != 0) return;
    if (rd32(anel + 0x48) > 16) return;
    opt_poda(anel);
    const int n = (int)rd32(anel + 0x48);
    if (n < 1 || n > 16) return;
    const int vol = opt_vol_ligado() && n <= 13;
    const int gun = g_lightgun && vol && n <= 12;
    const int keybinds = g_titulo_estado == 26 && n + gun + (vol ? 3 : 0) < 16;
    const int primeiro = gun ? OPT_GUN_ID : vol ? OPT_VOL_ID : OPT_KEYBINDS_ID;
    const int costumes = keybinds && n + gun + (vol ? 3 : 0) + 2 <= 16;
    const int ultimo = costumes ? OPT_COSTUMES_ID : keybinds ? OPT_KEYBINDS_ID : OPT_VOL_ID + 2;
    if (g_vsync_count - __atomic_load_n(&g_opt_v, __ATOMIC_ACQUIRE) > 4) s_opt_vol = costume_focus = 0;   // the list just opened
    if (s_opt_vol < primeiro || s_opt_vol > ultimo) s_opt_vol = 0;
    if (!costumes) costume_focus = 0;
    int cmd = __atomic_exchange_n(&g_opt_cmd, 0, __ATOMIC_ACQ_REL);
    const int shortcut = inv_return_phase != 0;
    if(inv_return_phase==1){
        inv_return_phase=2;
        cmd=(TITULO_DECIDE<<8)|12;
    }else if(inv_return_phase==3){
        inv_return_phase=4;
        cmd=TITULO_VOLTA<<8;
    }else if(shortcut) cmd=0;
    if (costume_focus) {
        if (costume_input(c, palavra, c->r[6].uw, cmd)) return;
        cmd = 0;
    } else if (vol || keybinds) opt_extra_teclas(c, anel, n, palavra, c->r[6].uw, primeiro, ultimo);
    if (cmd)
    {
        const int tipo = cmd >> 8, id = cmd & 0xFF, atual = (int)rd32(anel);
        if (tipo == TITULO_VOLTA) { if (ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 22); }
        else if (id >= primeiro && id <= ultimo)
        {   // one of the port's rows: the pointer chose it or clicked its arrows
            if (id != s_opt_vol && tipo == TITULO_SOBRE) titulo_som(c, f_0016FDA0);
            s_opt_vol = id;
            if (id == OPT_GUN_ID)
            {
                if (tipo == TITULO_DECIDE) __atomic_store_n(&g_gun_request, 1, __ATOMIC_RELEASE);
            }
            else if (id == OPT_COSTUMES_ID)
            {
                if (tipo == TITULO_DECIDE) { costume_focus = OPT_BRUCE_ID; titulo_som(c, f_0016FDFC); }
            }
            else if (id == OPT_KEYBINDS_ID)
            {
                if (tipo == TITULO_DECIDE) __atomic_store_n(&g_opt_keybinds_pedido, 1, __ATOMIC_RELEASE);
            }
            else if ((tipo == OPT_ESQ || tipo == OPT_DIR) && opt_vol_muda(id - OPT_VOL_ID, tipo == OPT_ESQ ? -1 : 1)) titulo_som(c, f_0016FDA0);
        }
        else if (opt_gira(anel, n, id))
        {
            if (tipo == TITULO_SOBRE && (id != atual || s_opt_vol)) titulo_som(c, f_0016FDA0);
            s_opt_vol = 0;
            const int valor = id == 6 || id == 8 || id == 9;
            uint32_t bit = 0;
            if (tipo == TITULO_DECIDE) bit = valor ? 1u << 19 : 1u << 21;
            else if (tipo == OPT_ESQ) bit = 1u << 18;
            else if (tipo == OPT_DIR) bit = 1u << 19;
            if (bit && ok_end(palavra)) wr32(palavra, rd32(palavra) | bit);
        }
    }
    {   // publish the list in screen order: the ring turned so the top entry comes first
        const int topo = (int)rd32(anel + 0x40); int k0 = 0;
        for (int i = 0; i < n; i++) if ((int)rd32(anel + 4 * i) == topo) { k0 = i; break; }
        int ids[16], m = 0;
        for (int i = 0; i < n; i++)
        {
            ids[m++] = (int)rd32(anel + 4 * ((k0 + i) % n));
            if (ids[m - 1] == 9) for (int id = primeiro; id <= ultimo; ++id) ids[m++] = id;
        }
        for (int i = 0; i < m; i++) g_opt_ids[i] = ids[i];
        g_opt_n = m;
    }
    g_opt_atual = s_opt_vol ? s_opt_vol : (int)rd32(anel); g_opt_tela = shortcut ? -1 : 0;
    { static int lg = -1; if (lg < 0) lg = getenv("RDA_OPT_LOG") != NULL;
      if (lg && g_vsync_count % 30 == 0) { fprintf(stderr, "[opt] v%lu n %d atual %d ids", g_vsync_count, n, g_opt_atual); for (int i = 0; i < n; i++) fprintf(stderr, " %d", g_opt_ids[i]); fputc(10, stderr); } }
    g_opt_som = (int)rd32(0x2DDFA0); g_opt_vib = (int)rd32(0x2DDFB4); g_opt_leg = (int)rd32(0x2DDFB8);
    __atomic_store_n(&g_opt_v, g_vsync_count, __ATOMIC_RELEASE);
}
int opt_nativa(void)
{
    // (the title task stops updating while OPTION runs: its last state, 26, says OPTION came from the title)
    // (from the title, or from the inventory's Menu Select in play: the same OPTION, with RESTART added there)
    return g_vsync_count - __atomic_load_n(&g_opt_v, __ATOMIC_ACQUIRE) <= 4;
}

// ---- The inventory (STATUS screen): mc_menu 0x2F74B0 (Menu Select) holding menu_item at +0x7D8 ----
// Parent update 0x1A4350 (a1 = &press word, a2 = &repeat word): +0x7C4 focus (0 Menu Select, 1 the page),
// +0x7B0 Menu Select cursor (0 ITEM 1 MAP 2 FILE 3 OPTION 4 EXIT), +0x79C the page shown.
// menu_item update 0x1CB058 (same words): +0x79C column (0 back on Menu Select, 1 weapons, 2 ammo, 3 items); rings
// (selected = ring[0], the list scrolls under a fixed cursor; negative = empty) at +0x954 / +0x9B8 / +0xA1C, count at
// ring + 0x58. Words: bit 21 decide, 22 back, 16 up, 17 down, 18 left, 19 right (left/right/up/down read the repeat word).
// The mouse sets the game's own selectors where that is all a move does (Menu Select); in the columns, whose moves
// scroll with an animation (0x1CA49C), it gives the column's update its up/down/left/right command until the clicked
// entry is under the cursor, so the game's scrolling, sounds and description stay its own.
volatile int g_inv_foco, g_inv_pagina, g_inv_menu, g_inv_col, g_inv_anel[3][4], g_inv_n[3];
volatile unsigned long g_inv_v;
volatile int g_inv_cmd;   // (kind << 16) | (a << 8) | b; kinds INV_*
// MAP / FILE pages (menu_map at parent+0x1260, vtable 0x2F77B8, update 0x1B18B4; menu_file at parent+0x2240, vtable
// 0x2F79C8, update 0x1C0D10; a1 = &press, a2 = &repeat). +0x79C mode (1 = the page has the focus; left sets 0 and the
// parent goes back to Menu Select). Floors: ring at +0xFA8 (count +0x1C, bottom id +0x14, top id +0x18); files: ring at
// +0x8C0 (count +0x54, bottom +0x4C, top +0x50). Selected = ring[0]; up (press bit 16) goes to ring[1], toward the top;
// down (17) to ring[n-1]; decide (21) opens the floor's detailed map (code 0xB) / reads the file (code 0xC). +0x784 is the
// scroll animation (+0xC == 1 while it runs).
volatile int g_inv_vsel = -1, g_inv_vn, g_inv_vbase, g_inv_vtopo, g_inv_vanel[8], g_inv_vmapa = -1;
static const uint32_t inv_aneis[3] = { 0x954, 0x9B8, 0xA1C };
static int s_inv_menu = -1, s_inv_col, s_inv_id, s_inv_tem_id, s_inv_decide, s_inv_passo, s_inv_tempo, s_inv_sai, s_inv_alvo, s_inv_tem_alvo;
static void inv_limpa(void) { s_inv_menu = -1; s_inv_col = 0; s_inv_tem_id = 0; s_inv_decide = 0; s_inv_passo = 0; s_inv_sai = 0; s_inv_tem_alvo = 0; }
static int inv_filho_ok(uint32_t f) { return ok_end(f) && ok_end(f + 0xA90) && rd32(f + 0x798) == 0x2F7E18; }
static void inv_pai_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw, f = o + 0x7D8;
    if (!ok_end(o) || !ok_end(o + 0x7E0) || rd32(o + 0x798) != 0x2F74B0 || !inv_filho_ok(f) || !rd32(0x2DE188)) return;
    const int foco = (int)rd32(o + 0x7C4), pagina = (int)rd32(o + 0x79C);
    if(inv_return_phase==4) inv_return_phase=0;
    int cmd = __atomic_exchange_n(&g_inv_cmd, 0, __ATOMIC_ACQ_REL);
    {   // test: RDA_INV_VOLTA="v1,v2,..." sends the right click's back at those VSyncs
        static const char* e = (const char*)1; static unsigned long feito;
        if (e == (const char*)1) e = getenv("RDA_INV_VOLTA");
        for (const char* q = e; q && *q; ) { char* fim; const unsigned long v = strtoul(q, &fim, 10); if (fim == q) break;
            if (g_vsync_count >= v && feito < v) { feito = v; cmd = INV_VOLTA << 16; fprintf(stderr, "[inv] volta v%lu\n", g_vsync_count); }
            q = *fim == ',' ? fim + 1 : fim; }
    }
    // The sixth row belongs to the port. The game only accepts indices 0..4.
    static int main_row;
    if(g_vsync_count-g_inv_v>4 || foco!=0)main_row=0;
    if(pagina>=0 && pagina<=2 && foco==0 && ok_end(palavra) && ok_end(c->r[6].uw)){
        uint32_t repeat=c->r[6].uw,press=rd32(palavra),moves=rd32(repeat);
        int row=(int)rd32(o+0x7B0);
        int wheel=(cmd>>16)==INV_RODA;
        int dir=wheel?((cmd&256)?1:-1):(moves&PC_UI_DOWN)?1:(moves&PC_UI_UP)?-1:0;
        if(dir && (main_row || (row==4 && dir>0) || (row==0 && dir<0))){
            if(main_row)titulo_sel(o+0x7B0,dir>0?0:4);
            main_row=!main_row;
            wr32(repeat,moves&~(PC_UI_UP|PC_UI_DOWN));
            wr32(palavra,press&~(PC_UI_UP|PC_UI_DOWN));
            if(wheel)cmd=0;
            titulo_som(c,f_0016FDA0);
        }else if(main_row && (press&PC_UI_CONFIRM)){
            cmd=(INV_MENU<<16)|(INV_MAIN_MENU<<8);
            wr32(palavra,press&~PC_UI_CONFIRM);
        }
        if(main_row)wr32(repeat,rd32(repeat)&~PC_UI_RIGHT);
    }
    if((cmd>>16)==INV_SOBRE_MENU || (cmd>>16)==INV_MENU){
        main_row=((cmd>>8)&255)==INV_MAIN_MENU;
        if(main_row && (cmd>>16)==INV_SOBRE_MENU){cmd=0;titulo_som(c,f_0016FDA0);}
    }
    if (s_inv_tempo > 0 && --s_inv_tempo == 0) inv_limpa();
    if (cmd && pagina >= 0 && pagina <= 2)
    {
        const int tipo = cmd >> 16, a = (cmd >> 8) & 0xFF, b = cmd & 0xFF;
        const int col = (int)rd32(f + 0x79C);
        inv_limpa(); s_inv_tempo = 90;
        if (tipo == INV_SOBRE_MENU) { if (foco == 0 && (int)rd32(o + 0x7B0) != a && titulo_sel(o + 0x7B0, a)) titulo_som(c, f_0016FDA0); }
        else if (tipo == INV_MENU) s_inv_menu = a;
        else if (tipo == INV_SOBRE_COL) { if (foco == 1) s_inv_col = a; }
        else if (tipo == INV_CELULA && a >= 1 && a <= 3 && b < 4)
        {
            const uint32_t anel = f + inv_aneis[a - 1];
            const int n = (int)rd32(anel + 0x58);
            if (foco == 0) { s_inv_menu = 0; s_inv_col = a; }            // from Menu Select: into ITEM, then to that column
            else if (col == a && b == 0) s_inv_decide = 1;              // the entry under the cursor: use / equip it
            else s_inv_col = a;
            if (b > 0 && n > 0) { const int id = (int)rd32(anel + 4 * (b % n)); if (id >= 0) { s_inv_id = id; s_inv_tem_id = 1; } }
        }
        else if (tipo == INV_RODA)
        {
            if (foco == 0) { const int v = (int)rd32(o + 0x7B0) + (a ? 1 : -1); if (titulo_sel(o + 0x7B0, v)) titulo_som(c, f_0016FDA0); }
            else s_inv_passo = a ? 1 : -1;
        }
        else if (tipo == INV_VOLTA)
        {   // back: from a page to Menu Select (the game's left), from Menu Select the game's back (closes)
            if (foco == 1) s_inv_sai = 1;
            else if (ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 22);
        }
        else if (tipo == INV_PISO && pagina == 1)
        {   // MAP: a floor (the page first, when Menu Select has the focus)
            if (foco == 0) s_inv_menu = 1;
            s_inv_alvo = a; s_inv_tem_alvo = 1;
        }
        else if (tipo == INV_ABRE && (pagina == 1 || pagina == 2))
        {   // MAP: the detailed map / FILE: read it (the page first, when Menu Select has the focus)
            if (foco == 0) s_inv_menu = pagina; else s_inv_decide = 1;
        }
    }
    if (s_inv_sai && foco == 0) s_inv_sai = 0;
    if (s_inv_menu >= 0 && foco == 0)
    {   // Menu Select: the entry, then the game's decide (ITEM goes into the columns, MAP / FILE / OPTION open, EXIT closes)
        if(s_inv_menu==INV_MAIN_MENU){
            main_row=1; // Keep the visible selection on MAIN MENU while the native cursor routes through OPTION.
            inv_return_at=g_vsync_count;
            inv_return_phase=1;
            s_inv_menu=3; // OPTION
        }
        if ((int)rd32(o + 0x7B0) != s_inv_menu) titulo_sel(o + 0x7B0, s_inv_menu);
        if (ok_end(palavra)) wr32(palavra, rd32(palavra) | 1u << 21);
        s_inv_menu = -1;
    }
    g_inv_foco = foco; g_inv_pagina = pagina; g_inv_menu = (main_row || inv_return_phase==1) ? INV_MAIN_MENU : (int)rd32(o + 0x7B0);
    { static int lg = -1; if (lg < 0) lg = getenv("RDA_INV_LOG") != NULL;
      extern volatile int g_inv_mouse, g_inv_pisos_n; extern volatile float g_inv_pisos_y[8];
      if (lg && g_vsync_count % 20 == 0) fprintf(stderr, "[inv] v%lu foco %d pagina %d pisos %d (%.0f %.0f %.0f) rato %X topo %d\n", g_vsync_count, foco, pagina, g_inv_pisos_n, g_inv_pisos_y[0], g_inv_pisos_y[1], g_inv_pisos_y[2], g_inv_mouse, g_inv_vtopo); }
    __atomic_store_n(&g_inv_v, g_vsync_count, __ATOMIC_RELEASE);
}
static void inv_filho_gancho(Ctx* c)
{
    const uint32_t f = c->r[4].uw, palavra = c->r[5].uw, repete = c->r[6].uw;
    if (!inv_filho_ok(f) || !ok_end(palavra) || !ok_end(repete)) return;
    const int col = (int)rd32(f + 0x79C);
    for (int k = 0; k < 3; k++)
    {
        const uint32_t anel = f + inv_aneis[k];
        const int n = (int)rd32(anel + 0x58);
        g_inv_n[k] = n;
        for (int i = 0; i < 4; i++) g_inv_anel[k][i] = n > 0 && n <= 24 ? (int)rd32(anel + 4 * (i % n)) : -1;
    }
    g_inv_col = col;
    uint32_t press = 0, rep = 0;
    if (s_inv_menu >= 0 || s_inv_sai) { if (col > 0) rep = 1u << 18; }     // back to Menu Select (the parent picks the entry)
    else if (s_inv_col >= 1 && s_inv_col <= 3 && col >= 1)
    {
        if (col != s_inv_col) rep = col < s_inv_col ? 1u << 19 : 1u << 18;
        else if (s_inv_tem_id)
        {
            const uint32_t anel = f + inv_aneis[col - 1];
            const int n = (int)rd32(anel + 0x58);
            int k = -1; for (int i = 0; i < n && i < 24; i++) if ((int)rd32(anel + 4 * i) == s_inv_id) { k = i; break; }
            if (k <= 0) inv_limpa();
            else rep = k <= n / 2 ? 1u << 17 : 1u << 16;
        }
        else inv_limpa();
    }
    else if (s_inv_decide && col >= 1) { press = 1u << 21; inv_limpa(); }
    else if (s_inv_passo && col >= 1) { rep = s_inv_passo > 0 ? 1u << 17 : 1u << 16; inv_limpa(); }
    if (press) wr32(palavra, rd32(palavra) | press);
    if (rep) wr32(repete, rd32(repete) | rep);
}
static void inv_vista_gancho(Ctx* c, int mapa)
{   // MAP / FILE: publish the ring, then the mouse's floor / file, step, open or back as the game's own commands
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw, repete = c->r[6].uw;
    if (!ok_end(o) || !ok_end(o + 0xFE0) || rd32(o + 0x798) != (mapa ? 0x2F77B8u : 0x2F79C8u) || !ok_end(palavra) || !ok_end(repete) || !rd32(0x2DE188)) return;
    const uint32_t anel = o + (mapa ? 0xFA8 : 0x8C0);
    const int n = (int)rd32(anel + (mapa ? 0x1C : 0x54)), modo = (int)rd32(o + 0x79C);
    if (n <= 0 || n > 32) return;
    g_inv_vn = n; g_inv_vbase = (int)rd32(anel + (mapa ? 0x14 : 0x4C)); g_inv_vtopo = (int)rd32(anel + (mapa ? 0x18 : 0x50));
    for (int i = 0; i < 8; i++) g_inv_vanel[i] = i < n ? (int)rd32(anel + 4 * i) : -1;
    g_inv_vsel = (int)rd32(anel); g_inv_vmapa = mapa ? (int)rd32(o + 0xFD8) : -1;
    if (modo != 1) return;
    const int parado = rd32(o + 0x784 + 0xC) != 1;   // the scroll animation is not running
    uint32_t press = 0, rep = 0;
    if (s_inv_menu >= 0 || s_inv_sai) rep = 1u << 18;                          // left: back to Menu Select
    else if (s_inv_tem_alvo)
    {   // toward the clicked floor / file: up while it is above (ring[1..index of the top]), else down
        int k = -1, u = 0;
        for (int i = 0; i < n; i++) { const int id = (int)rd32(anel + 4 * i); if (id == s_inv_alvo) k = i; if (id == g_inv_vtopo) u = i; }
        if (k <= 0) inv_limpa();
        else if (parado) press = k <= u ? 1u << 16 : 1u << 17;
    }
    else if (s_inv_decide) { press = 1u << 21; inv_limpa(); }
    else if (s_inv_passo && parado) { press = s_inv_passo > 0 ? 1u << 17 : 1u << 16; inv_limpa(); }
    { static int lg = -1; if (lg < 0) lg = getenv("RDA_INV_LOG") != NULL;
      if (lg && (press || rep || s_inv_tem_alvo || s_inv_passo)) fprintf(stderr, "[inv] v%lu %s sel %d n %d modo %d anim %d/%d alvo %d/%d passo %d press %X rep %X pal %X\n", g_vsync_count, mapa ? "mapa" : "file", g_inv_vsel, n, modo, (int)rd32(o + 0x784), (int)rd32(o + 0x784 + 0xC), s_inv_tem_alvo, s_inv_alvo, s_inv_passo, press, rep, rd32(palavra)); }
    rep |= press & (1u << 16 | 1u << 17);   // up / down: a pad press is in both words (0x1B285C turns the ring from the repeat word)
    if (press) wr32(palavra, rd32(palavra) | press);
    if (rep) wr32(repete, rd32(repete) | rep);
}
// A screen that stopped updating while the game fades it out (its task no longer runs): it stays the port's until
// the picture has gone black (gs_gl.c g_gs_preto_v), 1.5 s at most, so the game's old drawing never shows meanwhile.
extern volatile unsigned long g_gs_preto_v;
int mv_nativo(void), fv_nativo(void);
static int saindo_de(unsigned long v)
{
    const unsigned long d = g_vsync_count - v;
    return d > 4 && d <= 90 && __atomic_load_n(&g_gs_preto_v, __ATOMIC_ACQUIRE) <= v;
}
int inv_saindo(void)
{   // the inventory fading out to the detailed map, the reader or the game
    extern volatile int g_inventario_aberto;
    return g_inventario_aberto && g_inv_pagina >= 0 && g_inv_pagina <= 2 && !mv_nativo() && !fv_nativo() &&
           saindo_de(__atomic_load_n(&g_inv_v, __ATOMIC_ACQUIRE));
}
int inv_nativo(void);
int inv_visivel(void) { return inv_nativo() || inv_saindo(); }
int inv_nativo(void)
{   // the inventory's ITEM, MAP or FILE page, drawn and driven by the port (g_inv_pagina says which)
    extern volatile int g_inventario_aberto;
    return g_inventario_aberto && g_inv_pagina >= 0 && g_inv_pagina <= 2 && g_vsync_count - __atomic_load_n(&g_inv_v, __ATOMIC_ACQUIRE) <= 4;
}

// ---- The detailed floor map (map_view, vtable 0x2F7AA8, update 0x1C25D8) and the file reader (file_view, vtable
// 0x2F7578, update 0x1A8584); a1 = &press word. map_view: +0x79C mode (0 = showing), +0x16A0/+0x16A4 == 2 loaded, map
// +0x18B4, floor +0x18B8; +0xF20 / +0xF22 (shorts) = where the map's corner sits on screen (game pixels), clamped by the
// game (0x1C22C4) each frame to the floor's range in the table at 0x29BAF0 + (map * 50 + floor) * 4: x [+0x78, +0x50],
// y [+0x8C, +0x64]; back (bit 22) returns to the inventory's MAP page. file_view: page selector +0x7B0 (value, min, max),
// +0xF50 == 2 loaded, +0x79C mode 0 = reading; right (bit 19) / left (18) turn a page, decide (21) on the last page and
// back (22) close it. The mouse drags the map by moving the corner (the game clamps it) and turns pages with the game's
// own commands.
volatile int g_mv_x, g_mv_y, g_mv_x0, g_mv_x1, g_mv_y0, g_mv_y1;
volatile unsigned long g_mv_v, g_fv_v;
volatile int g_mv_dx, g_mv_dy, g_mv_cmd;    // drag still to apply (game pixels); MV_VOLTA
volatile int g_mv_gx, g_mv_gy;              // an arrow / wheel step still to glide (16 px a frame, the game's own pan speed)
volatile int g_fv_pag, g_fv_max, g_fv_cmd;   // FV_PROX / FV_ANT / FV_VOLTA
static int s_fv_alvo = -1, s_fv_tempo;
static void mv_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw;
    if (!ok_end(o) || !ok_end(o + 0x18E0) || rd32(o + 0x798) != 0x2F7AA8u || !ok_end(palavra)) return;
    const int modo = (int)rd32(o + 0x79C), pronto = rd32(o + 0x16A0) == 2 && rd32(o + 0x16A4) == 2;
    const int mapa = (int)rd32(o + 0x18B4), piso = (int)rd32(o + 0x18B8);
    if (mapa < 0 || mapa > 15 || piso < 0 || piso > 24) return;
    const uint32_t b = 0x29BAF0u + (uint32_t)(mapa * 50 + piso) * 4;
    const int x0 = (int)rd32(b + 0x78), x1 = (int)rd32(b + 0x50), y0 = (int)rd32(b + 0x8C), y1 = (int)rd32(b + 0x64);
    {   // test: RDA_MV_ARRASTO="dx,dy@v;..." drags the map by that much at those VSyncs
        static const char* e = (const char*)1; static unsigned long feito;
        if (e == (const char*)1) e = getenv("RDA_MV_ARRASTO");
        for (const char* q = e; q && *q; ) { int dx, dy, k = 0; unsigned long v;
            if (sscanf(q, "%d,%d@%lu%n", &dx, &dy, &v, &k) != 3) break;
            if (g_vsync_count >= v && feito < v) { feito = v; __atomic_add_fetch(&g_mv_dx, dx, __ATOMIC_ACQ_REL); __atomic_add_fetch(&g_mv_dy, dy, __ATOMIC_ACQ_REL); }
            q += k; if (*q == ';') q++; }
    }
    const int cmd = __atomic_exchange_n(&g_mv_cmd, 0, __ATOMIC_ACQ_REL);
    int dx = __atomic_exchange_n(&g_mv_dx, 0, __ATOMIC_ACQ_REL), dy = __atomic_exchange_n(&g_mv_dy, 0, __ATOMIC_ACQ_REL);
    {   const int gx = g_mv_gx, gy = g_mv_gy;
        const int sx = gx > 16 ? 16 : gx < -16 ? -16 : gx, sy = gy > 16 ? 16 : gy < -16 ? -16 : gy;
        if (sx) __atomic_sub_fetch(&g_mv_gx, sx, __ATOMIC_ACQ_REL);
        if (sy) __atomic_sub_fetch(&g_mv_gy, sy, __ATOMIC_ACQ_REL);
        dx += sx; dy += sy; }
    if (modo != 0 || !pronto)
    {   // fading in or out: still the port's screen (frame, buttons), nothing to steer yet
        g_mv_gx = g_mv_gy = 0;
        __atomic_store_n(&g_mv_v, g_vsync_count, __ATOMIC_RELEASE);
        return;
    }
    if (dx || dy)
    {   // the map follows the pointer; the game's clamp (0x1C22C4, later this frame) keeps it inside the floor's range
        int x = (int16_t)rd16(o + 0xF20) + dx, y = (int16_t)rd16(o + 0xF22) + dy;
        if (x0 <= x1) { if (x < x0) x = x0; if (x > x1) x = x1; }
        if (y0 <= y1) { if (y < y0) y = y0; if (y > y1) y = y1; }
        wr16(o + 0xF20, (uint16_t)(int16_t)x); wr16(o + 0xF22, (uint16_t)(int16_t)y);
    }
    if (cmd == MV_VOLTA) wr32(palavra, rd32(palavra) | 1u << 21);   // decide: the game goes back to the MAP page (its back bit opens ITEM)
    if(journal_allowed()) journal_event(J_MAP);
    g_mv_x = (int16_t)rd16(o + 0xF20); g_mv_y = (int16_t)rd16(o + 0xF22);
    g_mv_x0 = x0; g_mv_x1 = x1; g_mv_y0 = y0; g_mv_y1 = y1;
    __atomic_store_n(&g_mv_v, g_vsync_count, __ATOMIC_RELEASE);
}
int mv_nativo(void) { return g_vsync_count - __atomic_load_n(&g_mv_v, __ATOMIC_ACQUIRE) <= 4; }
static void fv_gancho(Ctx* c)
{
    const uint32_t o = c->r[4].uw, palavra = c->r[5].uw;
    if (!ok_end(o) || !ok_end(o + 0xF60) || rd32(o + 0x798) != 0x2F7578u || !ok_end(palavra)) return;
    const int modo = (int)rd32(o + 0x79C), pronto = rd32(o + 0xF50) == 2;
    const int pag = (int)rd32(o + 0x7B0), max = (int)rd32(o + 0x7B8);
    const int cmd = __atomic_exchange_n(&g_fv_cmd, 0, __ATOMIC_ACQ_REL);
    if (modo != 0 || !pronto || max < 0 || max > 64)
    {   // fading in or out: still the port's screen, nothing to turn yet
        s_fv_alvo = -1;
        if (max >= 0 && max <= 64) { g_fv_pag = pag >= 0 && pag <= max ? pag : 0; g_fv_max = max; }
        __atomic_store_n(&g_fv_v, g_vsync_count, __ATOMIC_RELEASE);
        return;
    }
    uint32_t press = 0;
    if (cmd == FV_PROX) { if (pag >= max) press = 1u << 21; else { s_fv_alvo = pag + 1; s_fv_tempo = 90; } }   // the last page: the game's decide closes it
    else if (cmd == FV_ANT) { if (pag > 0) { s_fv_alvo = pag - 1; s_fv_tempo = 90; } }
    else if (cmd == FV_VOLTA) { press = 1u << 22; s_fv_alvo = -1; }
    if (s_fv_alvo >= 0)
    {   // the game turns a page only once the text has faded in, so the command is repeated until the page is there
        if (s_fv_alvo == pag || --s_fv_tempo <= 0) s_fv_alvo = -1;
        else press |= s_fv_alvo > pag ? 1u << 19 : 1u << 18;
    }
    if (press) wr32(palavra, rd32(palavra) | press);
    if(journal_allowed()) journal_event(J_FILE);
    g_fv_pag = pag; g_fv_max = max;
    __atomic_store_n(&g_fv_v, g_vsync_count, __ATOMIC_RELEASE);
}
int fv_nativo(void) { return g_vsync_count - __atomic_load_n(&g_fv_v, __ATOMIC_ACQUIRE) <= 4; }
// the map / the reader fading out after BACK (their task already gone): still the port's frame until black
int mv_visivel(void) { return mv_nativo() || (!fv_nativo() && !inv_nativo() && saindo_de(__atomic_load_n(&g_mv_v, __ATOMIC_ACQUIRE))); }
int fv_visivel(void) { return fv_nativo() || (!mv_nativo() && !inv_nativo() && saindo_de(__atomic_load_n(&g_fv_v, __ATOMIC_ACQUIRE))); }

static const uint32_t g_ganchos[] = { 0x001C25D8, 0x001A8584, 0x001A4350, 0x001CB058, 0x001B18B4, 0x001C0D10, 0x001BB650, 0x001A9CD0, 0x001B7588, 0x001C3F10, 0x001D7904, 0x002277D4, 0x00243558, 0x002433E0, 0x002434B0, 0x002383C0, 0x00210008, 0x001DAA14 };
static const uint32_t shoulder_hooks[] = { 0x001D6F30, 0x0022FCB4, 0x00187D90, 0x00185C38, 0x00179ECC,
                                           0x00227614, 0x00227754, 0x00228184, 0x002283AC, 0x002285E0 };
void mods_inicia(void)
{
    // classic mode (win_main.c g_classico): the first ten hooks are the port's own screens (map and file viewers, the
    // inventory, OPTION, Load/Save Games, the title, GET ITEM); without them the game draws and runs its own menus
    extern int g_classico;
    for (unsigned i = g_classico ? 10 : 0; i < sizeof g_ganchos / sizeof g_ganchos[0]; i++) g_cov[(g_ganchos[i] >> 2) & 0xFFFFF] = 2;
    // classic: GET ITEM and the file / map readers stay the game's, but their hooks still say they are up (mod_gancho_corpo)
    g_cov[(0x001C43D4 >> 2) & 0xFFFFF] = 2;   // get_item's frame (pega_tela_gancho)
    g_cov[(0x001CD50C >> 2) & 0xFFFFF] = 2;
    g_cov[(0x001B7588 >> 2) & 0xFFFFF] = 2;
    g_cov[(0x001A9CD0 >> 2) & 0xFFFFF] = 2;
    if (!g_classico) g_cov[(0x001AA7B8 >> 2) & 0xFFFFF] = 2;   // menu_save's frame (salvar_tela_gancho)
    if (g_classico) { g_cov[(0x001C3F10 >> 2) & 0xFFFFF] = 2; g_cov[(0x001A8584 >> 2) & 0xFFFFF] = 2; g_cov[(0x001C25D8 >> 2) & 0xFFFFF] = 2; }
    g_cov[(0x001C6A90 >> 2) & 0xFFFFF] = 2;
    if (g_shoulder_aim)
        for (unsigned i = 0; i < sizeof shoulder_hooks / sizeof shoulder_hooks[0]; ++i)
            g_cov[(shoulder_hooks[i] >> 2) & 0xFFFFF] = 2;
}
static void mod_gancho_corpo(Ctx* c, uint32_t a);
// time spent in the port's own hooks (log "[ganchos]" every 600 VSyncs: share of real time and the worst call)
void mod_gancho(Ctx* c, uint32_t a)
{
    static const uint32_t quais[] = { 0x001D6F30, 0x0022FCB4, 0x00185C38, 0x00179ECC, 0x002277D4, 0x001D7904 };
    static const char* nomes[] = { "movimento", "camera", "pose_inicio", "pose_fim", "mira", "comandos", "outros" };
    static uint64_t soma[7], pior[7], t_log; static unsigned long v_log;
    const uint64_t t0 = __builtin_ia32_rdtsc();
    mod_gancho_corpo(c, a);
    const uint64_t t1 = __builtin_ia32_rdtsc(), d = t1 - t0;
    int k = 6; for (int i = 0; i < 6; i++) if (quais[i] == a) { k = i; break; }
    soma[k] += d; if (d > pior[k]) pior[k] = d;
    extern unsigned long g_vsync_count;
    if (g_vsync_count - v_log >= 600)
    {
        if (t_log)
        {   // tsc per ms from the wall time of the last 600 VSyncs (10 s)
            const double tms = (double)(t1 - t_log) / ((g_vsync_count - v_log) * (1000.0 / 60));
            fprintf(stderr, "[ganchos]");
            for (int i = 0; i < 7; i++) fprintf(stderr, " %s %.2f ms/quadro (pior %.2f)", nomes[i], soma[i] / tms / (g_vsync_count - v_log), pior[i] / tms);
            fprintf(stderr, "\n");
        }
        memset(soma, 0, sizeof soma); memset(pior, 0, sizeof pior); t_log = t1; v_log = g_vsync_count;
    }
}
static void mod_gancho_corpo(Ctx* c, uint32_t a)
{
    extern int g_classico;
    if (g_classico && (a == 0x001C3F10 || a == 0x001C43D4 || a == 0x001A8584 || a == 0x001C25D8))
    {   // the game's own GET ITEM / file reader / floor map: nothing of the port's, only "a menu is up" (tela_classica)
        __atomic_store_n(&g_tela_classica_v, g_vsync_count, __ATOMIC_RELEASE);
        return;
    }
    switch (a)
    {
    case 0x001C6A90: pc_menu_despacha(c); break;
    case 0x001C25D8: mv_gancho(c); break;
    case 0x001A8584: fv_gancho(c); break;
    case 0x001A4350: inv_pai_gancho(c); break;
    case 0x001CB058: inv_filho_gancho(c); break;
    case 0x001B18B4: inv_vista_gancho(c, 1); break;
    case 0x001C0D10: inv_vista_gancho(c, 0); break;
    case 0x001BB650: opt_gancho(c); break;
    case 0x001CD50C: journal_results(c->r[4].uw);break;
    case 0x001A9CD0:
        journal_card(c->r[4].uw);
        if(!g_classico)carga_gancho(c);
        break;
    case 0x001B7588:
        if(!g_classico)titulo_gancho(c);
        else if(ok_end(c->r[4].uw) && ok_end(c->r[4].uw+0x79c))
            g_titulo_estado=(int)rd32(c->r[4].uw+0x79c);
        journal_title(g_titulo_estado);
        break;
    case 0x001C3F10: pega_gancho(c); break;
    case 0x001C43D4: pega_tela_gancho(c); break;
    case 0x001AA7B8: salvar_tela_gancho(c); break;
    case 0x001D6F30: shoulder_motion(c); break;
    case 0x0022FCB4: shoulder_camera(c); break;
    case 0x00187D90:
        if (g_shoulder_aim && c->r[31].uw==0x1D76DC && ok_end(g_jogador) && rd32(g_jogador+5208)!=0)
            c->f[20]=0;
        break;
    case 0x00185C38: pose_begin(c); break;
    case 0x00179ECC: pose_finish(c); break;
    case 0x00228184: shoulder_primary_shot(c); break;
    case 0x002283AC: shoulder_extra_pellets(c); break;
    case 0x00227614: case 0x002285E0: shoulder_note_shot(c); break;
    case 0x00227754:
        // The native Particle Rifle recharge already fills the chamber. Drive just the pose here.
        if (c->r[31].uw==0x22809C && c->r[4].uw==SHOULDER_SHOT_STATE && shoulder_is_aiming() &&
            shoulder_fongling() && shoulder_weapon()==WEAPON_PARTICLE && !g_recarga.ativa) {
            g_recarga=(struct Recarga){.ativa=1, .feita=1, .som=1, .inicio=g_vsync_count,
                                     .arma=WEAPON_PARTICLE, .jogador=g_jogador};
        }
        break;
    case 0x001D7904: g_cmd_ctx = c; mod_antes_comandos(c->r[4].uw); g_cmd_ctx = NULL; break;   // comandos do quadro -> jogador
    case 0x002277D4:
        if (g_shoulder_aim) {
            if (c->r[4].uw==SHOULDER_SHOT_STATE && shoulder_is_aiming()) shoulder_calc_target(c);
            else shoulder_laser_clear();
        } else {
            shoulder_laser_clear();
            mod_mira(c->r[4].uw);
        }
        break;
    case 0x00210008: dev_inimigo_visto(c->r[4].uw); break;   // CActorEnemy::onMove (dev.inc)
    case 0x001DAA14: dev_golpe_jogador(c->r[4].uw); if (ok_end(c->r[4].uw)) g_jogador = c->r[4].uw; break;   // CActorPlayer hit handling (dev.inc)
    case 0x002383C0:
        journal_heal(c->r[4].uw,c->r[31].uw,c->f[12]);
        if ((mod_cheats() & CHEAT_HEALTH) && player_inventory(c->r[4].uw) && c->f[12] > 0.0f)
            c->f[12] = 0.0f;
        break;
    default: if (ok_end(c->r[4].uw)) g_jogador = c->r[4].uw; break;   // métodos do CActorPlayer: a0 = o jogador
    }
}

// ------------------------------------------------------------------ light gun (GunCon2 on USBGUN.IRX)
// The game polls the gun with RPC 0x76510600 function 2 into 0x439680 and decodes it in 0x1D39D0:
// byte 0 = new data, bytes 1..2 = buttons (active low, word = byte1 << 8 | byte2), 3..4 = X, 5..6 = Y.
// 0x1D3AC4 turns X/Y into screen coordinates with the gun calibration. The port inverts that formula,
// so a pointer over the game image (a mouse, or a Sinden gun, which reports an absolute mouse position)
// lands where it points without calibrating.
// One snapshot across threads: [unread presses | held buttons | Y | X]. 0xFFFF means off screen.
static uint64_t g_lightgun_state = UINT64_C(0xFFFFFFFF);
#define LIGHTGUN_SAMPLE_MASK UINT64_C(0x0000FFFFFFFFFFFF)

void lightgun_pointer(int x, int y, int width, int height, unsigned buttons, int active)
{
    if (!active)
    {
        __atomic_store_n(&g_lightgun_state, UINT64_C(0xFFFFFFFF), __ATOMIC_RELAXED);
        return;
    }
    uint64_t aim = UINT64_C(0xFFFFFFFF);
    if (x >= 0 && y >= 0 && x < width && y < height)
        aim = ((uint64_t)y * 65535 / height << 16) | ((uint64_t)x * 65535 / width);
    uint64_t previous = __atomic_load_n(&g_lightgun_state, __ATOMIC_RELAXED), next;
    do
    {
        const unsigned pressed = buttons & ~(unsigned)(previous >> 32);
        next = aim | ((uint64_t)buttons << 32) | (previous & ~LIGHTGUN_SAMPLE_MASK) | ((uint64_t)pressed << 48);
    } while (!__atomic_compare_exchange_n(&g_lightgun_state, &previous, next, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
int lightgun_report(uint8_t r[8])
{
    if (!g_lightgun) return 0;
    // The gun counts as connected once it sends data (0x1D39D0 sets +8). Connected at boot, the game opens
    // its CRT adjustment screen. Connect only in play. The port handles pointer calibration separately.
    if (!g_pc_em_jogo_vs && !rd32(0x4394C0 + 8)) return 0;
    const uint32_t st = 0x4394C0, scr = 0x295250, cal = 0x2DDF98;
    const uint64_t sample = __atomic_fetch_and(&g_lightgun_state, LIGHTGUN_SAMPLE_MASK, __ATOMIC_RELAXED);
    unsigned int w = (uint16_t)(sample >> 32) | (unsigned int)(sample >> 48);
    float u = (uint16_t)sample / 65535.0f, v = (uint16_t)(sample >> 16) / 65535.0f;
    {   // scripted test: RDA_LIGHTGUN_TESTE="u,v,first,last[,buttons];..." points at (u,v) from VSync `first` on
        // and holds the buttons (default: the trigger, 0x20) until `last`
        static int lido, n; static float tu[16], tv[16]; static unsigned long t0[16], t1[16]; static unsigned tb[16];
        if (!lido) { lido = 1; const char* e = getenv("RDA_LIGHTGUN_TESTE");
            while (e && n < 16) { tb[n] = 0x20; int k = sscanf(e, "%f,%f,%lu,%lu,%x", &tu[n], &tv[n], &t0[n], &t1[n], &tb[n]); if (k < 4) break; n++; e = strchr(e, ';'); if (e) e++; } }
        extern unsigned long g_vsync_count;
        for (int i = 0; i < n; i++) if (g_vsync_count >= t0[i]) { u = tu[i]; v = tv[i]; w = g_vsync_count <= t1[i] ? tb[i] : 0; }
    }
    gun_x = u >= 0 && u < 1 && v >= 0 && v < 1 ? (int)(u * 640) : -1;
    gun_y = gun_x >= 0 ? (int)(v * 480) : 0;
    int x = 0, y = 0;   // X below 2: pointing off screen (0x1D3AC4)
    int s112 = (int)rd32(st + 112), s116 = (int)rd32(st + 116), s120 = (int)rd32(st + 120), s124 = (int)rd32(st + 124);
    int s128 = (int)rd32(st + 128), s152 = (int)rd32(st + 152), s156 = (int)rd32(st + 156);
    int W = (int)rd32(scr + 52), H = (int)rd32(scr + 56);
    if (u >= 0.0f && u < 1.0f && v >= 0.0f && v < 1.0f && s116 > 0 && s128 > 0 && W > 0 && H > 0)
    {
        float sx = u * W, sy = v * H;
        x = (int)lroundf((sx - (int)rd32(scr + 60)) * s112 / (float)s116) - s152 + (int)rd32(cal + 20) + 422;
        y = (int)lroundf((sy - (int)rd32(scr + 64) + s120) * s124 / (float)s128) - s156 + (int)rd32(cal + 24) + 134;
        if (x < 2) x = 2;
        if (y < 0) y = 0;
    }
    else if (u >= 0.0f && u < 1.0f && v >= 0.0f && v < 1.0f) { x = 422; y = 134; }   // not calibrated yet: the centre
    r[0] = 1;
    r[1] = (uint8_t)~(w >> 8);
    r[2] = (uint8_t)~(w & 0xFF);
    r[3] = (uint8_t)x; r[4] = (uint8_t)(x >> 8);
    r[5] = (uint8_t)y; r[6] = (uint8_t)(y >> 8);
    r[7] = 0;
    {   // RDA_LIGHTGUN_LOG=1: what the game made of it
        static int lg = -1; if (lg < 0) lg = getenv("RDA_LIGHTGUN_LOG") != 0;
        extern unsigned long g_vsync_count; static unsigned long ult;
        if (lg && (g_vsync_count - ult >= 60 || (w & 0x20) || (rd32(st + 20) & 0x20))) { ult = g_vsync_count;
            fprintf(stderr, "[gun] v%lu u %.2f v %.2f -> X %d Y %d btn %04X | estado %d tela %d,%d botões %04X/%04X/%04X cal %d %d %d %d %d %d %d | tela %dx%d\n", g_vsync_count, u, v, x, y, w,
                (int)rd32(st + 4), (int)rd32(st + 56), (int)rd32(st + 60), rd32(st + 20), rd32(st + 52), rd32(st + 44), s112, s116, s120, s124, s128, s152, s156, W, H); }
    }
    return 1;
}
