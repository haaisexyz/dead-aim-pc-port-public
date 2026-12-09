// vu.c — as duas unidades de vetores do PS2 (VU0 e VU1) em modo micro, e as interfaces VIF0/VIF1.
// O jogo usa microprogramas do VU0 (chamados pelo EE com VCALLMS) para projetar o 3D na tela, e o
// VU1 (chamado pelo VIF1 com MSCAL) para trabalhos de vértices. Cada par de instruções tem uma parte
// "superior" (contas de ponto flutuante) e uma "inferior" (memória, inteiros, desvios); as duas leem
// os registradores antes de qualquer uma escrever, como no hardware. Port nativo do Dead Aim por haaisexyz.
#include "vu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)

void gfx_gif_data(const uint8_t* qw, uint32_t count);

// memórias dos VUs (o EE também as enxerga em 0x11000000..0x1100FFFF — ver host_ptr em ee.h)
uint32_t g_vu1_prog, g_vu1_kick;
uint32_t g_vu1_code_ver = 1;   // muda a cada MPG no VU1 (invalida a escolha do microprograma traduzido)
uint8_t g_vu0_code[4096], g_vu0_mem[4096], g_vu1_code[16384], g_vu1_mem[16384];

static VU vu0 = { .vf[0][3] = 1.0f, .mem = g_vu0_mem, .memmask = 0xFF, .code = g_vu0_code, .codemask = 511, .unit = 0 };
static VU vu1 = { .vf[0][3] = 1.0f, .mem = g_vu1_mem, .memmask = 0x3FF, .code = g_vu1_code, .codemask = 2047, .unit = 1 };
unsigned long g_vu1_mpg, g_vu1_runs, g_vu1_instr, g_vu1_kicks, g_vu1_unknown, g_vu0_runs;
void gfx_gif_path(int path, const uint8_t* qw, uint32_t count);
void (*g_vu_gif_path)(int path, const uint8_t* qw, uint32_t count) = gfx_gif_path;
// ------------------------------------------------------------------ VU0: chamado pelo EE (VCALLMS / VCALLMSR) e pelo VIF0
static Ctx* g_vu0_ctx;
static void vu0_from_ctx(Ctx* c)
{
    memcpy(vu0.vf, c->vf, sizeof vu0.vf); memcpy(vu0.acc, c->vacc, 16);
    for (int k = 0; k < 16; k++) vu0.vi[k] = (int16_t)c->vi[k];
    vu0.q = c->vq; vu0.p = c->vp; vu0.i = c->vi_i; vu0.r = c->vr;
}
static void vu0_to_ctx(Ctx* c)
{
    memcpy(c->vf, vu0.vf, sizeof vu0.vf); memcpy(c->vacc, vu0.acc, 16);
    for (int k = 0; k < 16; k++) c->vi[k] = (uint16_t)vu0.vi[k];
    c->vq = vu0.q; c->vp = vu0.p; c->vi_i = vu0.i; c->vr = vu0.r;
}
// roda um microprograma do VU0: traduzido para C (vu0_nativo.c) quando existe; senão, o interpretador
// (e guarda o programa em RDA_VU0_COLETA para a próxima compilação)
typedef void (*NatFn0)(VU*, int);
extern NatFn0 vu0_nativo(const uint8_t*, int);
extern unsigned long g_vu0_nat_runs, g_vu0_int_runs;
static void vu0_roda(uint32_t pc)
{
    {   // RDA_VU0_DUMP=arquivo:N — grava as N primeiras execuções (estado na entrada) para conferir a tradução
        static int est = -1, n, lim; static FILE* df;
        if (est < 0) { const char* e = getenv("RDA_VU0_DUMP"); char fn[256]; est = 2; if (e && sscanf(e, "%255[^:]:%d", fn, &lim) == 2) { df = fopen(fn, "wb"); est = df ? 1 : 2; } }
        if (est == 1)
        {
            uint32_t hdr[4] = { pc, 0, 0, 0 };
            fwrite(hdr, 1, 16, df); fwrite(g_vu0_code, 1, 4096, df); fwrite(g_vu0_mem, 1, 4096, df); fwrite(vu0.vf, 1, sizeof vu0.vf, df); fwrite(vu0.vi, 1, sizeof vu0.vi, df);
            fwrite(vu0.acc, 1, 16, df); fwrite(&vu0.q, 4, 1, df); fwrite(&vu0.p, 4, 1, df); fwrite(&vu0.i, 4, 1, df); fwrite(&vu0.clip, 4, 1, df);
            if (++n >= lim) { fclose(df); est = 2; }
        }
    }
    static int forca = -1; if (forca < 0) forca = getenv("RDA_VU1_INTERP") != 0;
    NatFn0 fn = forca ? 0 : vu0_nativo(g_vu0_code, (int)pc);
    static int cmp0 = -1; if (cmp0 < 0) cmp0 = getenv("RDA_VU0_COMPARA_EXATO") != NULL;
    if (fn && cmp0)
    {   // RDA_VU0_COMPARA_EXATO=1: every native VU0 run is redone by the interpreter and compared bit for bit
        // (memory, registers, Q/P/I/R, flags, cycle count); the interpreter's result stays
        static VU a0, n0; static uint8_t m0[4096], mn[4096]; static unsigned long nc, nd;
        a0 = vu0; memcpy(m0, g_vu0_mem, 4096);
        fn(&vu0, (int)pc); n0 = vu0; memcpy(mn, g_vu0_mem, 4096);
        vu0 = a0; memcpy(g_vu0_mem, m0, 4096);
        vu_run0(&vu0, (int)pc);
        const char* onde = memcmp(mn, g_vu0_mem, 4096) ? "memória"
            : (memcmp(n0.vf, vu0.vf, sizeof vu0.vf) || memcmp(n0.vi, vu0.vi, sizeof vu0.vi) || memcmp(n0.acc, vu0.acc, sizeof vu0.acc)) ? "registradores"
            : (memcmp(&n0.q, &vu0.q, 4) || memcmp(&n0.p, &vu0.p, 4) || memcmp(&n0.i, &vu0.i, 4) || n0.r != vu0.r) ? "Q/P/I/R"
            : (n0.mac != vu0.mac || n0.status != vu0.status || n0.clip != vu0.clip || n0.mac_i != vu0.mac_i || n0.status_i != vu0.status_i || n0.clip_i != vu0.clip_i) ? "flags"
            : n0.cyc != vu0.cyc ? "ciclos" : NULL;
        nc++;
        if (onde && nd++ < 20) LOG("[vu0-compara] programa %u: diferença em %s\n", pc, onde);
        if (nc % 20000 == 0) LOG("[vu0-compara] %lu execuções comparadas, %lu com diferença\n", nc, nd);
        g_vu0_nat_runs++; return;
    }
    if (fn) { g_vu0_nat_runs++; fn(&vu0, (int)pc); return; }
    g_vu0_int_runs++;
    {
        static int on = -1; static char dir[260]; static uint64_t vistos[4096]; static int nv;
        if (on < 0) { const char* e = getenv("RDA_VU0_COLETA"); on = e != 0; if (e) snprintf(dir, sizeof dir, "%s", e); }
        if (on)
        {
            uint64_t h = 1469598103934665603ull ^ pc; for (int k = 0; k < 4096; k++) h = (h ^ g_vu0_code[k]) * 1099511628211ull;
            int novo = 1; for (int k = 0; k < nv; k++) if (vistos[k] == h) { novo = 0; break; }
            if (novo && nv < 4096) { vistos[nv++] = h; char fn2[400]; snprintf(fn2, sizeof fn2, "%s/vu0_%016llx.bin", dir, (unsigned long long)h); FILE* cf = fopen(fn2, "wb"); if (cf) { uint32_t hp = pc; fwrite(&hp, 4, 1, cf); fwrite(g_vu0_code, 1, 4096, cf); fclose(cf); } }
        }
    }
    vu_run0(&vu0, (int)pc);
}
void vu0_callms(Ctx* c, uint32_t pc)
{
    g_vu0_ctx = c; g_vu0_runs++;
    extern uint64_t g_t_vu0; uint64_t t0 = __builtin_ia32_rdtsc();
    vu0_from_ctx(c);
    vu0_roda(pc);
    vu0_to_ctx(c);
    g_t_vu0 += __builtin_ia32_rdtsc() - t0;
}
void vu0_note_ctx(Ctx* c) { g_vu0_ctx = c; }
// modo macro (COP2 pelo EE): flags imediatos
void vu0_set_mac(uint32_t mac)
{
    uint32_t st = 0; if (mac & 0xF) st |= 1; if (mac & 0xF0) st |= 2;
    vu0.mac = vu0.mac_i = mac;
    vu0.status = vu0.status_i = (vu0.status & 0xFF0) | st | (st << 6);
}
void vu0_set_clip(uint32_t f) { vu0.clip = vu0.clip_i = ((vu0.clip_i << 6) | f) & 0xFFFFFF; }
uint32_t vu0_flags(int which) { return which == 0 ? vu0.status : which == 1 ? vu0.mac : vu0.clip; }

// ------------------------------------------------------------------ VIF0 / VIF1
typedef struct
{
    int unit;
    uint32_t cl, wl, mode, mask, row[4], col[4], base, ofst, tops, itop, itops, top, dbf;
    int pending;          // 0 nada; 1 unpack; 2 mpg; 10 stmask; 11 strow; 12 stcol
    uint32_t cmd, num, addr, left_words, cyc;
    int usn, flg, mskflag;
    uint32_t mpg_addr, mpg_low, last_pc;
    uint32_t direct_left;
} VIF;
static VIF vif0s = { .unit = 0 }, vif1s = { .unit = 1 };
uint32_t vif1_top(int itop) { return itop ? vif1s.itop : vif1s.top; }


// ---- diagnóstico: RDA_VU1_COMPARA=1 roda cada microprograma traduzido também no interpretador (a referência)
// e compara os pacotes que vão ao GS, a memória e os registradores. Mostra a primeira diferença de cada programa.
static uint8_t* g_cmp_buf[2]; static uint32_t g_cmp_n[2], g_cmp_cap[2]; static int g_cmp_lado;
static void (*g_cmp_saida)(int, const uint8_t*, uint32_t);
static void cmp_grava(int path, const uint8_t* qw, uint32_t count)
{
    int l = g_cmp_lado; uint32_t b = count * 16 + 16;
    if (g_cmp_n[l] + b > g_cmp_cap[l]) { g_cmp_cap[l] = (g_cmp_n[l] + b) * 2; g_cmp_buf[l] = realloc(g_cmp_buf[l], g_cmp_cap[l]); }
    uint32_t h[4] = { (uint32_t)path, count, 0, 0 }; memcpy(g_cmp_buf[l] + g_cmp_n[l], h, 16); memcpy(g_cmp_buf[l] + g_cmp_n[l] + 16, qw, count * 16); g_cmp_n[l] += b;
}
typedef struct {
    VuNativeRun fn;
    unsigned checks;
    int mismatch;
} Vu1Validation;

// Owned by the VIF1 execution thread. Distinct programs can share an entry.
static Vu1Validation* vu1_validation(VuNativeRun fn, int pc)
{
    static Vu1Validation slots[2048][16];
    Vu1Validation* row = slots[pc & 2047];
    for (unsigned i = 0; i < sizeof slots[0] / sizeof slots[0][0]; i++)
    {
        if (!row[i].fn) row[i].fn = fn;
        if (row[i].fn == fn) return &row[i];
    }
    return NULL;
}

static int vu1_compara(void (*fn)(VU*, int), int pc)
{
    static VU antes; static uint8_t mem0[16384];
    static unsigned long nprog, ndif; static uint32_t visto_dif[4096];
    antes = vu1; memcpy(mem0, g_vu1_mem, 16384);
    g_cmp_saida = g_vu_gif_path; g_vu_gif_path = cmp_grava;
    g_cmp_n[0] = g_cmp_n[1] = 0;
    g_cmp_lado = 0; fn(&vu1, pc);
    const uint32_t fim_nat[3] = { vu1.mac, vu1.status, vu1.clip };   // flags the next program will see
    // RDA_VU1_COMPARA_EXATO=1: everything bit for bit (packets, VU memory, registers, Q/P, flags and the cycle
    // count, which any change in the stall bookkeeping would move)
    static int exato = -1; if (exato < 0) exato = getenv("RDA_VU1_COMPARA_EXATO") != NULL;
    static VU nat; static uint8_t mem_nat[16384];
    if (exato) { nat = vu1; memcpy(mem_nat, g_vu1_mem, 16384); }
    vu1 = antes; memcpy(g_vu1_mem, mem0, 16384);
    g_cmp_lado = 1; vu_run1(&vu1, pc);
    g_vu_gif_path = g_cmp_saida; nprog++;
    // compara: pacotes (o que importa para a imagem), depois memória e registradores
    const char* onde = 0; uint32_t off = 0;
    if (exato)
    {
        if (g_cmp_n[0] != g_cmp_n[1] || memcmp(g_cmp_buf[0], g_cmp_buf[1], g_cmp_n[0])) onde = "pacotes (exato)";
        else if (memcmp(mem_nat, g_vu1_mem, 16384))
        {
            onde = "memória (exato)";
            for (off = 0; off < 16384 && mem_nat[off] == g_vu1_mem[off]; off++) {}
            off &= ~3u; uint32_t a, b; memcpy(&a, mem_nat + off, 4); memcpy(&b, g_vu1_mem + off, 4);
            LOG("[vu1-compara] memória: endereço %u (qw %u) nativo %08X interpretador %08X, antes %08X\n", off, off / 16, a, b, *(uint32_t*)(mem0 + off));
        }
        else if (memcmp(nat.vf, vu1.vf, sizeof vu1.vf) || memcmp(nat.vi, vu1.vi, sizeof vu1.vi) || memcmp(nat.acc, vu1.acc, sizeof vu1.acc)) onde = "registradores (exato)";
        else if (memcmp(&nat.q, &vu1.q, 4) || memcmp(&nat.p, &vu1.p, 4) || memcmp(&nat.i, &vu1.i, 4) || nat.r != vu1.r) onde = "Q/P/I/R (exato)";
        else if (nat.mac != vu1.mac || nat.status != vu1.status || nat.clip != vu1.clip || nat.mac_i != vu1.mac_i || nat.status_i != vu1.status_i || nat.clip_i != vu1.clip_i) onde = "flags (exato)";
        else if (nat.cyc != vu1.cyc) { onde = "ciclos (exato)"; off = (uint32_t)(nat.cyc - vu1.cyc); }
    }
    if (onde) {}
    else if (g_cmp_n[0] != g_cmp_n[1]) onde = "tamanho dos pacotes";
    else for (uint32_t k = 0; k < g_cmp_n[0]; k += 4)
    {   // diferença de arredondamento no último bit (float) ou de 1 unidade (inteiro) não muda a imagem: ignora
        uint32_t a, b; memcpy(&a, g_cmp_buf[0] + k, 4); memcpy(&b, g_cmp_buf[1] + k, 4);
        if (a == b) continue;
        int32_t di = (int32_t)(a - b); if (di >= -1 && di <= 1) continue;
        float fa, fb; memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
        if (fa == fa && fb == fb && fabsf(fa - fb) <= 1e-5f * (fabsf(fa) + fabsf(fb))) continue;
        onde = "pacote"; off = k; break;
    }
    if (!onde && (fim_nat[0] != vu1.mac || fim_nat[1] != vu1.status || fim_nat[2] != vu1.clip)) onde = "flags no fim";
    if (onde && visto_dif[pc & 4095] < 3)
    {
        visto_dif[pc & 4095]++; ndif++;
        uint32_t a = 0, b = 0;
        if (!strcmp(onde, "pacote")) { memcpy(&a, g_cmp_buf[0] + off, 4); memcpy(&b, g_cmp_buf[1] + off, 4); }
        float fa, fb; memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
        LOG("[vu1-compara] programa %u: diferença em %s (byte %u de %u/%u): nativo %08X (%g) interpretador %08X (%g) -> esse programa passa a usar o interpretador\n", pc, onde, off, g_cmp_n[0], g_cmp_n[1], a, fa, b, fb);
    }
    // segue com o resultado do interpretador (a referência) e entrega os pacotes dele
    for (uint32_t k = 0; k < g_cmp_n[1];) { uint32_t h[4]; memcpy(h, g_cmp_buf[1] + k, 16); g_vu_gif_path((int)h[0], g_cmp_buf[1] + k + 16, h[1]); k += 16 + h[1] * 16; }
    if (nprog % 20000 == 0) LOG("[vu1-compara] %lu execuções comparadas, %lu com diferença\n", nprog, ndif);
    return onde != NULL;
}
static void vif_mscal(VIF* f, uint32_t pc)
{
    { static int lg = -1; if (lg < 0) lg = getenv("RDA_VULOG") != 0; if (lg) { static int k; if (k++ < 60) LOG("[vif%d] MSCAL %u\n", f->unit, pc); } }
    f->itop = f->itops; f->top = f->tops;
    static int semvu1 = -1; if (semvu1 < 0) semvu1 = getenv("RDA_SEM_VU1") != 0;
    if (f->unit == 1)
    {
        extern uint32_t g_vu1_prog; g_vu1_prog = pc; g_vu1_runs++;
        {   // RDA_VU1_DUMP=arquivo:vsync:pc — grava código, dados e registradores do VU1 na entrada do microprograma (diagnóstico)
            static int est = -1, nrec; static char fn[256]; static unsigned long dv; static unsigned dpc; static FILE* df;
            if (est < 0) { const char* e = getenv("RDA_VU1_DUMP"); est = e && sscanf(e, "%255[^:]:%lu:%u", fn, &dv, &dpc) == 3 ? 0 : 2; }
            extern unsigned long g_vsync_count;
            if (est == 0 && g_vsync_count >= dv && pc == dpc) { df = fopen(fn, "wb"); est = df ? 1 : 2; }
            if (est == 1 && pc == dpc)
            {
                uint32_t hdr[4] = { pc, f->top, f->itop, 0 };
                fwrite(hdr, 1, 16, df); fwrite(g_vu1_code, 1, 16384, df); fwrite(g_vu1_mem, 1, 16384, df); fwrite(vu1.vf, 1, sizeof vu1.vf, df); fwrite(vu1.vi, 1, sizeof vu1.vi, df);
                fwrite(vu1.acc, 1, 16, df); fwrite(&vu1.q, 4, 1, df); fwrite(&vu1.p, 4, 1, df); fwrite(&vu1.i, 4, 1, df); fwrite(&vu1.clip, 4, 1, df);
                if (++nrec >= 2500) { fclose(df); est = 2; LOG("[vu1dump] gravado %s (%d execuções, vsync %lu)\n", fn, nrec, g_vsync_count); }
            }
        }
        if (!semvu1)
        {   // microprograma traduzido para C (vu1_nativo.c) quando existe; senão, o interpretador
            extern uint64_t g_t_vu1; uint64_t t0 = __builtin_ia32_rdtsc();
            typedef void (*NatFn)(VU*, int); extern NatFn vu1_nativo(const uint8_t*, int); extern unsigned long g_vu1_nat_runs, g_vu1_int_runs;
            static int forca = -1; if (forca < 0) forca = getenv("RDA_VU1_INTERP") != 0;
            NatFn fn = forca ? 0 : vu1_nativo(g_vu1_code, (int)pc);
            {   // RDA_VU1_COLETA=pasta: guarda cada microprograma diferente (código + entrada) para a tradução nativa
                static int on = -1; static char dir[200]; static uint32_t ver_visto[2048]; static uint64_t vistos[8192]; static int nv;
                if (on < 0) { const char* e = getenv("RDA_VU1_COLETA"); on = e != 0; if (e) snprintf(dir, sizeof dir, "%s", e); }
                if (on && !fn && ver_visto[pc & 2047] != g_vu1_code_ver)
                {
                    ver_visto[pc & 2047] = g_vu1_code_ver;
                    uint64_t h = 1469598103934665603ull ^ pc; for (int k = 0; k < 16384; k++) h = (h ^ g_vu1_code[k]) * 1099511628211ull;
                    int novo = 1; for (int k = 0; k < nv; k++) if (vistos[k] == h) { novo = 0; break; }
                    if (novo && nv < 8192) { vistos[nv++] = h; char fn[300]; snprintf(fn, sizeof fn, "%s/vu1_%016llx.bin", dir, (unsigned long long)h); FILE* cf = fopen(fn, "wb"); if (cf) { uint32_t hp = pc; fwrite(&hp, 4, 1, cf); fwrite(g_vu1_code, 1, 16384, cf); fclose(cf); } }
                }
            }
            // Differential check of native code against the interpreter: opt-in (RDA_VU1_COMPARA=2 checks the first
            // calls of each variant, 1 every call). On by default it ran the interpreter too on each variant's first
            // calls, which all came at once on entering an area: a 2-VSync logic frame there. 600,000 compared runs
            // (walking, aiming, shooting, reloading, inventory) showed no difference.
            static int compara = -1;
            if (compara < 0)
            {
                const char* e = getenv("RDA_VU1_COMPARA");
                compara = e ? atoi(e) : 0;
            }
            Vu1Validation* validation = fn && compara ? vu1_validation(fn, (int)pc) : NULL;
            if (fn && compara && (!validation || validation->mismatch)) fn = NULL;
            if (fn && validation && (compara == 1 || validation->checks < 3))
            {
                validation->checks++;
                validation->mismatch = vu1_compara(fn, (int)pc);
                g_vu1_int_runs++; // comparison publishes the interpreter's output
            }
            else if (fn)
            {
                g_vu1_nat_runs++;
                fn(&vu1, (int)pc);
            }
            else
            {
                g_vu1_int_runs++;
                vu_run1(&vu1, (int)pc);
            }
            g_t_vu1 += __builtin_ia32_rdtsc() - t0;
        }
    }
    else if (g_vu0_ctx) vu0_callms(g_vu0_ctx, pc);
    else vu0_roda(pc);
    f->last_pc = pc;
    f->dbf ^= 1; f->tops = f->dbf ? f->base + f->ofst : f->base;
}

static void vif_code(VIF* f, uint32_t code)
{
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    switch (cmd)
    {
    case 0x00: case 0x10: case 0x11: case 0x13: break;                              // NOP, FLUSHE, FLUSH, FLUSHA
    case 0x01: f->cl = imm & 0xFF; f->wl = (imm >> 8) & 0xFF; break;               // STCYCL
    case 0x02: f->ofst = imm & 0x3FF; break;                                        // OFFSET
    case 0x03: f->base = imm & 0x3FF; break;                                        // BASE
    case 0x04: f->itops = imm & 0x3FF; break;                                       // ITOP
    case 0x05: f->mode = imm & 3; break;                                            // STMOD
    case 0x06: case 0x07: break;                                                    // MSKPATH3, MARK
    case 0x14: case 0x15: vif_mscal(f, imm); break;                                 // MSCAL, MSCALF
    case 0x17: vif_mscal(f, f->last_pc); break;                                     // MSCNT
    case 0x20: f->pending = 10; f->left_words = 1; break;                           // STMASK
    case 0x30: f->pending = 11; f->left_words = 4; break;                           // STROW
    case 0x31: f->pending = 12; f->left_words = 4; break;                           // STCOL
    case 0x4A: { static int lg = -1; if (lg < 0) lg = getenv("RDA_VULOG") != 0; if (lg) { static int k; if (k++ < 60) LOG("[vif%d] MPG endereço %u, %u instruções\n", f->unit, imm, num ? num : 256); } } g_vu1_mpg++; f->pending = 2; f->mpg_addr = imm; f->left_words = (num ? num : 256) * 2; break;   // MPG
    default:
        if (cmd >= 0x60)   // UNPACK
        {
            int vn = (cmd >> 2) & 3, vl = cmd & 3;
            f->cmd = cmd; f->num = num ? num : 256;
            f->usn = (imm >> 14) & 1; f->flg = (imm >> 15) & 1; f->mskflag = (cmd >> 4) & 1;
            f->addr = imm & 0x3FF;
            if (f->flg && f->unit == 1) f->addr += f->tops;
            // quantos elementos vêm nos dados: no modo de preenchimento (CL < WL) só CL de cada WL
            uint32_t cl = f->cl ? f->cl : 1, wl = f->wl ? f->wl : 1, elems = f->num;
            if (cl < wl) elems = (f->num / wl) * cl + (f->num % wl < cl ? f->num % wl : cl);
            uint32_t bits = (32 >> vl) * (vn + 1);
            f->left_words = (elems * bits + 31) / 32;
            f->cyc = 0;
            f->pending = 1;
        }
        else { static int k; if (k++ < 10) LOG("[vif%d] código %02X não tratado\n", f->unit, cmd); }
    }
}

static void unpack_store(VIF* f, VU* u, uint32_t qwaddr, const uint32_t v[4], int count, int cycle, int filling)
{
    uint32_t* dst = (uint32_t*)(u->mem + (qwaddr & u->memmask) * 16);
    for (int k = 0; k < 4; k++)
    {
        uint32_t val = k < count ? v[k] : 0;
        int cy = cycle < 4 ? cycle : 3;
        int m = f->mskflag ? (f->mask >> ((cy * 8) + k * 2)) & 3 : 0;
        if (filling) m = f->mskflag ? m : 1;   // posições de preenchimento: valor da linha (ROW) se sem máscara
        if (!filling && k >= count && count < 4 && !f->mskflag) continue;   // componentes que o formato não traz ficam como estão
        switch (m)
        {
        case 0:
            if (f->mode == 1) val += f->row[k]; else if (f->mode == 2) { f->row[k] += val; val = f->row[k]; }
            dst[k] = val; break;
        case 1: dst[k] = f->row[k]; break;
        case 2: dst[k] = f->col[cy]; break;
        case 3: break;
        }
    }
}

// The common UNPACK (no mask, no ROW addition, no filling write): each element's components go straight to VU
// memory, the others stay as they are, exactly what unpack_store does then. The general loop below spent most
// of the VU1 thread's VIF time on a division (n % wl, n / wl) and the mask lookup per component.
static inline __attribute__((always_inline)) void unpack_rapido(VU* u, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl,
                                                               const uint8_t* b, const int comps, const int bytes, const int usn)
{
    uint8_t* mem = u->mem; const uint32_t mm = u->memmask;
    uint32_t row = addr, cyc = 0;
    for (uint32_t n = 0; n < num; n++)
    {
        uint32_t* dst = (uint32_t*)(mem + ((row + cyc) & mm) * 16);
        if (comps == 1)
        {   // S: the one value in all four
            uint32_t x;
            if (bytes == 4) memcpy(&x, b, 4);
            else if (bytes == 2) { uint16_t h; memcpy(&h, b, 2); x = usn ? h : (uint32_t)(int32_t)(int16_t)h; }
            else x = usn ? b[0] : (uint32_t)(int32_t)(int8_t)b[0];
            dst[0] = dst[1] = dst[2] = dst[3] = x;
        }
        else if (bytes == 4) memcpy(dst, b, 4 * comps);
        else
            for (int k = 0; k < comps; k++)
            {
                uint32_t x;
                if (bytes == 2) { uint16_t h; memcpy(&h, b + 2 * k, 2); x = usn ? h : (uint32_t)(int32_t)(int16_t)h; }
                else x = usn ? b[k] : (uint32_t)(int32_t)(int8_t)b[k];
                dst[k] = x;
            }
        b += bytes * comps;
        if (++cyc == wl) { cyc = 0; row += cl; }
    }
}

static uint32_t do_unpack(VIF* f, const uint32_t* w, uint32_t avail)
{
    VU* u = f->unit ? &vu1 : &vu0;
    int vn = (f->cmd >> 2) & 3, vl = f->cmd & 3;
    int comps = vn + 1;
    uint32_t bits = 32 >> vl;
    const uint8_t* b = (const uint8_t*)w;
    uint32_t total_words = f->left_words;
    if (avail < total_words) return 0;   // o pacote veio partido (raro)
    uint32_t bitpos = 0;
    uint32_t cl = f->cl ? f->cl : 1, wl = f->wl ? f->wl : 1;
    static int geral = -1; if (geral < 0) geral = getenv("RDA_VIF_GERAL") != NULL;   // RDA_VIF_GERAL=1: always the general loop
    // RDA_VIF_CONFERE=1: every fast UNPACK is redone by the general loop and the VU memory compared byte for byte
    static int confere = -1; if (confere < 0) confere = getenv("RDA_VIF_CONFERE") != NULL;
    static uint8_t c_antes[2][16384], c_rapido[2][16384]; static unsigned long c_n[2], c_dif[2];
    const size_t c_tam = (size_t)(u->memmask + 1) * 16; int conferir = 0;
    if (!geral && !f->mskflag && f->mode == 0 && cl >= wl && vl != 3)
    {
        if (confere) memcpy(c_antes[f->unit], u->mem, c_tam);
        const uint32_t addr = f->addr, num = f->num;
        const int usn = f->usn;
#define UNP(c, by) (usn ? unpack_rapido(u, addr, num, cl, wl, b, c, by, 1) : unpack_rapido(u, addr, num, cl, wl, b, c, by, 0))
        switch (vn * 4 + vl)
        {
        case 0: unpack_rapido(u, addr, num, cl, wl, b, 1, 4, 0); break;
        case 1: UNP(1, 2); break;
        case 2: UNP(1, 1); break;
        case 4: unpack_rapido(u, addr, num, cl, wl, b, 2, 4, 0); break;
        case 5: UNP(2, 2); break;
        case 6: UNP(2, 1); break;
        case 8: unpack_rapido(u, addr, num, cl, wl, b, 3, 4, 0); break;
        case 9: UNP(3, 2); break;
        case 10: UNP(3, 1); break;
        case 12: unpack_rapido(u, addr, num, cl, wl, b, 4, 4, 0); break;
        case 13: UNP(4, 2); break;
        case 14: UNP(4, 1); break;
        }
#undef UNP
        if (!confere) { f->pending = 0; return total_words; }
        memcpy(c_rapido[f->unit], u->mem, c_tam); memcpy(u->mem, c_antes[f->unit], c_tam); conferir = 1;
    }
    for (uint32_t n = 0, cyc = 0, linha = 0; n < f->num; n++, cyc = cyc + 1 == wl ? 0 : cyc + 1, linha += !cyc)
    {
        int filling = cl < wl && cyc >= cl;
        uint32_t v[4] = { 0, 0, 0, 0 };
        int cnt = comps;
        if (!filling)
        {
            if (vn == 3 && vl == 3)   // V4-5 (RGBA 5551)
            {
                uint16_t h; memcpy(&h, b + bitpos / 8, 2); bitpos += 16;
                v[0] = (h & 31) << 3; v[1] = ((h >> 5) & 31) << 3; v[2] = ((h >> 10) & 31) << 3; v[3] = (h >> 15) << 7;
                cnt = 4;
            }
            else
            {
                for (int k = 0; k < comps; k++)
                {
                    uint32_t x;
                    if (bits == 32) memcpy(&x, b + bitpos / 8, 4);
                    else if (bits == 16) { uint16_t h; memcpy(&h, b + bitpos / 8, 2); x = f->usn ? h : (uint32_t)(int32_t)(int16_t)h; }
                    else { uint8_t c8 = b[bitpos / 8]; x = f->usn ? c8 : (uint32_t)(int32_t)(int8_t)c8; }
                    bitpos += bits;
                    v[k] = x;
                }
                if (vn == 0) { v[1] = v[2] = v[3] = v[0]; cnt = 4; }   // S: replica
            }
        }
        uint32_t qa = cl >= wl ? f->addr + linha * cl + cyc : f->addr + n;
        unpack_store(f, u, qa, v, cnt, (int)cyc, filling);
    }
    if (conferir)
    {
        c_n[f->unit]++;
        if (memcmp(c_rapido[f->unit], u->mem, c_tam) && c_dif[f->unit]++ < 10)
            LOG("[vif%d] UNPACK rápido diferente do geral: cmd %02X num %u cl %u wl %u usn %u endereço %u\n", f->unit, f->cmd, f->num, cl, wl, f->usn, f->addr);
        if (c_n[f->unit] % 200000 == 0) LOG("[vif%d] UNPACK conferidos %lu, diferentes %lu\n", f->unit, c_n[f->unit], c_dif[f->unit]);
    }
    f->pending = 0;
    return total_words;
}

extern unsigned long g_vif_mscal, g_vif_unpack_qw, g_vif_direct_qw, g_vif_codes;
static void vif_data(VIF* f, const uint8_t* qw, uint32_t count)
{
    const uint32_t* w = (const uint32_t*)qw;
    uint32_t n = count * 4;
    VU* u = f->unit ? &vu1 : &vu0;
    for (uint32_t i = 0; i < n;)
    {
        if (f->direct_left)
        {
            uint32_t take = (n - i) / 4; if (take > f->direct_left) take = f->direct_left;
            if (!take) break;
            g_vu_gif_path(2, (const uint8_t*)(w + i), take); g_vif_direct_qw += take;
            f->direct_left -= take; i += take * 4; continue;
        }
        if (f->pending)
        {
            uint32_t avail = n - i;
            switch (f->pending)
            {
            case 1: { uint32_t used = do_unpack(f, w + i, avail); if (!used) { static int k; if (k++ < 5) LOG("[vif%d] UNPACK partido entre pacotes (ignorado)\n", f->unit); f->pending = 0; i = n; break; } g_vif_unpack_qw += f->num; i += used; break; }
            case 2:
            {
                int changed = 0;
                while (f->left_words && i < n)
                {
                    if (!(f->left_words & 1))
                        f->mpg_low = w[i++];
                    else
                    {
                        const uint32_t pair[2] = { f->mpg_low, w[i++] };
                        uint8_t* slot = u->code + (size_t)(f->mpg_addr & u->codemask) * 8;
                        if (memcmp(slot, pair, sizeof pair))
                        {
                            memcpy(slot, pair, sizeof pair);
                            changed = 1;
                        }
                        f->mpg_addr++;
                    }
                    f->left_words--;
                }
                if (changed && f->unit == 1) g_vu1_code_ver++;
                if (!f->left_words) f->pending = 0;
                break;
            }
            case 10: f->mask = w[i++]; f->pending = 0; break;
            case 11: case 12: { uint32_t* dst = f->pending == 11 ? f->row : f->col; while (f->left_words && i < n) { dst[4 - f->left_words] = w[i++]; f->left_words--; } if (!f->left_words) f->pending = 0; break; }
            }
            continue;
        }
        uint32_t code = w[i++];
        uint32_t cmd = (code >> 24) & 0x7F;
        g_vif_codes++;
        if (f->unit == 1 && (cmd == 0x50 || cmd == 0x51)) { while (i % 4) i++; f->direct_left = (code & 0xFFFF) ? (code & 0xFFFF) : 65536; continue; }
        if (cmd == 0x14 || cmd == 0x15 || cmd == 0x17) g_vif_mscal++;
        vif_code(f, code);
    }
}
void gfx_vif1_data(const uint8_t* qw, uint32_t count) { vif_data(&vif1s, qw, count); }
void gfx_vif0_data(const uint8_t* qw, uint32_t count) { vif_data(&vif0s, qw, count); }

void vu1_report(void)
{
    { extern unsigned long g_vu1_nat_runs, g_vu1_int_runs; LOG("[vu] VU0: microprogramas %lu | VU1: MPG %lu, microprogramas %lu (nativos %lu, interpretados %lu), XGKICKs %lu | instruções %lu, desconhecidas %lu\n", g_vu0_runs, g_vu1_mpg, g_vu1_runs, g_vu1_nat_runs, g_vu1_int_runs, g_vu1_kicks, g_vu1_instr, g_vu1_unknown); }
}
