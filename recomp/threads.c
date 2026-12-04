// threads.c — threads e semáforos do kernel do PS2, reimplementados.
// Cada thread do jogo tem seu próprio contexto (registradores) e sua própria pilha no PC.
// Só uma roda por vez, como no PS2: a de maior prioridade que estiver pronta.
// Troca de thread: ao esperar um semáforo, dormir, mudar prioridade, ceder a vez,
// ou no fim de uma interrupção que acordou uma thread mais importante.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#include <malloc.h>
#else
#include <ucontext.h>
#endif

#define LOG(...) fprintf(stderr, __VA_ARGS__)
void ee_call(Ctx* c, uint32_t addr);
void ee_idle_wait(void);          // espera o próximo evento de tempo (VSync) e roda as interrupções
extern Ctx* g_main_ctx;

enum { T_FREE, T_DORMANT, T_READY, T_RUN, T_WAIT_SEMA, T_SLEEP, T_SUSPEND };
#define MAX_T 256
#define HOST_STACK (4 << 20)

typedef struct
{
    int state, prio, wakeups, sema, suspended;
    uint32_t entry, stack, size, gp, arg;
    Ctx* ctx;
#ifdef _WIN32
    void* fiber;
#else
    ucontext_t uc;
    void* host_stack;
#endif
    unsigned long order;   // ordem de chegada na fila (FIFO entre mesma prioridade)
} Thread;

static Thread T[MAX_T];
static int g_cur = 1;
static unsigned long g_order;
int g_resched;            // interrupção acordou alguém: trocar ao sair dela

typedef struct { int count, max, used; } Sema;
static Sema S[MAX_T];

static void make_ready(int id) { T[id].state = T_READY; T[id].order = ++g_order; }

void threads_init(Ctx* main)
{
    T[1].state = T_RUN; T[1].prio = 1; T[1].ctx = main;
#ifdef _WIN32
    T[1].fiber = ConvertThreadToFiber(0);
#endif
}

int thread_current(void) { return g_cur; }

static int pick(void)
{
    int best = 0;
    for (int i = 1; i < MAX_T; i++)
    {
        int cand = T[i].state == T_READY || (i == g_cur && T[i].state == T_RUN);
        if (!cand || T[i].suspended) continue;
        if (!best) { best = i; continue; }
        if (T[i].prio < T[best].prio) { best = i; continue; }
        if (T[i].prio == T[best].prio)
        {
            if (best == g_cur && T[best].state == T_RUN) continue;          // a atual fica (sem rodízio forçado)
            if (i == g_cur && T[i].state == T_RUN) { best = i; continue; }
            if (T[i].order < T[best].order) best = i;
        }
    }
    return best;
}

static void switch_to(int next)
{
    int prev = g_cur;
    if (next == prev) { T[prev].state = T_RUN; return; }
    if (T[prev].state == T_RUN) make_ready(prev);
    g_cur = next; T[next].state = T_RUN;
#ifdef _WIN32
    SwitchToFiber(T[next].fiber);
#else
    swapcontext(&T[prev].uc, &T[next].uc);
#endif
}

int thr_alguem_pronto(void) { return pick() != 0; }   // alguma thread acordou (interrupção de DMA, semáforo)?

// escolhe e troca; se ninguém pode rodar, deixa o tempo passar (interrupções acordam alguém)
void schedule(void)
{
    g_resched = 0;
    for (;;)
    {
        int next = pick();
        if (next) { switch_to(next); return; }
        ee_idle_wait();
    }
}

// chamado no fim de uma interrupção: se alguém mais importante acordou, ele passa à frente
void maybe_preempt(void)
{
    if (!g_resched) return;
    int next = pick();
    g_resched = 0;
    if (next && next != g_cur && T[next].prio < T[g_cur].prio) switch_to(next);
}

#ifdef _WIN32
static void __stdcall trampoline(void* p)
#else
static void trampoline(void)
#endif
{
    int id = g_cur;
    Thread* t = &T[id];
    ee_call(t->ctx, t->entry);
    // a thread terminou (retornou da função de entrada): ExitThread
    t->state = T_DORMANT;
    schedule();
    for (;;) schedule();
}

static int sys_create_thread(uint32_t param)
{
    for (int id = 2; id < MAX_T; id++)
        if (T[id].state == T_FREE)
        {
            Thread* t = &T[id];
            memset(t, 0, sizeof *t);
            t->state = T_DORMANT;
            t->entry = rd32(param + 4); t->stack = rd32(param + 8); t->size = rd32(param + 12);
            t->gp = rd32(param + 16); t->prio = rd32(param + 20);
            #ifdef _WIN32
            t->ctx = (Ctx*)_aligned_malloc(sizeof(Ctx), 16);
#else
            t->ctx = (Ctx*)aligned_alloc(16, sizeof(Ctx));
#endif
            LOG("[thr] CreateThread %d entrada=%08X pilha=%08X+%X prio=%d\n", id, t->entry, t->stack, t->size, t->prio);
            return id;
        }
    return -1;
}

static int sys_start_thread(int id, uint32_t arg)
{
    if (id <= 1 || id >= MAX_T || T[id].state != T_DORMANT) return -1;
    Thread* t = &T[id];
    memset(t->ctx, 0, sizeof(Ctx));
    vf0_fix(t->ctx);
    t->ctx->r[4].d = (int32_t)arg;
    t->ctx->r[28].d = (int32_t)t->gp;
    t->ctx->r[29].d = (int32_t)((t->stack + t->size - 0x20) & ~15u);
    t->ctx->r[31].d = 0;
#ifdef _WIN32
    if (t->fiber) DeleteFiber(t->fiber);
    t->fiber = CreateFiber(HOST_STACK, trampoline, 0);
#else
    if (!t->host_stack) t->host_stack = malloc(HOST_STACK);
    getcontext(&t->uc);
    t->uc.uc_stack.ss_sp = t->host_stack; t->uc.uc_stack.ss_size = HOST_STACK; t->uc.uc_link = 0;
    makecontext(&t->uc, trampoline, 0);
#endif
    make_ready(id);
    LOG("[thr] StartThread %d (prio %d)\n", id, t->prio);
    if (t->prio < T[g_cur].prio) schedule();
    return id;
}

static void sema_wakeup_one(int s)
{
    int best = 0;
    for (int i = 1; i < MAX_T; i++)
        if (T[i].state == T_WAIT_SEMA && T[i].sema == s && (!best || T[i].prio < T[best].prio || (T[i].prio == T[best].prio && T[i].order < T[best].order))) best = i;
    if (best) { make_ready(best); g_resched = 1; }
    else S[s].count++;
}

// devolve 1 se a chamada de sistema foi tratada aqui
int thread_syscall(Ctx* c, int n)
{
    uint32_t a0 = c->r[4].uw, a1 = c->r[5].uw;
    int64_t r = 0;
    switch (n)
    {
    case 0x20: r = sys_create_thread(a0); break;
    case 0x21: if (a0 > 1 && a0 < MAX_T) T[a0].state = T_FREE; r = a0; break;                 // DeleteThread
    case 0x22: c->r[2].d = a0; sys_start_thread(a0, a1); return 1;                           // StartThread
    case 0x23: case 0x24: T[g_cur].state = T_DORMANT; schedule(); return 1;                  // ExitThread / ExitDeleteThread
    case 0x25: if (a0 > 1 && a0 < MAX_T && a0 != (uint32_t)g_cur) T[a0].state = T_DORMANT; r = 0; break;   // TerminateThread
    case 0x29: case 0x2A:                                                                     // ChangeThreadPriority
    {
        int id = a0 ? (int)a0 : g_cur;
        r = T[id].prio; T[id].prio = (int)a1;
        if (n == 0x29) { c->r[2].d = r; schedule(); return 1; }
        g_resched = 1; break;
    }
    case 0x2B: case 0x2C:                                                                     // RotateThreadReadyQueue
        if (n == 0x2B) { c->r[2].d = 0; T[g_cur].state = T_READY; T[g_cur].order = ++g_order; schedule(); return 1; }
        r = 0; break;
    case 0x2F: r = g_cur; break;                                                              // GetThreadId
    case 0x30: case 0x31:                                                                     // ReferThreadStatus
    {
        int id = a0 ? (int)a0 : g_cur;
        if (a1)
        {
            static const int st[] = { 0, 0x10, 0x02, 0x01, 0x04, 0x04, 0x08 };
            wr32(a1 + 0, st[T[id].state]); wr32(a1 + 4, T[id].entry); wr32(a1 + 8, T[id].stack); wr32(a1 + 12, T[id].size);
            wr32(a1 + 16, T[id].gp); wr32(a1 + 20, T[id].prio); wr32(a1 + 24, T[id].prio);
        }
        r = T[id].state == T_FREE ? -1 : (int64_t)((const int[]){ 0, 0x10, 0x02, 0x01, 0x04, 0x04, 0x08 })[T[id].state];
        break;
    }
    case 0x32:                                                                                // SleepThread
        if (T[g_cur].wakeups > 0) { T[g_cur].wakeups--; r = g_cur; break; }
        T[g_cur].state = T_SLEEP; c->r[2].d = g_cur; schedule(); return 1;
    case 0x33: case 0x34:                                                                     // WakeupThread / iWakeupThread
        if (a0 < MAX_T && T[a0].state == T_SLEEP) { make_ready(a0); if (n == 0x33) { c->r[2].d = a0; if (T[a0].prio < T[g_cur].prio) schedule(); return 1; } g_resched = 1; }
        else if (a0 < MAX_T) T[a0].wakeups++;
        r = a0; break;
    case 0x35: case 0x36: r = a0 < MAX_T ? T[a0].wakeups : 0; if (a0 < MAX_T) T[a0].wakeups = 0; break;   // CancelWakeupThread
    case 0x37: case 0x38: if (a0 < MAX_T) T[a0].suspended = 1; r = a0; break;               // SuspendThread
    case 0x39: case 0x3A: if (a0 < MAX_T) T[a0].suspended = 0; r = a0; break;               // ResumeThread
    case 0x40:                                                                                // CreateSema
        for (int s = 1; s < MAX_T; s++) if (!S[s].used) { S[s].used = 1; S[s].count = rd32(a0 + 8); S[s].max = rd32(a0 + 4); r = s; break; }
        break;
    case 0x41: if (a0 < MAX_T) S[a0].used = 0; r = a0; break;                                 // DeleteSema
    case 0x42:                                                                                // SignalSema
        if (a0 >= MAX_T) { r = -1; break; }
        sema_wakeup_one(a0); c->r[2].d = a0;
        if (g_resched) { int nx = pick(); if (nx && T[nx].prio < T[g_cur].prio) schedule(); else g_resched = 0; }
        return 1;
    case 0x43: if (a0 < MAX_T) sema_wakeup_one(a0); r = a0; break;                           // iSignalSema
    case 0x44:                                                                                // WaitSema
        if (a0 >= MAX_T) { r = -1; break; }
        if (S[a0].count > 0) { S[a0].count--; r = a0; break; }
        T[g_cur].state = T_WAIT_SEMA; T[g_cur].sema = a0; c->r[2].d = a0;
        schedule(); return 1;
    case 0x45: case 0x46:                                                                     // PollSema / iPollSema
        if (a0 < MAX_T && S[a0].count > 0) { S[a0].count--; r = a0; } else r = -419; break;
    case 0x47: case 0x48:                                                                     // ReferSemaStatus
        if (a0 < MAX_T && a1) { wr32(a1, S[a0].count); wr32(a1 + 4, S[a0].max); wr32(a1 + 8, 0); int w = 0; for (int i = 1; i < MAX_T; i++) w += T[i].state == T_WAIT_SEMA && T[i].sema == (int)a0; wr32(a1 + 12, w); }
        r = a0; break;
    default: return 0;
    }
    c->r[2].d = r;
    return 1;
}

void threads_report(void)
{
    static const char* nm[] = { "livre", "parada", "pronta", "rodando", "esperando semáforo", "dormindo", "suspensa" };
    for (int i = 1; i < MAX_T; i++)
        if (T[i].state != T_FREE)
            LOG("[thr] thread %d: %s (prio %d, entrada %08X%s%d)\n", i, nm[T[i].state], T[i].prio, T[i].entry, T[i].state == T_WAIT_SEMA ? ", semáforo " : "", T[i].state == T_WAIT_SEMA ? T[i].sema : 0);
}

// diagnóstico (gdb): registrador do EE da thread atual
uint32_t dbg_reg(int r) { return T[g_cur].ctx ? T[g_cur].ctx->r[r].uw : 0; }
