// vu1.c — VIF1 + VU1: a unidade de vetores que monta o 3D do jogo.
// O VIF1 recebe pacotes por DMA, descompacta os dados (UNPACK) na memória do VU1, carrega
// microprogramas (MPG) e manda executá-los (MSCAL). O VU1 transforma os vértices e envia os
// triângulos prontos ao GS com XGKICK. Aqui o VU1 é um interpretador fiel às instruções;
// sem simular os atrasos do pipeline. Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)

void gfx_gif_data(const uint8_t* qw, uint32_t count);

// ------------------------------------------------------------------ estado do VU1
typedef struct
{
    float vf[32][4];
    float acc[4];
    int32_t vi[16];
    float q, p, i;
    uint32_t r;
    uint32_t mac, status, clip;
    uint8_t mem[16384];         // memória de dados (VU1: 16 KB)
    uint64_t code[2048];        // memória de microprograma (16 KB = 2048 pares de instruções)
} VU;
static VU vu;
unsigned long g_vu1_mpg, g_vu1_runs, g_vu1_instr, g_vu1_kicks, g_vu1_unknown;

static inline float clampf(float x) { if (isnan(x) || isinf(x)) return signbit(x) ? -3.4028235e38f : 3.4028235e38f; return x; }

static void warn(const char* what, uint32_t w)
{
    static uint32_t seen[128]; static int n;
    for (int k = 0; k < n; k++) if (seen[k] == w) return;
    if (n < 128) seen[n++] = w;
    g_vu1_unknown++;
    LOG("[vu1] %s não implementada: %08X\n", what, w);
}

// MAC/status a partir de um resultado (por componente, x = bit 3 ... w = bit 0)
static void set_flags(const float r[4], int dest)
{
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++)
        if (dest & (8 >> k))
        {
            int bit = 3 - k;
            if (r[k] == 0.0f) mac |= 1u << bit;
            if (signbit(r[k])) mac |= 1u << (bit + 4);
        }
    vu.mac = mac;
    uint32_t st = 0;
    if (mac & 0xF) st |= 1; if (mac & 0xF0) st |= 2;
    vu.status = (vu.status & 0xFC0) | st | (st << 6);
}

static void store(int fd, int dest, const float r[4]) { for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { if (fd) vu.vf[fd][k] = clampf(r[k]); } set_flags(r, dest); }
static void store_acc(int dest, const float r[4]) { for (int k = 0; k < 4; k++) if (dest & (8 >> k)) vu.acc[k] = clampf(r[k]); set_flags(r, dest); }

// ------------------------------------------------------------------ instruções superiores (FMAC)
static void upper(uint32_t w)
{
    int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31, bc = w & 3, op = w & 0x3F;
    float* S = vu.vf[fs]; float* T = vu.vf[ft];
    float r[4], b;
    if (op < 0x3C)
    {
        switch (op)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = S[k] + b; store(fd, dest, r); return;
        case 0x04: case 0x05: case 0x06: case 0x07: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = S[k] - b; store(fd, dest, r); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * b; store(fd, dest, r); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * b; store(fd, dest, r); return;
        case 0x10: case 0x11: case 0x12: case 0x13: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = fmaxf(S[k], b); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && fd) vu.vf[fd][k] = r[k]; return;
        case 0x14: case 0x15: case 0x16: case 0x17: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = fminf(S[k], b); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && fd) vu.vf[fd][k] = r[k]; return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: b = T[bc]; for (int k = 0; k < 4; k++) r[k] = S[k] * b; store(fd, dest, r); return;
        case 0x1C: for (int k = 0; k < 4; k++) r[k] = S[k] * vu.q; store(fd, dest, r); return;
        case 0x1D: for (int k = 0; k < 4; k++) r[k] = fmaxf(S[k], vu.i); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && fd) vu.vf[fd][k] = r[k]; return;
        case 0x1E: for (int k = 0; k < 4; k++) r[k] = S[k] * vu.i; store(fd, dest, r); return;
        case 0x1F: for (int k = 0; k < 4; k++) r[k] = fminf(S[k], vu.i); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && fd) vu.vf[fd][k] = r[k]; return;
        case 0x20: for (int k = 0; k < 4; k++) r[k] = S[k] + vu.q; store(fd, dest, r); return;
        case 0x21: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * vu.q; store(fd, dest, r); return;
        case 0x22: for (int k = 0; k < 4; k++) r[k] = S[k] + vu.i; store(fd, dest, r); return;
        case 0x23: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * vu.i; store(fd, dest, r); return;
        case 0x24: for (int k = 0; k < 4; k++) r[k] = S[k] - vu.q; store(fd, dest, r); return;
        case 0x25: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * vu.q; store(fd, dest, r); return;
        case 0x26: for (int k = 0; k < 4; k++) r[k] = S[k] - vu.i; store(fd, dest, r); return;
        case 0x27: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * vu.i; store(fd, dest, r); return;
        case 0x28: for (int k = 0; k < 4; k++) r[k] = S[k] + T[k]; store(fd, dest, r); return;
        case 0x29: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * T[k]; store(fd, dest, r); return;
        case 0x2A: for (int k = 0; k < 4; k++) r[k] = S[k] * T[k]; store(fd, dest, r); return;
        case 0x2B: for (int k = 0; k < 4; k++) r[k] = fmaxf(S[k], T[k]); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && fd) vu.vf[fd][k] = r[k]; return;
        case 0x2C: for (int k = 0; k < 4; k++) r[k] = S[k] - T[k]; store(fd, dest, r); return;
        case 0x2D: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * T[k]; store(fd, dest, r); return;
        case 0x2E: r[0] = vu.acc[0] - S[1] * T[2]; r[1] = vu.acc[1] - S[2] * T[0]; r[2] = vu.acc[2] - S[0] * T[1]; r[3] = 0; store(fd, 0xE, r); return;   // OPMSUB
        case 0x2F: for (int k = 0; k < 4; k++) r[k] = fminf(S[k], T[k]); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && fd) vu.vf[fd][k] = r[k]; return;
        }
        warn("superior", w); return;
    }
    int op2 = ((w >> 4) & 0x7C) | bc;
    switch (op2)
    {
    case 0x00: case 0x01: case 0x02: case 0x03: for (int k = 0; k < 4; k++) r[k] = S[k] + T[bc]; store_acc(dest, r); return;
    case 0x04: case 0x05: case 0x06: case 0x07: for (int k = 0; k < 4; k++) r[k] = S[k] - T[bc]; store_acc(dest, r); return;
    case 0x08: case 0x09: case 0x0A: case 0x0B: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * T[bc]; store_acc(dest, r); return;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * T[bc]; store_acc(dest, r); return;
    case 0x10: case 0x11: case 0x12: case 0x13:   // ITOF0/4/12/15
    {
        static const float sc[4] = { 1.f, 1.f / 16, 1.f / 4096, 1.f / 32768 };
        int32_t v[4]; memcpy(v, S, 16);
        for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = v[k] * sc[op2 & 3];
        return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17:   // FTOI0/4/12/15
    {
        static const float sc[4] = { 1.f, 16.f, 4096.f, 32768.f };
        for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) { int32_t v = f2i(S[k] * sc[op2 & 3]); memcpy(&vu.vf[ft][k], &v, 4); }
        return;
    }
    case 0x18: case 0x19: case 0x1A: case 0x1B: for (int k = 0; k < 4; k++) r[k] = S[k] * T[bc]; store_acc(dest, r); return;
    case 0x1C: for (int k = 0; k < 4; k++) r[k] = S[k] * vu.q; store_acc(dest, r); return;
    case 0x1D: for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = fabsf(S[k]); return;   // ABS
    case 0x1E: for (int k = 0; k < 4; k++) r[k] = S[k] * vu.i; store_acc(dest, r); return;
    case 0x1F:   // CLIPw: compara x,y,z com |w|
    {
        float wv = fabsf(T[3]);
        uint32_t f = 0;
        if (S[0] > wv) f |= 1; if (S[0] < -wv) f |= 2;
        if (S[1] > wv) f |= 4; if (S[1] < -wv) f |= 8;
        if (S[2] > wv) f |= 16; if (S[2] < -wv) f |= 32;
        vu.clip = ((vu.clip << 6) | f) & 0xFFFFFF;
        return;
    }
    case 0x20: for (int k = 0; k < 4; k++) r[k] = S[k] + vu.q; store_acc(dest, r); return;
    case 0x21: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * vu.q; store_acc(dest, r); return;
    case 0x22: for (int k = 0; k < 4; k++) r[k] = S[k] + vu.i; store_acc(dest, r); return;
    case 0x23: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * vu.i; store_acc(dest, r); return;
    case 0x24: for (int k = 0; k < 4; k++) r[k] = S[k] - vu.q; store_acc(dest, r); return;
    case 0x25: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * vu.q; store_acc(dest, r); return;
    case 0x26: for (int k = 0; k < 4; k++) r[k] = S[k] - vu.i; store_acc(dest, r); return;
    case 0x27: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * vu.i; store_acc(dest, r); return;
    case 0x28: for (int k = 0; k < 4; k++) r[k] = S[k] + T[k]; store_acc(dest, r); return;
    case 0x29: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] + S[k] * T[k]; store_acc(dest, r); return;
    case 0x2A: for (int k = 0; k < 4; k++) r[k] = S[k] * T[k]; store_acc(dest, r); return;
    case 0x2C: for (int k = 0; k < 4; k++) r[k] = S[k] - T[k]; store_acc(dest, r); return;
    case 0x2D: for (int k = 0; k < 4; k++) r[k] = vu.acc[k] - S[k] * T[k]; store_acc(dest, r); return;
    case 0x2E: r[0] = S[1] * T[2]; r[1] = S[2] * T[0]; r[2] = S[0] * T[1]; r[3] = 0; store_acc(0xE, r); return;   // OPMULA
    case 0x2F: case 0x30: return;   // NOP
    }
    warn("superior especial", w);
}

// ------------------------------------------------------------------ instruções inferiores
static inline uint32_t memaddr(int32_t qw) { return ((uint32_t)qw & 0x3FF) * 16; }
static inline void vi_set(int r, int32_t v) { if (r) vu.vi[r] = (int16_t)v; }

// devolve: -1 continua; >=0 novo PC (desvio, com atraso); -2 fim imediato
static int lower(uint32_t w, int pc, int* link)
{
    int op = w >> 25;
    int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31;
    int it = ft & 15, is = fs & 15, id = fd & 15;
    int32_t imm11 = (w & 0x400) ? (int32_t)(w | 0xFFFFF800u) : (int32_t)(w & 0x7FF);
    int32_t imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF);
    uint8_t* m = vu.mem;
    switch (op)
    {
    case 0x00:   // LQ
    { uint32_t a = memaddr(vu.vi[is] + imm11); float v[4]; memcpy(v, m + a, 16); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = v[k]; return -1; }
    case 0x01:   // SQ
    { uint32_t a = memaddr(vu.vi[it] + imm11); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(m + a + k * 4, &vu.vf[fs][k], 4); return -1; }
    case 0x04:   // ILW
    { uint32_t a = memaddr(vu.vi[is] + imm11); int k = (dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3; int32_t v; memcpy(&v, m + a + k * 4, 4); vi_set(it, v & 0xFFFF); return -1; }
    case 0x05:   // ISW
    { uint32_t a = memaddr(vu.vi[is] + imm11); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { uint32_t v = (uint16_t)vu.vi[it]; memcpy(m + a + k * 4, &v, 4); } return -1; }
    case 0x08: vi_set(it, vu.vi[is] + imm15); return -1;   // IADDIU
    case 0x09: vi_set(it, vu.vi[is] - imm15); return -1;   // ISUBIU
    case 0x10: vu.vi[1] = (vu.clip & 0xFFFFFF) == (w & 0xFFFFFF); return -1;   // FCEQ
    case 0x11: vu.clip = w & 0xFFFFFF; return -1;                             // FCSET
    case 0x12: vu.vi[1] = (vu.clip & w & 0xFFFFFF) != 0; return -1;           // FCAND
    case 0x13: vu.vi[1] = ((vu.clip | w) & 0xFFFFFF) == 0xFFFFFF; return -1;  // FCOR
    case 0x14: vi_set(it, (vu.status & 0xFFF) == (((w >> 10) & 0x800) | (w & 0x7FF))); return -1;   // FSEQ
    case 0x15: vu.status = (vu.status & 0x3F) | ((((w >> 10) & 0x800) | (w & 0x7FF)) & 0xFC0); return -1;   // FSSET
    case 0x16: vi_set(it, vu.status & (((w >> 10) & 0x800) | (w & 0x7FF))); return -1;   // FSAND
    case 0x17: vi_set(it, vu.status | (((w >> 10) & 0x800) | (w & 0x7FF))); return -1;   // FSOR
    case 0x18: vi_set(it, (vu.mac & 0xFFFF) == (uint32_t)(vu.vi[is] & 0xFFFF)); return -1;   // FMEQ
    case 0x1A: vi_set(it, vu.mac & vu.vi[is]); return -1;    // FMAND
    case 0x1B: vi_set(it, vu.mac | vu.vi[is]); return -1;    // FMOR
    case 0x1C: vi_set(it, vu.clip & 0xFFF); return -1;       // FCGET
    case 0x20: return pc + 1 + imm11;                        // B
    case 0x21: vi_set(it, pc + 2); *link = 1; return pc + 1 + imm11;   // BAL
    case 0x24: return (vu.vi[is] & 0x7FF);                   // JR (endereço em pares de instruções... em unidades de 8 bytes)
    case 0x25: vi_set(it, pc + 2); return (vu.vi[is] & 0x7FF);   // JALR
    case 0x28: return vu.vi[is] == vu.vi[it] ? pc + 1 + imm11 : -1;   // IBEQ
    case 0x29: return vu.vi[is] != vu.vi[it] ? pc + 1 + imm11 : -1;   // IBNE
    case 0x2C: return (int16_t)vu.vi[is] < 0 ? pc + 1 + imm11 : -1;   // IBLTZ
    case 0x2D: return (int16_t)vu.vi[is] > 0 ? pc + 1 + imm11 : -1;   // IBGTZ
    case 0x2E: return (int16_t)vu.vi[is] <= 0 ? pc + 1 + imm11 : -1;  // IBLEZ
    case 0x2F: return (int16_t)vu.vi[is] >= 0 ? pc + 1 + imm11 : -1;  // IBGEZ
    case 0x40: break;
    default: warn("inferior", w); return -1;
    }
    // op 0x40: inteiros e especiais
    int f = w & 0x3F;
    switch (f)
    {
    case 0x30: vi_set(id, vu.vi[is] + vu.vi[it]); return -1;   // IADD
    case 0x31: vi_set(id, vu.vi[is] - vu.vi[it]); return -1;   // ISUB
    case 0x32: { int32_t im = (fd & 0x10) ? (int32_t)(fd | ~0x1F) : fd; vi_set(it, vu.vi[is] + im); return -1; }   // IADDI
    case 0x34: vi_set(id, vu.vi[is] & vu.vi[it]); return -1;   // IAND
    case 0x35: vi_set(id, vu.vi[is] | vu.vi[it]); return -1;   // IOR
    }
    if (f < 0x3C) { warn("inferior 0x40", w); return -1; }
    int op2 = ((w >> 4) & 0x7C) | (w & 3);
    float* S = vu.vf[fs];
    int fsf = (w >> 21) & 3, ftf = (w >> 23) & 3;
    switch (op2)
    {
    case 0x30: for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = S[k]; return -1;   // MOVE
    case 0x31: { float t[4] = { S[1], S[2], S[3], S[0] }; for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = t[k]; return -1; }   // MR32
    case 0x34: { uint32_t a = memaddr(vu.vi[is]); float v[4]; memcpy(v, m + a, 16); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = v[k]; vi_set(is, vu.vi[is] + 1); return -1; }   // LQI
    case 0x35: { uint32_t a = memaddr(vu.vi[it]); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(m + a + k * 4, &S[k], 4); vi_set(it, vu.vi[it] + 1); return -1; }   // SQI
    case 0x36: { vi_set(is, vu.vi[is] - 1); uint32_t a = memaddr(vu.vi[is]); float v[4]; memcpy(v, m + a, 16); for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = v[k]; return -1; }   // LQD
    case 0x37: { vi_set(it, vu.vi[it] - 1); uint32_t a = memaddr(vu.vi[it]); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(m + a + k * 4, &S[k], 4); return -1; }   // SQD
    case 0x38: { float a = S[fsf], b = vu.vf[ft][ftf]; vu.q = b == 0 ? ((signbit(a) ^ signbit(b)) ? -3.4028235e38f : 3.4028235e38f) : clampf(a / b); return -1; }   // DIV
    case 0x39: vu.q = sqrtf(fabsf(vu.vf[ft][ftf])); return -1;   // SQRT
    case 0x3A: { float b = sqrtf(fabsf(vu.vf[ft][ftf])); vu.q = b == 0 ? 3.4028235e38f : clampf(S[fsf] / b); return -1; }   // RSQRT
    case 0x3B: return -1;   // WAITQ
    case 0x3C: { int32_t v; memcpy(&v, &S[fsf], 4); vi_set(it, v & 0xFFFF); return -1; }   // MTIR
    case 0x3D: { int32_t v = (int16_t)vu.vi[is]; for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) memcpy(&vu.vf[ft][k], &v, 4); return -1; }   // MFIR
    case 0x3E: { uint32_t a = memaddr(vu.vi[is]); int k = (dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3; int32_t v; memcpy(&v, m + a + k * 4, 4); vi_set(it, v & 0xFFFF); return -1; }   // ILWR
    case 0x3F: { uint32_t a = memaddr(vu.vi[is]); for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { uint32_t v = (uint16_t)vu.vi[it]; memcpy(m + a + k * 4, &v, 4); } return -1; }   // ISWR
    case 0x40: case 0x41:   // RNEXT / RGET
    {
        if (op2 == 0x40) { uint32_t x = vu.r; int bit = ((x >> 4) ^ (x >> 22)) & 1; vu.r = ((x << 1) | bit) & 0x7FFFFF; }
        uint32_t v = 0x3F800000 | vu.r; float fv; memcpy(&fv, &v, 4);
        for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = fv;
        return -1;
    }
    case 0x42: { uint32_t v; memcpy(&v, &S[fsf], 4); vu.r = v & 0x7FFFFF; return -1; }   // RINIT
    case 0x43: { uint32_t v; memcpy(&v, &S[fsf], 4); vu.r ^= v & 0x7FFFFF; return -1; }  // RXOR
    case 0x64: for (int k = 0; k < 4; k++) if ((dest & (8 >> k)) && ft) vu.vf[ft][k] = vu.p; return -1;   // MFP
    case 0x68: vi_set(it, 0); return -1;   // XTOP (TOP do VIF1: tratado como 0)
    case 0x69: vi_set(it, 0); return -1;   // XITOP
    case 0x6C:   // XGKICK: manda o pacote GIF da memória do VU1 para o GS
    {
        uint32_t a = memaddr(vu.vi[is]);
        g_vu1_kicks++;
        for (int guard = 0; guard < 1024 && a < 16384; guard++)
        {
            uint64_t lo; memcpy(&lo, m + a, 8);
            uint32_t nloop = lo & 0x7FFF, eop = (lo >> 15) & 1, flg = (lo >> 58) & 3, nreg = (lo >> 60) & 15; if (!nreg) nreg = 16;
            uint32_t qw = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
            uint32_t total = 1 + qw;
            if (a + total * 16 > 16384) total = (16384 - a) / 16;
            gfx_gif_data(m + a, total);
            a += total * 16;
            if (eop) break;
        }
        return -1;
    }
    case 0x70: { float x = S[0], y = S[1], z = S[2]; vu.p = x * x + y * y + z * z; return -1; }   // ESADD
    case 0x71: { float x = S[0], y = S[1], z = S[2]; float s = x * x + y * y + z * z; vu.p = s ? 1.f / s : 3.4e38f; return -1; }   // ERSADD
    case 0x72: { float x = S[0], y = S[1], z = S[2]; vu.p = sqrtf(x * x + y * y + z * z); return -1; }   // ELENG
    case 0x73: { float x = S[0], y = S[1], z = S[2]; float s = sqrtf(x * x + y * y + z * z); vu.p = s ? 1.f / s : 3.4e38f; return -1; }   // ERLENG
    case 0x74: vu.p = atan2f(S[1], S[0]); return -1;   // EATANxy
    case 0x75: vu.p = atan2f(S[2], S[0]); return -1;   // EATANxz
    case 0x76: vu.p = S[0] + S[1] + S[2] + S[3]; return -1;   // ESUM
    case 0x78: vu.p = sqrtf(fabsf(S[fsf])); return -1;        // ESQRT
    case 0x79: { float s = sqrtf(fabsf(S[fsf])); vu.p = s ? 1.f / s : 3.4e38f; return -1; }   // ERSQRT
    case 0x7A: vu.p = S[fsf] ? 1.f / S[fsf] : 3.4e38f; return -1;   // ERCPR
    case 0x7B: return -1;   // WAITP
    case 0x7C: vu.p = sinf(S[fsf]); return -1;     // ESIN
    case 0x7D: vu.p = atanf(S[fsf]); return -1;    // EATAN
    case 0x7E: vu.p = expf(-S[fsf]); return -1;    // EEXP
    case 0x2F: case 0x3F + 0x40: return -1;
    }
    warn("inferior especial", w);
    return -1;
}

// executa o microprograma a partir do endereço (em pares de instruções)
static unsigned long g_pcstart[2048];
static void vu1_run(int pc)
{
    g_vu1_runs++; g_pcstart[pc & 2047]++;
    int end_after = 0, branch_to = -1;
    for (int steps = 0; steps < 2000000; steps++)
    {
        uint64_t ins = vu.code[pc & 2047];
        uint32_t hi = (uint32_t)(ins >> 32), lo = (uint32_t)ins;
        g_vu1_instr++;
        int ebit = (hi >> 30) & 1, ibit = (hi >> 31) & 1;
        // a instrução inferior lê os registradores antes da superior escrever (execução em paralelo)
        int next = -1, link = 0;
        if (ibit) { upper(hi & 0x07FFFFFF); memcpy(&vu.i, &lo, 4); }
        else
        {
            // salva o destino da superior para não contaminar a leitura da inferior (caso comum: ambos independentes)
            next = lower(lo, pc, &link);
            upper(hi & 0x07FFFFFF);
        }
        vu.vf[0][0] = vu.vf[0][1] = vu.vf[0][2] = 0; vu.vf[0][3] = 1; vu.vi[0] = 0;
        int cur_branch = branch_to;
        branch_to = next >= 0 ? next : -1;
        if (end_after) return;            // a instrução depois do E foi executada
        if (ebit) end_after = 1;
        pc = cur_branch >= 0 ? cur_branch : pc + 1;   // desvio com um par de atraso
    }
    LOG("[vu1] microprograma não terminou (pc=%d)\n", pc);
}

// ------------------------------------------------------------------ VIF1
static struct
{
    uint32_t cl, wl, mode, mask, row[4], col[4], base, ofst, tops, itop, itops, top, dbf;
    // estado de UNPACK/MPG/DIRECT em andamento
    int pending;          // 0 nada; 1 unpack; 2 mpg; 3 direct
    uint32_t cmd, num, addr, left_words, cyc;
    int usn, flg, mskflag;
    uint32_t mpg_addr, mpg_left;
} vif;

static void unpack_word_stream(const uint32_t* w, uint32_t nwords, uint32_t* used_words);

static uint32_t vif_pending_words(void);

void gfx_vif1_data(const uint8_t* qw, uint32_t count);

// executa um VIFcode de 32 bits; devolve quantas palavras de dados seguem
static void vif_code(uint32_t code)
{
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    switch (cmd)
    {
    case 0x00: case 0x10: case 0x11: case 0x13: break;                              // NOP, FLUSHE, FLUSH, FLUSHA
    case 0x01: vif.cl = imm & 0xFF; vif.wl = (imm >> 8) & 0xFF; break;              // STCYCL
    case 0x02: vif.ofst = imm & 0x3FF; break;                                        // OFFSET
    case 0x03: vif.base = imm & 0x3FF; break;                                        // BASE
    case 0x04: vif.itops = imm & 0x3FF; break;                                       // ITOP
    case 0x05: vif.mode = imm & 3; break;                                            // STMOD
    case 0x06: case 0x07: break;                                                     // MSKPATH3, MARK
    case 0x14: case 0x15: case 0x17:                                                 // MSCAL, MSCALF, MSCNT
    {
        vif.itop = vif.itops; vif.top = vif.tops;
        vu.vi[0] = 0;
        // TOP/ITOP disponíveis para XTOP/XITOP: guardamos em memória do VU? (lidos por XTOP)
        static uint32_t last_pc;
        uint32_t pc = cmd == 0x17 ? last_pc : imm;
        last_pc = pc;
        vu1_run((int)pc);
        // troca de buffer duplo
        vif.dbf ^= 1; vif.tops = vif.dbf ? vif.base + vif.ofst : vif.base;
        break;
    }
    case 0x20: vif.pending = 10; vif.left_words = 1; break;                          // STMASK
    case 0x30: vif.pending = 11; vif.left_words = 4; break;                          // STROW
    case 0x31: vif.pending = 12; vif.left_words = 4; break;                          // STCOL
    case 0x4A: g_vu1_mpg++; vif.pending = 2; vif.mpg_addr = imm; vif.mpg_left = num ? num : 256; vif.left_words = vif.mpg_left * 2; break;   // MPG
    default:
        if (cmd >= 0x60)   // UNPACK
        {
            int vn = (cmd >> 2) & 3, vl = cmd & 3;
            vif.cmd = cmd; vif.num = num ? num : 256;
            vif.usn = (imm >> 14) & 1; vif.flg = (imm >> 15) & 1; vif.mskflag = (cmd >> 4) & 1;
            vif.addr = imm & 0x3FF;
            if (vif.flg) vif.addr += vif.tops;
            uint32_t bits = (32 >> vl) * (vn + 1);
            vif.left_words = (vif.num * bits + 31) / 32;
            vif.cyc = 0;
            vif.pending = 1;
            (void)vn;
        }
        else { static int k; if (k++ < 10) LOG("[vif1] código %02X não tratado\n", cmd); }
    }
}

// escreve um vetor descompactado na memória do VU1 (com máscara/linha/coluna)
static void unpack_store(uint32_t qwaddr, const uint32_t v[4], int count)
{
    uint32_t* dst = (uint32_t*)(vu.mem + (qwaddr & 0x3FF) * 16);
    for (int k = 0; k < 4; k++)
    {
        uint32_t val = k < count ? v[k] : (k == 3 ? 1 : 0);
        int m = vif.mskflag ? (vif.mask >> (((vif.cyc < 4 ? vif.cyc : 3) * 8) + k * 2)) & 3 : 0;
        if (count < 4 && k >= count && !vif.mskflag) { if (count == 3 && k == 3) continue; /* V3: w não é tocado */ }
        switch (m)
        {
        case 0:
            if (vif.mode == 1) val += vif.row[k]; else if (vif.mode == 2) { vif.row[k] += val; val = vif.row[k]; }
            dst[k] = val; break;
        case 1: dst[k] = vif.row[k]; break;
        case 2: dst[k] = vif.col[vif.cyc < 4 ? vif.cyc : 3]; break;
        case 3: break;   // protegido
        }
    }
}

// processa as palavras de dados de um UNPACK
static uint32_t do_unpack(const uint32_t* w, uint32_t avail)
{
    int vn = (vif.cmd >> 2) & 3, vl = vif.cmd & 3;
    int comps = vn + 1;
    uint32_t bits = 32 >> vl;
    const uint8_t* b = (const uint8_t*)w;
    uint32_t total_words = vif.left_words;
    uint32_t words = avail < total_words ? avail : total_words;
    // só processamos quando o pacote inteiro chegou (o DMA entrega tudo de uma vez)
    if (words < total_words) return 0;
    uint32_t bitpos = 0;
    uint32_t wlcl_addr = vif.addr;
    int cl = vif.cl ? vif.cl : 1, wl = vif.wl ? vif.wl : 1;
    for (uint32_t n = 0; n < vif.num; n++)
    {
        uint32_t v[4] = { 0, 0, 0, 0 };
        if (vif.cmd == 0x6F || (vn == 3 && vl == 3))   // V4-5 (RGBA 5551)
        {
            uint16_t h; memcpy(&h, b + bitpos / 8, 2); bitpos += 16;
            v[0] = (h & 31) << 3; v[1] = ((h >> 5) & 31) << 3; v[2] = ((h >> 10) & 31) << 3; v[3] = (h >> 15) << 7;
            comps = 4;
        }
        else
            for (int k = 0; k < comps; k++)
            {
                uint32_t x;
                if (bits == 32) memcpy(&x, b + bitpos / 8, 4);
                else if (bits == 16) { uint16_t h; memcpy(&h, b + bitpos / 8, 2); x = vif.usn ? h : (uint32_t)(int32_t)(int16_t)h; }
                else { uint8_t c8 = b[bitpos / 8]; x = vif.usn ? c8 : (uint32_t)(int32_t)(int8_t)c8; }
                bitpos += bits;
                v[k] = x;
            }
        if (vn == 0 && !(vif.cmd == 0x6F)) { v[1] = v[2] = v[3] = v[0]; comps = 4; }   // S: replica
        // escrita em ciclos (CL/WL)
        uint32_t qa;
        if (cl >= wl) { qa = wlcl_addr + (n / wl) * cl + (n % wl); }
        else qa = wlcl_addr + n;
        vif.cyc = n % (wl > 4 ? 4 : wl);
        unpack_store(qa, v, comps);
    }
    vif.pending = 0;
    return total_words;
}

static uint32_t vif_pending_words(void) { return vif.left_words; }

void gfx_vif1_data(const uint8_t* qw, uint32_t count)
{
    const uint32_t* w = (const uint32_t*)qw;
    uint32_t n = count * 4;
    static uint32_t direct_left;
    extern unsigned long g_vif_mscal, g_vif_unpack_qw, g_vif_direct_qw, g_vif_codes;
    for (uint32_t i = 0; i < n;)
    {
        if (direct_left)
        {
            uint32_t take = (n - i) / 4; if (take > direct_left) take = direct_left;
            if (!take) break;
            gfx_gif_data((const uint8_t*)(w + i), take); g_vif_direct_qw += take;
            direct_left -= take; i += take * 4; continue;
        }
        if (vif.pending)
        {
            uint32_t avail = n - i;
            switch (vif.pending)
            {
            case 1: { uint32_t used = do_unpack(w + i, avail); if (!used) { static int k; if (k++ < 5) LOG("[vif1] UNPACK partido entre pacotes (ignorado)\n"); vif.pending = 0; i = n; break; } g_vif_unpack_qw += vif.num; i += used; break; }
            case 2: { while (vif.left_words && i + 1 < n) { uint64_t ins = (uint64_t)w[i] | ((uint64_t)w[i + 1] << 32); vu.code[vif.mpg_addr & 2047] = ins; vif.mpg_addr++; vif.left_words -= 2; i += 2; } if (!vif.left_words) vif.pending = 0; break; }
            case 10: vif.mask = w[i++]; vif.pending = 0; break;
            case 11: case 12: { uint32_t* dst = vif.pending == 11 ? vif.row : vif.col; while (vif.left_words && i < n) { dst[4 - vif.left_words] = w[i++]; vif.left_words--; } if (!vif.left_words) vif.pending = 0; break; }
            }
            continue;
        }
        uint32_t code = w[i++];
        uint32_t cmd = (code >> 24) & 0x7F;
        g_vif_codes++;
        if (cmd == 0x50 || cmd == 0x51) { while (i % 4) i++; direct_left = (code & 0xFFFF) ? (code & 0xFFFF) : 65536; continue; }
        if (cmd == 0x14 || cmd == 0x15 || cmd == 0x17) g_vif_mscal++;
        vif_code(code);
    }
}

void vu1_report(void)
{
    if (getenv("RDA_VU1_DUMP")) { FILE* f = fopen(getenv("RDA_VU1_DUMP"), "wb"); if (f) { fwrite(vu.code, 8, 2048, f); fwrite(vu.mem, 1, 16384, f); fclose(f); } }
    { static uint32_t hist[2048]; (void)hist; }
    LOG("[vu1] MPG %lu, ", g_vu1_mpg);
    for (int k = 0; k < 2048; k++) if (g_pcstart[k]) LOG("[vu1] início %d: %lu vezes\n", k, g_pcstart[k]);
    LOG("[vu1] microprogramas executados %lu, instruções %lu, XGKICKs %lu, instruções desconhecidas %lu\n", g_vu1_runs, g_vu1_instr, g_vu1_kicks, g_vu1_unknown);
}
