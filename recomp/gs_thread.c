// gs_thread.c — o GS (chip de vídeo) roda numa thread própria, em paralelo com o jogo, como no
// PS2 de verdade (e como o MTGS do PCSX2). O jogo só copia os pacotes de desenho para uma fila e
// segue em frente; a thread do GS desenha. Se o desenho atrasar mais de 2 quadros, a thread pula
// o desenho dos quadros atrasados (mas aplica as texturas e registradores), então a lógica do jogo
// nunca fica mais lenta por causa do desenho. Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
// gravação de quadros do GS pedida pelo programa (diagnóstico; ver gs_dump_pedir)
volatile int g_dump_req_n; char g_dump_req_path[512];
void gs_dump_pedir(int quadros) { if (g_dump_req_path[0]) g_dump_req_n = quadros; }
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#include <sched.h>
#endif
#define LOG(...) fprintf(stderr, __VA_ARGS__)

void gs_gif_process(const uint8_t* qw, uint32_t count);
extern int g_gs_skip;
extern uint64_t gs_priv[0x200];
const uint64_t* g_disp_regs;
void gs_on_flip(void);   // ee_rt.c: mostra o quadro (janela / gravação de teste)

#define RING (64u << 20)
// fila circular entre threads. São duas: jogo -> thread do VU1 (R_VU) e (VU1 ou jogo) -> thread do GS (R_GS).
// A thread do VU1 roda os microprogramas 3D em paralelo com o jogo (o VU1 era mais da metade do tempo da
// thread do jogo) e repassa tudo, na mesma ordem, para a thread do GS.
typedef struct
{
    uint8_t* buf; volatile uint64_t head, tail;
#ifdef _WIN32
    HANDLE ev; volatile int dorme;   // dorme: the consumer is (about to be) blocked on ev
#else
    pthread_mutex_t mx; pthread_cond_t cv;
#endif
} Ring;
static Ring R_GS, R_VU;
static uint64_t tempo_ms(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}
int gs_ncpu(void);
static uint8_t* ring;                           // != 0: threads iniciadas
static volatile unsigned long flips_in, flips_out;
static int g_sync = -1;
static int g_mtvu = -1;                         // 1: VU1 em thread própria (padrão); RDA_GS_SYNC=1: desenha na hora (depuração)
unsigned long g_gs_frames_skipped, g_gs_frames_drawn;
#ifdef _WIN32
static __thread int t_sou_vu;   // __declspec(thread) é ignorado pelo GCC do MinGW        // esta thread é a do VU1 (o que ela manda vai direto para o GS)
#else
static __thread int t_sou_vu;
#endif

typedef struct { uint32_t type, size, aux; } Hdr;   // aux: microprograma do VU1 que gerou o pacote (diagnóstico)
static uint32_t g_push_aux; uint32_t g_vu1_prog_gs;

static void ring_init(Ring* r)
{
    r->buf = malloc(RING); r->head = r->tail = 0;
#ifdef _WIN32
    r->ev = CreateEventA(0, FALSE, FALSE, 0);
#else
    pthread_mutex_init(&r->mx, 0); pthread_cond_init(&r->cv, 0);
#endif
}
#ifdef _WIN32
static void wake_r(Ring* r) { SetEvent(r->ev); }
static void wait_r(Ring* r)
{   // A short spin first (RDA_FILA_GIRO_US, default 50 µs): in a heavy room the VU1 thread hands the GS a packet every
    // few microseconds, the GS drained each one and went to sleep, and every next packet paid a SetEvent (17% of the
    // VU1 thread). Staying awake that long lets the producer skip the kernel call; a longer gap still sleeps.
    static int giro_us = -1; static LONGLONG por_us;
    if (giro_us < 0) { const char* e = getenv("RDA_FILA_GIRO_US"); LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); por_us = fq.QuadPart / 1000000 ? fq.QuadPart / 1000000 : 1; giro_us = e ? atoi(e) : 50; }
    if (giro_us > 0)
    {
        LARGE_INTEGER t0, t; QueryPerformanceCounter(&t0);
        for (unsigned i = 1;; i++)
        {
            if (__atomic_load_n(&r->head, __ATOMIC_ACQUIRE) != r->tail) return;
            __builtin_ia32_pause();
            if (!(i & 15)) { QueryPerformanceCounter(&t); if (t.QuadPart - t0.QuadPart > giro_us * por_us) break; }
        }
    }
    // announce the sleep before the last look at the ring (the producer looks at dorme after publishing head)
    __atomic_store_n(&r->dorme, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&r->head, __ATOMIC_SEQ_CST) == r->tail) WaitForSingleObject(r->ev, 2);
    __atomic_store_n(&r->dorme, 0, __ATOMIC_RELAXED);
}
// after a push: SetEvent is a kernel call, and it cost the VU1 thread an eighth of its time when it ran for every
// packet while the consumer was busy anyway. Only a consumer that announced its sleep is signalled.
static void wake_if_asleep(Ring* r) { if (__atomic_load_n(&r->dorme, __ATOMIC_SEQ_CST)) SetEvent(r->ev); }
static void nap(void) { Sleep(0); }
#else
static void wake_r(Ring* r) { pthread_mutex_lock(&r->mx); pthread_cond_signal(&r->cv); pthread_mutex_unlock(&r->mx); }
static void wait_r(Ring* r) { pthread_mutex_lock(&r->mx); if (__atomic_load_n(&r->head, __ATOMIC_ACQUIRE) == r->tail) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 2000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; } pthread_cond_timedwait(&r->cv, &r->mx, &ts); } pthread_mutex_unlock(&r->mx); }
static void nap(void) { usleep(100); }
static void wake_if_asleep(Ring* r) { wake_r(r); }
#endif

static void ring_push(Ring* r, uint32_t type, uint32_t aux, const void* a, uint32_t na)
{
    uint32_t total = 16 + ((na + 15) & ~15u);
    while (__atomic_load_n(&r->head, __ATOMIC_RELAXED) + total + 64 - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) > RING) { wake_r(r); nap(); }
    uint64_t h = r->head;
    uint8_t tmp[16]; memset(tmp, 0, 16); Hdr hd = { type, na, aux }; memcpy(tmp, &hd, sizeof hd);
    const uint8_t* parts[2] = { tmp, (const uint8_t*)a }; uint32_t sizes[2] = { 16, na };
    uint64_t pos = h;
    for (int k = 0; k < 2; k++)
    {
        uint32_t n = sizes[k]; const uint8_t* src = parts[k];
        while (n) { uint32_t off = (uint32_t)(pos % RING), c = RING - off; if (c > n) c = n; memcpy(r->buf + off, src, c); src += c; n -= c; pos += c; }
    }
    __atomic_store_n(&r->head, h + total, __ATOMIC_SEQ_CST);
    wake_if_asleep(r);
}
static void ring_pull(Ring* r, uint8_t* dst, uint64_t pos, uint32_t n)
{
    while (n) { uint32_t off = (uint32_t)(pos % RING), c = RING - off; if (c > n) c = n; memcpy(dst, r->buf + off, c); dst += c; n -= c; pos += c; }
}
// o que o jogo manda entra na fila do VU1 (se ela existe); o que a thread do VU1 manda vai para o GS
static void push(uint32_t type, const void* a, uint32_t na)
{
    ring_push((g_mtvu && !t_sou_vu) ? &R_VU : &R_GS, type, g_push_aux, a, na);
}

// thread do VU1: roda os pacotes do VIF1 e repassa o resto, na ordem, para a thread do GS
void gfx_vif1_data(const uint8_t* qw, uint32_t count);
#ifdef _WIN32
static DWORD WINAPI vu_main(LPVOID p)
#else
static void* vu_main(void* p)
#endif
{
    (void)p; t_sou_vu = 1;
#ifdef _WIN32
    { extern void amostra_registra(const char*); amostra_registra("vu1"); }
#endif
    static uint8_t* buf; static uint32_t cap;
    Ring* r = &R_VU;
    for (;;)
    {
        uint64_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        if (r->tail == h) { wait_r(r); continue; }
        Hdr hd; uint8_t t16[16]; ring_pull(r, t16, r->tail, 16); memcpy(&hd, t16, sizeof hd);
        if (hd.size > cap) { cap = hd.size * 2 + 4096; buf = realloc(buf, cap); }
        ring_pull(r, buf, r->tail + 16, hd.size);
        uint64_t next = r->tail + 16 + ((hd.size + 15) & ~15u);
        uint64_t t0 = __builtin_ia32_rdtsc();
        if (hd.type == 4) gfx_vif1_data(buf, hd.size / 16);
        else ring_push(&R_GS, hd.type, hd.aux, buf, hd.size);
        { extern uint64_t g_t_vu1thr; g_t_vu1thr += __builtin_ia32_rdtsc() - t0; }
        __atomic_store_n(&r->tail, next, __ATOMIC_RELEASE);
    }
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI gs_main(LPVOID p)
#else
static void* gs_main(void* p)
#endif
{
    (void)p;
#ifdef _WIN32
    { extern void amostra_registra(const char*); amostra_registra("gs"); }
#endif
    static uint8_t* buf; static uint32_t cap;
    extern void gsgl_interp_tick(void);
    unsigned ntique = 0;
    for (;;)
    {
        Ring* r = &R_GS;
        uint64_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        if (r->tail == h) { gsgl_interp_tick(); { extern long long g_gs_ocioso; LARGE_INTEGER a, b; QueryPerformanceCounter(&a); wait_r(r); QueryPerformanceCounter(&b); g_gs_ocioso += b.QuadPart - a.QuadPart; } continue; }   // idle time: RDA_GPU_QUADROS
        if (!(++ntique & 15)) gsgl_interp_tick();   // quadros intermediários também com a fila cheia
        uint64_t t_ini = __builtin_ia32_rdtsc();
        Hdr hd; uint8_t t16[16]; ring_pull(r, t16, r->tail, 16); memcpy(&hd, t16, sizeof hd);
        if (hd.size > cap) { cap = hd.size * 2 + 4096; buf = realloc(buf, cap); }
        ring_pull(r, buf, r->tail + 16, hd.size);
        uint64_t next = r->tail + 16 + ((hd.size + 15) & ~15u);
        if (hd.type >= 5 && hd.type <= 7) { g_vu1_prog_gs = hd.aux; extern void gs_gif_process_path(int, const uint8_t*, uint32_t); gs_gif_process_path(hd.type == 5 ? 2 : hd.type == 6 ? 1 : 0x11, buf, hd.size / 16); }
        else if (hd.type == 1)
        {   // fila do GS mais da metade cheia: o jogo ia ter que esperar (travadinha); pula o desenho na tela até alcançar
            extern int g_gs_pressao;
            g_gs_pressao = (__atomic_load_n(&r->head, __ATOMIC_ACQUIRE) - r->tail) > RING / 2;
            gs_gif_process(buf, hd.size / 16);
        }
        else if (hd.type == 4) gfx_vif1_data(buf, hd.size / 16);
        else if (hd.type == 3)
        {   // apresentação de tela parada: não mexe na contagem de quadros nem no pulo
            static uint64_t regs3[0x20];
            memcpy(regs3, buf, sizeof regs3);
            g_disp_regs = regs3;
            g_gs_skip = 0;   // tela parada: o desenho já alcançou o jogo
            gs_on_flip();
        }
        else if (hd.type == 2)
        {
            static uint64_t regs[0x20];
            memcpy(regs, buf, sizeof regs);
            g_disp_regs = regs;
            if (!g_gs_skip) { extern uint64_t g_t_tela; uint64_t tp0 = __builtin_ia32_rdtsc(); gs_on_flip(); g_t_tela += __builtin_ia32_rdtsc() - tp0; g_gs_frames_drawn++; } else g_gs_frames_skipped++;
            { extern uint32_t g_gs_fbp_tela; g_gs_fbp_tela = regs[0x70 / 8] & 0x1FF; }
            __atomic_add_fetch(&flips_out, 1, __ATOMIC_RELEASE);
            // PULO DE QUADROS SEM DESACELERAR O JOGO: se o jogo já terminou outro quadro depois do próximo,
            // o próximo não precisa aparecer (só aplica texturas/registradores, muito rápido) — o desenho vai
            // direto para o quadro mais novo. Sem limite de pulos seguidos: assim o desenho nunca fica para
            // trás (nem atraso de controle, nem jogo lento). Só garante uma imagem a cada 250 ms.
            // RITMO FIXO: em vez de pular "quando dá" (o que mostrava quadros em intervalos irregulares — o
            // movimento dava saltos e parecia acelerado), mostra 1 de cada N quadros, sempre igual:
            // N = 1 (60 por segundo), 2 (30) ou 3 (20). N sobe quando o desenho fica para trás e desce quando
            // sobra folga por um tempo. A lógica do jogo continua a 60 em qualquer caso.
            { static int nopulo = -1; static uint64_t ult; static unsigned long idx; static int N = 1, atras, folga;
              if (nopulo < 0) nopulo = getenv("RDA_SEM_PULO") != 0;
              { extern int gs_gl_ativo(void); if (gs_gl_ativo()) nopulo = 1; }   // placa (gsgl): todos os quadros vão para a tela
              uint64_t agora = tempo_ms();
              if (!g_gs_skip || !ult) ult = agora;
              int velho = agora - ult > 250;
              long pend = (long)(__atomic_load_n(&flips_in, __ATOMIC_ACQUIRE) - flips_out);
              // ajuste do ritmo (com histerese): atrasado de forma contínua -> N+1; sobrando folga -> N-1
              if (pend > N + 1) { folga = 0; if (++atras > 20 && N < 3) { N++; atras = 0; } }
              else if (pend <= N) { atras = 0; if (++folga > 45 && N > 1) { N--; folga = 0; } }   // não está acumulando: tenta mais quadros
              else { atras = 0; folga = 0; }
              idx++;
              int pula = (idx % (unsigned)N) != 0;
              if (pend > 3 * N + 2) pula = 1;   // muito atrasado (carregamento): alcança o jogo
              g_gs_skip = !nopulo && pula && !velho;
              { extern int g_gs_ritmo; g_gs_ritmo = N; }
              extern int g_gs_forca; g_gs_forca = nopulo || velho; }
        }
        {   // RDA_GSDUMP=arquivo:vsync:quadros — grava estado + pacotes de alguns quadros (ver gs_replay.c)
            static int est = -1; static FILE* df; static unsigned long dv; static int dn; static char dfn[256];
            if (est < 0) { const char* e = getenv("RDA_GSDUMP"); est = 2; if (e) { const char* b = strrchr(e, ':'); const char* a = b; if (b) { a = b - 1; while (a > e && *a != ':') a--; }   // caminho:vsync:quadros (o caminho pode ter "C:")
                if (b && a > e && a < b) { snprintf(dfn, sizeof dfn, "%.*s", (int)(a - e), e); dv = strtoul(a + 1, 0, 10); dn = atoi(b + 1); est = 0; if (dn <= 0) dn = 1; } } }
            extern unsigned long g_vsync_count;
            if (est == 2 && g_dump_req_n > 0 && hd.type == 2 && g_dump_req_path[0])
            {   // pedido do programa (mods.c: a primeira vez que a mira abre)
                snprintf(dfn, sizeof dfn, "%s", g_dump_req_path); dn = g_dump_req_n; g_dump_req_n = 0; dv = 0; est = 0;
            }
            if (est == 1) { uint8_t h16[16] = { 0 }; memcpy(h16, &hd, sizeof hd); fwrite(h16, 1, 16, df); fwrite(buf, 1, (hd.size + 15) & ~15u, df); if (hd.type == 2 && --dn <= 0) { fclose(df); est = 2; fprintf(stderr, "[gsdump] gravado %s\n", dfn); } }
            else if (est == 0 && hd.type == 2 && g_vsync_count >= dv) {
                extern void gs_dump_estado(FILE*);
                df = fopen(dfn, "wb");
                if (df) {
                    const unsigned long frame = g_vsync_count;
                    const uint64_t before = tempo_ms();
                    gs_dump_estado(df);
                    est = 1;
                    fprintf(stderr, "[gsdump] começando em vsync %lu (captura do estado: %llu ms)\n",
                            frame, (unsigned long long)(tempo_ms() - before));
                } else est = 2;
            }
        }
        { extern uint64_t g_t_gs; g_t_gs += __builtin_ia32_rdtsc() - t_ini; }
        __atomic_store_n(&r->tail, next, __ATOMIC_RELEASE);
    }
    return 0;
}

// a janela pegou uma imagem: acorda a thread do GS (quadros intermediários)
void gs_acorda(void) { if (ring) wake_r(&R_GS); }
// quadros do jogo já na fila e ainda não desenhados (os intermediários esperam: o quadro de verdade vem antes)
int gs_flips_pendentes(void) { return (int)(long)(__atomic_load_n(&flips_in, __ATOMIC_ACQUIRE) - __atomic_load_n(&flips_out, __ATOMIC_ACQUIRE)); }
static void start(void)
{
    if (g_sync < 0) g_sync = getenv("RDA_GS_SYNC") != 0;
    // VU1 em thread própria: ligado por padrão (RDA_MTVU=0 desliga). O VU1 consumia mais da metade do tempo
    // da thread do jogo; em paralelo, a lógica do jogo fica livre para rodar na velocidade normal.
    if (g_mtvu < 0) { const char* e = getenv("RDA_MTVU"); g_mtvu = e ? *e == '1' : gs_ncpu() >= 2; }   // ligado com 2+ núcleos lógicos (desligar: vu1_paralelo=0)
    // (era 6+: um i5 de 4 núcleos sem HT rodava o VU1 na thread do jogo, jogo+VU1 ~70% de um núcleo rápido, >100% num
    //  de 2012. Medido em 2026-12-11 com a afinidade reduzida a 2 núcleos físicos: em paralelo 56-60 fps, na thread do jogo 44-56.)
    if (g_sync) g_mtvu = 0;
    LOG("[gs] VU1 %s\n", g_mtvu ? "em thread própria (paralelo ao jogo)" : "na thread do jogo");
    if (g_sync || ring) return;
    ring_init(&R_GS); ring = R_GS.buf;
    if (g_mtvu) ring_init(&R_VU);
#ifdef _WIN32
    HANDLE th = CreateThread(0, 16 << 20, gs_main, 0, 0, 0);
    SetThreadPriority(th, THREAD_PRIORITY_ABOVE_NORMAL);
    if (g_mtvu) { HANDLE tv = CreateThread(0, 16 << 20, vu_main, 0, 0, 0); SetThreadPriority(tv, THREAD_PRIORITY_ABOVE_NORMAL); }
#else
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 16 << 20);
    pthread_create(&th, &at, gs_main, 0);
    if (g_mtvu) { pthread_t tv; pthread_create(&tv, &at, vu_main, 0); }
#endif
    LOG("[gs] desenho em thread própria (fila de %u MB)\n", RING >> 20);
}

// chamado pelo jogo (DMA do GIF, VIF DIRECT, XGKICK)
uint32_t g_dma_cur_addr; int g_dma_cur_ch;
void gfx_gif_data(const uint8_t* qw, uint32_t count)
{
    {   // RDA_ACHAR_Z=1: mostra a origem de vértices com Z de mundo (diagnóstico)
        static int on = -1, shown; if (on < 0) on = getenv("RDA_ACHAR_Z") != 0;
        if (on && shown < 4)
            for (uint32_t i = 0; i < count; i++)
            {
                uint32_t w[4]; memcpy(w, qw + i * 16, 16);
                if (((w[2] >> 20) == 0xFF && (w[0] & 0xFFFF) > 1700 * 16 && (w[0] & 0xFFFF) < 2500 * 16 && (w[1] & 0xFFFF) > 1700 * 16) ||
                    ((w[2] == 5 || w[2] == 0xD) && (w[1] >> 20) == 0xFF && (w[0] & 0xFFFF) > 1700 * 16 && (w[0] >> 16) > 1700 * 16))
                {
                    shown++;
                    LOG("[acharz] canal %d origem %08X (+%u qw): %08X %08X %08X %08X | anterior %08X %08X %08X %08X\n", g_dma_cur_ch, g_dma_cur_addr, i, w[0], w[1], w[2], w[3], i ? *(uint32_t*)(qw + i * 16 - 16) : 0, i ? *(uint32_t*)(qw + i * 16 - 12) : 0, i ? *(uint32_t*)(qw + i * 16 - 8) : 0, i ? *(uint32_t*)(qw + i * 16 - 4) : 0);
                    extern uint32_t g_trace_ring[256]; extern unsigned g_trace_pos; LOG("[acharz] funções recentes:"); for (int k = 48; k > 0; k--) LOG(" %X", g_trace_ring[(g_trace_pos - k) & 255]); LOG("\n");
                    break;
                }
            }
    }
    if (g_sync < 0) start();
    if (g_sync) { gs_gif_process(qw, count); return; }
    if (!ring) start();
    if (count) push(1, qw, count * 16);
}

// pacotes do VIF1 (3D pelo VU1): o VU1 roda na thread do GS, em paralelo com o jogo (como o MTVU do PCSX2)
void gfx_vif1_data(const uint8_t* qw, uint32_t count);
void gs_push_vif1(const uint8_t* qw, uint32_t count)
{
    if (g_sync < 0) start();
    if (!g_sync && !ring) start();
    if (g_sync || !g_mtvu) { gfx_vif1_data(qw, count); return; }
    if (!ring) start();
    if (count) push(4, qw, count * 16);
}

// pacotes GIF do VIF1 (PATH2 = DIRECT) e do VU1 (PATH1 = XGKICK; 0x11 = começo de um XGKICK)
void gfx_gif_path(int path, const uint8_t* qw, uint32_t count)
{
    extern void gs_gif_process_path(int, const uint8_t*, uint32_t);
    if (g_sync < 0) start();
    if (g_sync) { gs_gif_process_path(path, qw, count); return; }
    if (!ring) start();
    if (count || (path & 0x10)) { extern uint32_t g_vu1_prog; if (t_sou_vu || !g_mtvu) g_push_aux = g_vu1_prog; push(path == 2 ? 5 : path == 1 ? 6 : 7, qw, count * 16); }
}

// o jogo terminou um quadro: a thread do GS mostra quando chegar nele
void gs_push_flip(void)
{
    {   // RDA_DISPLOG=1: mostra quando os registradores de tela mudam entre trocas (diagnóstico de tremor)
        static int on = -1; static uint64_t last[4]; static int n;
        if (on < 0) on = getenv("RDA_DISPLOG") != 0;
        if (on && n < 400)
        {
            uint64_t cur[4] = { gs_priv[0x70 / 8], gs_priv[0x80 / 8], gs_priv[0x20 / 8], gs_priv[0] };
            if (memcmp(cur, last, sizeof cur)) { extern unsigned long g_vsync_count; fprintf(stderr, "[disp] v%lu DISPFB1=%llX DISPLAY1=%llX SMODE2=%llX PMODE=%llX\n", g_vsync_count, (unsigned long long)cur[0], (unsigned long long)cur[1], (unsigned long long)cur[2], (unsigned long long)cur[3]); memcpy(last, cur, sizeof cur); n++; }
        }
    }
    if (g_sync < 0) start();
    if (g_sync) { g_disp_regs = 0; gs_on_flip(); return; }
    if (!ring) start();
    __atomic_add_fetch(&flips_in, 1, __ATOMIC_RELEASE);
    push(2, gs_priv, 0x20 * 8);
    // ATRASO DE CONTROLE: o jogo não pode correr mais que N quadros à frente da imagem na tela. Sem esse
    // limite a fila guardava muitos quadros: o som (que anda no relógio do jogo) chegava antes da imagem e o
    // controle respondia atrasado. Com o limite, quem está atrasado (desenho) pula quadros, e o jogo espera.
    {
        static int lim = -1; if (lim < 0) { const char* e = getenv("RDA_LATENCIA"); lim = e ? atoi(e) : 6; if (lim < 1) lim = 1; }   // só segurança: com o pulo de quadros o desenho não fica para trás
        int n = 0; extern uint64_t g_t_cap; uint64_t tc0 = __builtin_ia32_rdtsc();
        while ((long)(__atomic_load_n(&flips_in, __ATOMIC_ACQUIRE) - __atomic_load_n(&flips_out, __ATOMIC_ACQUIRE)) > lim)
        {
            if (g_mtvu) wake_r(&R_VU);
            wake_r(&R_GS);
            if (n++ < 50) nap();
#ifdef _WIN32
            else Sleep(1);
#else
            else usleep(500);
#endif
        }
        g_t_cap += __builtin_ia32_rdtsc() - tc0;
    }
}

// mostra a memória de vídeo como está, sem contar como quadro do jogo (telas paradas)
void gs_push_present(void)
{
    if (g_sync < 0) start();
    if (g_sync) { g_disp_regs = 0; gs_on_flip(); return; }
    if (!ring) start();
    push(3, gs_priv, 0x20 * 8);
}

// espera o GS terminar tudo (antes de ler a memória de vídeo pelo lado do jogo)
void gs_sync(void)
{
    if (!ring) return;
    if (g_mtvu) while (__atomic_load_n(&R_VU.tail, __ATOMIC_ACQUIRE) != __atomic_load_n(&R_VU.head, __ATOMIC_ACQUIRE)) { wake_r(&R_VU); nap(); }
    while (__atomic_load_n(&R_GS.tail, __ATOMIC_ACQUIRE) != __atomic_load_n(&R_GS.head, __ATOMIC_ACQUIRE)) { wake_r(&R_GS); nap(); }
}

int g_gs_ritmo = 1;   // 1 de cada N quadros vai para a tela (diagnóstico)

// ------------------------------------------------------------------ apoio ao desenho em paralelo (gs.c)
// Os trabalhadores ociosos dormem de verdade (evento) e são acordados quando chega trabalho: não roubam
// tempo de processador da thread do jogo (antes giravam e o jogo caía para ~10 quadros/s).
#define MAXT 16
static volatile int g_dormindo[MAXT], g_ndormindo;
#ifdef _WIN32
typedef struct { void* (*fn)(void*); void* arg; } TArg;
static HANDLE g_ev_trab[MAXT];
static DWORD WINAPI t_entrada(LPVOID p) { TArg a = *(TArg*)p; free(p); a.fn(a.arg); return 0; }
void gs_cria_thread(void* (*fn)(void*), void* arg)
{
    int k = (int)(intptr_t)arg;
    if (k >= 0 && k < MAXT && !g_ev_trab[k]) g_ev_trab[k] = CreateEventA(0, FALSE, FALSE, 0);
    TArg* a = (TArg*)malloc(sizeof *a); a->fn = fn; a->arg = arg;
    HANDLE h = CreateThread(0, 1 << 20, t_entrada, a, 0, 0);
    if (h) { SetThreadPriority(h, THREAD_PRIORITY_NORMAL); CloseHandle(h); }
}
int gs_ncpu(void)
{   // logical CPUs this process may run on (an affinity set by the player or a tool counts)
    DWORD_PTR proc = 0, sys = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && proc) { int n = 0; for (; proc; proc &= proc - 1) n++; return n; }
    SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors;
}
void gs_cede(int* n)
{   // espera curta (quem espera algo que está para acontecer)
    int k = (*n)++;
    if (k < 256) { YieldProcessor(); return; }
    if (k < 4096) { SwitchToThread(); return; }
    Sleep(0);
}
void gs_trab_dorme(int k) { WaitForSingleObject(g_ev_trab[k], 2); }
void gs_trab_acorda(void) { for (int k = 0; k < MAXT; k++) if (g_dormindo[k] && g_ev_trab[k]) SetEvent(g_ev_trab[k]); }
#else
static pthread_mutex_t tmx = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t tcv = PTHREAD_COND_INITIALIZER;
void gs_cria_thread(void* (*fn)(void*), void* arg) { pthread_t t; pthread_create(&t, 0, fn, arg); pthread_detach(t); }
int gs_ncpu(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
void gs_cede(int* n)
{
    int k = (*n)++;
    if (k < 256) { __builtin_ia32_pause(); return; }
    if (k < 4096) { sched_yield(); return; }
    usleep(50);
}
void gs_trab_dorme(int k) { (void)k; pthread_mutex_lock(&tmx); struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 2000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; } pthread_cond_timedwait(&tcv, &tmx, &ts); pthread_mutex_unlock(&tmx); }
void gs_trab_acorda(void) { pthread_mutex_lock(&tmx); pthread_cond_broadcast(&tcv); pthread_mutex_unlock(&tmx); }
#endif
volatile int* gs_trab_flag(int k) { return &g_dormindo[k]; }
volatile int* gs_trab_ndormindo(void) { return &g_ndormindo; }

// o jogo vai mexer no VU1 (memória, registradores do VIF1): espera a thread do VU1 terminar o que tem
void vu1_sync(void)
{
    if (!ring || !g_mtvu || t_sou_vu) return;
    while (__atomic_load_n(&R_VU.tail, __ATOMIC_ACQUIRE) != __atomic_load_n(&R_VU.head, __ATOMIC_ACQUIRE)) { wake_r(&R_VU); nap(); }
}
