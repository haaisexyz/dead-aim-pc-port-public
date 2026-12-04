// gs_replay.c — reproduz um quadro gravado com RDA_GSDUMP (diagnóstico do desenho, fora do jogo).
// Uso: gs_replay arquivo.gsd saida.ppm [fbp]   (RDA_SONDA=x,y mostra tudo o que tocou um pixel)
// Port nativo do Dead Aim por haaisexyz.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
int gs_replay_carrega(FILE* f);
void gs_replay_sync(void);
void gs_gif_process(const uint8_t* qw, uint32_t count);
void gs_gif_process_path(int path, const uint8_t* qw, uint32_t count);
int gs_frame_rgba(uint32_t* out, int* w, int* h);
const uint64_t* g_disp_regs;
uint32_t g_dma_cur_addr; int g_dma_cur_ch; unsigned g_trace_pos; uint32_t g_trace_ring[256]; unsigned long g_vsync_count = 99999;
uint8_t g_vu0_code[4096], g_vu0_mem[4096], g_vu1_code[16384], g_vu1_mem[16384];
uint32_t g_vu1_kick, g_vu1_prog_gs;
uint8_t* ram; uint8_t spr[16384];
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
static pthread_mutex_t tmx = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t tcv = PTHREAD_COND_INITIALIZER;
static volatile int g_dormindo[16], g_ndormindo;
void gs_cria_thread(void* (*fn)(void*), void* arg) { pthread_t t; pthread_create(&t, 0, fn, arg); pthread_detach(t); }
int gs_ncpu(void) { return getenv("RDA_NCPU") ? atoi(getenv("RDA_NCPU")) : 1; }
void gs_cede(int* n) { int k = (*n)++; if (k < 256) { __builtin_ia32_pause(); return; } if (k < 4096) { sched_yield(); return; } usleep(50); }
void gs_trab_dorme(int k) { (void)k; pthread_mutex_lock(&tmx); struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 2000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; } pthread_cond_timedwait(&tcv, &tmx, &ts); pthread_mutex_unlock(&tmx); }
void gs_trab_acorda(void) { pthread_mutex_lock(&tmx); pthread_cond_broadcast(&tcv); pthread_mutex_unlock(&tmx); }
volatile int* gs_trab_flag(int k) { return &g_dormindo[k]; }
volatile int* gs_trab_ndormindo(void) { return &g_ndormindo; }
uint32_t io_read32(uint32_t a) { (void)a; return 0; }
void vu1_report(void) {}
int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "uso: %s arquivo.gsd saida.ppm\n", argv[0]); return 1; }
    int nq = 0; long np = 0;
    { const char* e = getenv("RDA_PULA"); if (e) { extern int g_gs_skip; extern uint32_t g_gs_fbp_tela; g_gs_skip = 1; g_gs_fbp_tela = (uint32_t)atoi(e); } }
    int rep = getenv("RDA_REPETE") ? atoi(getenv("RDA_REPETE")) : 1;
    for (int it = 0; it < rep; it++) {
    FILE* f = fopen(argv[1], "rb"); if (!f || !gs_replay_carrega(f)) { fprintf(stderr, "arquivo inválido\n"); return 1; }
    static uint64_t regs[0x20];
    uint8_t* buf = 0; uint32_t cap = 0;
    for (;;)
    {
        uint32_t h[4]; if (fread(h, 1, 16, f) != 16) break;
        uint32_t type = h[0], size = h[1], aux = h[2], sz = (size + 15) & ~15u;
        if (sz > cap) { cap = sz * 2 + 4096; buf = realloc(buf, cap); }
        if (fread(buf, 1, sz, f) != sz) break;
        np++; g_vu1_prog_gs = aux;
        if (type >= 5 && type <= 7) gs_gif_process_path(type == 5 ? 2 : type == 6 ? 1 : 0x11, buf, size / 16);
        else if (type == 1) gs_gif_process(buf, size / 16);
        else if (type == 2 || type == 3) { memcpy(regs, buf, sizeof regs); g_disp_regs = regs; nq++; }
    }
    gs_replay_sync(); fclose(f);
    }
    static uint32_t img[1024 * 1024]; int w, hh;
    gs_frame_rgba(img, &w, &hh);
    FILE* o = fopen(argv[2], "wb"); fprintf(o, "P6\n%d %d\n255\n", w, hh);
    for (int i = 0; i < w * hh; i++) { uint8_t c[3] = { img[i] & 255, (img[i] >> 8) & 255, (img[i] >> 16) & 255 }; fwrite(c, 1, 3, o); }
    fclose(o);
    { extern void gs_contadores(void); gs_contadores(); }
    fprintf(stderr, "[replay] %ld pacotes, %d trocas de quadro, imagem %dx%d\n", np, nq, w, hh);
    return 0;
}
