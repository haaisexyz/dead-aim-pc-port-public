// ee_rt.c — runtime do código recompilado: memória, carga do ELF, despacho de chamadas,
// chamadas de sistema do kernel do PS2 (HLE) e registradores de hardware.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include "entrada_pc.h"
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include <stdarg.h>
#ifdef _WIN32
#include <windows.h>
#define usleep(us) Sleep((us) >= 1000 ? (us) / 1000 : 0)
#else
#include <signal.h>
#include <unistd.h>
#endif
#include <time.h>

extern const FuncEntry g_funcs[];
extern const int g_func_count;

uint8_t* ram;
uint32_t g_test_pc_actions;   // Optional scripted keyboard actions, on the game thread.
void (*g_present)(void);
extern unsigned long g_vsync_count;
unsigned long g_passo_hist[8];
volatile uint32_t g_teste_pad_extra;   // test (RDA_CLIQUE): menu presses made by the mouse code
unsigned long g_exec_n, g_exec_passo;
static void pump_interrupts(void);
static int g_noswitch;
static void call_handlers(int cause);
static uint32_t g_dstat;
static void deliver_dma(void);
#ifdef _WIN32
static double now_s(void) { static LARGE_INTEGER f; LARGE_INTEGER c; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / f.QuadPart; }
#else
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#endif
double g_frame_start;
uint32_t g_trace_ring[256]; unsigned g_trace_pos;
uint8_t g_cov[1 << 20];
uint8_t spr[16384];
static jmp_buf g_exit;
uint64_t g_t_vu1, g_t_vu0, g_t_gs, g_t_vu1thr, g_t_tela, g_t_cap;   // tempo gasto (rdtsc) no VU1, VU0 e na thread do GS — diagnóstico de desempenho
static int g_trace = 0;
static uint32_t g_last_call;
static unsigned long g_calls;

// ------------------------------------------------------------------ registro de eventos
#define LOG(...) do { fprintf(stderr, __VA_ARGS__); } while (0)

// ------------------------------------------------------------------ despacho
static const FuncEntry* find_func(uint32_t a)
{
    int lo = 0, hi = g_func_count - 1;
    while (lo <= hi)
    {
        int m = (lo + hi) / 2;
        if (g_funcs[m].addr == a) return &g_funcs[m];
        if (g_funcs[m].addr < a) lo = m + 1; else hi = m - 1;
    }
    return 0;
}

void ee_call(Ctx* c, uint32_t addr)
{
    const FuncEntry* f = find_func(addr);
    g_last_call = addr; g_calls++;
    if (!f)
    {
        LOG("[ee] chamada para 0x%08X, que não é início de função (ra=0x%08X) | s0=%08X a0=%08X v0=%08X\n", addr, c->r[31].uw, c->r[16].uw, c->r[4].uw, c->r[2].uw);
        LOG("[ee] funções recentes:"); for (int i = 40; i > 0; i--) LOG(" %X", g_trace_ring[(g_trace_pos - i) & 255]); LOG("\n");
        if (c->r[31].uw == 0x185E94)
        {
            uint32_t base = c->r[18].uw;
            LOG("[ee] gerente de tarefas %08X (s1=%d):\n", base, (int)c->r[17].uw);
            for (int k = 0; k < 8; k++)
            {
                uint32_t o = rd32(base + 4 + k * 4); LOG("  lista %d:", k);
                for (int g = 0; g < 40 && o; g++) { LOG(" %08X(vt %08X, flag %08X)", o, (o > 0x100000 && o < 0x2000000) ? rd32(o + 0x120) : 0, (o > 0x100000 && o < 0x2000000) ? rd32(o) : 0); if (o < 0x100000 || o >= 0x2000000) break; o = rd32(o + 0x14); }
                LOG("\n");
            }
        }
        if (getenv("RDA_APRENDER")) { FILE* f = fopen(getenv("RDA_APRENDER"), "a"); if (f) { fprintf(f, "0x%08X  # aprendido em execução (ra=0x%08X)\n", addr, c->r[31].uw); fclose(f); } }
        longjmp(g_exit, 2);
    }
    if (g_trace) LOG("[call] %08X\n", addr);
    {   // RDA_TRACE_V=v0,v1: the indirect calls (task updates, virtual functions) of those VSyncs, with ra and a0
        static unsigned long t0 = 1, t1; if (t0 == 1) { const char* e = getenv("RDA_TRACE_V"); t0 = e ? strtoul(e, (char**)&e, 10) : ~0ul; t1 = e && *e == ',' ? strtoul(e + 1, 0, 10) : t0; }
        if (g_vsync_count >= t0 && g_vsync_count <= t1) LOG("[tv] v%lu %08X ra %08X a0 %08X\n", g_vsync_count, addr, c->r[31].uw, c->r[4].uw);
    }
    if (addr == 0x001880CC) { extern unsigned long g_exec_n, g_exec_passo; g_exec_n++; g_exec_passo += rd32(0x294350); }   // CTaskVSync::Execute: um quadro da lógica
    if (addr == 0x001D2168) { extern uint32_t g_setup_obj, g_open_obj; g_setup_obj = c->r[4].uw; }
    if (addr == 0x001B877C) { extern uint32_t g_open_obj; g_open_obj = c->r[4].uw; }
    {   // RDA_VIGIAR=endereço: avisa quando o valor muda (diagnóstico)
        static uint32_t wa = 1, last; static int n;
        if (wa == 1) { const char* e = getenv("RDA_VIGIAR"); wa = e ? (uint32_t)strtoul(e, 0, 16) : 0; if (wa) last = rd32(wa); }
        if (wa && rd32(wa) != last && n < 20)
        {
            n++; LOG("[vigia] %08X: %08X -> %08X (antes de chamar %08X), últimas:", wa, last, rd32(wa), addr); last = rd32(wa);
            for (int i = 10; i > 0; i--) LOG(" %08X", g_trace_ring[(g_trace_pos - i) & 255]);
            LOG("\n");
        }
    }
    { extern unsigned g_hist_n; extern uint32_t g_hist[4096][2]; if (g_vsync_count > 300) { unsigned h = (addr >> 2) & 4095; if (g_hist[h][0] == addr || !g_hist[h][0]) { g_hist[h][0] = addr; g_hist[h][1]++; } } }
    if ((g_calls & 1023) == 0) pump_interrupts();
    static int chk = -1; if (chk < 0) chk = getenv("RDA_CHK_ABI") != 0;
    if (chk)
    {   // diagnóstico: s0-s8/sp/gp devem sobreviver a qualquer chamada (ABI do MIPS)
        static const int rr[] = { 16, 17, 18, 19, 20, 21, 22, 23, 28, 29, 30 };
        uint64_t sv[11], sh[11]; uint32_t ra = c->r[31].uw;
        for (int i = 0; i < 11; i++) { sv[i] = c->r[rr[i]].ud[0]; sh[i] = c->r[rr[i]].ud[1]; }
        f->fn(c);
        static int nlog;
        for (int i = 0; i < 11; i++)
            if ((uint32_t)sv[i] != c->r[rr[i]].uw && nlog < 40)
            {
                nlog++;
                LOG("[abi] %08X (chamada de ra=%08X, vsync %lu) mudou r%d: %08X -> %08X\n", addr, ra, g_vsync_count, rr[i], (uint32_t)sv[i], c->r[rr[i]].uw);
            }
        (void)sh;
        return;
    }
    f->fn(c);
}

#ifdef RDA_ABI_CHECK
uint32_t g_wwatch_lo, g_wwatch_hi = 0, g_abi_watch_fn; int32_t g_abi_watch_off;
__attribute__((constructor)) static void wwatch_init(void) { const char* e = getenv("RDA_ABI_WATCH"); if (e) { g_abi_watch_fn = strtoul(e, 0, 16); const char* k = strchr(e, ','); if (k) g_abi_watch_off = strtol(k + 1, 0, 0); } }
void wwatch_hit(uint32_t a, int n)
{
    static int cnt; if (cnt++ > 60) return;
    extern uint32_t dbg_reg(int); extern int thread_current(void);
    LOG("[wwatch] escrita de %d bytes em %08X (vsync %lu, thread %d, sp=%08X ra=%08X s0=%08X) funções:", n, a, g_vsync_count, thread_current(), dbg_reg(29), dbg_reg(31), dbg_reg(16));
    for (int i = 6; i > 0; i--) LOG(" %X", g_trace_ring[(g_trace_pos - i) & 255]);
    LOG("\n");
}
void abi_fail(uint32_t fn, int r, uint32_t was, uint32_t now)
{
    static uint32_t seen[64]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == fn) return;
    if (n < 64) seen[n++] = fn;
    LOG("[abi] f_%08X voltou com r%d mudado: %08X -> %08X (vsync %lu)\n", fn, r, was, now, g_vsync_count);
}
#endif
void ee_break(Ctx* c, uint32_t pc) { LOG("[ee] break em 0x%08X\n", pc); longjmp(g_exit, 3); }
void ee_unknown(Ctx* c, uint32_t pc, const char* op) { LOG("[ee] instrução não traduzida '%s' em 0x%08X\n", op, pc); longjmp(g_exit, 4); }
uint64_t ee_mfc0(Ctx* c, int reg) { if (reg == 9) { static uint32_t cnt; cnt += 4096; return cnt; } return c->cop0[reg]; }   // 9 = Count
void ee_mtc0(Ctx* c, int reg, uint64_t v) { c->cop0[reg] = (uint32_t)v; }

// ------------------------------------------------------------------ interrupções (VSync a 60 Hz)
static Ctx g_ctx __attribute__((aligned(16)));
static uint32_t g_intc_stat;
unsigned long g_vsync_count;

// ------------------------------------------------------------------ timers do EE (4 contadores de 16 bits)
static struct { double t0; uint32_t base; uint64_t ult; } g_tim[4];   // ult: contagem (sem dar a volta) já vista pelas interrupções
static uint32_t g_io[0x10000 / 4];
uint32_t* io_regs(void) { return g_io; }
static unsigned long g_last_flip;
static double g_vs_next;   // when the next VSync is due (pump_interrupts)
static uint32_t g_dma_pending;   // (defined below: DMA ends not yet handed to the game)
// IDLE WAITS. Between frames the game does not sleep: it spins reading Timer 1 (the HBLANK counter, mode 0x83)
// in two loops, about 200 000 reads per VSync, which kept one processor core at 100 % all the time:
//  - 0x00188160 (main loop): until CTaskVSync releases the next logic frame (the VSync), calling an idle
//    method (f_001D0FE0) with the counter each time;
//  - 0x001D1140 (f_001D1110, after a frame is sent): until the pending action at obj + 408 has run.
// Both run that action (f_001D1378 -> f_001D3910) only when the counter's low byte is in 201..255. Nothing
// else changes while they spin, except through time: the VSync, that raster window, and the interrupts and
// thread switches pump_interrupts delivers. So the thread now sleeps until the earliest of the next VSync
// and the start of the window (1.5 ms early, then spins as before: a late wake-up must not delay the VSync),
// at most 1 ms at a time, so a thread woken by something else (the disc) still runs within a millisecond.
// Never while a DMA end is pending: deliver_dma hands it to the game after a number of hardware reads, not
// after a time, so sleeping between reads delayed it by milliseconds (the next transfer with it: frame-time
// jitter doubled). RDA_ESPERA_GIRA=1: the old spinning.
#ifdef _WIN32
static void espera_precisa(double s)
{
    static HANDLE h; static int ini;
    if (!ini)
    {
        ini = 1; h = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        // A process that sleeps between frames can be put in Windows 11's power-saving mode (EcoQoS: lower
        // clocks) when its window is not in front, which made frame times less even. Opt out, as games do
        // (SetProcessInformation, ProcessPowerThrottling, execution speed: not throttled; Windows 8+).
        typedef BOOL (WINAPI *SPI)(HANDLE, int, LPVOID, DWORD);
        SPI spi = (SPI)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
        struct { ULONG Version, ControlMask, StateMask; } pt = { 1, 1, 0 };
        if (spi) spi(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &pt, sizeof pt);
    }
    if (h) { LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(s * 1e7); if (SetWaitableTimer(h, &due, 0, NULL, NULL, FALSE)) { WaitForSingleObject(h, 50); return; } }
    if (s >= 0.0015) Sleep(1);   // (older Windows: 1 ms ticks with timeBeginPeriod(1))
}
#else
static void espera_precisa(double s) { struct timespec t = { 0, (long)(s * 1e9) }; nanosleep(&t, NULL); }
#endif
unsigned long g_espera_dormiu;   // diagnostics: sleeps taken in the idle waits
static void espera_ociosa(uint32_t ra, uint32_t cnt, double t)
{
    static int gira = -1; if (gira < 0) { const char* e = getenv("RDA_ESPERA_GIRA"); gira = e && *e == '1'; }
    if (gira || g_dma_pending) return;
    uint32_t obj;
    if (ra == 0x00188168) obj = g_ctx.r[17].uw;        // main loop: the object of the idle method (offset 0 seen)
    else if (ra == 0x001D1148) obj = g_ctx.r[16].uw;   // f_001D1110
    else return;
    if (g_vs_next <= 0) return;
    double ate = g_vs_next;
    if ((obj & 3) == 0 && obj < 0x2000000 && rd32(obj + 408))
    {   // the action waits for the raster window
        const uint32_t lb = cnt & 0xFF;
        if (lb >= 201) return;
        const double w = t + (201 - lb) / 15734.0;
        if (w < ate) ate = w;
    }
    double d = ate - t - 0.0015;
    if (d < 0.0004) return;
    if (d > 0.001) d = 0.001;
    g_espera_dormiu++;
    espera_precisa(d);
}
static uint32_t timer_count(int n)
{
    uint32_t mode = g_io[(n * 0x800 + 0x10) / 4], comp = g_io[(n * 0x800 + 0x20) / 4] & 0xFFFF;
    static const double rate[4] = { 147456000.0, 147456000.0 / 16, 147456000.0 / 256, 15734.0 };
    if (!(mode & 0x80)) return g_tim[n].base & 0xFFFF;   // CUE = 0: parado
    double ticks = (now_s() - g_tim[n].t0) * rate[mode & 3];
    uint64_t c = g_tim[n].base + (uint64_t)ticks;
    if ((mode & 0x40) && comp) c %= (uint64_t)comp + 1;   // ZRET: volta a zero ao atingir o valor de comparação
    return (uint32_t)(c & 0xFFFF);
}
static void timer_write(int n, int reg, uint32_t v)
{
    if (RDA_ENV("RDA_TIMERLOG")) { static int k; if (k++ < 60) fprintf(stderr, "[timer] T%d reg %02X = %08X (vsync %lu)\n", n, reg, v, g_vsync_count); }
    if (reg == 0x00) { g_tim[n].base = v & 0xFFFF; g_tim[n].t0 = now_s(); }
    if (reg == 0x10) { g_tim[n].t0 = now_s(); }   // a base já foi lida com o modo antigo (io_write32)
    g_tim[n].ult = g_tim[n].base;
}
// contagem sem dar a volta desde a última escrita (para achar estouros e comparações)
static uint64_t timer_bruto(int n)
{
    uint32_t mode = g_io[(n * 0x800 + 0x10) / 4];
    static const double rate[4] = { 147456000.0, 147456000.0 / 16, 147456000.0 / 256, 15734.0 };
    if (!(mode & 0x80)) return g_tim[n].base;
    return g_tim[n].base + (uint64_t)((now_s() - g_tim[n].t0) * rate[mode & 3]);
}
// interrupções dos timers (INTC 9..12): o jogo registra uma rotina no estouro do Timer 0 e usa isso para
// contar o tempo (parte alta do relógio). Sem elas o relógio do jogo "voltava" a cada ~114 ms: o tocador
// de vídeo esperava demais entre quadros (som do filme sem dados = estalos) e o ritmo do jogo oscilava.
static void call_handlers(int cause);
static void timers_irq(void)
{
    for (int n = 0; n < 4; n++)
    {
        uint32_t* mr = &g_io[(n * 0x800 + 0x10) / 4];
        uint32_t mode = *mr;
        if (!(mode & 0x80) || !(mode & 0x300)) continue;   // parado ou sem interrupção pedida
        uint64_t c = timer_bruto(n), u = g_tim[n].ult;
        if (c <= u) continue;
        uint32_t comp = g_io[(n * 0x800 + 0x20) / 4] & 0xFFFF;
        int eventos = 0, eq = 0, ov = 0;
        if ((mode & 0x40) && comp)
        {   // ZRET: volta a zero depois de chegar em comp
            uint64_t per = (uint64_t)comp + 1;
            eq = (int)(c / per - u / per);
        }
        else
        {
            ov = (int)((c >> 16) - (u >> 16));
            if (comp) eq = (int)(((c + 0x10000 - comp - 1) >> 16) - ((u + 0x10000 - comp - 1) >> 16));
        }
        g_tim[n].ult = c;
        if (!(mode & 0x100)) eq = 0;   // CMPE
        if (!(mode & 0x200)) ov = 0;   // OVFE
        eventos = eq + ov; if (eventos > 4) eventos = 4;   // atrasado demais: entrega só algumas (o jogo conta pelo contador)
        for (int k = 0; k < eventos; k++)
        {
            *mr |= (k < eq ? 0x400u : 0x800u);   // EQUF / OVFF
            g_intc_stat |= 1u << (9 + n);
            call_handlers(9 + n);
        }
    }
}

// ------------------------------------------------------------------ hardware (por enquanto: registra e devolve valores neutros)
unsigned long g_ipu_reads, g_ipu_writes;
uint32_t io_read32(uint32_t a)
{
    g_nat_efeitos++;   // hardware: o teste diferencial (nativo.c) não repete a função
    if ((a & 0xFFFFF000u) == 0x10002000u) { extern uint32_t ipu_read(uint32_t); g_ipu_reads++; pump_interrupts(); return ipu_read(a); }
    uint32_t off = a & 0xFFFF;
    if ((a & 0xFFFF0000u) == 0x10000000u)
    {
        if (off == 0xB000 || off == 0xB400) { extern uint32_t ipu_read(uint32_t); ipu_read(0x10002010); return g_io[off / 4]; }   // canais do IPU: estado real
        if (off == 0x8000 || off == 0x9000 || off == 0xA000 || off == 0xC000 || off == 0xC400 || off == 0xC800 || off == 0xD000 || off == 0xD400)
            return g_io[off / 4] & ~0x100u;    // DMA CHCR: canal sempre livre (STR = 0)
        if ((off & 0xE7FF) == 0x0000 && off <= 0x1800)   // Tn_COUNT: relógio conforme o modo do timer
        {
            pump_interrupts();
            int n = off >> 11;
            const uint32_t cnt = timer_count(n);
            // After a gameplay flip the PC already owns the submitted frame. The
            // post-submit poll in f_001D1110 only needs a safe raster window
            // to dispatch f_001D1378. Waiting for the next physical scanline
            // here can hold the logic across VBlank on room entry. Supply the
            // window locally, leaving the timer, DMA and VSync clocks intact.
            if (n == 1 && g_ctx.r[31].uw == 0x001D1148 && g_last_flip == g_vsync_count)
            {
                extern volatile unsigned long g_pc_em_jogo_vs;
                const uint32_t obj = g_ctx.r[16].uw;
                if (g_vsync_count && g_pc_em_jogo_vs == g_vsync_count &&
                    obj < 0x02000000u - 408 && rd32(obj + 408) && (cnt & 255) < 201)
                    return (cnt & ~255u) | 201u;
            }
            if (n == 1) espera_ociosa(g_ctx.r[31].uw, cnt, now_s());
            return cnt;
        }
        if (off == 0xF000) { pump_interrupts(); return g_intc_stat; }   // INTC_STAT
        if (off == 0xE010) return g_dstat;                                 // D_STAT
        return g_io[off / 4];
    }
    if ((a & 0xFFFF0000u) == 0x12000000u)
    {
        // GS CSR: VSINT + campo. O campo (FIELD, bit 13) troca a cada VSync, como no console (e como o
        // SetVSyncFlag grava). Antes trocava a cada leitura: o tocador de filmes espera o campo par depois
        // de cada imagem ("while (sceGsSyncV(0) == 1)") e, com o campo trocando por leitura, perdia um VSync
        // inteiro — 3 VSyncs por imagem em vez de 2 (filmes a 20 quadros/s, som sem dados a tempo).
        if ((a & 0xFFFF) == 0x1000) { pump_interrupts(); return 0x08 | ((uint32_t)(g_vsync_count & 1) << 13); }
        return 0;
    }
    if ((a & 0xFFFFF000u) == 0x1000F000u) return 0;
    if ((a & 0xFFFFFFF0u) == 0x10007000u) { extern uint32_t ipu_fifo_read(uint32_t); return ipu_fifo_read(a); }
    LOG("[io] leitura de 0x%08X\n", a);
    return 0;
}
void dma_kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);
void gfx_report(void);
extern unsigned long g_ipu_reads, g_ipu_writes;
static uint32_t g_dma_pending;
static unsigned long g_dma_irq_count[10];
void dmac_raise(int ch) { g_dma_pending |= 1u << ch; }   // entregue um pouco depois, como no PS2
static int g_dma_atraso = 4;
static void dma_atraso_le(void) { const char* e = getenv("RDA_DMA_ATRASO"); if (e) g_dma_atraso = atoi(e); }
static void deliver_dma(void)
{
    static int polls, lido; if (!lido) { lido = 1; dma_atraso_le(); }
    if (!g_dma_pending || ++polls < g_dma_atraso) return;   // alguns acessos ao hardware depois do início
    polls = 0;
    uint32_t p = g_dma_pending; g_dma_pending = 0;
    for (int ch = 0; ch < 10; ch++) if (p & (1u << ch)) { g_dstat |= 1u << ch; g_dma_irq_count[ch]++; call_handlers(0x100 | ch); }
}
extern uint64_t gs_priv[0x200];
void io_write32(uint32_t a, uint32_t v)
{
    g_nat_efeitos++;
    if ((a & 0xFFFFE000u) == 0x10000000u && (a & 0x7FF) <= 0x30 && ((a >> 11) & 3) < 4 && (a & 0xFFFF) < 0x2000)
    {
        int n = (a >> 11) & 3, reg = a & 0x7FF;
        { static int k; if (k++ < 12) LOG("[tim] T%d reg %02X = %08X\n", n, reg, v); }
        if (reg == 0x10)
        {   // modo: a contagem continua de onde estava; gravar 1 nos bits 10/11 apaga os avisos
            g_tim[n].base = timer_count(n);
            uint32_t ant = g_io[(a & 0xFFFF) / 4];
            g_io[(a & 0xFFFF) / 4] = (v & ~0xC00u) | (ant & 0xC00u & ~v);
            timer_write(n, reg, v); return;
        }
        if (reg == 0x00) { timer_write(n, reg, v); g_io[(a & 0xFFFF) / 4] = v; return; }
    }
    if (RDA_ENV("RDA_IPULOG") && ((a & 0xFFFFF800u) == 0x1000B000u)) { static int k; if (k++ < 200) LOG("[ipulog] w %08X = %08X\n", a, v); }
    if ((a == 0x1000B410u || a == 0x1000B420u || a == 0x1000B010u || a == 0x1000B020u) && (g_io[(a & 0xFF00) / 4 + (0xB000 & 0xFFFF) / 4 * 0] , (g_io[((a & 0xFFFF) & ~0xFFu) / 4] & 0x100)))
    { static int k; if (k++ < 20) LOG("[ipu] escrita em %08X = %08X com o canal ativo\n", a, v); }
    if (a == 0x1000E010u) { g_dstat &= ~(v & 0xFFFF); g_dstat ^= (v & 0xFFFF0000u); return; }   // D_STAT
    {
        static const uint32_t base[10] = { 0x8000, 0x9000, 0xA000, 0xB000, 0xB400, 0xC000, 0xC400, 0xC800, 0xD000, 0xD400 };
        for (int ch = 0; ch < 10; ch++)
            if (a == 0x10000000u + base[ch] && (v & 0x100) && (ch == 3 || ch == 4))
            {
                // IPU: o canal fica ligado e o IPU puxa/entrega os dados conforme decodifica
                extern void ipu_dma_kick(int);
                if (g_io[base[ch] / 4] & 0x100) { static int k; if (k++ < 20) LOG("[ipu] canal %d religado ainda ativo (QWC restante %u)\n", ch, g_io[base[ch] / 4 + 8]); }
                g_io[base[ch] / 4] = v;
                ipu_dma_kick(ch);
                return;
            }
            else if (a == 0x10000000u + base[ch] && (v & 0x100) && ch == 1 && !(v & 1))
            {   // VIF1 em sentido inverso (DIR=0): o jogo está lendo a memória de vídeo (ex.: guardar a tela)
                // antes isso mandava a memória do EE como se fosse comando do VIF1 — o VU1 ficava com lixo e
                // o 3D quebrava de vez (polígonos coloridos, nada carregava)
                uint32_t* r = &g_io[base[ch] / 4];
                extern void gs_sync(void); extern uint32_t gs_download(uint8_t*, uint32_t);
                gs_sync();
                uint8_t* dst = host_ptr(r[4] & 0x01FFFFF0u);
                uint32_t n = r[8] * 16;
                static int k; if (k++ < 20) LOG("[dma] VIF1 lendo da memória de vídeo: %u bytes -> EE %08X\n", n, r[4]);
                if (dst && n) gs_download(dst, n);
                r[0] = v & ~0x100u; r[4] += n; r[8] = 0;
                dmac_raise(ch);
                return;
            }
            else if (a == 0x10000000u + base[ch] && (v & 0x100) && (ch == 8 || ch == 9))
            {   // scratchpad <-> RAM
                uint32_t* r = &g_io[base[ch] / 4];
                extern void dma_spr(int, uint32_t, uint32_t*, uint32_t);
                dma_spr(ch, v, r, g_io[0xE030 / 4]);
                r[0] = v & ~0x100u;
                dmac_raise(ch);
                return;
            }
            else if (a == 0x10000000u + base[ch] && (v & 0x100))
            {
                uint32_t* r = &g_io[base[ch] / 4];
                dma_kick(ch, v, r[4], r[8], r[12]);   // MADR +0x10, QWC +0x20, TADR +0x30
                r[0] = v & ~0x100u; r[8] = 0;
                dmac_raise(ch);
                return;
            }
    }
    if (a == 0x1000F000u) { g_intc_stat &= ~v; return; }   // escrever 1 limpa o bit
    if ((a & 0xFFFFF000u) == 0x10002000u) { extern void ipu_write(uint32_t, uint32_t); g_ipu_writes++; ipu_write(a, v); return; }
    if ((a & 0xFFFF0000u) == 0x10000000u) { g_io[(a & 0xFFFF) / 4] = v; return; }
    if ((a & 0xFF000000u) == 0x12000000u)   // registradores privilegiados do GS
    {
        uint64_t* r = &gs_priv[((a & 0xFFFF) >> 3) & 0x1FF];
        if (RDA_ENV("RDA_GSLOG") && (a & 0xFFFF) < 0x100) { static int k; if (k++ < 400) fprintf(stderr, "[gspriv32] %04X = %08X\n", a & 0xFFFF, v); }
        if (a & 4) *r = (*r & 0xFFFFFFFFull) | ((uint64_t)v << 32); else *r = (*r & ~0xFFFFFFFFull) | v;
        { void gs_flip_hint32(uint32_t); if (!(a & 4)) gs_flip_hint32(a & 0xFFF8); }
        return;
    }
}
extern uint64_t gs_priv[0x200];
// o jogo escreve DISPFB uma vez por quadro, quando o quadro está pronto: é a hora de mostrar
// (mostrar no meio do desenho fazia a imagem tremer, porque o jogo desenha no buffer exibido)
volatile unsigned long g_flip_count;   // quadros que o jogo terminou (usado pela entrada para segurar o toque)
static void gs_flip_hint(uint32_t off)
{
    if (off == 0x0070 || off == 0x0090)
    {
        extern unsigned long g_vsync_count;
        if (g_last_flip != g_vsync_count) {
            // Count distinct late gameplay frames, even at a steady two VSyncs per flip.
            // Ignore intentional half-rate movies, loading pauses and repeated register writes.
            extern volatile unsigned long g_pc_em_jogo_vs, g_logica_lenta;
            const unsigned long gap = g_vsync_count - g_last_flip;
            if (gap >= 2 && gap <= 6 && g_pc_em_jogo_vs && g_vsync_count - g_pc_em_jogo_vs < 4)
                __atomic_add_fetch(&g_logica_lenta, 1, __ATOMIC_RELAXED);
            g_flip_count++;
            extern void gs_push_flip(void);
            gs_push_flip();
        }
        g_last_flip = g_vsync_count;
    }
}
// chamado pela thread do GS quando o quadro está desenhado: mostra na janela / grava (teste)
void gs_on_flip(void)
{
    extern void (*g_present)(void); extern unsigned long g_vsync_count;
    if (g_present) g_present();
    // Keep HD uploads behind the published frame and its GPU fence.
    { extern void gsgl_hd_apos_quadro(void); gsgl_hd_apos_quadro(); }
    {   // RDA_QUADROS_TROCA=dir:N — grava um quadro a cada N trocas de tela (comparável entre execuções)
        static char dir[200]; static unsigned long n_, k_; static int parsed;
        if (!parsed) { parsed = 1; const char* e = getenv("RDA_QUADROS_TROCA"); if (e) sscanf(e, "%199[^:]:%lu", dir, &n_); }
        if (n_ && (++k_ % n_) == 0)
        {
            extern int gs_frame_rgba(uint32_t*, int*, int*);
            static uint32_t img[1024 * 1024]; int w, h;
            if (gs_frame_rgba(img, &w, &h))
            {
                char fn[256]; snprintf(fn, sizeof fn, "%s/t%06lu.ppm", dir, k_);
                FILE* f = fopen(fn, "wb");
                if (f) { fprintf(f, "P6 %d %d 255\n", w, h); for (int i = 0; i < w * h; i++) { uint8_t p[3] = { (uint8_t)img[i], (uint8_t)(img[i] >> 8), (uint8_t)(img[i] >> 16) }; fwrite(p, 1, 3, f); } fclose(f); }
            }
        }
    }
    const char* fd = getenv("RDA_FLIPDUMP");   // dir:vsync_inicial:quantidade — grava quadros consecutivos na troca
    if (fd)
    {
        static char dir[200]; static unsigned long st, cnt, done; static int parsed;
        if (!parsed) { parsed = 1; sscanf(fd, "%199[^:]:%lu:%lu", dir, &st, &cnt); }
        if (g_vsync_count >= st && done < cnt)
        {
            extern int gs_frame_rgba(uint32_t*, int*, int*);
            static uint32_t img[1024 * 1024]; int w, h;
            if (gs_frame_rgba(img, &w, &h))
            {
                char fn[256]; snprintf(fn, sizeof fn, "%s/f%05lu_%03lu.ppm", dir, g_vsync_count, done++);
                FILE* f = fopen(fn, "wb");
                if (f) { fprintf(f, "P6 %d %d 255\n", w, h); for (int i = 0; i < w * h; i++) { uint8_t p[3] = { (uint8_t)img[i], (uint8_t)(img[i] >> 8), (uint8_t)(img[i] >> 16) }; fwrite(p, 1, 3, f); } fclose(f); }
            }
        }
    }
}
void gs_flip_hint32(uint32_t off) { gs_flip_hint(off); }
void io_write64(uint32_t a, uint64_t v)
{
    g_nat_efeitos++;
    if ((a & 0xFFFF0000u) == 0x12000000u)
    {
        if (RDA_ENV("RDA_GSLOG") && (a & 0xFFFF) < 0x100) { static int k; if (k++ < 400) fprintf(stderr, "[gspriv] %04X = %016llX\n", a & 0xFFFF, (unsigned long long)v); }
        gs_priv[((a & 0xFFFF) >> 3) & 0x1FF] = v; gs_flip_hint(a & 0xFFFF); return;
    }
    io_write32(a, (uint32_t)v); io_write32(a + 4, (uint32_t)(v >> 32));
}
void io_write128(uint32_t a, const Reg128* v)
{
    g_nat_efeitos++;
    if ((a & 0xFFFFFFF0u) == 0x10007010u) { extern void ipu_fifo_write(const uint8_t*); ipu_fifo_write((const uint8_t*)v); return; }
}   // FIFOs (VIF/GIF): a seguir

// ------------------------------------------------------------------ kernel do PS2 (HLE)
static uint32_t g_vsflag, g_vscsr;   // SetVSyncFlag
static uint32_t g_heap_end, g_stack_top;
static int g_next_sema = 1, g_next_thread = 2;
static struct { int count, max; } g_sema[256];
static struct { uint32_t entry, stack, size, gp, prio; int status; } g_threads[256];
static struct { uint32_t func, arg; int cause; } g_handlers[64];
static int g_nhandlers;
static uint32_t g_syscall_count[256];
static uint32_t g_user_syscall[256];   // SetSyscall: chamadas instaladas pelo próprio jogo

static void sys_ret(Ctx* c, int64_t v) { c->r[2].d = v; }
int iop_sif_set_dma(uint32_t dmat, uint32_t count);
void iop_sif_set_reg(uint32_t reg, uint32_t v);
uint32_t iop_sif_get_reg(uint32_t reg);

void ee_syscall(Ctx* c)
{
    g_nat_efeitos++;
    int32_t n = (int32_t)c->r[3].w;
    uint32_t a0 = c->r[4].uw, a1 = c->r[5].uw, a2 = c->r[6].uw, a3 = c->r[7].uw;
    int an = n < 0 ? -n : n;
    if (an < 256 && g_syscall_count[an]++ < 3) LOG("[sys] %d (a0=%08X a1=%08X a2=%08X a3=%08X) pc=%08X\n", n, a0, a1, a2, a3, c->pc);
    if (an < 256 && g_user_syscall[an]) { ee_call(c, g_user_syscall[an]); return; }
    { extern int thread_syscall(Ctx*, int); if (thread_syscall(c, an)) return; }
    switch (an)
    {
    case 0x73: { static int n; if (n++ < 8) LOG("[sys] SetVSyncFlag(%08X, %08X) ra=%08X\n", a0, a1, c->r[31].uw); } g_vsflag = a0; g_vscsr = a1; break;   // SetVSyncFlag: o kernel marca *flag = 1 e grava o CSR a cada VSync
    case 0x74: if (a0 < 256 && a1 < 0x80000000u) g_user_syscall[a0] = a1;   /* código copiado para a RAM do kernel: tratado por HLE */
         LOG("[sys] SetSyscall(0x%X) = %08X\n", a0, a1); sys_ret(c, 0); return;
    case 0x3C:   // SetupThread(gp, stack, size, args, root)
    {
        uint32_t stack = a1, size = a2;
        g_stack_top = (stack == 0xFFFFFFFFu) ? RAM_SIZE - 0x100 : stack + size;
        sys_ret(c, (int32_t)(g_stack_top - 0x20));
        return;
    }
    case 0x3D: g_heap_end = (a1 == 0xFFFFFFFFu) ? g_stack_top - 0x100000 : a0 + a1; sys_ret(c, (int32_t)g_heap_end); return;   // SetupHeap
    case 0x3E: sys_ret(c, (int32_t)g_heap_end); return;   // EndOfHeap
    case 0x64: case 0x68: sys_ret(c, 0); return;           // FlushCache / iFlushCache
    case 0x02: sys_ret(c, 0); return;                      // GsSetCrt
    case 0x70: case 0x71: sys_ret(c, 0); return;           // GsGetIMR / GsPutIMR
    case 0x10: case 0x12:                                  // AddIntcHandler / AddDmacHandler
    {   // devolve o número do tratador (1..64); um lugar de um tratador removido é usado de novo
        int k = -1;
        for (int i = 0; i < g_nhandlers; i++) if (!g_handlers[i].func) { k = i; break; }
        if (k < 0) { if (g_nhandlers >= 64) { LOG("[sys] tratadores de interrupção esgotados\n"); sys_ret(c, -1); return; } k = g_nhandlers++; }
        g_handlers[k].cause = (int)a0 | (an == 0x12 ? 0x100 : 0); g_handlers[k].func = a1; g_handlers[k].arg = a3;
        sys_ret(c, k + 1); return;
    }
    case 0x11: case 0x13:                                  // RemoveIntcHandler / RemoveDmacHandler(causa, número)
    {   // antes não removia: a cada troca de cena o jogo punha de novo o tratador do VSync e ele passava a
        // rodar 2, 3 vezes por VSync — a lógica achava que cada quadro tinha levado 3 VSyncs (jogo 3x acelerado)
        int k = (int)a1 - 1, cause = (int)a0 | (an == 0x13 ? 0x100 : 0);
        if (k >= 0 && k < g_nhandlers && g_handlers[k].cause == cause) { g_handlers[k].func = 0; sys_ret(c, 0); }
        else sys_ret(c, -1);
        return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17: sys_ret(c, 0); return;   // Enable/Disable Intc/Dmac
    case 0x1A: case 0x1B: case 0x1C: case 0x1D: sys_ret(c, 0); return;   // iEnable/iDisable
    case 0x20:   // CreateThread(param)
    {
        int id = g_next_thread++;
        g_threads[id].status = rd32(a0 + 0); g_threads[id].entry = rd32(a0 + 4); g_threads[id].stack = rd32(a0 + 8);
        g_threads[id].size = rd32(a0 + 12); g_threads[id].gp = rd32(a0 + 16); g_threads[id].prio = rd32(a0 + 20);
        LOG("[sys] CreateThread %d entrada=%08X pilha=%08X+%X prio=%d\n", id, g_threads[id].entry, g_threads[id].stack, g_threads[id].size, g_threads[id].prio);
        sys_ret(c, id); return;
    }
    case 0x21: sys_ret(c, 0); return;                      // DeleteThread
    case 0x22: LOG("[sys] StartThread %d (arg %08X) — threads ainda não executam\n", a0, a1); sys_ret(c, 0); return;
    case 0x29: case 0x2A: sys_ret(c, 0); return;           // ChangeThreadPriority
    case 0x2F: sys_ret(c, 1); return;                      // GetThreadId: thread principal
    case 0x30: case 0x31: sys_ret(c, 0); return;           // ReferThreadStatus
    case 0x32: case 0x33: case 0x34: case 0x37: case 0x39: case 0x3A: sys_ret(c, 0); return;   // Sleep/Wakeup/Suspend/Resume
    case 0x40:   // CreateSema(param)
    {
        int id = g_next_sema++;
        g_sema[id & 255].count = rd32(a0 + 8); g_sema[id & 255].max = rd32(a0 + 4);
        sys_ret(c, id); return;
    }
    case 0x41: sys_ret(c, 0); return;                      // DeleteSema
    // o kernel devolve o número do semáforo em caso de sucesso
    case 0x42: case 0x43: g_sema[a0 & 255].count++; sys_ret(c, a0); return;   // SignalSema / iSignalSema
    case 0x44:   // WaitSema: com uma thread só, esperar = travar; seguimos e registramos
        if (g_sema[a0 & 255].count > 0) g_sema[a0 & 255].count--;
        else { static int w; if (w++ < 5) LOG("[sys] WaitSema(%d) bloquearia (pc=%08X)\n", a0, c->pc); }
        sys_ret(c, a0); return;
    case 0x45: case 0x46: if (g_sema[a0 & 255].count > 0) { g_sema[a0 & 255].count--; sys_ret(c, a0); } else sys_ret(c, -419); return;   // PollSema / iPollSema
    case 0x47: case 0x48: sys_ret(c, 0); return;           // ReferSemaStatus
    case 0x76: sys_ret(c, -1); return;                     // SifDmaStat: transferência concluída
    case 0x77: sys_ret(c, iop_sif_set_dma(a0, a1)); return; // SifSetDma
    case 0x78: sys_ret(c, 0); return;                      // SifSetDChain
    case 0x79: iop_sif_set_reg(a0, a1); sys_ret(c, 0); return;   // SifSetReg
    case 0x7A: sys_ret(c, (int32_t)iop_sif_get_reg(a0)); return; // SifGetReg
    case 0x7C: sys_ret(c, 0); return;                      // Deci2Call
    case 0x7F: sys_ret(c, 0); return;                      // GetMemorySize? (varia)
    case 0x04: LOG("[sys] Exit\n"); longjmp(g_exit, 1);
    default:
        if (g_syscall_count[an] <= 3) LOG("[sys] syscall %d sem tratamento (devolve 0)\n", n);
        sys_ret(c, 0);
    }
}


int g_irq_level;
static void call_handlers(int cause)
{
    static int busy[0x200];
    static Ctx ictx[8] __attribute__((aligned(16)));
    extern int g_irq_level;
    #define level g_irq_level
    if (busy[cause & 0x1FF] || level >= 8) return;   // a mesma causa não se aninha (causas diferentes podem)
    busy[cause & 0x1FF]++;
    extern int g_nat_irq; extern volatile unsigned long g_nat_efeitos;
    g_nat_irq++; g_nat_efeitos++;   // nativo.c: tratadores ficam fora do teste diferencial
    for (int i = 0; i < g_nhandlers; i++)
    {
        if (g_handlers[i].cause != cause || !g_handlers[i].func) continue;
        Ctx* ic = &ictx[level++];
        memset(ic, 0, sizeof *ic); vf0_fix(ic);
        ic->r[4].d = cause & 0xFF; ic->r[5].d = (int32_t)g_handlers[i].arg;
        ic->r[28].d = 0x00320CF0;                                   // gp do jogo
        ic->r[29].d = (int32_t)(0x01F00000 - level * 0x8000);      // pilha própria (uma por nível)
        double t0 = now_s();
        ee_call(ic, g_handlers[i].func);
        { double dt = now_s() - t0; static int k; if (dt > 0.05 && k++ < 6) LOG("[irq] tratador da causa %X levou %.0f ms\n", cause, dt * 1000); }
        level--;
    }
    g_nat_irq--;
    busy[cause & 0x1FF]--;
    #undef level
}

// chamado quando o jogo consulta o hardware: gera VBLANK_START (2) e VBLANK_END (3) a 60 Hz
static void pump_interrupts_noswitch(void);
#ifdef _WIN32
static void sched_cede_curto(void) { SwitchToThread(); }
#else
#include <sched.h>
static void sched_cede_curto(void) { sched_yield(); }
#endif
static void pump_interrupts_noswitch(void) { g_noswitch = 1; pump_interrupts(); g_noswitch = 0; }

static void append_vsync_log(char* buffer, size_t capacity, size_t* used, const char* format, ...)
{
    const size_t remaining = capacity - *used;
    va_list args;
    va_start(args, format);
    int written = vsnprintf(buffer + *used, remaining, format, args);
    va_end(args);
    if (written > 0) *used += (size_t)written < remaining ? (size_t)written : remaining - 1;
}

unsigned long g_vs_adiados, g_vs_estouros; double g_vs_adiado_max;   // elastic VSync (log)
static void pump_interrupts(void)
{
    #define next g_vs_next
    deliver_dma();
    { static int on = -1; if (on < 0) { const char* e = getenv("RDA_TIMER_IRQ"); on = e && *e == '1'; } if (on) timers_irq(); }   // em teste: ver timers_irq
    double t = now_s();
    if (next == 0) next = t;
    if (t < next) return;
    // ELASTIC VSYNC. The game's VSync handler (f_00186D54, CTaskVSync at 0x294558) releases a logic frame
    // only if the previous one is already waiting (+0 == 0). A frame that runs even 1 ms past the VSync
    // made that VSync a "miss" (+24): the frame cost 33 ms and the logic moved 2 steps at once — the
    // stutter in heavy rooms ("passo da lógica 2"). Now, when the frame released by the last VSync is
    // still running at the deadline, the VSync waits for it (up to VS_ELASTICO seconds) and the clock
    // restarts from there: a 18 ms frame is shown as one 18 ms step instead of a 33 ms double step.
    // Frames longer than the limit get the old behaviour (no extra delay). RDA_VSYNC_ELASTICO=0 turns it off.
    static unsigned long liberou_vs = ~0ul; static int adiou;
    {
        static int on = -1; if (on < 0) { const char* e = getenv("RDA_VSYNC_ELASTICO"); on = e ? atoi(e) != 0 : 1; }
        const uint32_t vs = 0x294558;
        #define VS_ELASTICO (6.0 / 1000)
        if (on && liberou_vs == g_vsync_count && rd32(vs) == 1 && rd32(vs + 28) == 1 && rd32(vs + 32) == 0 && rd32(vs + 24) == 0)
        {
            if (t - next < VS_ELASTICO) { adiou = 1; return; }
            g_vs_estouros++;   // longer than the limit: this VSync is a miss, as before
            adiou = 0;
        }
    }
    if (adiou)
    {   // the frame finished inside the limit: this VSync now, the next one a full period later
        const double d = t - next; g_vs_adiados++; if (d > g_vs_adiado_max) g_vs_adiado_max = d;
        adiou = 0; next = t + 1.0 / 60;
    }
    else { next += 1.0 / 60; if (t > next + 0.1) next = t + 1.0 / 60; }
    g_vsync_count++;
    {   // test: RDA_PAUSA_TESTE="1500:120,1560:80" stalls the game thread that many ms at those VSyncs (a host hitch)
        static const char* e = (const char*)1; if (e == (const char*)1) e = getenv("RDA_PAUSA_TESTE");
        for (const char* q = e; q && *q; )
        {
            unsigned long v = strtoul(q, (char**)&q, 10), ms = 100;
            if (*q == ':') ms = strtoul(q + 1, (char**)&q, 10);
            if (v == g_vsync_count) { fprintf(stderr, "[teste] pausa de %lu ms no VSync %lu\n", ms, v);
#ifdef _WIN32
                Sleep(ms);
#endif
            }
            if (*q == ',') q++; else break;
        }
    }
    {   // Progressive output (PCSX2 "no interlace" patch for SLUS-20669, as a per-VSync write like a pnach):
        // the game keeps a full-height display buffer instead of squeezing every frame into 224-line fields
        // with a line blend, which halved the vertical resolution of everything (text looked blurred).
        extern int g_progressivo;
        if (g_progressivo) { wr32(0x28A268, 0x50); wr32(0x28A274, 0x1E0); wr32(0x28A284, 0); }
    }
    {   // 0x2DE188: the inventory/status screen is open (the load/save screens reuse its background texture)
        extern volatile int g_inventario_aberto;
        __atomic_store_n(&g_inventario_aberto, rd32(0x2DE188) != 0, __ATOMIC_RELAXED);
        extern volatile int g_legendas_filme;   // MOVIE CAPTION (win_main.c: fullscreen movies keep the captions' bar)
        __atomic_store_n(&g_legendas_filme, rd32(0x2DDFB8) != 0, __ATOMIC_RELAXED);
    }
    {   // ritmo do jogo (CTaskVSync, estrutura em 0x294558): passo da lógica em VSyncs (0x294350) por VSync
        extern unsigned long g_passo_hist[8];
        uint32_t p = rd32(0x294350); g_passo_hist[p > 7 ? 7 : p]++;
        {   // a logic frame that took 2+ VSyncs: when, and whether the disc was being read then (log)
            static uint32_t ant; static int n; extern unsigned long g_cd_setores;
            static unsigned long cd_ant;
            // where the last VSyncs went (ms): VU0 and VU1 on the game thread, waiting for the GS thread, the GS thread busy
            static uint64_t v0a, v1a, capa, gsa, tsca; static double tsc_ms;
            const uint64_t tsc = __builtin_ia32_rdtsc();
            if (!tsc_ms) { LARGE_INTEGER f, c0, c1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c0); uint64_t r0 = __builtin_ia32_rdtsc(); do QueryPerformanceCounter(&c1); while ((c1.QuadPart - c0.QuadPart) * 200 < f.QuadPart); tsc_ms = (double)(__builtin_ia32_rdtsc() - r0) * 1000.0 * f.QuadPart / ((c1.QuadPart - c0.QuadPart) * 1000.0) / 1000.0; }
            if (p >= 2 && p != ant && n < 200) { n++; LOG("[lento] vsync %lu: o quadro da lógica levou %u VSyncs (setores do disco lidos desde o último: %lu) | último VSync: VU0 %.1f ms, VU1 %.1f ms, esperando o desenho %.1f ms, GS ocupado %.1f ms, total %.1f ms\n",
                g_vsync_count, p, g_cd_setores - cd_ant, (g_t_vu0 - v0a) / tsc_ms, (g_t_vu1 - v1a) / tsc_ms, (g_t_cap - capa) / tsc_ms, (g_t_gs - gsa) / tsc_ms, (tsc - tsca) / tsc_ms); }
            if (p >= 2 && p != ant) cd_ant = g_cd_setores;
            v0a = g_t_vu0; v1a = g_t_vu1; capa = g_t_cap; gsa = g_t_gs; tsca = tsc;
            ant = p;
        }
    }
#ifdef RDA_GPROF
    { extern void moncontrol(int); static int st; if (!st) { moncontrol(0); st = 1; } if (st == 1 && g_vsync_count == 3600) { moncontrol(1); st = 2; } }
#endif
    if (g_vsync_count % 600 == 0)   // estado a cada ~10 s no log (ajuda a diagnosticar no PC do usuário)
    {
        char report[4096]; size_t used = 0;
#define VSYNC_LOG(...) append_vsync_log(report, sizeof report, &used, __VA_ARGS__)
        extern unsigned long g_ipu_mb, g_ipu_csc_mb, g_ipu_waits;
        extern unsigned long g_gs_pixels, g_gs_prims;
        static unsigned long lf, lp; static double lt;
        double t = now_s();
        extern unsigned long g_gs_frames_skipped, g_gs_frames_drawn;
        {   // onde o tempo foi (% do tempo real): jogo, VU1, thread do GS (paradas, fila, tela) e trabalhadores
            extern uint64_t g_t_sync, g_t_fila; extern struct TTrab { volatile uint64_t v; char pad[56]; } g_t_trab[]; extern int gs_n_trab(void);
            static uint64_t tl, a, b, c, e4, f5, g6, h7, i8, tr; uint64_t tn = __builtin_ia32_rdtsc();
            int nt = gs_n_trab(); uint64_t trab = 0; for (int k = 0; k < nt; k++) trab += g_t_trab[k].v;
            if (tl)
            {
                double d = (double)(tn - tl);
                VSYNC_LOG("[tempo] jogo: VU0 %.0f%%, esperando o desenho %.0f%% | VU1 %.0f%% | GS: ocupado %.0f%% (paradas %.0f%%, fila cheia %.0f%%, entrega da tela %.0f%%) | trabalhadores %.0f%% (%d)\n",
                    100.0 * (g_t_vu0 - b) / d, 100.0 * (g_t_cap - i8) / d, 100.0 * (g_t_vu1 - a) / d, 100.0 * (g_t_gs - c) / d,
                    100.0 * (g_t_sync - f5) / d, 100.0 * (g_t_fila - g6) / d, 100.0 * (g_t_tela - h7) / d, nt ? 100.0 * (trab - tr) / d / nt : 0.0, nt);
            }
            {   // VU1 programs run natively vs interpreted (an interpreted share in a new area is what causes first-visit slowdowns)
                extern unsigned long g_vu1_nat_runs, g_vu1_int_runs; static unsigned long ln, li;
                if (tl) VSYNC_LOG("[vu1] programas: nativos %lu, interpretados %lu\n", g_vu1_nat_runs - ln, g_vu1_int_runs - li);
                ln = g_vu1_nat_runs; li = g_vu1_int_runs;
            }
            tl = tn; a = g_t_vu1; b = g_t_vu0; c = g_t_gs; e4 = g_t_vu1thr; f5 = g_t_sync; g6 = g_t_fila; h7 = g_t_tela; i8 = g_t_cap; tr = trab;
        }
        { extern uint64_t g_t_gpu_cpu, g_t_gpu_tela; extern unsigned long g_gpu_lotes; static uint64_t a, b, tl; static unsigned long l; uint64_t tn = __builtin_ia32_rdtsc(); if (tl && g_gpu_lotes) { extern unsigned long g_gpu_por_mot[8], g_gpu_prims_n, g_gpu_lista_n; static unsigned long pm[8], pp, pl; extern double g_gpu_ms_soma; extern unsigned long g_gpu_ms_n; static double ms0; static unsigned long mn0; VSYNC_LOG("[gpu] placa: %.2f ms por quadro | ", g_gpu_ms_n > mn0 ? (g_gpu_ms_soma - ms0) / (g_gpu_ms_n - mn0) : 0.0); ms0 = g_gpu_ms_soma; mn0 = g_gpu_ms_n; VSYNC_LOG("lotes %lu | preparando lotes %.0f%% | entregando a tela %.0f%% | primitivas %lu, entradas de bloco %lu | motivos: outro %lu, estados %lu, regiões %lu, leituras %lu, textura desenhada %lu, envio %lu, efeito %lu, tela %lu\n", g_gpu_lotes - l, 100.0 * (g_t_gpu_cpu - a) / (double)(tn - tl), 100.0 * (g_t_gpu_tela - b) / (double)(tn - tl), g_gpu_prims_n - pp, g_gpu_lista_n - pl, g_gpu_por_mot[0] - pm[0], g_gpu_por_mot[1] - pm[1], g_gpu_por_mot[2] - pm[2], g_gpu_por_mot[3] - pm[3], g_gpu_por_mot[4] - pm[4], g_gpu_por_mot[5] - pm[5], g_gpu_por_mot[6] - pm[6], g_gpu_por_mot[7] - pm[7]); for (int q = 0; q < 8; q++) pm[q] = g_gpu_por_mot[q]; pp = g_gpu_prims_n; pl = g_gpu_lista_n; } a = g_t_gpu_cpu; b = g_t_gpu_tela; l = g_gpu_lotes; tl = tn; }
        { extern int g_gs_ritmo; VSYNC_LOG("[estado] ritmo da tela: 1 de cada %d quadros (%d por segundo)\n", g_gs_ritmo, 60 / (g_gs_ritmo ? g_gs_ritmo : 1)); }
        {
            extern unsigned long g_passo_hist[8];
            VSYNC_LOG("[ritmo] passo da lógica (VSyncs por quadro): 0:%lu 1:%lu 2:%lu 3:%lu 4+:%lu | intervalo %u próximo %u atraso %u\n", g_passo_hist[0], g_passo_hist[1], g_passo_hist[2], g_passo_hist[3],
                g_passo_hist[4] + g_passo_hist[5] + g_passo_hist[6] + g_passo_hist[7], rd32(0x294558 + 0x1C), rd32(0x294558 + 0x24), rd32(0x294558 + 0x14));
            memset(g_passo_hist, 0, sizeof g_passo_hist);
            VSYNC_LOG("[ritmo] VSync elástico: %lu quadros esperados (máx %.1f ms), %lu longos demais\n", g_vs_adiados, g_vs_adiado_max * 1000, g_vs_estouros);
            g_vs_adiados = g_vs_estouros = 0; g_vs_adiado_max = 0;
            {   // velocidade: soma dos passos (em VSyncs) dos quadros da lógica nestes 600 VSyncs; 600 = velocidade certa
                extern unsigned long g_exec_n, g_exec_passo; static unsigned long n0, p0;
                VSYNC_LOG("[ritmo] quadros da lógica %lu, soma dos passos %lu (velocidade %.0f%%)\n", g_exec_n - n0, g_exec_passo - p0, (g_exec_passo - p0) / 6.0);
                n0 = g_exec_n; p0 = g_exec_passo;
            }
        }
        if (RDA_ENV("RDA_BENCH"))
        {
            extern unsigned long g_vu0_nat_runs, g_vu0_int_runs, g_vu1_nat_runs, g_vu1_int_runs;
            VSYNC_LOG("[vu-bench] vsync %lu | VU0 native %lu interp %lu | VU1 native %lu interp %lu\n",
                g_vsync_count, g_vu0_nat_runs, g_vu0_int_runs, g_vu1_nat_runs, g_vu1_int_runs);
        }
        VSYNC_LOG("[estado] vsync %lu | quadros do jogo %lu (%.1f/s) | desenhados %lu, pulados %lu | pixels %lu M | vídeo: macroblocos %lu, convertidos %lu, esperas %lu\n", g_vsync_count, g_flip_count, lt ? (g_flip_count - lf) / (t - lt) : 0.0, g_gs_frames_drawn, g_gs_frames_skipped, (g_gs_pixels - lp) / 1000000, g_ipu_mb, g_ipu_csc_mb, g_ipu_waits);
        { extern unsigned long g_px_rej[4]; static unsigned long lr[3]; VSYNC_LOG("[estado] pixels rejeitados: tesoura %lu, alfa %lu, Z %lu\n", g_px_rej[0] - lr[0], g_px_rej[1] - lr[1], g_px_rej[2] - lr[2]); for (int i = 0; i < 3; i++) lr[i] = g_px_rej[i]; }
        { extern uint64_t g_t_ocioso; static uint64_t lo, lt1; uint64_t tn = __builtin_ia32_rdtsc(); if (lt1) VSYNC_LOG("[thr] jogo sem nada para fazer (esperando interrupção/VSync): %.0f%% do tempo\n", 100.0 * (g_t_ocioso - lo) / (double)(tn - lt1)); lo = g_t_ocioso; lt1 = tn; }
        { extern uint64_t g_t_ipu; extern unsigned long g_ipu_tentativas; static uint64_t li, lt0; static unsigned long ln; uint64_t tn = __builtin_ia32_rdtsc(); if (lt0 && g_t_ipu != li) VSYNC_LOG("[vídeo] decodificação do filme: %.0f%% do tempo, %lu tentativas\n", 100.0 * (g_t_ipu - li) / (double)(tn - lt0), g_ipu_tentativas - ln); li = g_t_ipu; ln = g_ipu_tentativas; lt0 = tn; }
        { extern unsigned long g_som_paradas; static unsigned long ls; if (g_som_paradas != ls) VSYNC_LOG("[som] filme sem dados de som a tempo: %lu vezes (suavizado)\n", g_som_paradas - ls); ls = g_som_paradas; }
        {   // quanto som de filme o jogo entregou x quanto tocou (100% = o jogo acompanha o relógio do som)
            extern unsigned long long g_bt_escritos, g_bt_tocados; static unsigned long long le, lt2;
            if (g_bt_tocados != lt2) VSYNC_LOG("[som] filme: jogo entregou %.0f%% do som tocado (%.1f s tocados)\n", 100.0 * (double)(g_bt_escritos - le) / (double)(g_bt_tocados - lt2), (double)(g_bt_tocados - lt2) / 192000.0);
            le = g_bt_escritos; lt2 = g_bt_tocados;
        }
        lf = g_flip_count; lp = g_gs_pixels; lt = t;
        fwrite(report, 1, used, stderr);
#undef VSYNC_LOG
    }

    g_intc_stat |= 0x4 | 0x8;
    { extern void audio_vsync(void); audio_vsync(); }
    {   // RDA_COVJANELA=a:b — lista as funções executadas entre os VSyncs a e b (diagnóstico)
        static long ca = -2, cb; if (ca == -2) { ca = -1; const char* e = getenv("RDA_COVJANELA"); if (e) sscanf(e, "%ld:%ld", &ca, &cb); }
        if (ca >= 0 && (long)g_vsync_count == ca) memset(g_cov, 0, sizeof g_cov);
        if (ca >= 0 && (long)g_vsync_count == cb) { FILE* f = fopen("/tmp/cov_janela.txt", "w"); for (uint32_t i = 0; i < sizeof g_cov; i++) if (g_cov[i]) fprintf(f, "%08X\n", i << 2); fclose(f); LOG("[cov] janela gravada\n"); }
    }
    // SetVSyncFlag é de disparo único: o kernel grava *flag e *csr no próximo VSync e esquece os ponteiros
    // (o jogo passa endereços de variáveis locais na pilha; continuar gravando corrompia a pilha de outras funções)
    if (g_vsflag) { uint32_t fl = g_vsflag, cs = g_vscsr; g_vsflag = g_vscsr = 0; wr32(fl, 1); if (cs) wr64(cs, ((uint64_t)(g_vsync_count & 1) << 13) | 0x8); }
    // telas paradas (o jogo não troca o quadro há ~1/3 s, ex.: carregando): mostra o que está na memória de vídeo.
    // Antes isso disparava com só 3 VSyncs sem troca e mostrava quadros pela metade (o jogo desenha direto no
    // buffer exibido) — era o "derretido"/piscando e as texturas que pareciam não carregar.
    { static unsigned long ult; if (g_vsync_count - g_last_flip > 20 && g_vsync_count - ult > 20) { ult = g_vsync_count; extern void gs_push_present(void); gs_push_present(); } }
    {   // teste sem janela: RDA_TECLAS="start@300,cross@420" aperta botões em quadros definidos (8 quadros cada)
        static int parsed; static struct { unsigned long at, dur; uint32_t bit; } ev[4096]; static int nev;
        if (!parsed) { parsed = 1; const char* e = getenv("RDA_TECLAS");
            while (e && *e && nev < 4096) { char nm[16]; unsigned long at; int used;
                unsigned long dur = 8; int u2 = 0;
                if (sscanf(e, "%15[a-z0-9]@%lu+%lu%n", nm, &at, &dur, &u2) == 3) used = u2;   // "r1@4500+300": segura 300 quadros
                else dur = 8;
                if (u2 || sscanf(e, "%15[a-z0-9]@%lu%n", nm, &at, &used) == 2) {
                    static const char* names[] = { "select","l3","r3","start","up","right","down","left","l2","r2","l1","r1","tri","cir","cross","sqr",
                                                   "lfrente","ltras","lesq","ldir","rcima","rbaixo","resq","rdir",
                                                   "pca","pcd","pcw","pcs","pcaim","pcfire","pcreload" };
                    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcmp(nm, names[i])) { ev[nev].at = at; ev[nev].dur = dur; ev[nev].bit = 1u << i; nev++; }
                    e += used; if (*e == ',') e++; } else break; } }
        if (nev)
        {
            extern volatile uint32_t g_host_pad; extern volatile int g_host_lx, g_host_ly, g_host_rx, g_host_ry;
            uint32_t b = 0; for (int i = 0; i < nev; i++) if (g_vsync_count >= ev[i].at && g_vsync_count < ev[i].at + ev[i].dur) b |= ev[i].bit;
            extern volatile uint32_t g_teste_pad_extra;
            g_host_pad = (b | (getenv("RDA_CLIQUE") ? g_teste_pad_extra : 0)) & 0xFFFF;
            g_host_ly = (b & 0x10000) ? 0 : (b & 0x20000) ? 255 : 128; g_host_lx = (b & 0x40000) ? 0 : (b & 0x80000) ? 255 : 128;
            g_host_ry = (b & 0x100000) ? 0 : (b & 0x200000) ? 255 : 128; g_host_rx = (b & 0x400000) ? 0 : (b & 0x800000) ? 255 : 128;
            {   // RDA_STICK="v1:v2:lx:ly[:rx:ry];..." holds the analog sticks at those values (0..255, 128 = centre) between VSyncs v1 and v2
                static const char* st = (const char*)1; if (st == (const char*)1) st = getenv("RDA_STICK");
                for (const char* q = st; q && *q; ) { unsigned long a = strtoul(q, (char**)&q, 10), z = 0; long x = 128, y = 128, rx = 128, ry = 128;
                    if (*q == ':') z = strtoul(q + 1, (char**)&q, 10); if (*q == ':') x = strtol(q + 1, (char**)&q, 10); if (*q == ':') y = strtol(q + 1, (char**)&q, 10);
                    if (*q == ':') rx = strtol(q + 1, (char**)&q, 10); if (*q == ':') ry = strtol(q + 1, (char**)&q, 10);   // optional right stick
                    if (g_vsync_count >= a && g_vsync_count < z) { g_host_lx = (int)x; g_host_ly = (int)y; g_host_rx = (int)rx; g_host_ry = (int)ry; }
                    if (*q == ';') q++; else break; }
            }
            g_test_pc_actions = ((b >> 26) & 3u) << PC_FRENTE |
                                ((b >> 24) & 3u) << PC_ESQ |
                                ((b >> 28) & 7u) << PC_MIRAR;
        }
    }
    { extern void pad_update(void); pad_update(); }
    { extern void mod_tick(void); mod_tick(); }   // mods de jogabilidade (mods.c)
    { extern void nativo_tick(void); nativo_tick(); }   // resumo das funções nativas a cada 10 s (nativo.c)
    if (RDA_ENV("RDA_QUADROS") && g_vsync_count % 30 == 0)
    {
        extern int gs_frame_rgba(uint32_t*, int*, int*);
        static uint32_t img[1024 * 1024]; int w, h;
        if (gs_frame_rgba(img, &w, &h))
        {
            char fn[256]; snprintf(fn, sizeof fn, "%s/q%05lu.ppm", getenv("RDA_QUADROS"), g_vsync_count);
            FILE* f = fopen(fn, "wb");
            if (f) { fprintf(f, "P6 %d %d 255\n", w, h); for (int i = 0; i < w * h; i++) { uint8_t p[3] = { (uint8_t)img[i], (uint8_t)(img[i] >> 8), (uint8_t)(img[i] >> 16) }; fwrite(p, 1, 3, f); } fclose(f); }
        }
    }
    {
        const uint32_t f_antes = rd32(0x294558);
        call_handlers(2);
        call_handlers(3);
        if (!f_antes && rd32(0x294558) == 1) liberou_vs = g_vsync_count;   // this VSync released a logic frame
    }
    if (!g_noswitch) { extern void maybe_preempt(void); maybe_preempt(); }
    #undef next
}

// nenhuma thread pode rodar: roda as interrupções até alguém acordar (ou chegar o próximo VSync).
// Antes esperava sempre o próximo VSync, mesmo quando a interrupção que o jogo esperava (fim de um DMA,
// do decodificador de vídeo) chegava 1 ms depois: cada espera custava até 16,7 ms. O tocador de vídeo
// levava 3 VSyncs por passo em vez de 2 e o som do filme ficava sem dados (estalos); no jogo, a lógica
// perdia quadros.
int thr_alguem_pronto(void);
uint64_t g_t_ocioso;   // tempo com todas as threads do jogo esperando (diagnóstico)
void ee_idle_wait(void)
{
    static unsigned long idle;
    unsigned long v = g_vsync_count; uint64_t t0 = __builtin_ia32_rdtsc();
    for (int volta = 0;; volta++)
    {
        pump_interrupts_noswitch();
        if (v != g_vsync_count || thr_alguem_pronto()) break;
        if (volta < 64) { sched_cede_curto(); continue; }   // primeiras voltas: só cede o processador
        espera_precisa(0.0005);   // (was usleep(500): on Windows that is Sleep(0), so this spun too)
    }
    g_t_ocioso += __builtin_ia32_rdtsc() - t0;
    if (v != g_vsync_count && ++idle % 600 == 0) LOG("[thr] todas as threads esperando há %lu quadros\n", idle);
}

// ------------------------------------------------------------------ carga do ELF e execução
static int load_elf(const char* path, uint32_t* entry)
{
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t eh[52]; if (fread(eh, 1, 52, f) != 52) return 0;
    uint32_t phoff, e; uint16_t phnum, phsz;
    memcpy(&e, eh + 24, 4); memcpy(&phoff, eh + 28, 4); memcpy(&phsz, eh + 42, 2); memcpy(&phnum, eh + 44, 2);
    for (int i = 0; i < phnum; i++)
    {
        uint8_t ph[32]; fseek(f, phoff + i * phsz, SEEK_SET); if (fread(ph, 1, 32, f) != 32) return 0;
        uint32_t type, off, va, fsz, msz;
        memcpy(&type, ph, 4); memcpy(&off, ph + 4, 4); memcpy(&va, ph + 8, 4); memcpy(&fsz, ph + 16, 4); memcpy(&msz, ph + 20, 4);
        if (type != 1) continue;
        fseek(f, off, SEEK_SET);
        if (fread(ram + (va & (RAM_SIZE - 1)), 1, fsz, f) != fsz) return 0;
        memset(ram + (va & (RAM_SIZE - 1)) + fsz, 0, msz - fsz);
    }
    fclose(f);
    *entry = e;
    return 1;
}

unsigned g_hist_n; uint32_t g_hist[4096][2];
uint32_t g_setup_obj, g_open_obj;
static void report_coverage(void)
{
    if (getenv("RDA_DUMPRAM")) { FILE* f = fopen(getenv("RDA_DUMPRAM"), "wb"); if (f) { fwrite(host_ptr(0), 1, 32u << 20, f); fclose(f); } }
    { extern unsigned long g_dma_qw[10]; fprintf(stderr, "[dma] qw por canal:"); for (int i = 0; i < 10; i++) fprintf(stderr, " %d:%lu", i, g_dma_qw[i]); { extern unsigned long g_dma_spr[10]; fprintf(stderr, " | de scratchpad:"); for (int i = 0; i < 10; i++) fprintf(stderr, " %d:%lu", i, g_dma_spr[i]); } fprintf(stderr, " | IPU leituras %lu escritas %lu | comandos:", g_ipu_reads, g_ipu_writes); extern unsigned long g_ipu_cmds[16]; for (int i = 0; i < 16; i++) if (g_ipu_cmds[i]) fprintf(stderr, " %X:%lu", i, g_ipu_cmds[i]); fprintf(stderr, "\n"); extern void ipu_report(void); ipu_report(); }
    {   // chamadas indiretas mais frequentes depois do quadro 300 (tarefas e métodos virtuais em uso)
        for (int k = 0; k < 25; k++)
        {
            int best = -1; for (int i = 0; i < 4096; i++) if (g_hist[i][1] && (best < 0 || g_hist[i][1] > g_hist[best][1])) best = i;
            if (best < 0) break;
            fprintf(stderr, "[hist] %08X x%u\n", g_hist[best][0], g_hist[best][1]); g_hist[best][1] = 0;
        }
    }
    gfx_report();
    int ran = 0, game = 0, game_ran = 0;
    for (int i = 0; i < g_func_count; i++)
    {
        int r = g_cov[(g_funcs[i].addr >> 2) & 0xFFFFF];
        ran += r;
        if (g_funcs[i].addr >= 0x13A5C8 && g_funcs[i].addr < 0x24C600) { game++; game_ran += r; }
    }
    fprintf(stderr, "[ee] funções executadas: %d de %d (código do jogo: %d de %d)\n", ran, g_func_count, game_ran, game);
}

#ifndef _WIN32
static void on_alarm(int s)
{
    (void)s;
    report_coverage();
    { extern void threads_report(void); threads_report(); extern void iop_report(void); iop_report(); }
    { uint32_t vs = rd32(0x0031C914); fprintf(stderr, "[ee] CTaskVSync %08X: estado DMA 0x194=%u 0x124=%u 0x198=%u | interrupções DMA canal1=%lu canal2=%lu\n", vs, vs ? rd32(vs + 0x194) : 0, vs ? rd32(vs + 0x124) : 0, vs ? rd32(vs + 0x198) : 0, g_dma_irq_count[1], g_dma_irq_count[2]); }
    {
        uint32_t st = 0x002875B8;
        fprintf(stderr, "[ee] fluxo de disco %08X: C14=%u D14=%u D4C=%u D10=%u D28=%u D48=%u | leitores:", st, rd32(st + 0xC14), rd32(st + 0xD14), rd32(st + 0xD4C), rd32(st + 0xD10), rd32(st + 0xD28), rd32(st + 0xD48));
        for (int k = 0; k < 4; k++) { uint32_t o = 0x002871B8 + k * 0x100; fprintf(stderr, " [%d: F4=%u F8=%u 0=%u 4=%u E4=%u]", k, rd32(o + 0xF4), rd32(o + 0xF8), rd32(o), rd32(o + 4), rd32(o + 0xE4)); }
        fprintf(stderr, "\n");
    }
    if (g_setup_obj) fprintf(stderr, "[ee] CBioTaskSetup %08X: fase 0x124=%d contador 0x148=%d 0x12C=%08X 0x130=%08X 0x134=%08X\n", g_setup_obj, (int)rd32(g_setup_obj + 0x124), (int)rd32(g_setup_obj + 0x148), rd32(g_setup_obj + 0x12C), rd32(g_setup_obj + 0x130), rd32(g_setup_obj + 0x134));
    if (g_open_obj) fprintf(stderr, "[ee] open_game %08X: 0x2C=%d estado 0x79C=%d 0x9C8=%d 0x9FC=%08X\n", g_open_obj, (int)rd32(g_open_obj + 0x2C), (int)rd32(g_open_obj + 0x79C), (int)rd32(g_open_obj + 0x9C8), rd32(g_open_obj + 0x9FC));
    fprintf(stderr, "[ee] libpad usado? read(106CA8)=%d state(106D28)=%d info(107108)=%d 106C58=%d | buffer0: %08X %08X ... cont %u estado %02X\n", g_cov[(0x106CA8 >> 2) & 0xFFFFF], g_cov[(0x106D28 >> 2) & 0xFFFFF], g_cov[(0x107108 >> 2) & 0xFFFFF], g_cov[(0x106C58 >> 2) & 0xFFFFF], rd32(0x31D680), rd32(0x31D684), rd32(0x31D680 + 0x58), rd8(0x31D680 + 0x70));
    fprintf(stderr, "[ee] som: 32E9C0=%u 32A9C4=%u 28EC3C=%u\n", rd32(0x32E9C0), rd32(0x32A9C4), rd32(0x28EC3C));
    fprintf(stderr, "[ee] rodaram? vfunc15(1D12D4)=%d vsync(186D54)=%d 1D0EBC=%d 1882A0=%d\n", g_cov[(0x1D12D4 >> 2) & 0xFFFFF], g_cov[(0x186D54 >> 2) & 0xFFFFF], g_cov[(0x1D0EBC >> 2) & 0xFFFFF], g_cov[(0x1882A0 >> 2) & 0xFFFFF]);
    fprintf(stderr, "[ee] nível de interrupção no momento: %d; tratadores:", g_irq_level);
    for (int i = 0; i < g_nhandlers; i++) fprintf(stderr, " [causa %X -> %08X]", g_handlers[i].cause, g_handlers[i].func);
    fprintf(stderr, "\n");
    fprintf(stderr, "[ee] ainda rodando após o limite de tempo: última chamada 0x%08X, %lu chamadas, %lu vsyncs\n", g_last_call, g_calls, g_vsync_count);
    fprintf(stderr, "[ee] últimas funções:");
    for (int i = 255; i > 0; i--) fprintf(stderr, " %08X", g_trace_ring[(g_trace_pos - i) & 255]);
    fprintf(stderr, "\n");
    if (getenv("RDA_PERFIL")) exit(5);
    _exit(5);
}
#endif

int disc_load_file(const char* name, uint8_t** data, uint32_t* size);
static int load_elf_mem(const uint8_t* d, uint32_t n, uint32_t* entry)
{
    uint32_t phoff, e; uint16_t phnum, phsz;
    if (n < 52 || memcmp(d, "\x7F" "ELF", 4)) return 0;
    memcpy(&e, d + 24, 4); memcpy(&phoff, d + 28, 4); memcpy(&phsz, d + 42, 2); memcpy(&phnum, d + 44, 2);
    for (int i = 0; i < phnum; i++)
    {
        const uint8_t* ph = d + phoff + i * phsz;
        uint32_t type, off, va, fsz, msz;
        memcpy(&type, ph, 4); memcpy(&off, ph + 4, 4); memcpy(&va, ph + 8, 4); memcpy(&fsz, ph + 16, 4); memcpy(&msz, ph + 20, 4);
        if (type != 1 || off + fsz > n) continue;
        memcpy(ram + (va & (RAM_SIZE - 1)), d + off, fsz);
        memset(ram + (va & (RAM_SIZE - 1)) + fsz, 0, msz - fsz);
    }
    *entry = e;
    return 1;
}

#ifdef RDA_SEM_MAIN
int ee_main(int argc, char** argv)
#else
int main(int argc, char** argv)
#endif
{
    const char* elf = argc > 1 ? argv[1] : "SLUS_206.69";
    int secs = argc > 2 ? atoi(argv[2]) : 10;
    g_trace = getenv("RDA_TRACE") != 0;
    ram = (uint8_t*)calloc(1, RAM_SIZE);
    { extern void audio_init(void); audio_init(); }
    uint32_t entry;
    if (!strcmp(elf, "@iso"))   // executável lido direto da ISO do jogador
    {
        uint8_t* d; uint32_t n;
        if (!disc_load_file("\\SLUS_206.69;1", &d, &n) || !load_elf_mem(d, n, &entry)) { fprintf(stderr, "não consegui ler SLUS_206.69 da ISO\n"); return 1; }
        free(d);
    }
    else if (!load_elf(elf, &entry)) { fprintf(stderr, "não consegui carregar %s\n", elf); return 1; }
    Ctx* c = &g_ctx;
    { extern void threads_init(Ctx*); threads_init(c); }
    vf0_fix(c);
    c->vr = 0x3F800000 & 0x7FFFFF;
#ifndef _WIN32
    if (secs > 0) { signal(SIGALRM, on_alarm); alarm(secs); }
#endif
    LOG("[ee] %d funções traduzidas; entrada 0x%08X\n", g_func_count, entry);
    { extern void nativo_inicia(void); nativo_inicia(); }   // funções reescritas em C++ (nativo.c, src/nativo)
    { extern void mods_inicia(void); mods_inicia(); }   // ganchos dos mods (mods.c)
    int r = setjmp(g_exit);
    if (r == 0) { ee_call(c, entry); LOG("[ee] a entrada retornou\n"); }
    LOG("[ee] fim (código %d), %lu chamadas, última 0x%08X\n", r, g_calls, g_last_call);
    return r;
}
