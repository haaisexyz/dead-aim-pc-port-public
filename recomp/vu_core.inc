// vu_core.inc — interpretador de um VU (incluído por vu_core0.c e vu_core1.c). Port nativo do Dead Aim por haaisexyz.
#include "vu.h"
#ifndef VU_FN_PEQ
#define VU_FN_PEQ static   // funções pequenas (flags, guardar resultado): inline na tradução nativa
#endif
#ifndef VU_FN
#define VU_FN static   // na tradução nativa (vu1_nativo.c) vira always_inline: cada instrução é compilada com o código já decodificado
#endif
#define LOG(...) fprintf(stderr, __VA_ARGS__)
static VU* V;

static inline float clampf(float x) { if (isnan(x) || isinf(x)) return signbit(x) ? -3.4028235e38f : 3.4028235e38f; return x; }
// MIN/MAX: the C library's fminf/fmaxf were called out of line for every lane. These give bit for bit the same
// results as MinGW's (checked on 20 million random pairs plus zeros, infinities and NaNs): a NaN operand yields
// the other one, and of two equal zeros min takes the negative and max the positive.
static inline float vu_minf(float a, float b) { if (__builtin_isnan(a)) return b; if (__builtin_isnan(b)) return a; if (a < b) return a; if (b < a) return b; return __builtin_signbit(a) ? a : b; }
static inline float vu_maxf(float a, float b) { if (__builtin_isnan(a)) return b; if (__builtin_isnan(b)) return a; if (a > b) return a; if (b > a) return b; return __builtin_signbit(a) ? b : a; }

// ------------------------------------------------------------------ tempo do pipeline
// as leituras de cada par de instruções são decodificadas uma vez e guardadas (cache por endereço)
typedef struct { uint8_t r[4], m[4]; uint8_t n, accm; } Leituras;
static Leituras* g_rec;   // != 0: gravando as leituras em vez de esperar
static inline void espera_vf(int r, int mask) { if (!r || !mask) return; if (g_rec) { if (g_rec->n < 4) { g_rec->r[g_rec->n] = (uint8_t)r; g_rec->m[g_rec->n] = (uint8_t)mask; g_rec->n++; } return; } for (int k = 0; k < 4; k++) if ((mask & (8 >> k)) && V->rdy[r][k] > V->cyc) V->cyc = V->rdy[r][k]; }
// o ACC NÃO causa parada: o hardware encaminha o acumulador direto para a próxima MADDA/MADD (a sequência
// MULA/MADDA/MADDA/MADD de uma matriz roda sem esperar). Esperar aqui atrasava o programa e fazia os flags
// lidos por FMAND/FCAND serem os de outra instrução — era o que deixava triângulos atrás da câmera passarem
// (lascas e polígonos cinza gigantes na frente da tela).
static inline void espera_acc(int mask) { (void)mask; }
static inline void pronto_vf(int r, int mask, int lat) { if (!r) return; for (int k = 0; k < 4; k++) if (mask & (8 >> k)) V->rdy[r][k] = V->cyc + lat; }
VU_FN_PEQ void amadurece_lento(void);
static inline void amadurece(void) { if (V->cyc >= V->prox) amadurece_lento(); }
static void amadurece_lento(void)
{   // Q e P que já saíram do divisor/EFU até o ciclo atual
    if (V->q_on && V->q_rdy <= V->cyc) { V->q = V->q_pend; V->q_on = 0; }
    if (V->p_on && V->p_rdy <= V->cyc) { V->p = V->p_pend; V->p_on = 0; }
    uint64_t px = ~0ull;
    if (V->q_on && V->q_rdy < px) px = V->q_rdy;
    if (V->p_on && V->p_rdy < px) px = V->p_rdy;
    V->prox = px;
}
// flags (MAC, status, clip) visíveis no ciclo atual. São aplicadas só quando alguém vai ler ou escrever
// flags (FMAND, FCAND, FSSET...) — o resultado é o mesmo de aplicar a cada ciclo, mas sem custo por instrução.
static inline void flags_sync(void)
{
    while (V->flh != V->flt && V->fl[V->flh & 31].pronto <= V->cyc)
    {
        const unsigned i = V->flh++ & 31;
        if (V->fl[i].tipo == 1) { V->mac = V->fl[i].mac; V->status = (V->status & 0x30) | (V->fl[i].status & 0xFCF); }
        else V->clip = V->fl[i].clip;
    }
}
static void esvazia(void) { V->cyc += 64; V->prox = 0; amadurece(); flags_sync(); }
VU_FN_PEQ void flag_push(int tipo)
{
    if (V->flt - V->flh >= 32) flags_sync();   // fila cheia de flags já maduras: aplica
    const unsigned i = V->flt++ & 31;
    V->fl[i].pronto = V->cyc + 4; V->fl[i].tipo = tipo;
    V->fl[i].mac = V->mac_i; V->fl[i].status = V->status_i; V->fl[i].clip = V->clip_i;
}
static void fdiv_inicia(float v, int ciclos) { if (V->q_on) { if (V->q_rdy > V->cyc) V->cyc = V->q_rdy; V->prox = 0; amadurece(); } V->q_pend = v; V->q_rdy = V->cyc + ciclos; V->q_on = 1; if (V->q_rdy < V->prox) V->prox = V->q_rdy; }
// translated code keeps the cycle counter in a local: hand it over and take back the stalled one
static inline uint64_t fdiv_n(uint64_t cyc, float v, int ciclos) { V->cyc = cyc; fdiv_inicia(v, ciclos); return V->cyc; }
static void efu_inicia(float v, int ciclos) { if (V->p_on) { if (V->p_rdy - 1 > V->cyc) V->cyc = V->p_rdy - 1; V->p = V->p_pend; V->p_on = 0; } V->p_pend = v; V->p_rdy = V->cyc + ciclos; V->p_on = 1; if (V->p_rdy < V->prox) V->prox = V->p_rdy; }

// histórico das escritas em VI (desvio condicional logo após a escrita lê o valor antigo, como no hardware)
// desvio condicional logo depois de uma conta inteira (IADD/IADDI/ISUB/IAND/IOR/MTIR, LQI/LQD/SQI/SQD)
// enxerga o valor ANTIGO do registrador VI, se não houve espera entre os dois (como no hardware e no
// interpretador do PCSX2). ILW, flags (FCAND...), BAL/JALR e XTOP não entram nessa regra.
static int bk_reg; static int32_t bk_antigo; static uint64_t bk_ate;

static void warn(const char* what, uint32_t w)
{
    static uint32_t seen[128]; static int n;
    for (int k = 0; k < n; k++) if (seen[k] == w) return;
    if (n < 128) seen[n++] = w;
    g_vu1_unknown++;
    LOG("[vu%d] %s não implementada: %08X\n", V->unit, what, w);
}

// ------------------------------------------------------------------ escrita adiada da instrução superior
static struct { int on; int fd; int dest; float v[4]; int acc; int raw; uint32_t mac; int setflags; } P;

VU_FN_PEQ void set_flags_val(const float r[4], int dest, uint32_t* macout)
{
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++)
        if (dest & (8 >> k))
        {
            int bit = 3 - k;
            if (r[k] == 0.0f) mac |= 1u << bit;
            if (signbit(r[k])) mac |= 1u << (bit + 4);
        }
    *macout = mac;
}
VU_FN_PEQ void up_store(int fd, int dest, const float r[4], int flags)
{
    P.on = 1; P.fd = fd; P.dest = dest; P.acc = 0; P.raw = !flags; P.setflags = flags;
    for (int k = 0; k < 4; k++) P.v[k] = flags ? clampf(r[k]) : r[k];
    if (flags) set_flags_val(r, dest, &P.mac);
}
VU_FN_PEQ void up_store_acc(int dest, const float r[4])
{
    P.on = 1; P.fd = 0; P.dest = dest; P.acc = 1; P.raw = 0; P.setflags = 1;
    for (int k = 0; k < 4; k++) P.v[k] = clampf(r[k]);
    set_flags_val(r, dest, &P.mac);
}
VU_FN_PEQ void up_commit(void)
{
    if (!P.on) return;
    P.on = 0;
    for (int k = 0; k < 4; k++)
        if (P.dest & (8 >> k)) { if (P.acc) { V->acc[k] = P.v[k]; V->acc_rdy[k] = V->cyc + 4; } else if (P.fd) { V->vf[P.fd][k] = P.v[k]; V->rdy[P.fd][k] = V->cyc + 4; } }
    if (P.setflags)
    {
        V->mac_i = P.mac;
        uint32_t st = 0; if (P.mac & 0xF) st |= 1; if (P.mac & 0xF0) st |= 2;
        V->status_i = (V->status_i & 0xFC0) | (V->status_i & 0x30) | st | (st << 6);
        flag_push(1);
    }
}

// ------------------------------------------------------------------ instruções superiores (FMAC)
VU_FN void upper(uint32_t w)
{
    int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31, bc = w & 3, op = w & 0x3F;
    float* S = V->vf[fs]; float* T = V->vf[ft];
    float r[4], b;
    if (op < 0x3C)
    {
        switch (op)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = S[k] + b; up_store(fd, dest, r, 1); return;
        case 0x04: case 0x05: case 0x06: case 0x07: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = S[k] - b; up_store(fd, dest, r, 1); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * b; up_store(fd, dest, r, 1); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * b; up_store(fd, dest, r, 1); return;
        case 0x10: case 0x11: case 0x12: case 0x13: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = vu_maxf(S[k], b); up_store(fd, dest, r, 0); return;
        case 0x14: case 0x15: case 0x16: case 0x17: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = vu_minf(S[k], b); up_store(fd, dest, r, 0); return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = S[k] * b; up_store(fd, dest, r, 1); return;
        case 0x1C: for (int k = 0; k < 4; k++) r[k] = S[k] * V->q; up_store(fd, dest, r, 1); return;
        case 0x1D: for (int k = 0; k < 4; k++) r[k] = vu_maxf(S[k], V->i); up_store(fd, dest, r, 0); return;
        case 0x1E: for (int k = 0; k < 4; k++) r[k] = S[k] * V->i; up_store(fd, dest, r, 1); return;
        case 0x1F: for (int k = 0; k < 4; k++) r[k] = vu_minf(S[k], V->i); up_store(fd, dest, r, 0); return;
        case 0x20: for (int k = 0; k < 4; k++) r[k] = S[k] + V->q; up_store(fd, dest, r, 1); return;
        case 0x21: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * V->q; up_store(fd, dest, r, 1); return;
        case 0x22: for (int k = 0; k < 4; k++) r[k] = S[k] + V->i; up_store(fd, dest, r, 1); return;
        case 0x23: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * V->i; up_store(fd, dest, r, 1); return;
        case 0x24: for (int k = 0; k < 4; k++) r[k] = S[k] - V->q; up_store(fd, dest, r, 1); return;
        case 0x25: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * V->q; up_store(fd, dest, r, 1); return;
        case 0x26: for (int k = 0; k < 4; k++) r[k] = S[k] - V->i; up_store(fd, dest, r, 1); return;
        case 0x27: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * V->i; up_store(fd, dest, r, 1); return;
        case 0x28: for (int k = 0; k < 4; k++) r[k] = S[k] + T[k]; up_store(fd, dest, r, 1); return;
        case 0x29: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * T[k]; up_store(fd, dest, r, 1); return;
        case 0x2A: for (int k = 0; k < 4; k++) r[k] = S[k] * T[k]; up_store(fd, dest, r, 1); return;
        case 0x2B: for (int k = 0; k < 4; k++) r[k] = vu_maxf(S[k], T[k]); up_store(fd, dest, r, 0); return;
        case 0x2C: for (int k = 0; k < 4; k++) r[k] = S[k] - T[k]; up_store(fd, dest, r, 1); return;
        case 0x2D: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * T[k]; up_store(fd, dest, r, 1); return;
        case 0x2E: r[0] = V->acc[0] - S[1] * T[2]; r[1] = V->acc[1] - S[2] * T[0]; r[2] = V->acc[2] - S[0] * T[1]; r[3] = 0; up_store(fd, 0xE, r, 1); return;   // OPMSUB
        case 0x2F: for (int k = 0; k < 4; k++) r[k] = vu_minf(S[k], T[k]); up_store(fd, dest, r, 0); return;
        }
        warn("superior", w); return;
    }
    int op2 = ((w >> 4) & 0x7C) | bc;
    switch (op2)
    {
    case 0x00: case 0x01: case 0x02: case 0x03: for (int k = 0; k < 4; k++) r[k] = S[k] + T[bc]; up_store_acc(dest, r); return;
    case 0x04: case 0x05: case 0x06: case 0x07: for (int k = 0; k < 4; k++) r[k] = S[k] - T[bc]; up_store_acc(dest, r); return;
    case 0x08: case 0x09: case 0x0A: case 0x0B: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * T[bc]; up_store_acc(dest, r); return;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * T[bc]; up_store_acc(dest, r); return;
    case 0x10: case 0x11: case 0x12: case 0x13:   // ITOF0/4/12/15
    {
        static const float sc[4] = { 1.f, 1.f / 16, 1.f / 4096, 1.f / 32768 };
        int32_t v[4]; memcpy(v, S, 16);
        for (int k = 0; k < 4; k++) r[k] = v[k] * sc[op2 & 3];
        up_store(ft, dest, r, 0); return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17:   // FTOI0/4/12/15
    {
        static const float sc[4] = { 1.f, 16.f, 4096.f, 32768.f };
        for (int k = 0; k < 4; k++) { int32_t v = f2i(S[k] * sc[op2 & 3]); memcpy(&r[k], &v, 4); }
        up_store(ft, dest, r, 0); return;
    }
    case 0x18: case 0x19: case 0x1A: case 0x1B: for (int k = 0; k < 4; k++) r[k] = S[k] * T[bc]; up_store_acc(dest, r); return;
    case 0x1C: for (int k = 0; k < 4; k++) r[k] = S[k] * V->q; up_store_acc(dest, r); return;
    case 0x1D: for (int k = 0; k < 4; k++) r[k] = fabsf(S[k]); up_store(ft, dest, r, 0); return;   // ABS
    case 0x1E: for (int k = 0; k < 4; k++) r[k] = S[k] * V->i; up_store_acc(dest, r); return;
    case 0x1F:   // CLIPw: compara x,y,z com |w|
    {
        float wv = fabsf(T[3]);
        uint32_t f = 0;
        if (S[0] > wv) f |= 1; if (S[0] < -wv) f |= 2;
        if (S[1] > wv) f |= 4; if (S[1] < -wv) f |= 8;
        if (S[2] > wv) f |= 16; if (S[2] < -wv) f |= 32;
        V->clip_i = ((V->clip_i << 6) | f) & 0xFFFFFF;
        flag_push(2);
        return;
    }
    case 0x20: for (int k = 0; k < 4; k++) r[k] = S[k] + V->q; up_store_acc(dest, r); return;
    case 0x21: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * V->q; up_store_acc(dest, r); return;
    case 0x22: for (int k = 0; k < 4; k++) r[k] = S[k] + V->i; up_store_acc(dest, r); return;
    case 0x23: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * V->i; up_store_acc(dest, r); return;
    case 0x24: for (int k = 0; k < 4; k++) r[k] = S[k] - V->q; up_store_acc(dest, r); return;
    case 0x25: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * V->q; up_store_acc(dest, r); return;
    case 0x26: for (int k = 0; k < 4; k++) r[k] = S[k] - V->i; up_store_acc(dest, r); return;
    case 0x27: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * V->i; up_store_acc(dest, r); return;
    case 0x28: for (int k = 0; k < 4; k++) r[k] = S[k] + T[k]; up_store_acc(dest, r); return;
    case 0x29: for (int k = 0; k < 4; k++) r[k] = V->acc[k] + S[k] * T[k]; up_store_acc(dest, r); return;
    case 0x2A: for (int k = 0; k < 4; k++) r[k] = S[k] * T[k]; up_store_acc(dest, r); return;
    case 0x2C: for (int k = 0; k < 4; k++) r[k] = S[k] - T[k]; up_store_acc(dest, r); return;
    case 0x2D: for (int k = 0; k < 4; k++) r[k] = V->acc[k] - S[k] * T[k]; up_store_acc(dest, r); return;
    case 0x2E: r[0] = S[1] * T[2]; r[1] = S[2] * T[0]; r[2] = S[0] * T[1]; r[3] = 0; up_store_acc(0xE, r); return;   // OPMULA
    case 0x2F: case 0x30: return;   // NOP
    }
    warn("superior especial", w);
}

// ------------------------------------------------------------------ instruções inferiores
static inline uint32_t memaddr(int32_t qw) { return ((uint32_t)qw & V->memmask) * 16; }
static inline void vi_set(int r, int32_t v) { if (r) V->vi[r] = (int16_t)v; }
static inline void vi_set_bk(int r, int32_t v)
{
    if (!r) return;
    if (!(bk_reg == r && V->cyc < bk_ate)) { bk_reg = r; bk_antigo = V->vi[r]; }   // escritas seguidas: guarda o valor de antes da sequência
    bk_ate = V->cyc + 2;
    V->vi[r] = (int16_t)v;
}
static inline void vi1_flags(int32_t v) { V->vi[1] = v; }
// valor de VI visto por um desvio condicional
static int32_t vi_br(int r)
{
    if (!r) return 0;
    if (r == bk_reg && V->cyc < bk_ate) return bk_antigo;
    return V->vi[r];
}
static inline void vf_marca(int ft, int dest) { pronto_vf(ft, dest, 4); }
static inline void vf_load(int ft, int dest, const uint8_t* p) { float v[4]; memcpy(v, p, 16); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) V->vf[ft][k] = v[k]; pronto_vf(ft, dest, 4); }
static inline void vf_store(int fs, int dest, uint8_t* p, const float* src) { for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + k * 4, &src[k], 4); (void)fs; }

// devolve: -1 continua; >=0 novo PC (desvio, com um par de atraso)
VU_FN int lower(uint32_t w, int pc)
{
    int op = w >> 25;
    int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31;
    int it = ft & 15, is = fs & 15, id = fd & 15;
    int32_t imm11 = (w & 0x400) ? (int32_t)(w | 0xFFFFF800u) : (int32_t)(w & 0x7FF);
    int32_t imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF);
    uint8_t* m = V->mem;
    if ((w >> 25) >= 0x10 && (w >> 25) <= 0x1C) flags_sync();
    switch (op)
    {
    case 0x00: vf_load(ft, dest, m + memaddr(V->vi[is] + imm11)); return -1;                               // LQ
    case 0x01: { float src[4]; memcpy(src, V->vf[fs], 16); vf_store(fs, dest, m + memaddr(V->vi[it] + imm11), src); return -1; }   // SQ
    case 0x04: { uint32_t a = memaddr(V->vi[is] + imm11); int k = (dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3; int32_t v; memcpy(&v, m + a + k * 4, 4); vi_set(it, v & 0xFFFF); return -1; }   // ILW
    case 0x05: { uint32_t a = memaddr(V->vi[is] + imm11); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { uint32_t v = (uint16_t)V->vi[it]; memcpy(m + a + k * 4, &v, 4); } return -1; }   // ISW
    case 0x08: vi_set_bk(it, V->vi[is] + imm15); return -1;   // IADDIU
    case 0x09: vi_set_bk(it, V->vi[is] - imm15); return -1;   // ISUBIU
    case 0x10: vi1_flags((V->clip & 0xFFFFFF) == (w & 0xFFFFFF)); return -1;   // FCEQ
    case 0x11: V->clip = V->clip_i = w & 0xFFFFFF; return -1;                  // FCSET
    case 0x12: vi1_flags((V->clip & w & 0xFFFFFF) != 0); return -1;            // FCAND
    case 0x13: vi1_flags(((V->clip | w) & 0xFFFFFF) == 0xFFFFFF); return -1;   // FCOR
    case 0x14: vi_set(it, (V->status & 0xFFF) == (((w >> 10) & 0x800) | (w & 0x7FF))); return -1;   // FSEQ
    case 0x15: V->status = (V->status & 0x3F) | ((((w >> 10) & 0x800) | (w & 0x7FF)) & 0xFC0); V->status_i = (V->status_i & 0x3F) | (V->status & 0xFC0); return -1;   // FSSET
    case 0x16: vi_set(it, V->status & (((w >> 10) & 0x800) | (w & 0x7FF))); return -1;   // FSAND
    case 0x17: vi_set(it, V->status | (((w >> 10) & 0x800) | (w & 0x7FF))); return -1;   // FSOR
    case 0x18: vi_set(it, (V->mac & 0xFFFF) == (uint32_t)(V->vi[is] & 0xFFFF)); return -1;   // FMEQ
    case 0x1A: vi_set(it, V->mac & V->vi[is]); return -1;    // FMAND
    case 0x1B: vi_set(it, V->mac | V->vi[is]); return -1;    // FMOR
    case 0x1C: vi_set(it, V->clip & 0xFFF); return -1;       // FCGET
    case 0x20: return pc + 1 + imm11;                        // B
    case 0x21: vi_set(it, pc + 2); return pc + 1 + imm11;    // BAL
    case 0x24: return V->vi[is] & V->codemask;   // JR (VI guarda o índice do par de instruções)
    case 0x25: { int t = V->vi[is] & V->codemask; vi_set(it, pc + 2); return t; }   // JALR
    case 0x28: return vi_br(is) == vi_br(it) ? pc + 1 + imm11 : -1;   // IBEQ
    case 0x29: return vi_br(is) != vi_br(it) ? pc + 1 + imm11 : -1;   // IBNE
    case 0x2C: return (int16_t)vi_br(is) < 0 ? pc + 1 + imm11 : -1;   // IBLTZ
    case 0x2D: return (int16_t)vi_br(is) > 0 ? pc + 1 + imm11 : -1;   // IBGTZ
    case 0x2E: return (int16_t)vi_br(is) <= 0 ? pc + 1 + imm11 : -1;  // IBLEZ
    case 0x2F: return (int16_t)vi_br(is) >= 0 ? pc + 1 + imm11 : -1;  // IBGEZ
    case 0x40: break;
    default: warn("inferior", w); return -1;
    }
    int f = w & 0x3F;
    switch (f)
    {
    case 0x30: vi_set_bk(id, V->vi[is] + V->vi[it]); return -1;   // IADD
    case 0x31: vi_set_bk(id, V->vi[is] - V->vi[it]); return -1;   // ISUB
    case 0x32: { int32_t im = (fd & 0x10) ? (int32_t)(fd | ~0x1F) : fd; vi_set_bk(it, V->vi[is] + im); return -1; }   // IADDI
    case 0x34: vi_set_bk(id, V->vi[is] & V->vi[it]); return -1;   // IAND
    case 0x35: vi_set_bk(id, V->vi[is] | V->vi[it]); return -1;   // IOR
    }
    if (f < 0x3C) { warn("inferior 0x40", w); return -1; }
    int op2 = ((w >> 4) & 0x7C) | (w & 3);
    float* S = V->vf[fs];
    int fsf = (w >> 21) & 3, ftf = (w >> 23) & 3;
    switch (op2)
    {
    case 0x30: for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) V->vf[ft][k] = S[k]; pronto_vf(ft, dest, 4); return -1;   // MOVE
    case 0x31: { float t[4] = { S[1], S[2], S[3], S[0] }; for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) V->vf[ft][k] = t[k]; pronto_vf(ft, dest, 4); return -1; }   // MR32
    case 0x34: { vf_load(ft, dest, m + memaddr(V->vi[is])); vi_set_bk(is, V->vi[is] + 1); return -1; }   // LQI
    case 0x35: { float src[4]; memcpy(src, S, 16); vf_store(fs, dest, m + memaddr(V->vi[it]), src); vi_set_bk(it, V->vi[it] + 1); return -1; }   // SQI
    case 0x36: { vi_set_bk(is, V->vi[is] - 1); vf_load(ft, dest, m + memaddr(V->vi[is])); return -1; }   // LQD
    case 0x37: { vi_set_bk(it, V->vi[it] - 1); float src[4]; memcpy(src, S, 16); vf_store(fs, dest, m + memaddr(V->vi[it]), src); return -1; }   // SQD
    case 0x38: { float a = S[fsf], b = V->vf[ft][ftf]; fdiv_inicia(b == 0 ? ((signbit(a) ^ signbit(b)) ? -3.4028235e38f : 3.4028235e38f) : clampf(a / b), 7); return -1; }   // DIV
    case 0x39: fdiv_inicia(sqrtf(fabsf(V->vf[ft][ftf])), 7); return -1;   // SQRT
    case 0x3A: { float b = sqrtf(fabsf(V->vf[ft][ftf])); fdiv_inicia(b == 0 ? 3.4028235e38f : clampf(S[fsf] / b), 13); return -1; }   // RSQRT
    case 0x3B: if (V->q_on) { if (V->q_rdy > V->cyc) V->cyc = V->q_rdy; V->prox = 0; amadurece(); } return -1;   // WAITQ
    case 0x3C: { int32_t v; memcpy(&v, &S[fsf], 4); vi_set_bk(it, v & 0xFFFF); return -1; }   // MTIR
    case 0x3D: { int32_t v = (int16_t)V->vi[is]; for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) memcpy(&V->vf[ft][k], &v, 4); pronto_vf(ft, dest, 4); return -1; }   // MFIR
    case 0x3E: { uint32_t a = memaddr(V->vi[is]); int k = (dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3; int32_t v; memcpy(&v, m + a + k * 4, 4); vi_set(it, v & 0xFFFF); return -1; }   // ILWR
    case 0x3F: { uint32_t a = memaddr(V->vi[is]); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { uint32_t v = (uint16_t)V->vi[it]; memcpy(m + a + k * 4, &v, 4); } return -1; }   // ISWR
    case 0x40: case 0x41:   // RNEXT / RGET
    {
        if (op2 == 0x40) { uint32_t x = V->r; int bit = ((x >> 4) ^ (x >> 22)) & 1; V->r = ((x << 1) | bit) & 0x7FFFFF; }
        uint32_t v = 0x3F800000 | V->r; float fv; memcpy(&fv, &v, 4);
        for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) V->vf[ft][k] = fv;
        pronto_vf(ft, dest, 4);
        return -1;
    }
    case 0x42: { uint32_t v; memcpy(&v, &S[fsf], 4); V->r = v & 0x7FFFFF; return -1; }   // RINIT
    case 0x43: { uint32_t v; memcpy(&v, &S[fsf], 4); V->r ^= v & 0x7FFFFF; return -1; }  // RXOR
    case 0x64: for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) V->vf[ft][k] = V->p; pronto_vf(ft, dest, 4); return -1;   // MFP
    case 0x68: case 0x69: { extern uint32_t vif1_top(int itop); vi_set(it, vif1_top(op2 == 0x69)); return -1; }   // XTOP / XITOP
    case 0x6C:   // XGKICK: manda o pacote GIF da memória do VU1 para o GS
    {
        if (V->unit != 1) return -1;
        uint32_t a = memaddr(V->vi[is]);
        g_vu1_kicks++; { extern uint32_t g_vu1_kick; g_vu1_kick = a; }
        int primeiro = 1;
        for (int guard = 0; guard < 1024 && a < 16384; guard++)
        {
            uint64_t lo; memcpy(&lo, m + a, 8);
            uint32_t nloop = lo & 0x7FFF, eop = (lo >> 15) & 1, flg = (lo >> 58) & 3, nreg = (lo >> 60) & 15; if (!nreg) nreg = 16;
            uint32_t qw = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
            uint32_t total = 1 + qw;
            if (a + total * 16 > 16384) total = (16384 - a) / 16;
            g_vu_gif_path(primeiro ? 0x11 : 1, m + a, total); primeiro = 0;
            a += total * 16;
            if (eop) break;
        }
        return -1;
    }
    case 0x70: { float x = S[0], y = S[1], z = S[2]; efu_inicia(x * x + y * y + z * z, 11); return -1; }   // ESADD
    case 0x71: { float x = S[0], y = S[1], z = S[2]; float s = x * x + y * y + z * z; efu_inicia(s ? 1.f / s : 3.4e38f, 18); return -1; }   // ERSADD
    case 0x72: { float x = S[0], y = S[1], z = S[2]; efu_inicia(sqrtf(x * x + y * y + z * z), 18); return -1; }   // ELENG
    case 0x73: { float x = S[0], y = S[1], z = S[2]; float s = sqrtf(x * x + y * y + z * z); efu_inicia(s ? 1.f / s : 3.4e38f, 24); return -1; }   // ERLENG
    case 0x74: efu_inicia(atan2f(S[1], S[0]), 54); return -1;   // EATANxy
    case 0x75: efu_inicia(atan2f(S[2], S[0]), 54); return -1;   // EATANxz
    case 0x76: efu_inicia(S[0] + S[1] + S[2] + S[3], 12); return -1;   // ESUM
    case 0x78: efu_inicia(sqrtf(fabsf(S[fsf])), 12); return -1;        // ESQRT
    case 0x79: { float s = sqrtf(fabsf(S[fsf])); efu_inicia(s ? 1.f / s : 3.4e38f, 18); return -1; }   // ERSQRT
    case 0x7A: efu_inicia(S[fsf] ? 1.f / S[fsf] : 3.4e38f, 12); return -1;   // ERCPR
    case 0x7B: if (V->p_on) { if (V->p_rdy > V->cyc) V->cyc = V->p_rdy; V->prox = 0; amadurece(); } return -1;   // WAITP
    case 0x7C: efu_inicia(sinf(S[fsf]), 29); return -1;     // ESIN
    case 0x7D: efu_inicia(atanf(S[fsf]), 54); return -1;    // EATAN
    case 0x7E: efu_inicia(expf(-S[fsf]), 44); return -1;    // EEXP
    case 0x2F: case 0x7F: return -1;
    }
    warn("inferior especial", w);
    return -1;
}

// paradas (stalls): uma instrução que lê um registrador ainda no pipeline espera ele ficar pronto
VU_FN void paradas_superior(uint32_t w)
{
    int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, bc = w & 3, op = w & 0x3F, bcm = 8 >> bc;
    if (op < 0x3C)
    {
        if (op < 0x1C) { espera_vf(fs, dest); espera_vf(ft, bcm); if (op >= 0x08 && op < 0x10) espera_acc(dest); return; }
        if (op < 0x28) { espera_vf(fs, dest); if (op == 0x21 || op == 0x23 || op == 0x25 || op == 0x27) espera_acc(dest); return; }
        if (op == 0x2E) { espera_vf(fs, 0xE); espera_vf(ft, 0xE); espera_acc(0xE); return; }
        espera_vf(fs, dest); espera_vf(ft, dest); if (op == 0x29 || op == 0x2D) espera_acc(dest);
        return;
    }
    int op2 = ((w >> 4) & 0x7C) | bc;
    if (op2 < 0x10) { espera_vf(fs, dest); espera_vf(ft, bcm); if (op2 >= 0x08) espera_acc(dest); return; }
    if (op2 < 0x18 || op2 == 0x1D) { espera_vf(fs, dest); return; }
    if (op2 < 0x1C) { espera_vf(fs, dest); espera_vf(ft, bcm); return; }
    if (op2 == 0x1F) { espera_vf(fs, 0xE); espera_vf(ft, 1); return; }
    if (op2 < 0x28) { espera_vf(fs, dest); if (op2 == 0x21 || op2 == 0x23 || op2 == 0x25 || op2 == 0x27) espera_acc(dest); return; }
    if (op2 == 0x2E) { espera_vf(fs, 0xE); espera_vf(ft, 0xE); return; }
    if (op2 < 0x2E) { espera_vf(fs, dest); espera_vf(ft, dest); if (op2 == 0x29 || op2 == 0x2D) espera_acc(dest); }
}
VU_FN void paradas_inferior(uint32_t w)
{
    int op = w >> 25, dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31;
    if (op == 0x01) { espera_vf(fs, dest); return; }   // SQ
    if (op != 0x40 || (w & 0x3F) < 0x3C) return;
    int op2 = ((w >> 4) & 0x7C) | (w & 3), fsm = 8 >> ((w >> 21) & 3), ftm = 8 >> ((w >> 23) & 3);
    switch (op2)
    {
    case 0x30: case 0x35: case 0x37: espera_vf(fs, dest); break;   // MOVE, SQI, SQD
    case 0x31: espera_vf(fs, 0xF); break;                           // MR32
    case 0x38: case 0x3A: espera_vf(fs, fsm); espera_vf(ft, ftm); break;   // DIV, RSQRT
    case 0x39: espera_vf(ft, ftm); break;                           // SQRT
    case 0x3C: case 0x42: case 0x43: espera_vf(fs, fsm); break;     // MTIR, RINIT, RXOR
    case 0x70: case 0x71: case 0x72: case 0x73: espera_vf(fs, 0xE); break;
    case 0x74: espera_vf(fs, 0xC); break;
    case 0x75: espera_vf(fs, 0xA); break;
    case 0x76: espera_vf(fs, 0xF); break;
    case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E: espera_vf(fs, fsm); break;
    }
}

// Native code can hand over an unexpected target with its pending branch and E delay slot.
#define VU_MICRO_STEPS 4000000
static void vu_interpret_loop(VU* u, int pc, int end_after, int branch_to, int remaining)
{
    while (remaining-- > 0)
    {
        uint64_t ins; memcpy(&ins, u->code + (size_t)(pc & u->codemask) * 8, 8);
        uint32_t hi = (uint32_t)(ins >> 32), lo = (uint32_t)ins;
        g_vu1_instr++;
        int ebit = (hi >> 30) & 1, ibit = (hi >> 31) & 1;
        int next = -1;
#ifndef SEM_TEMPO
        {   // paradas (com as leituras do par decodificadas uma vez por endereço)
            static struct { uint64_t ins; Leituras l; } cache[2][2048];
            int slot = pc & u->codemask;
            Leituras* L = &cache[u->unit][slot].l;
            if (cache[u->unit][slot].ins != ins || !(L->n & 0x80))
            {
                memset(L, 0, sizeof *L); g_rec = L;
                paradas_superior(hi & 0x07FFFFFF); if (!ibit) paradas_inferior(lo);
                g_rec = 0; cache[u->unit][slot].ins = ins; L->n |= 0x80;
            }
            int n = L->n & 7;
            for (int k = 0; k < n; k++)
            {
                const uint64_t* rd = u->rdy[L->r[k]]; int m = L->m[k];
                if ((m & 8) && rd[0] > u->cyc) u->cyc = rd[0];
                if ((m & 4) && rd[1] > u->cyc) u->cyc = rd[1];
                if ((m & 2) && rd[2] > u->cyc) u->cyc = rd[2];
                if ((m & 1) && rd[3] > u->cyc) u->cyc = rd[3];
            }
        }
        amadurece();                       // flags/Q/P que já saíram do pipeline neste ciclo
#endif
        upper(hi & 0x07FFFFFF);            // calcula (ainda não escreve)
        if (ibit) memcpy(&u->i, &lo, 4);   // a inferior é o valor de I
        else next = lower(lo, pc);         // lê os registradores antigos
        up_commit();                       // agora a superior escreve (tem prioridade)
        u->vf[0][0] = u->vf[0][1] = u->vf[0][2] = 0; u->vf[0][3] = 1; u->vi[0] = 0;
#ifdef VU_TRACE
        VU_TRACE(pc, u);
#endif
        u->cyc++;
        int cur_branch = branch_to;
        branch_to = next >= 0 ? next : -1;
        if (end_after) { esvazia(); return; }   // a instrução depois do E foi executada
        if (ebit) end_after = 1;
        pc = cur_branch >= 0 ? cur_branch : pc + 1;
    }
    LOG("[vu%d] microprograma não terminou (pc=%d)\n", u->unit, pc);
}

void VU_RUN_NAME(VU* u, int pc)
{
    VU* prevV = V;
    V = u;
    bk_reg = 0;
    bk_ate = 0;
    vu_interpret_loop(u, pc, 0, -1, VU_MICRO_STEPS);
    V = prevV;
}
