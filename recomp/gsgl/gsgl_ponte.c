// gsgl_ponte.c — liga o renderizador por placa de vídeo do recvx-enhanced-port (pasta gsgl, licença MIT,
// (c) 2026 aikatore and contributors — ver LICENSE_recvx-enhanced-port.txt) ao port do Dead Aim.
//
// No recvx-enhanced-port a thread do jogo grava os comandos do GS num fluxo e a thread de desenho os
// executa. Aqui a nossa thread do GS já é a thread de desenho: cada registrador e cada envio de imagem
// é executado na hora (gs_exec_reg / gs_exec_upload), num contexto OpenGL próprio desta thread. Os
// recursos que dependem do código decompilado do Code Veronica (quadros intermediários, texturas e 3D
// nativos, pacotes HD, filmes PSS, sobreposição) ficam desligados.
// Port nativo do Dead Aim por haaisexyz.
#include "gs.h"
#include "stream.h"
#include "native.h"
#include "textures.h"
#include "hdpack.h"
#include "host/prof.h"
#include "movie/movie.h"
#include "ps2_platform.h"
#include "render/gl_loader.h"
#include <SDL3/SDL.h>
#include <stdarg.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

// ------------------------------------------------------------------ o que o renderizador espera do resto do programa
HostConfig g_config;
SDL_Window* g_window;
int gs_replaying;
uint32_t gs_tex_epoch;
int prof_enabled, g_perf_graph;
void prof_push(int c) { (void)c; }
void prof_pop(void) {}
void host_log(const char* fmt, ...) { static int n; if (strstr(fmt, "feedback texture")) return; if (!strstr(fmt, "desempenho") && !getenv("RDA_LOG_TUDO") && ++n > 200) return; va_list a; va_start(a, fmt); fputs("[gsgl] ", stderr); vfprintf(stderr, fmt, a); va_end(a); }
void host_fatal(const char* fmt, ...) { va_list a; va_start(a, fmt); fputs("[gsgl] ERRO: ", stderr); vfprintf(stderr, fmt, a); va_end(a); fflush(stderr); }
uint64_t SDL_GetTicksNS(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f; LARGE_INTEGER c; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}
void SDL_DelayPrecise(uint64_t ns)
{
#ifdef _WIN32
    Sleep((DWORD)(ns / 1000000));
#else
    usleep((useconds_t)(ns / 1000));
#endif
}
void* (*gsgl_getproc)(const char*);   // Linux (teste): quem cria o contexto informa
void* SDL_GL_GetProcAddress(const char* n)
{
#ifdef _WIN32
    void* p = (void*)wglGetProcAddress(n);
    if (!p || p == (void*)1 || p == (void*)2 || p == (void*)3 || p == (void*)-1) { HMODULE m = GetModuleHandleA("opengl32.dll"); p = m ? (void*)GetProcAddress(m, n) : 0; }
    return p;
#else
    return gsgl_getproc ? gsgl_getproc(n) : 0;
#endif
}
int gsgl_janela_w = 1280, gsgl_janela_h = 960;   // área de desenho da janela do jogo (win_main.c)
bool SDL_GetWindowSizeInPixels(SDL_Window* w, int* ww, int* wh) { (void)w; *ww = gsgl_janela_w; *wh = gsgl_janela_h; return true; }
bool SDL_GL_SwapWindow(SDL_Window* w) { (void)w; return true; }
// fluxo: aqui tudo é executado na hora
void stream_reg(int reg, uint64_t v);
void stream_image(const uint8_t* data, uint32_t len);
void stream_tag_last(uint32_t mesh, uint32_t strip) { (void)mesh; (void)strip; }
void stream_replay(const Frame* f, float t) { (void)f; (void)t; }
void stream_note_upload(const uint64_t* pages) { (void)pages; }
uint64_t stream_game_frames(void) { return 0; }
void native_marker(uint64_t v) { (void)v; }
void replay_check_compare(uint64_t frame, uint8_t* a, uint8_t* b, int w, int h) { (void)frame; (void)a; (void)b; (void)w; (void)h; }
int render_present_hz(void) { return 60; }
void overlay_render(void) {}
const uint8_t* movie_lock_frame(int index, uint32_t* serial, int* w, int* h, int* stride) { (void)index; (void)serial; (void)w; (void)h; (void)stride; return 0; }
void movie_unlock_frame(void) {}
// pacotes de texturas HD (formato do PCSX2): hdpack.c do recvx-enhanced-port, pasta mods\textures do port
static char g_hd_dir[1024], g_hd_cache[1024]; static int g_hd_on = 1;
void gsgl_cfg_texturas(const char* pasta, const char* pasta_cache, int ligado)
{
    snprintf(g_hd_dir, sizeof g_hd_dir, "%s", pasta ? pasta : ""); snprintf(g_hd_cache, sizeof g_hd_cache, "%s", pasta_cache ? pasta_cache : ".");
    g_hd_on = ligado;
}

// ------------------------------------------------------------------ quadros intermediários (acima de 60 FPS)
// A lógica do jogo anda em passos de 1/60 s, então mais imagens por segundo só saem refazendo o quadro.
// Com isto ligado, cada quadro do GS é gravado (registradores e envios de imagem) e executado inteiro na
// troca de quadro. Entre uma troca e a seguinte, a thread do desenho refaz o último quadro com cada
// vértice entre onde estava no quadro anterior e onde está no último (t de 0 a 1), usando o replay do
// renderizador do recvx-enhanced-port (alvos trocados, texturas resolvidas pelo quadro executado). A
// imagem mostrada fica um quadro do jogo atrás (16 ms), como em toda interpolação de quadros.
// Os vértices dos dois quadros são casados por trecho: a sequência de vértices entre duas escritas de
// estado, com a mesma chave (primitiva, formato da textura, mistura, teste, destino sem o endereço) e o
// mesmo número de vértices, na mesma ordem de ocorrência. Um trecho sem par, ou que andou demais (troca
// de câmera), aparece como no último quadro; um quadro quase sem pares (corte de cena) aparece inteiro.
volatile int g_interp_cfg = 0;          // desligado (texturas erradas e quedas no PC do usuário, 2026-11-30); só RDA_INTERP=1 liga, para testes
/* Optional presentation experiment. The EE clock stays at 60 Hz.
   Replay one pose at half time, then publish the untouched game frame. */
static int pose_mode, pose_sent, live_mode;
int live_depth_requested,live_depth_valid;
float live_yaw, live_pitch, live_lens[8];
extern int shoulder_view_read(float out[8],unsigned long tick);
extern int gsgl_live_ready(void);
static int g_interp;                    // o quadro atual está sendo gravado (decidido na troca)
static void aplica_cfg(void);
void gs_renderer_init(void);
typedef struct { uint64_t v; uint32_t reg, n; } Ev;      // reg EV_IMG: envio de imagem (v = posição no blob, n = bytes)
#define EV_IMG 0x100u
typedef struct { uint64_t key; uint32_t v0, nv; } Seg;
typedef struct {
    Ev* ev; size_t nev, cev;
    uint8_t* blob; size_t nb, cb;
    uint32_t* vev; size_t nvv, cvv;      // por vértice: o evento
    Seg* seg; size_t nseg, cseg;
    uint64_t* par; uint8_t* tem; size_t cpar, ctem;   // por vértice: o mesmo vértice no quadro anterior
    size_t exec;                          // eventos já executados
    int iniciado, em_seg;
    GsState inicio;                       // registradores no começo do quadro
    uint64_t est[16];                     // registradores que formam a chave do trecho
} Quadro;
static Quadro g_q[3]; static int q_rec, q_cur = -1, q_ant = -1;
static int g_cur_ok;                      // q_cur pode ser refeito (recursos do quadro executado ainda valem)
static int g_final_mostrado;              // a imagem do próprio quadro (t = 1) já foi entregue
static uint64_t g_t_quadro, g_dur = 16666667;   // quando o último quadro chegou; intervalo médio entre quadros
static float g_t_alvo;                    // t da próxima imagem intermediária
static int g_iW = 640, g_iH = 448;        // área da tela do último quadro
static unsigned long g_n_inter, g_n_final, g_n_corte; static uint64_t g_ns_inter;
#define CRESCE(p, n, c) do { if ((size_t)(n) >= (c)) { size_t nc_ = (c) ? (c) * 2 : 4096; while (nc_ <= (size_t)(n)) nc_ *= 2; void* np_ = realloc((p), nc_ * sizeof *(p)); if (!np_) abort(); (p) = np_; (c) = nc_; } } while (0)
static int slot_chave(uint32_t r)
{
    switch (r) {
    case 0x00: return 0; case 0x06: return 1; case 0x07: return 2; case 0x14: return 3; case 0x15: return 4;
    case 0x42: return 5; case 0x43: return 6; case 0x47: return 7; case 0x48: return 8; case 0x4c: return 9;
    case 0x4d: return 10; case 0x4e: return 11; case 0x4f: return 12; case 0x18: return 13; case 0x19: return 14; case 0x1b: return 15;
    }
    return -1;
}
static uint64_t mist64(uint64_t h, uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); return h * 0xBF58476D1CE4E5B9ull; }
static int eh_vertice(uint32_t r) { return r == 0x04 || r == 0x05 || r == 0x0c || r == 0x0d; }
static void grava(uint32_t reg, uint64_t v, uint32_t n)
{
    Quadro* q = &g_q[q_rec];
    CRESCE(q->ev, q->nev, q->cev);
    q->ev[q->nev].v = v; q->ev[q->nev].reg = reg; q->ev[q->nev].n = n; q->nev++;
    if (eh_vertice(reg)) {
        if (!q->em_seg) {
            uint64_t h = 0x51ED27ull;
            for (int i = 0; i < 16; i++) h = mist64(h, q->est[i]);
            CRESCE(q->seg, q->nseg, q->cseg);
            q->seg[q->nseg].key = h; q->seg[q->nseg].v0 = (uint32_t)q->nvv; q->seg[q->nseg].nv = 0; q->nseg++;
            q->em_seg = 1;
        }
        CRESCE(q->vev, q->nvv, q->cvv);
        q->vev[q->nvv++] = (uint32_t)(q->nev - 1);
        q->seg[q->nseg - 1].nv++;
        return;
    }
    if (reg == 0x01 || reg == 0x02 || reg == 0x03 || reg == 0x0a) return;   // atributos do próximo vértice
    if (q->em_seg) { q->em_seg = 0; Seg* s = &q->seg[q->nseg - 1]; s->key = mist64(s->key, s->nv); }
    int k = slot_chave(reg);
    if (k >= 0) {
        if (k == 1 || k == 2) v &= ~(0x3FFFull | (0x3FFFull << 37) | (7ull << 61));   // TEX0 sem endereços (texturas animadas) nem CLD
        else if (k >= 9 && k <= 12) v &= ~0x1FFull;                                      // FRAME/ZBUF sem o endereço (buffer duplo)
        q->est[k] = v;
    }
}
void stream_image(const uint8_t* data, uint32_t len)
{
    if (!g_interp) { gs_exec_upload(data, len); return; }
    Quadro* q = &g_q[q_rec];
    CRESCE(q->blob, q->nb + len, q->cb);
    memcpy(q->blob + q->nb, data, len);
    grava(EV_IMG, q->nb, len);
    q->nb += len;
}
/* eventos que mudam o que a textura de um desenho é (o renderizador guarda as texturas por época) */
static int ev_epoca(const Ev* e)
{
    uint32_t r = e->reg;
    // (um TEX0 que carrega a paleta não conta: a paleta vem da memória no CBP, que faz parte da chave; contá-lo
    // quebrava cada tira num lote de desenho próprio, 10x mais lotes)
    return r == EV_IMG || r == 0x53 || r == 0x54 || r == 0x16 || r == 0x17;
}
static void inicia_execucao(Quadro* q)
{
    if (q->iniciado) return;
    q->iniciado = 1;
    g_cur_ok = 0;   // o começo de outro quadro invalida os recursos do anterior
    aplica_cfg(); g_config.interpolate = 1;
    gs_frame_begin(); gs_scene_begin(g_config.dithering != 0);
    q->inicio = gs;
    gs_tex_epoch = 0;
}
static void executa_pendente(void)
{
    Quadro* q = &g_q[q_rec];
    inicia_execucao(q);
    for (size_t i = q->exec; i < q->nev; i++) {
        const Ev* e = &q->ev[i];
        if (ev_epoca(e)) gs_tex_epoch = (uint32_t)i + 1;
        if (e->reg == EV_IMG) gs_exec_upload(q->blob + e->v, e->n); else gs_exec_reg((int)e->reg, e->v);
    }
    q->exec = q->nev;
}
static void quadro_limpa(Quadro* q, const uint64_t* est)
{
    q->nev = q->nb = q->nvv = q->nseg = 0; q->exec = 0; q->iniciado = 0; q->em_seg = 0;
    if (est) memcpy(q->est, est, sizeof q->est);
}
/* tabela de espalhamento simples: chave -> valor (UINT32_MAX: vazio) */
typedef struct { uint64_t k; uint32_t v, c; } Ent;
static Ent* tab_pos(Ent* t, size_t cap, uint64_t k)
{
    size_t i = (size_t)(k * 0x9E3779B97F4A7C15ull >> 20) & (cap - 1);
    while (t[i].v != UINT32_MAX && t[i].k != k) i = (i + 1) & (cap - 1);
    return &t[i];
}
/* casa os vértices de c (último quadro) com os de a (anterior); devolve 1 se dá para interpolar */
static int casa(Quadro* c, const Quadro* a)
{
    static Ent *occ, *idx; static size_t tcap;
    CRESCE(c->par, c->nvv, c->cpar); CRESCE(c->tem, c->nvv, c->ctem);
    memset(c->tem, 0, c->nvv);
    if (!a || !a->nseg || !c->nseg) return 0;
    size_t need = (a->nseg > c->nseg ? a->nseg : c->nseg) * 2, cap = 1024;
    while (cap < need) cap <<= 1;
    if (cap > tcap) { occ = realloc(occ, cap * sizeof *occ); idx = realloc(idx, cap * sizeof *idx); tcap = cap; if (!occ || !idx) abort(); }
    cap = tcap;
    for (size_t i = 0; i < cap; i++) { occ[i].v = UINT32_MAX; idx[i].v = UINT32_MAX; }
    for (size_t s = 0; s < a->nseg; s++) {
        Ent* o = tab_pos(occ, cap, a->seg[s].key);
        if (o->v == UINT32_MAX) { o->k = a->seg[s].key; o->v = 0; o->c = 0; }
        uint64_t ck = mist64(a->seg[s].key, o->c++);
        Ent* e = tab_pos(idx, cap, ck);
        e->k = ck; e->v = (uint32_t)s;
    }
    for (size_t i = 0; i < cap; i++) occ[i].v = UINT32_MAX;
    size_t casados = 0, moved = 0;
    for (size_t s = 0; s < c->nseg; s++) {
        const Seg* cs = &c->seg[s];
        Ent* o = tab_pos(occ, cap, cs->key);
        if (o->v == UINT32_MAX) { o->k = cs->key; o->v = 0; o->c = 0; }
        uint64_t ck = mist64(cs->key, o->c++);
        Ent* e = tab_pos(idx, cap, ck);
        if (e->v == UINT32_MAX) continue;
        const Seg* as = &a->seg[e->v];
        if (as->nv != cs->nv) continue;
        int maxd = 0, ok = 1;
        for (uint32_t j = 0; j < cs->nv && ok; j++) {
            const Ev* ce = &c->ev[c->vev[cs->v0 + j]];
            const Ev* ae = &a->ev[a->vev[as->v0 + j]];
            int fc = ce->reg == 0x04 || ce->reg == 0x0c, fa = ae->reg == 0x04 || ae->reg == 0x0c;
            if (fc != fa || (pose_mode && ce->reg != ae->reg)) { ok = 0; break; }
            int dx = abs((int)(ce->v & 0xFFFF) - (int)(ae->v & 0xFFFF)), dy = abs((int)((ce->v >> 16) & 0xFFFF) - (int)((ae->v >> 16) & 0xFFFF));
            if (dx > maxd) maxd = dx;
            if (dy > maxd) maxd = dy;
        }
        if (!ok || maxd > 160 * 16) continue;   // andou mais de 160 pixels num quadro: não é o mesmo objeto (ou a câmera cortou)
        for (uint32_t j = 0; j < cs->nv; j++) { c->par[cs->v0 + j] = a->ev[a->vev[as->v0 + j]].v; c->tem[cs->v0 + j] = 1; }
        if (maxd >= 2) moved += cs->nv;
        casados += cs->nv;
    }
    if (pose_mode && (moved < 3 || casados * 2 < c->nvv)) return 0;
    return casados * 4 >= c->nvv;   // menos de 1/4 dos vértices com par: corte de cena
}
static uint64_t mistura_v(uint32_t reg, uint64_t a, uint64_t b, float t)
{
    int ax = (int)(a & 0xFFFF), bx = (int)(b & 0xFFFF), ay = (int)((a >> 16) & 0xFFFF), by = (int)((b >> 16) & 0xFFFF);
    uint64_t x = (uint64_t)(int)floorf(ax + (bx - ax) * t + 0.5f) & 0xFFFF, y = (uint64_t)(int)floorf(ay + (by - ay) * t + 0.5f) & 0xFFFF;
    if (reg == 0x04 || reg == 0x0c) {
        double az = (double)((a >> 32) & 0xFFFFFF), bz = (double)((b >> 32) & 0xFFFFFF), af = (double)(a >> 56), bf = (double)(b >> 56);
        uint64_t z = (uint64_t)(az + (bz - az) * t + 0.5), f = (uint64_t)(af + (bf - af) * t + 0.5);
        return x | (y << 16) | ((z & 0xFFFFFF) << 32) | ((f & 0xFF) << 56);
    }
    double az = (double)(uint32_t)(a >> 32), bz = (double)(uint32_t)(b >> 32);
    uint64_t z = (uint64_t)(az + (bz - az) * t + 0.5);
    return x | (y << 16) | ((z & 0xFFFFFFFFull) << 32);
}
int gsgl_replay_fim(unsigned int dst_fbo, int W, int H);   // gs_gl.c: imagem do replay para dst e os alvos de volta
/* refaz q_cur em t para a textura dst_fbo; devolve 1 se deu */
static int desenha_intermedio(unsigned int dst_fbo, float t)
{
    const Quadro* q = &g_q[q_cur];
    GsState salvo = gs; uint32_t ep = gs_tex_epoch;
    gs_flush();
    gs = q->inicio;
    gs.disp_fbp = salvo.disp_fbp; gs.disp_fbw = salvo.disp_fbw; gs.disp_psm = salvo.disp_psm; gs.disp_dw = salvo.disp_dw; gs.disp_dh = salvo.disp_dh;
    gs_tex_epoch = 0;
    gs_scene_begin(g_config.dithering != 0);
    gs_replaying = 1;
    gs_replay_begin();
    size_t vi = 0;
    for (size_t i = 0; i < q->nev; i++) {
        const Ev* e = &q->ev[i];
        uint32_t r = e->reg;
        if (ev_epoca(e)) gs_tex_epoch = (uint32_t)i + 1;
        if (r == EV_IMG || r == 0x53 || r == 0x54) continue;   // o replay não escreve na memória de vídeo
        uint64_t v = e->v;
        if (!live_mode && eh_vertice(r)) { if (q->tem[vi]) v = mistura_v(r, q->par[vi], v, t); vi++; }
        gs_exec_reg((int)r, v);
    }
    if (g_config.anti_aliasing || g_config.dithering) gs_scene_aa(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10);
    int ok = gsgl_replay_fim(dst_fbo, g_iW, g_iH)>0;
    gs_replaying = 0;
    gs = salvo; gs_tex_epoch = ep;
    return ok;
}
/* troca de quadro com interpolação: o gravado vira o último; casa com o anterior */
static void interp_troca(void)
{
    uint64_t agora = SDL_GetTicksNS();
    Quadro* r = &g_q[q_rec];
    if (r->em_seg) { r->em_seg = 0; Seg* s = &r->seg[r->nseg - 1]; s->key = mist64(s->key, s->nv); }
    int livre = 0; while (livre == q_rec || livre == q_cur) livre++;
    q_ant = q_cur; q_cur = q_rec; q_rec = livre;
    quadro_limpa(&g_q[q_rec], g_q[q_cur].est);
    g_cur_ok = live_mode ? gsgl_live_ready() : q_ant >= 0 && casa(&g_q[q_cur], &g_q[q_ant]);
    if (!live_mode && q_ant >= 0 && !g_cur_ok) g_n_corte++;
    if (g_t_quadro) {
        uint64_t d = agora - g_t_quadro;
        if (d > 5000000 && d < 70000000) g_dur = (g_dur * 7 + d) / 8;
    }
    g_t_quadro = agora;
    pose_sent = 0;
    g_final_mostrado = !g_cur_ok;
}

// ------------------------------------------------------------------ leitura da memória de vídeo pelo jogo
// O jogo pede (TRXDIR = 1) e depois lê pelo DMA na thread do jogo, com a thread do GS parada: os pixels
// são lidos aqui, na hora do pedido (na thread do GS, que tem o OpenGL), e guardados para a leitura.
static uint8_t* g_dl; static uint32_t g_dl_n, g_dl_pos, g_dl_cap;
void stream_reg(int reg, uint64_t v)
{
    static int lg = -1; if (lg < 0) lg = getenv("RDA_GSGL_LOG") != 0;
    if (lg && (reg == 0x53 || reg == 0x06 || reg == 0x07 || reg == 0x00)) fprintf(stderr, "[gsgl-log] reg %02X = %016llX%s\n", reg, (unsigned long long)v,
        reg == 0x53 ? (char[64]){0} : "");
    if (lg && reg == 0x53) fprintf(stderr, "[gsgl-log]   bitbltbuf %016llX trxpos %016llX trxreg %016llX\n", (unsigned long long)gs.bitbltbuf, (unsigned long long)gs.trxpos, (unsigned long long)gs.trxreg);
    if (g_interp)
    {   // quadros intermediários: grava; só uma leitura da memória de vídeo executa o que já veio do quadro
        grava((uint32_t)reg, v, 0);
        if (reg != 0x53 || (v & 3) != 1) return;
        executa_pendente();
    }
    else gs_exec_reg(reg, v);
    if (reg == 0x53 && (v & 3) == 1)
    {
        uint32_t rrw = gs.trxreg & 0xFFF, rrh = (gs.trxreg >> 32) & 0xFFF, psm = (gs.bitbltbuf >> 24) & 0x3F;
        uint32_t bits = (psm == PSMCT32 || psm == PSMZ32) ? 32 : (psm == PSMCT24 || psm == PSMZ24) ? 24 : (psm == PSMCT16 || psm == PSMCT16S || psm >= PSMZ16) ? 16 : (psm == PSMT8 || psm == PSMT8H) ? 8 : 4;
        uint32_t n = (uint32_t)(((uint64_t)rrw * rrh * bits + 7) / 8);
        if (n > g_dl_cap) { g_dl_cap = n; g_dl = (uint8_t*)realloc(g_dl, n); }
        if (g_dl) { memset(g_dl, 0, n); gs_exec_download(g_dl, n); g_dl_n = n; g_dl_pos = 0; }
    }
}
uint32_t gsgl_download(uint8_t* dst, uint32_t bytes)
{
    uint32_t n = g_dl_n - g_dl_pos; if (n > bytes) n = bytes;
    if (n) { memcpy(dst, g_dl + g_dl_pos, n); g_dl_pos += n; }
    if (n < bytes) memset(dst + n, 0, bytes - n);
    return bytes;
}

// ------------------------------------------------------------------ contexto OpenGL desta thread (Windows)
#ifdef _WIN32
static LRESULT CALLBACK gsgl_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
void* rda_glrc_janela(void);   // win_main.c: contexto OpenGL da janela (0 sem ele)
int rda_pf_janela(void);       // win_main.c: formato de pixel da janela (0 sem ele)
static int g_compart;           // 1: este contexto divide texturas com o da janela (imagem mostrada sem cópia)
static int gsgl_contexto(void)
{   // janela invisível só para ter um contexto OpenGL na thread do desenho
    WNDCLASSA wc = { 0 }; wc.lpfnWndProc = gsgl_wndproc; wc.hInstance = GetModuleHandleA(0); wc.lpszClassName = "rda_gsgl";
    RegisterClassA(&wc);
    HWND h = CreateWindowA("rda_gsgl", "", WS_POPUP, 0, 0, 1, 1, 0, 0, wc.hInstance, 0);
    if (!h) return 0;
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    pfd.cDepthBits = 24; pfd.cStencilBits = 8;
    int pf = rda_pf_janela();   // o mesmo formato de pixel da janela: exigido para dividir as texturas com ela
    if (pf > 0) DescribePixelFormat(dc, pf, sizeof pfd, &pfd); else pf = ChoosePixelFormat(dc, &pfd);
    if (!pf || !SetPixelFormat(dc, pf, &pfd)) return 0;
    HGLRC div = (HGLRC)rda_glrc_janela();   // criado pela janela já dividindo as texturas com ela
    if (div && !getenv("RDA_SEM_COMPARTILHAR") && wglMakeCurrent(dc, div)) g_compart = 1;
    else
    {
        if (div) fprintf(stderr, "[gsgl] contexto dividido não ficou ativo (erro %lu)\n", (unsigned long)GetLastError());
        HGLRC rc = wglCreateContext(dc); if (!rc || !wglMakeCurrent(dc, rc)) return 0;
    }
    fprintf(stderr, "[gsgl] imagem para a janela: %s\n", g_compart ? "direto na placa (texturas compartilhadas)" : "cópia pela memória");
    return 1;
}
#else
static int g_compart;
#include <dlfcn.h>
static int gsgl_contexto(void)
{   // teste no Linux: sem contexto dado por quem chama, cria um OSMesa (desenho em software) nesta thread
    if (gsgl_getproc) return 1;
    void* m = dlopen("libOSMesa.so.8", RTLD_NOW); if (!m) return 0;
    void* (*cria)(unsigned, int, int, int, void*) = (void* (*)(unsigned, int, int, int, void*))dlsym(m, "OSMesaCreateContextExt");
    int (*usa)(void*, void*, unsigned, int, int) = (int (*)(void*, void*, unsigned, int, int))dlsym(m, "OSMesaMakeCurrent");
    gsgl_getproc = (void* (*)(const char*))dlsym(m, "OSMesaGetProcAddress");
    if (!cria || !usa || !gsgl_getproc) return 0;
    void* c = cria(0x1908 /*GL_RGBA*/, 24, 8, 0, 0); static uint8_t buf[64 * 64 * 4];
    return c && usa(c, buf, 0x1401 /*GL_UNSIGNED_BYTE*/, 64, 64);
}
#endif

// ------------------------------------------------------------------ opções do renderizador (menu F1 / config\rda.ini)
// As mesmas do recvx-enhanced-port: resolução interna (0 = automática pela altura da janela), anti-serrilhado
// do 3D (0 desligado, 1 FXAA, 2 SMAA), dithering (0, 1 ligado, 2 deband), brilho -50..50, contraste 50..150 %,
// gama em décimos 5..20. Valem a partir do próximo quadro (lidas na thread do desenho).
volatile int gsgl_cfg_escala = 0, gsgl_cfg_aa = 0, gsgl_cfg_dith = 0, gsgl_cfg_brilho = 0, gsgl_cfg_contraste = 100, gsgl_cfg_gama = 10;
volatile int gsgl_cfg_wide;
int gsgl_layout_wide;
#define GSGL_ESCALA_MAX 4   // a imagem lida da placa cabe nos buffers da janela até 4x (2560 x 2048)
int gs_escala_real(void);   // gs_gl.c: a escala em que os quadros saem agora
static int escala_quer(void)
{
    int e = gsgl_cfg_escala;
    if (e <= 0) { e = (int)((float)gsgl_janela_h / 448.0f + 0.5f); }   // automática, como no recvx (auto_scale)
    return e < 1 ? 1 : e > GSGL_ESCALA_MAX ? GSGL_ESCALA_MAX : e;
}
static void aplica_cfg(void)
{
    gsgl_layout_wide = gsgl_cfg_wide;
    g_config.scale = escala_quer();
    g_config.anti_aliasing = gsgl_cfg_aa < 0 ? 0 : gsgl_cfg_aa > 2 ? 2 : gsgl_cfg_aa;
    g_config.dithering = gsgl_cfg_dith < 0 ? 0 : gsgl_cfg_dith > 2 ? 2 : gsgl_cfg_dith;
    g_config.brightness = gsgl_cfg_brilho < -50 ? -50 : gsgl_cfg_brilho > 50 ? 50 : gsgl_cfg_brilho;
    g_config.contrast = gsgl_cfg_contraste < 50 ? 50 : gsgl_cfg_contraste > 150 ? 150 : gsgl_cfg_contraste;
    g_config.gamma = gsgl_cfg_gama < 5 ? 5 : gsgl_cfg_gama > 20 ? 20 : gsgl_cfg_gama;
}

// ------------------------------------------------------------------ interface com o gs.c do Dead Aim
void gs_gif_reset_path(int path);   // gs.c (recvx): o caminho recomeça num GIFtag
static int g_ok = -1;
int gsgl_ativo(void) { return g_ok == 1; }
int gsgl_inicia(int escala)
{
    if (g_ok >= 0) return g_ok;
    g_ok = 0;
    fprintf(stderr, "[gsgl] iniciando\n"); fflush(stderr);
    if (!gsgl_contexto()) { fprintf(stderr, "[gsgl] sem contexto OpenGL\n"); return 0; }
    memset(&g_config, 0, sizeof g_config);
    (void)escala;
    g_config.aspect = ASPECT_4_3;
    g_config.hd_textures = g_hd_on; g_config.hd_textures_ui = 1; g_config.hd_textures_font = 1;   // Dead Aim: a fonte também pode ser trocada
    if (g_hd_dir[0]) snprintf(g_config.hd_textures_dir, sizeof g_config.hd_textures_dir, "%s", g_hd_dir);
    snprintf(g_config.save_dir, sizeof g_config.save_dir, "%s", g_hd_cache[0] ? g_hd_cache : ".");
    aplica_cfg();
    fprintf(stderr, "[gsgl] contexto ok\n"); fflush(stderr);
    gs_renderer_init();
    fprintf(stderr, "[gsgl] renderizador ok\n"); fflush(stderr);
    gs_reset();
    gs_frame_begin();
    fprintf(stderr, "[gsgl] primeiro quadro ok\n"); fflush(stderr);
    g_ok = 1;
    fprintf(stderr, "[gsgl] desenho pela placa de vídeo (renderizador do recvx-enhanced-port, MIT) ligado, resolução interna %dx\n", g_config.scale);
    gs_scene_begin(g_config.dithering != 0);
    return 1;
}
static uint32_t g_pacotes;   // pacotes recebidos desde o último quadro
static int g_hd_pendente;
static uint64_t g_ns_gif, g_ns_fim; static uint32_t g_nq;   // tempo da thread do desenho (log de desempenho)
static uint64_t g_tsc_gif;   // tempo dos pacotes em ciclos do processador (convertido no log)
void gsgl_gif(int path, const uint8_t* qw, uint32_t qwc, int novo)
{
    // port do Dead Aim: rdtsc em vez do relógio do sistema. Esta função roda uma vez por pacote (mais de
    // 8 mil por quadro nas salas cheias): as duas leituras do relógio custavam ~15% da thread do desenho.
    uint64_t t0 = __builtin_ia32_rdtsc();
    g_pacotes++;
    if (novo) gs_gif_reset_path(path);
    gs_gif_transfer(path, (const uint32_t*)qw, qwc);
    g_tsc_gif += __builtin_ia32_rdtsc() - t0;
}
void gsgl_contadores(uint32_t* prims, uint32_t* flushes, uint32_t* reloads, uint32_t* reuse, uint32_t* decodes, uint32_t* decode_kpx);
static void log_tempo(void)
{   // a cada 600 quadros: quanto a thread do desenho gastou por quadro, e em quê
    if (++g_nq < 600) return;
    {   // ciclos -> ns pela razão medida neste intervalo
        static uint64_t tsc0, ns0; uint64_t tsc = __builtin_ia32_rdtsc(), ns = SDL_GetTicksNS();
        if (tsc0 && tsc > tsc0 && ns > ns0) g_ns_gif = (uint64_t)((double)g_tsc_gif * (double)(ns - ns0) / (double)(tsc - tsc0));
        tsc0 = tsc; ns0 = ns; g_tsc_gif = 0;
    }
    uint32_t pr, fl, rl, reuse, dc, kpx; gsgl_contadores(&pr, &fl, &rl, &reuse, &dc, &kpx);
    fprintf(stderr, "[gsgl-tempo] por quadro: pacotes %.2f ms, fim do quadro %.2f ms | por quadro: %u primitivas, %u lotes | em 600 quadros: %u recargas de alvos, %u reutilizadas, %u texturas decodificadas (%u mil pixels)\n",
            g_ns_gif / 1e6 / g_nq, g_ns_fim / 1e6 / g_nq, pr / g_nq, fl / g_nq, rl, reuse, dc, kpx);
    { void gsgl_invalidacoes_log(void); gsgl_invalidacoes_log(); }
    g_nq = 0; g_ns_gif = g_ns_fim = 0;
}
int gsgl_le_final(uint32_t* out, int W, int H, int bgra);   // gs_gl.c (adição do port)
int gsgl_blit_final(unsigned int dst_fbo, int W, int H);
void gs_scene_begin(int scene); void gs_scene_aa(uint32_t fbp, uint32_t fbw);   // gs_gl.c
// fim de um quadro do jogo: executa o quadro e lê a imagem da área de tela na resolução interna (BGRA,
// linha de cima primeiro). Devolve o buffer (válido até o próximo quadro) e o tamanho; 0 se não havia imagem.
static uint32_t* g_hd; static int g_hd_w, g_hd_h, g_hd_cap;
const uint32_t* gsgl_quadro_hd(int W, int H, uint32_t fbp_pag, uint32_t fbw, uint32_t psm, int* ow, int* oh)
{
    if (g_interp) { if (g_hd && g_hd_w) { *ow = g_hd_w; *oh = g_hd_h; return g_hd; } return 0; }   // (diagnóstico; com interpolação o quadro sai por gsgl_quadro_tex)
    if (!g_pacotes && g_hd && g_hd_w) { *ow = g_hd_w; *oh = g_hd_h; return g_hd; }   // nada novo: repete
    g_pacotes = 0;
    gs.disp_fbp = fbp_pag; gs.disp_fbw = fbw; gs.disp_psm = psm; gs.disp_dw = (uint32_t)W; gs.disp_dh = (uint32_t)H;
    if (g_config.anti_aliasing || g_config.dithering) gs_scene_aa(fbp_pag, fbw ? fbw : 10);   // como no recvx, ao fim do 3D
    gs_frame_executed(0, 0);
    g_hd_pendente = 1;
    int s = gs_escala_real();
    int n = W * s * H * s, ok = 0;
    if (n > g_hd_cap) { free(g_hd); g_hd = (uint32_t*)malloc((size_t)n * 4); g_hd_cap = g_hd ? n : 0; }
    if (g_hd) { s = gsgl_le_final(g_hd, W, H, 1); ok = s > 0; }
    aplica_cfg();          // opções novas valem no próximo quadro (gs_frame_executed troca a escala no início dele)
    gs_frame_begin();
    gs_scene_begin(g_config.dithering != 0);
    if (!ok) return 0;
    g_hd_w = W * s; g_hd_h = H * s; *ow = g_hd_w; *oh = g_hd_h;
    return g_hd;
}
int gsgl_escala_atual(void) { return gs_escala_real(); }   // a escala de agora (a resolução dinâmica pode estar abaixo da configurada)

// ------------------------------------------------------------------ imagem para a janela sem cópia (contextos compartilhados)
// Três texturas (uma por buffer da janela). A thread do desenho escreve a do índice k (que a janela não
// está usando), põe uma cerca (pronto) e a janela espera essa cerca na placa antes de desenhar; depois de
// desenhar, a janela põe outra cerca (usado) que a thread do desenho espera antes de escrever de novo.
int gsgl_compartilhado(void) { return g_ok == 1 && g_compart; }
void* volatile gsgl_cerca_pronto[3];
void* volatile gsgl_cerca_usado[3];
GLuint gsgl_pt_depth[3];
int gsgl_depth_ok[3];
extern int gsgl_blit_depth(unsigned,int,int);
static GLuint pt_tex[3], pt_fbo[3]; static int pt_w[3], pt_h[3], pt_ult = -1;
static uint64_t pt_version[3], pt_sequence;
static void prepara_slot(int k, int tw, int th)
{
    {   // a janela terminou de usar esta textura?
        GLsync u = (GLsync)__atomic_exchange_n(&gsgl_cerca_usado[k], (void*)0, __ATOMIC_ACQ_REL);
        if (u)
        {
            typedef void (GLAPIENTRY* EsperaNaPlaca)(GLsync, GLbitfield, GLuint64); static EsperaNaPlaca ws; static int t;
            if (!t) { t = 1; ws = (EsperaNaPlaca)SDL_GL_GetProcAddress("glWaitSync"); }
            if (ws) ws(u, 0, 0xFFFFFFFFFFFFFFFFull /*GL_TIMEOUT_IGNORED*/); else glClientWaitSync(u, 0, 100000000ull);
            glDeleteSync(u);
        }
    }
    if (!pt_tex[k]) { glGenTextures(1, &pt_tex[k]); glGenFramebuffers(1, &pt_fbo[k]); }
    if (pt_w[k] != tw || pt_h[k] != th)
    {
        glBindTexture(GL_TEXTURE_2D, pt_tex[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, pt_fbo[k]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pt_tex[k], 0);
        if(getenv("RDA_DLSS") && atoi(getenv("RDA_DLSS"))==1) {
            if(!gsgl_pt_depth[k]) glGenTextures(1,&gsgl_pt_depth[k]);
            glBindTexture(GL_TEXTURE_2D,gsgl_pt_depth[k]);
            glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT32F,tw,th,0,GL_DEPTH_COMPONENT,GL_FLOAT,NULL);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,gsgl_pt_depth[k],0);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        pt_w[k] = tw; pt_h[k] = th;
    }
}
static void publica_slot(int k)
{
    {
        GLsync f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        {   // a cerca precisa chegar à placa antes da janela esperar por ela
            typedef void (GLAPIENTRY* Descarga)(void); static Descarga fl; static int t;
            if (!t) { t = 1; fl = (Descarga)SDL_GL_GetProcAddress("glFlush"); }
            if (fl) fl();
        }
        GLsync v = (GLsync)__atomic_exchange_n(&gsgl_cerca_pronto[k], (void*)f, __ATOMIC_ACQ_REL);
        if (v) glDeleteSync(v);
    }
}
static void interp_proximo(void); static void interp_teste(void);
unsigned int gsgl_quadro_tex(int k, int W, int H, uint32_t fbp_pag, uint32_t fbw, uint32_t psm, int* ow, int* oh)
{
    if (k < 0 || k > 2) return 0;
    gsgl_depth_ok[k]=0;
    int novo = g_pacotes != 0 || pt_ult < 0;
    int tw, th, ok = 0, proximo_feito = 0;
    uint64_t tq0 = SDL_GetTicksNS();
    if (novo)
    {
        g_pacotes = 0;
        gs.disp_fbp = fbp_pag; gs.disp_fbw = fbw; gs.disp_psm = psm; gs.disp_dw = (uint32_t)W; gs.disp_dh = (uint32_t)H;
        if (g_interp) executa_pendente();
        if (g_config.anti_aliasing || g_config.dithering) gs_scene_aa(fbp_pag, fbw ? fbw : 10);
        gs_frame_executed(g_interp, !g_interp);
        g_hd_pendente = 1;
        int s = gs_escala_real();
        tw = W * s;
        th = H * s;
        g_iW = W; g_iH = H;
        if (g_interp)
        {   // as imagens deste quadro saem pelo tique (gsgl_interp_tick), entre ele e o anterior
            interp_troca();
            interp_teste();
            interp_proximo(); proximo_feito = 1;
            if (g_interp && g_cur_ok && !live_mode) { g_ns_fim += SDL_GetTicksNS() - tq0; log_tempo(); return 0; }
        }
    }
    else
    {   // An unchanged frame keeps its own extent even if scanout registers have changed.
        tw = pt_w[pt_ult];
        th = pt_h[pt_ult];
        if (pt_version[k] && pt_version[k] == pt_version[pt_ult]) {
            *ow = tw; *oh = th;
            g_ns_fim += SDL_GetTicksNS() - tq0; log_tempo();
            return pt_tex[k];
        }
    }
    prepara_slot(k, tw, th);
    if (novo) {
        pt_version[k] = 0;
        ok = gsgl_blit_final(pt_fbo[k], W, H) > 0;
        if(ok && gsgl_pt_depth[k]) gsgl_depth_ok[k]=gsgl_blit_depth(pt_fbo[k],W,H);
    }
    else if (pt_ult != k)
    {   // nada novo: repete a última imagem nesta textura
        glBindFramebuffer(GL_READ_FRAMEBUFFER, pt_fbo[pt_ult]); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, pt_fbo[k]);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, tw, th, 0, 0, tw, th, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        ok = 1;
    }
    else ok = 1;
    if (novo && !proximo_feito) interp_proximo();
    if (!ok) return 0;
    publica_slot(k);
    pt_version[k] = novo ? ++pt_sequence : pt_version[pt_ult];
    pt_ult = k; *ow = tw; *oh = th;
    g_ns_fim += SDL_GetTicksNS() - tq0; log_tempo();
    return pt_tex[k];
}

/* teste: imagem de um framebuffer em BMP (de baixo para cima, como o BMP) */
static void salva_fbo(unsigned int fbo, int tw, int th, const char* fn)
{
    static uint8_t* px; static size_t cap; size_t need = (size_t)tw * th * 4;
    if (need > cap) { free(px); px = malloc(need); cap = need; }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo); glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, tw, th, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, px); glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    FILE* f = fopen(fn, "wb");
    if (!f) return;
    uint32_t sz = 54 + (uint32_t)need; uint8_t h[54] = { 'B', 'M' }; memcpy(h + 2, &sz, 4); h[10] = 54; h[14] = 40;
    int32_t w32 = tw, h32 = th; memcpy(h + 18, &w32, 4); memcpy(h + 22, &h32, 4); h[26] = 1; h[28] = 32;
    fwrite(h, 1, 54, f); fwrite(px, 1, need, f); fclose(f);
}
/* teste: RDA_INTERP_TESTE=v[:dir] — no primeiro quadro a partir do VSync v, grava o anterior (t = 0 de verdade), o
   quadro refeito em t = 0, 1/3, 2/3 e o próprio quadro (t = 1) em dir\interp_*.bmp */
static void interp_teste(void)
{
    static long v0 = -2; static char dir[512];
    if (v0 == -2) { const char* e = getenv("RDA_INTERP_TESTE"); v0 = -1; if (e) { v0 = atol(e); const char* d = strchr(e, ':'); snprintf(dir, sizeof dir, "%s", d && d[1] ? d + 1 : "logs"); } }
    extern unsigned long g_vsync_count;
    if (v0 < 0 || (long)g_vsync_count < v0 || !g_cur_ok) return;
    v0 = -1;
    int s = gs_escala_real(), tw = g_iW * s, th = g_iH * s;
    static GLuint tex, fbo;
    if (!tex) { glGenTextures(1, &tex); glGenFramebuffers(1, &fbo); }
    glBindTexture(GL_TEXTURE_2D, tex); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0); glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0); glBindFramebuffer(GL_FRAMEBUFFER, 0);
    char fn[700];
    if (pt_ult >= 0) { snprintf(fn, sizeof fn, "%s/interp_0_anterior.bmp", dir); salva_fbo(pt_fbo[pt_ult], tw, th, fn); }
    static const float ts[4] = { 0.0f, 1.0f / 3, 2.0f / 3, 1.0f };
    for (int i = 0; i < 4; i++) {
        uint64_t t0 = SDL_GetTicksNS();
        desenha_intermedio(fbo, ts[i]);
        glFinish();
        fprintf(stderr, "[interp-teste] t=%.2f em %.2f ms\n", ts[i], (SDL_GetTicksNS() - t0) / 1e6);
        snprintf(fn, sizeof fn, "%s/interp_%d_t%02d.bmp", dir, i + 1, (int)(ts[i] * 100 + 0.5f)); salva_fbo(fbo, tw, th, fn);
    }
    gsgl_blit_final(fbo, g_iW, g_iH);
    snprintf(fn, sizeof fn, "%s/interp_5_final.bmp", dir); salva_fbo(fbo, tw, th, fn);
    fprintf(stderr, "[interp-teste] gravado em %s (vértices %zu, com par %s)\n", dir, g_q[q_cur].nvv, g_cur_ok ? "sim" : "não");
}
/* depois da troca: o próximo quadro grava (interpolação) ou executa na hora */
static void interp_proximo(void)
{
    int quer = g_interp_cfg && g_compart;
    pose_mode = g_interp_cfg == 2;
    // Use only the current packet stream. No vertex matching or previous pose.
    live_mode = g_interp_cfg == 3;
    if (pose_mode || live_mode) {
        extern unsigned long g_vsync_count;
        extern volatile unsigned long g_pc_em_jogo_vs;
        unsigned long last = g_pc_em_jogo_vs;
        quer = quer && last && g_vsync_count - last <= 3;
    }
    if (g_interp && quer) return;   // o começo do próximo quadro fica para quando ele for executado
    if (g_interp)
    {
        g_interp = 0; g_cur_ok = 0; q_cur = q_ant = -1; g_config.interpolate = 0;
        aplica_cfg(); gs_frame_begin(); gs_scene_begin(g_config.dithering != 0);
        fprintf(stderr, "[interp] quadros intermediários desligados\n");
        return;
    }
    aplica_cfg();
    if (quer) g_config.interpolate = 1;
    gs_frame_begin(); gs_scene_begin(g_config.dithering != 0);
    if (!quer) return;
    g_interp = 1; q_cur = q_ant = -1; g_cur_ok = 0;
    quadro_limpa(&g_q[q_rec], 0);
    g_q[q_rec].iniciado = 1; g_q[q_rec].inicio = gs; gs_tex_epoch = 0;
    fprintf(stderr,live_mode ? "[camera] segunda vista por entrada, sem mistura de vertices\n" : "[interp] quadros intermediários ligados\n");
}
/* imagem intermediária (ou a do próprio quadro, t = 1) na textura k da janela */
unsigned int gsgl_intermedio_tex(int k, int* ow, int* oh)
{
    if (k < 0 || k > 2 || !g_interp || q_cur < 0) return 0;
    int s = gs_escala_real(), tw = g_iW * s, th = g_iH * s, ok;
    uint64_t t0 = SDL_GetTicksNS();
    prepara_slot(k, tw, th);
    gsgl_depth_ok[k]=0;
    if(live_mode) {
        if(!g_cur_ok) return 0;
        live_depth_requested=gsgl_pt_depth[k]!=0;
        live_depth_valid=0;
        ok=desenha_intermedio(pt_fbo[k],1.f);
        gsgl_depth_ok[k]=ok && live_depth_valid;
        g_final_mostrado=1;
        g_n_inter++; g_ns_inter+=SDL_GetTicksNS()-t0;
    } else if (g_t_alvo >= 1.0f || !g_cur_ok) { ok = gsgl_blit_final(pt_fbo[k], g_iW, g_iH) > 0; g_final_mostrado = 1; g_n_final++; }
    else { ok = desenha_intermedio(pt_fbo[k], g_t_alvo); g_n_inter++; g_ns_inter += SDL_GetTicksNS() - t0; }
    if (!ok) { g_final_mostrado = 1; return 0; }
    publica_slot(k);
    pt_version[k] = ++pt_sequence; pt_ult = k; *ow = tw; *oh = th;
    {   // log a cada 10 s
        static uint64_t ult; uint64_t agora = SDL_GetTicksNS();
        if (!ult) ult = agora;
        if (agora - ult > 10000000000ull) {
            if(live_mode) fprintf(stderr,"[camera] vistas=%lu media=%.2f ms\n",g_n_inter,g_n_inter ? g_ns_inter / 1e6 / g_n_inter : 0.0);
            else fprintf(stderr, "[interp] em 10 s: %lu intermediárias (%.2f ms cada), %lu do próprio quadro, %lu cortes; quadro do jogo a cada %.2f ms\n",
                    g_n_inter, g_n_inter ? g_ns_inter / 1e6 / g_n_inter : 0.0, g_n_final, g_n_corte, g_dur / 1e6);
            g_n_inter = g_n_final = g_n_corte = 0; g_ns_inter = 0; ult = agora;
        }
    }
    return pt_tex[k];
}
int rda_janela_livre(void); void rda_entrega_intermedio(void);   // win_main.c
/* thread do desenho, entre os pacotes: a janela já pegou a última imagem? então a próxima */
void gsgl_interp_tick(void)
{
    if (!g_interp || q_cur < 0 || g_final_mostrado || g_ok != 1) return;
    if (!rda_janela_livre()) return;
    extern int gs_flips_pendentes(void);
    // o próximo quadro já chegou (o desenho está atrás): só a imagem deste (uma cópia), e ele em seguida
    double t = g_cur_ok && gs_flips_pendentes() <= 0 ? (double)(SDL_GetTicksNS() - g_t_quadro) / (double)g_dur : 1.0;
    if(live_mode) {
        if(!g_cur_ok || t>=0.85) { g_final_mostrado=1; return; }
        // Start before half-tick to leave time for the GPU submission.
        if(t<0.37) return;
        extern volatile int g_host_rx,g_host_ry,g_pc_mdx,g_pc_mdy;
        extern int g_shoulder_aim,g_stick_inv,g_mouse_inv_pc;
        extern float g_stick_sens,g_mira_sens,g_mouse_sens_pc;
        g_final_mostrado=1;
        extern unsigned long g_vsync_count;
        if(!g_shoulder_aim || !shoulder_view_read(live_lens,g_vsync_count)) return;
        float rx=(g_host_rx-128)/127.f,ry=(g_host_ry-128)/127.f;
        rx=fabsf(rx)>.1f?copysignf((fabsf(rx)-.1f)/.9f,rx):0;
        ry=fabsf(ry)>.1f?copysignf((fabsf(ry)-.1f)/.9f,ry):0;
        float sens=.0024f*g_mira_sens*g_mouse_sens_pc;
        live_yaw=rx*.014f*g_stick_sens+__atomic_load_n(&g_pc_mdx,__ATOMIC_RELAXED)*sens;
        live_pitch=ry*.011f*g_stick_sens*(g_stick_inv?-1:1)+__atomic_load_n(&g_pc_mdy,__ATOMIC_RELAXED)*sens*(g_mouse_inv_pc?-1:1);
        if(fabsf(live_yaw)+fabsf(live_pitch)>.00001f && fabsf(live_yaw)+fabsf(live_pitch)<.05f)
            rda_entrega_intermedio();
        live_yaw=live_pitch=0;
        return;
    }
    if (pose_mode) {
        /* Pending flips take priority. Limit the replay to one per tick,
           and never start it once the half-tick deadline has passed. */
        if (pose_sent && t < 0.5) return;
        g_t_alvo = !pose_sent && t < 0.5 ? 0.5f : 1.0f;
        pose_sent = 1;
    } else g_t_alvo = t >= 1.0 ? 1.0f : (float)t;
    rda_entrega_intermedio();
}

void gsgl_hd_apos_quadro(void)
{
    if (!g_hd_pendente) return;
    g_hd_pendente = 0;
    extern void hdpack_frame(int faded);
    hdpack_frame(0);
}

// ------------------------------------------------------------------ gravação/reprodução de quadros (diagnóstico, RDA_GSDUMP)
// Com o renderizador gsgl a memória de vídeo e os registradores estão aqui (gs_mem, gs), não no gs.c antigo.
extern uint8_t gs_mem[];
void gsgl_rts_para_mem(void);
void gsgl_estado_grava(FILE* f)
{
    if (g_interp) executa_pendente();
    gs_flush(); gsgl_rts_para_mem();
    uint32_t n = (uint32_t)sizeof gs;
    fwrite("RDAGSG1", 1, 8, f); fwrite(gs_mem, 1, 4u << 20, f); fwrite(&n, 4, 1, f); fwrite(&gs, sizeof gs, 1, f);
}
int gsgl_estado_carrega(FILE* f)   // depois do "RDAGSG1"
{
    uint32_t n = 0;
    if (fread(gs_mem, 1, 4u << 20, f) != (4u << 20) || fread(&n, 4, 1, f) != 1 || n != sizeof gs || fread(&gs, sizeof gs, 1, f) != 1) return 0;
    extern void gsgl_memory_replaced(void);
    gsgl_memory_replaced();
    return 1;
}
void crash_thread_init(void) {}   // (o recvx registra a thread para o relatório de falhas)
int g_rp_quadro;   // diagnóstico: quadro atual do replay (gsr_gl)
