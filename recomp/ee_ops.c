// ee_ops.c — VU0 em modo macro (COP2) e instruções MMI de 128 bits do EE.
// Port nativo do Dead Aim por haaisexyz.
#define RDA_VU0_SEM_INLINE   // the real vu0_op lives here (vu0_macro.h inlines the constant calls elsewhere)
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>

static void warn_once(const char* what, uint32_t insn)
{
    static uint32_t seen[256]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == (insn & 0xFE00003F)) return;
    if (n < 256) seen[n++] = insn & 0xFE00003F;
    fprintf(stderr, "[ee] %s não implementada: %08X\n", what, insn);
}

// ------------------------------------------------------------------ VU0 (macro)
static inline float vclamp(float x) { return fclamp(x); }

// flags do VU0 no modo macro: MAC (zero/sinal por campo) e status — o jogo lê com cfc2 $vi17 para
// testes de visibilidade e colisão (ex.: "vsub vf0, a, b" só para olhar o sinal do resultado)
static int g_mfl;
static void macro_flags(int dest, const float r[4])
{
    extern void vu0_set_mac(uint32_t mac);
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++)
        if (dest & (8 >> k)) { int bit = 3 - k; if (r[k] == 0.0f) mac |= 1u << bit; if (signbit(r[k])) mac |= 1u << (bit + 4); }
    vu0_set_mac(mac);
}
static void vstore(Ctx* c, int fd, int dest, const float r[4])
{
    if (g_mfl) macro_flags(dest, r);
    if (!fd) return;
    for (int i = 0; i < 4; i++) if (dest & (8 >> i)) c->vf[fd][i] = vclamp(r[i]);
}
static void astore(Ctx* c, int dest, const float r[4])
{
    if (g_mfl) macro_flags(dest, r);
    for (int i = 0; i < 4; i++) if (dest & (8 >> i)) c->vacc[i] = vclamp(r[i]);
}

void vu0_op(Ctx* c, uint32_t w)
{
    int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31, bc = w & 3;
    int funct = w & 0x3F;
    float* S = c->vf[fs]; float* T = c->vf[ft];
    float r[4];
    if (funct < 0x3C)   // quais operações gravam os flags MAC/status
        g_mfl = (funct < 0x10) || (funct >= 0x18 && funct <= 0x1C) || funct == 0x1E || (funct >= 0x20 && funct <= 0x2A && funct != 0x2B) || funct == 0x2C || funct == 0x2D || funct == 0x2E;
    else
    {
        int o2 = ((w >> 4) & 0x7C) | bc;
        g_mfl = (o2 < 0x10) || (o2 >= 0x18 && o2 <= 0x1C) || o2 == 0x1E || (o2 >= 0x20 && o2 <= 0x2A) || o2 == 0x2C || o2 == 0x2D;
    }
    if (funct < 0x3C)
    {
        float b;
        switch (funct)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = S[i] + b; vstore(c, fd, dest, r); return;
        case 0x04: case 0x05: case 0x06: case 0x07: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = S[i] - b; vstore(c, fd, dest, r); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * b; vstore(c, fd, dest, r); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * b; vstore(c, fd, dest, r); return;
        case 0x10: case 0x11: case 0x12: case 0x13: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = fmaxf(S[i], b); vstore(c, fd, dest, r); return;
        case 0x14: case 0x15: case 0x16: case 0x17: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = fminf(S[i], b); vstore(c, fd, dest, r); return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = S[i] * b; vstore(c, fd, dest, r); return;
        case 0x1C: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vq; vstore(c, fd, dest, r); return;
        case 0x1D: for (int i = 0; i < 4; i++) r[i] = fmaxf(S[i], c->vi_i); vstore(c, fd, dest, r); return;
        case 0x1E: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vi_i; vstore(c, fd, dest, r); return;
        case 0x1F: for (int i = 0; i < 4; i++) r[i] = fminf(S[i], c->vi_i); vstore(c, fd, dest, r); return;
        case 0x20: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vq; vstore(c, fd, dest, r); return;
        case 0x21: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vq; vstore(c, fd, dest, r); return;
        case 0x22: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vi_i; vstore(c, fd, dest, r); return;
        case 0x23: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vi_i; vstore(c, fd, dest, r); return;
        case 0x24: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vq; vstore(c, fd, dest, r); return;
        case 0x25: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vq; vstore(c, fd, dest, r); return;
        case 0x26: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vi_i; vstore(c, fd, dest, r); return;
        case 0x27: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vi_i; vstore(c, fd, dest, r); return;
        case 0x28: for (int i = 0; i < 4; i++) r[i] = S[i] + T[i]; vstore(c, fd, dest, r); return;
        case 0x29: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * T[i]; vstore(c, fd, dest, r); return;
        case 0x2A: for (int i = 0; i < 4; i++) r[i] = S[i] * T[i]; vstore(c, fd, dest, r); return;
        case 0x2B: for (int i = 0; i < 4; i++) r[i] = fmaxf(S[i], T[i]); vstore(c, fd, dest, r); return;
        case 0x2C: for (int i = 0; i < 4; i++) r[i] = S[i] - T[i]; vstore(c, fd, dest, r); return;
        case 0x2D: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * T[i]; vstore(c, fd, dest, r); return;
        case 0x2E:   // vopmsub: fd = acc - fs x ft (produto vetorial)
            r[0] = c->vacc[0] - S[1] * T[2]; r[1] = c->vacc[1] - S[2] * T[0]; r[2] = c->vacc[2] - S[0] * T[1]; r[3] = 0;
            vstore(c, fd, 0xE, r); return;
        case 0x2F: for (int i = 0; i < 4; i++) r[i] = fminf(S[i], T[i]); vstore(c, fd, dest, r); return;
        case 0x30: if (fd & 15) c->vi[fd & 15] = (uint16_t)(c->vi[fs & 15] + c->vi[ft & 15]); return;   // viadd: id=fd, is=fs, it=ft
        case 0x31: if (fd & 15) c->vi[fd & 15] = (uint16_t)(c->vi[fs & 15] - c->vi[ft & 15]); return;
        case 0x32: { int imm = (fd & 0x10) ? (int)(fd | ~0x1F) : fd; if (ft & 15) c->vi[ft & 15] = (uint16_t)(c->vi[fs & 15] + imm); return; }
        case 0x34: if (fd & 15) c->vi[fd & 15] = c->vi[fs & 15] & c->vi[ft & 15]; return;
        case 0x35: if (fd & 15) c->vi[fd & 15] = c->vi[fs & 15] | c->vi[ft & 15]; return;
        case 0x38: { extern void vu0_callms(Ctx*, uint32_t); vu0_callms(c, (w >> 6) & 0x7FFF); return; }   // VCALLMS
        case 0x39: { extern void vu0_callms(Ctx*, uint32_t); extern uint32_t g_cmsar0; vu0_callms(c, g_cmsar0 & 0x1FF); return; }   // VCALLMSR
        }
        warn_once("VU0", w); return;
    }
    int op = ((w >> 4) & 0x7C) | bc;
    switch (op)
    {
    case 0x00: case 0x01: case 0x02: case 0x03: for (int i = 0; i < 4; i++) r[i] = S[i] + T[bc]; astore(c, dest, r); return;
    case 0x04: case 0x05: case 0x06: case 0x07: for (int i = 0; i < 4; i++) r[i] = S[i] - T[bc]; astore(c, dest, r); return;
    case 0x08: case 0x09: case 0x0A: case 0x0B: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * T[bc]; astore(c, dest, r); return;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * T[bc]; astore(c, dest, r); return;
    case 0x10: case 0x11: case 0x12: case 0x13:
    {
        static const float sc[4] = { 1.f, 1.f / 16, 1.f / 4096, 1.f / 32768 };
        int32_t v[4]; memcpy(v, S, 16);
        for (int i = 0; i < 4; i++) r[i] = v[i] * sc[op & 3];
        vstore(c, ft, dest, r); return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17:
    {
        {   // RDA_VU0LOG=n: depois de n conversões, mostra os registradores do VU0 (diagnóstico da projeção)
            static long lim = -2, cnt; static int shown; if (lim == -2) { const char* e = getenv("RDA_VU0LOG"); lim = e ? atol(e) : -1; }
            if (lim >= 0 && ++cnt >= lim && shown < 6 && ((cnt % 1009) == 0))
            {
                shown++;
                fprintf(stderr, "[vu0log] FTOI%d vf%d -> vf%d dest=%X | S=(%g %g %g %g) Q=%g I=%g ACC=(%g %g %g %g)\n", (op & 3) == 0 ? 0 : (op & 3) == 1 ? 4 : (op & 3) == 2 ? 12 : 15, fs, ft, dest, S[0], S[1], S[2], S[3], c->vq, c->vi_i, c->vacc[0], c->vacc[1], c->vacc[2], c->vacc[3]);
                for (int k = 1; k < 32; k++) fprintf(stderr, "   vf%-2d %12g %12g %12g %12g\n", k, c->vf[k][0], c->vf[k][1], c->vf[k][2], c->vf[k][3]);
            }
        }
        static const float sc[4] = { 1.f, 16.f, 4096.f, 32768.f };
        if (!ft) return;
        for (int i = 0; i < 4; i++) if (dest & (8 >> i)) { int32_t v = f2i(S[i] * sc[op & 3]); memcpy(&c->vf[ft][i], &v, 4); }
        return;
    }
    case 0x18: case 0x19: case 0x1A: case 0x1B: for (int i = 0; i < 4; i++) r[i] = S[i] * T[bc]; astore(c, dest, r); return;
    case 0x1C: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vq; astore(c, dest, r); return;
    case 0x1D: for (int i = 0; i < 4; i++) r[i] = fabsf(S[i]); vstore(c, ft, dest, r); return;
    case 0x1E: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vi_i; astore(c, dest, r); return;
    case 0x1F:   // vclipw: flags de recorte
    {
        extern void vu0_set_clip(uint32_t f);
        float wv = fabsf(T[3]); uint32_t f = 0;
        if (S[0] > wv) f |= 1; if (S[0] < -wv) f |= 2;
        if (S[1] > wv) f |= 4; if (S[1] < -wv) f |= 8;
        if (S[2] > wv) f |= 16; if (S[2] < -wv) f |= 32;
        vu0_set_clip(f); return;
    }
    case 0x20: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vq; astore(c, dest, r); return;
    case 0x21: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vq; astore(c, dest, r); return;
    case 0x22: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vi_i; astore(c, dest, r); return;
    case 0x23: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vi_i; astore(c, dest, r); return;
    case 0x24: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vq; astore(c, dest, r); return;
    case 0x25: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vq; astore(c, dest, r); return;
    case 0x26: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vi_i; astore(c, dest, r); return;
    case 0x27: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vi_i; astore(c, dest, r); return;
    case 0x28: for (int i = 0; i < 4; i++) r[i] = S[i] + T[i]; astore(c, dest, r); return;
    case 0x29: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * T[i]; astore(c, dest, r); return;
    case 0x2A: for (int i = 0; i < 4; i++) r[i] = S[i] * T[i]; astore(c, dest, r); return;
    case 0x2C: for (int i = 0; i < 4; i++) r[i] = S[i] - T[i]; astore(c, dest, r); return;
    case 0x2D: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * T[i]; astore(c, dest, r); return;
    case 0x2E:   // vopmula
        r[0] = S[1] * T[2]; r[1] = S[2] * T[0]; r[2] = S[0] * T[1]; r[3] = 0; g_mfl = 1; astore(c, 0xE, r); return;
    case 0x2F: return;   // vnop
    case 0x30: for (int i = 0; i < 4; i++) r[i] = S[i]; vstore(c, ft, dest, r); return;          // vmove
    case 0x31: r[0] = S[1]; r[1] = S[2]; r[2] = S[3]; r[3] = S[0]; vstore(c, ft, dest, r); return;   // vmr32
    case 0x34: case 0x36:   // vlqi / vlqd (memória do VU0: não usada fora de microprogramas)
    case 0x35: case 0x37: warn_once("vlqi/vsqi", w); return;
    case 0x38: { int fsf = (w >> 21) & 3, ftf = (w >> 23) & 3; c->vq = fdiv(S[fsf], T[ftf]); return; }
    case 0x39: { int ftf = (w >> 23) & 3; c->vq = sqrtf(fabsf(T[ftf])); return; }
    case 0x3A: { int fsf = (w >> 21) & 3, ftf = (w >> 23) & 3; c->vq = fdiv(S[fsf], sqrtf(fabsf(T[ftf]))); return; }
    case 0x3B: return;   // vwaitq
    case 0x3C: { int fsf = (w >> 21) & 3; int32_t v; memcpy(&v, &S[fsf], 4); if (ft & 15) c->vi[ft & 15] = (uint16_t)v; return; }   // vmtir
    case 0x3D: { int32_t v = (int16_t)c->vi[fs & 15]; for (int i = 0; i < 4; i++) if ((dest & (8 >> i)) && ft) memcpy(&c->vf[ft][i], &v, 4); return; }   // vmfir
    case 0x40: case 0x41:   // vrnext / vrget
    {
        if (op == 0x40) { uint32_t x = c->vr; int bit = ((x >> 4) ^ (x >> 22)) & 1; c->vr = ((x << 1) | bit) & 0x7FFFFF; }
        uint32_t v = 0x3F800000 | c->vr; float f; memcpy(&f, &v, 4);
        for (int i = 0; i < 4; i++) if ((dest & (8 >> i)) && ft) c->vf[ft][i] = f;
        return;
    }
    case 0x42: { uint32_t v; memcpy(&v, &S[(w >> 21) & 3], 4); c->vr = v & 0x7FFFFF; return; }
    case 0x43: { uint32_t v; memcpy(&v, &S[(w >> 21) & 3], 4); c->vr ^= v & 0x7FFFFF; return; }
    }
    warn_once("VU0 especial", w);
}

uint32_t g_cmsar0;
uint32_t vu0_cfc(Ctx* c, int reg)
{
    if (reg < 16) return c->vi[reg];
    extern uint32_t vu0_flags(int);
    switch (reg)
    {
    case 16: return vu0_flags(0);   // status
    case 17: return vu0_flags(1);   // MAC
    case 18: return vu0_flags(2);   // clipping
    case 27: return g_cmsar0;
    case 20: return c->vr;
    case 21: { uint32_t v; memcpy(&v, &c->vi_i, 4); return v; }
    case 22: { uint32_t v; memcpy(&v, &c->vq, 4); return v; }
    case 29: return 0;   // VPU-STAT: VU0/VU1 parados
    default: return 0;
    }
}

void vu0_ctc(Ctx* c, int reg, uint32_t v)
{
    if (reg > 0 && reg < 16) { c->vi[reg] = (uint16_t)v; return; }
    switch (reg)
    {
    case 20: c->vr = v & 0x7FFFFF; break;
    case 21: memcpy(&c->vi_i, &v, 4); break;
    case 22: memcpy(&c->vq, &v, 4); break;
    case 27: g_cmsar0 = v & 0xFFFF; break;   // CMSAR0: endereço para VCALLMSR
    case 31: break;   // CMSAR1: inicia microprograma do VU1 — tratado pelo VIF1
    }
}

// ------------------------------------------------------------------ MMI (instruções de 128 bits)
static inline int16_t sat16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }

void mmi_op(Ctx* c, uint32_t w)
{
    int rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31;
    int funct = w & 0x3F;
    Reg128 A = c->r[rs], B = c->r[rt], D; memset(&D, 0, sizeof D);
    int ok = 1;
    switch (funct)
    {
    case 0x04: { uint64_t x = (uint64_t)A.ud[0]; (void)x; ok = 0; break; }   // plzcw
    case 0x30:   // pmfhl
        switch (sa)
        {
        case 0: D.u32[0] = (uint32_t)c->lo; D.u32[1] = (uint32_t)c->hi; D.u32[2] = (uint32_t)c->lo1; D.u32[3] = (uint32_t)c->hi1; break;
        case 1: D.u32[0] = (uint32_t)(c->lo >> 32); D.u32[1] = (uint32_t)(c->hi >> 32); D.u32[2] = (uint32_t)(c->lo1 >> 32); D.u32[3] = (uint32_t)(c->hi1 >> 32); break;
        default: ok = 0;
        }
        break;
    case 0x34: for (int i = 0; i < 8; i++) D.u16[i] = B.u16[i] << (sa & 15); break;            // psllh
    case 0x36: for (int i = 0; i < 8; i++) D.u16[i] = B.u16[i] >> (sa & 15); break;            // psrlh
    case 0x37: for (int i = 0; i < 8; i++) D.s16[i] = B.s16[i] >> (sa & 15); break;            // psrah
    case 0x3C: for (int i = 0; i < 4; i++) D.u32[i] = B.u32[i] << sa; break;                   // psllw
    case 0x3E: for (int i = 0; i < 4; i++) D.u32[i] = B.u32[i] >> sa; break;                   // psrlw
    case 0x3F: for (int i = 0; i < 4; i++) D.s32[i] = B.s32[i] >> sa; break;                   // psraw
    case 0x08:   // MMI0
        switch (sa)
        {
        case 0x00: for (int i = 0; i < 4; i++) D.u32[i] = A.u32[i] + B.u32[i]; break;
        case 0x01: for (int i = 0; i < 4; i++) D.u32[i] = A.u32[i] - B.u32[i]; break;
        case 0x02: for (int i = 0; i < 4; i++) D.u32[i] = A.s32[i] > B.s32[i] ? 0xFFFFFFFF : 0; break;
        case 0x03: for (int i = 0; i < 4; i++) D.s32[i] = A.s32[i] > B.s32[i] ? A.s32[i] : B.s32[i]; break;
        case 0x04: for (int i = 0; i < 8; i++) D.u16[i] = A.u16[i] + B.u16[i]; break;
        case 0x05: for (int i = 0; i < 8; i++) D.u16[i] = A.u16[i] - B.u16[i]; break;
        case 0x06: for (int i = 0; i < 8; i++) D.u16[i] = A.s16[i] > B.s16[i] ? 0xFFFF : 0; break;
        case 0x07: for (int i = 0; i < 8; i++) D.s16[i] = A.s16[i] > B.s16[i] ? A.s16[i] : B.s16[i]; break;
        case 0x08: for (int i = 0; i < 16; i++) D.u8[i] = A.u8[i] + B.u8[i]; break;
        case 0x09: for (int i = 0; i < 16; i++) D.u8[i] = A.u8[i] - B.u8[i]; break;
        case 0x0A: for (int i = 0; i < 16; i++) D.u8[i] = A.s8[i] > B.s8[i] ? 0xFF : 0; break;
        case 0x10: for (int i = 0; i < 4; i++) { int64_t s = (int64_t)A.s32[i] + B.s32[i]; D.s32[i] = s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s; } break;
        case 0x11: for (int i = 0; i < 4; i++) { int64_t s = (int64_t)A.s32[i] - B.s32[i]; D.s32[i] = s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s; } break;
        case 0x12: D.u32[0] = B.u32[0]; D.u32[1] = A.u32[0]; D.u32[2] = B.u32[1]; D.u32[3] = A.u32[1]; break;   // pextlw
        case 0x13: D.u32[0] = B.u32[0]; D.u32[1] = B.u32[2]; D.u32[2] = A.u32[0]; D.u32[3] = A.u32[2]; break;   // ppacw
        case 0x14: for (int i = 0; i < 8; i++) D.s16[i] = sat16(A.s16[i] + B.s16[i]); break;
        case 0x15: for (int i = 0; i < 8; i++) D.s16[i] = sat16(A.s16[i] - B.s16[i]); break;
        case 0x16: for (int i = 0; i < 4; i++) { D.u16[2 * i] = B.u16[i]; D.u16[2 * i + 1] = A.u16[i]; } break;   // pextlh
        case 0x17: for (int i = 0; i < 4; i++) { D.u16[i] = B.u16[2 * i]; D.u16[4 + i] = A.u16[2 * i]; } break;   // ppach
        case 0x1A: for (int i = 0; i < 8; i++) { D.u8[2 * i] = B.u8[i]; D.u8[2 * i + 1] = A.u8[i]; } break;      // pextlb
        case 0x1B: for (int i = 0; i < 8; i++) { D.u8[i] = B.u8[2 * i]; D.u8[8 + i] = A.u8[2 * i]; } break;      // ppacb
        default: ok = 0;
        }
        break;
    case 0x28:   // MMI1
        switch (sa)
        {
        case 0x01: for (int i = 0; i < 4; i++) D.s32[i] = B.s32[i] < 0 ? -B.s32[i] : B.s32[i]; break;
        case 0x02: for (int i = 0; i < 4; i++) D.u32[i] = A.u32[i] == B.u32[i] ? 0xFFFFFFFF : 0; break;
        case 0x03: for (int i = 0; i < 4; i++) D.s32[i] = A.s32[i] < B.s32[i] ? A.s32[i] : B.s32[i]; break;
        case 0x05: for (int i = 0; i < 8; i++) D.s16[i] = B.s16[i] < 0 ? -B.s16[i] : B.s16[i]; break;
        case 0x06: for (int i = 0; i < 8; i++) D.u16[i] = A.u16[i] == B.u16[i] ? 0xFFFF : 0; break;
        case 0x07: for (int i = 0; i < 8; i++) D.s16[i] = A.s16[i] < B.s16[i] ? A.s16[i] : B.s16[i]; break;
        case 0x0A: for (int i = 0; i < 16; i++) D.u8[i] = A.u8[i] == B.u8[i] ? 0xFF : 0; break;
        case 0x10: for (int i = 0; i < 4; i++) { uint64_t s = (uint64_t)A.u32[i] + B.u32[i]; D.u32[i] = s > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)s; } break;
        case 0x11: for (int i = 0; i < 4; i++) D.u32[i] = A.u32[i] > B.u32[i] ? A.u32[i] - B.u32[i] : 0; break;
        case 0x12: D.u32[0] = B.u32[2]; D.u32[1] = A.u32[2]; D.u32[2] = B.u32[3]; D.u32[3] = A.u32[3]; break;   // pextuw
        case 0x14: for (int i = 0; i < 8; i++) { int s = A.u16[i] + B.u16[i]; D.u16[i] = s > 0xFFFF ? 0xFFFF : s; } break;
        case 0x15: for (int i = 0; i < 8; i++) D.u16[i] = A.u16[i] > B.u16[i] ? A.u16[i] - B.u16[i] : 0; break;
        case 0x16: for (int i = 0; i < 4; i++) { D.u16[2 * i] = B.u16[4 + i]; D.u16[2 * i + 1] = A.u16[4 + i]; } break;
        case 0x18: for (int i = 0; i < 16; i++) { int s = A.u8[i] + B.u8[i]; D.u8[i] = s > 255 ? 255 : s; } break;
        case 0x19: for (int i = 0; i < 16; i++) D.u8[i] = A.u8[i] > B.u8[i] ? A.u8[i] - B.u8[i] : 0; break;
        case 0x1A: for (int i = 0; i < 8; i++) { D.u8[2 * i] = B.u8[8 + i]; D.u8[2 * i + 1] = A.u8[8 + i]; } break;   // pextub
        case 0x1B:   // qfsrv: deslocamento funil de 256 bits por SA
        {
            uint8_t buf[32]; memcpy(buf, B.u8, 16); memcpy(buf + 16, A.u8, 16);
            int sh = (int)(c->sa & 0xFF) / 8;
            for (int i = 0; i < 16; i++) D.u8[i] = (i + sh < 32) ? buf[i + sh] : 0;
            break;
        }
        default: ok = 0;
        }
        break;
    case 0x09:   // MMI2
        switch (sa)
        {
        case 0x02: for (int i = 0; i < 2; i++) D.ud[i] = (uint64_t)(int64_t)(int32_t)(B.u32[2 * i] << (A.u32[2 * i] & 31)); break;
        case 0x03: for (int i = 0; i < 2; i++) D.ud[i] = (uint64_t)(int64_t)(int32_t)(B.u32[2 * i] >> (A.u32[2 * i] & 31)); break;
        case 0x08: D.ud[0] = c->hi; D.ud[1] = c->hi1; break;
        case 0x09: D.ud[0] = c->lo; D.ud[1] = c->lo1; break;
        case 0x0A: for (int i = 0; i < 4; i++) { D.u16[2 * i] = B.u16[i]; D.u16[2 * i + 1] = A.u16[4 + i]; } break;   // pinth
        case 0x0C:   // pmultw
        {
            int64_t p0 = (int64_t)A.s32[0] * B.s32[0], p1 = (int64_t)A.s32[2] * B.s32[2];
            c->lo = (int32_t)p0; c->hi = (int32_t)(p0 >> 32); c->lo1 = (int32_t)p1; c->hi1 = (int32_t)(p1 >> 32);
            D.ud[0] = p0; D.ud[1] = p1; break;
        }
        case 0x0E: D.ud[0] = B.ud[0]; D.ud[1] = A.ud[0]; break;   // pcpyld
        case 0x12: D.ud[0] = A.ud[0] & B.ud[0]; D.ud[1] = A.ud[1] & B.ud[1]; break;
        case 0x13: D.ud[0] = A.ud[0] ^ B.ud[0]; D.ud[1] = A.ud[1] ^ B.ud[1]; break;
        case 0x15:   // phmsbh
        case 0x11:   // phmadh
        {
            int sgn = sa == 0x15 ? -1 : 1;
            for (int i = 0; i < 4; i++) D.s32[i] = A.s16[2 * i + 1] * B.s16[2 * i + 1] + sgn * A.s16[2 * i] * B.s16[2 * i];
            c->lo = D.s32[0]; c->hi = D.s32[1]; c->lo1 = D.s32[2]; c->hi1 = D.s32[3];
            break;
        }
        case 0x1A: D = B; D.u16[0] = B.u16[2]; D.u16[2] = B.u16[0]; D.u16[4] = B.u16[6]; D.u16[6] = B.u16[4]; break;   // pexeh
        case 0x1B: for (int i = 0; i < 2; i++) for (int k = 0; k < 4; k++) D.u16[4 * i + k] = B.u16[4 * i + 3 - k]; break;   // prevh
        case 0x1C:   // pmulth
        {
            int32_t p[8]; for (int i = 0; i < 8; i++) p[i] = A.s16[i] * B.s16[i];
            D.s32[0] = p[0]; D.s32[1] = p[2]; D.s32[2] = p[4]; D.s32[3] = p[6];
            c->lo = (uint32_t)p[0] | ((uint64_t)(uint32_t)p[1] << 32); c->hi = (uint32_t)p[2] | ((uint64_t)(uint32_t)p[3] << 32);
            c->lo1 = (uint32_t)p[4] | ((uint64_t)(uint32_t)p[5] << 32); c->hi1 = (uint32_t)p[6] | ((uint64_t)(uint32_t)p[7] << 32);
            break;
        }
        case 0x1E: D.u32[0] = B.u32[2]; D.u32[1] = B.u32[1]; D.u32[2] = B.u32[0]; D.u32[3] = B.u32[3]; break;   // pexew
        case 0x1F: D.u32[0] = B.u32[1]; D.u32[1] = B.u32[2]; D.u32[2] = B.u32[0]; D.u32[3] = B.u32[3]; break;   // prot3w
        default: ok = 0;
        }
        break;
    case 0x29:   // MMI3
        switch (sa)
        {
        case 0x03: for (int i = 0; i < 2; i++) D.ud[i] = (uint64_t)(int64_t)(B.s32[2 * i] >> (A.u32[2 * i] & 31)); break;
        case 0x08: c->hi = A.ud[0]; c->hi1 = A.ud[1]; return;
        case 0x09: c->lo = A.ud[0]; c->lo1 = A.ud[1]; return;
        case 0x0A: for (int i = 0; i < 4; i++) { D.u16[2 * i] = B.u16[2 * i]; D.u16[2 * i + 1] = A.u16[2 * i]; } break;   // pinteh
        case 0x0E: D.ud[0] = A.ud[1]; D.ud[1] = B.ud[1]; break;   // pcpyud: baixo = rs.alto, alto = rt.alto
        case 0x12: D.ud[0] = A.ud[0] | B.ud[0]; D.ud[1] = A.ud[1] | B.ud[1]; break;
        case 0x13: D.ud[0] = ~(A.ud[0] | B.ud[0]); D.ud[1] = ~(A.ud[1] | B.ud[1]); break;
        case 0x1A: D = B; D.u16[1] = B.u16[2]; D.u16[2] = B.u16[1]; D.u16[5] = B.u16[6]; D.u16[6] = B.u16[5]; break;   // pexch
        case 0x1B: for (int k = 0; k < 4; k++) { D.u16[k] = B.u16[0]; D.u16[4 + k] = B.u16[4]; } break;              // pcpyh
        case 0x1E: D.u32[0] = B.u32[0]; D.u32[1] = B.u32[2]; D.u32[2] = B.u32[1]; D.u32[3] = B.u32[3]; break;         // pexcw
        default: ok = 0;
        }
        break;
    default: ok = 0;
    }
    if (!ok) { warn_once("MMI", w); return; }
    if (rd) c->r[rd] = D;
}
