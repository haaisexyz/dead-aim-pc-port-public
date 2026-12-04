// vu0_macro.h — VU0 macro-mode (COP2) instructions compiled in place. Port nativo do Dead Aim por haaisexyz.
// The translated game code calls vu0_op(c, <constant instruction word>) about 6300 times (matrices, culling,
// and the collision queries the shoulder camera and the aim ray run every frame). Through the out-of-line
// vu0_op in ee_ops.c every one of those decoded the word at run time and went through a switch, the flag
// helpers and a call (a third of the game thread's busy time in a heavy room). Included at the end of ee.h,
// the macro below sends constant words here instead: always inlined, so the compiler folds the decode and
// keeps only the arithmetic of that instruction. The results and the MAC/status/clip flags are exactly those
// of ee_ops.c (same order of operations, same clamping, same lanes); anything rare goes to the real vu0_op.
#ifndef RDA_VU0_MACRO_H
#define RDA_VU0_MACRO_H
void vu0_set_mac(uint32_t mac);
void vu0_set_clip(uint32_t f);

#define VU0K static inline __attribute__((always_inline))
VU0K void vu0k_flags(int dest, const float r[4])
{
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++)
        if (dest & (8 >> k)) { int bit = 3 - k; if (r[k] == 0.0f) mac |= 1u << bit; if (signbit(r[k])) mac |= 1u << (bit + 4); }
    vu0_set_mac(mac);
}
VU0K void vu0k_vst(Ctx* c, int fd, int dest, const float r[4], int fl)
{
    if (fl) vu0k_flags(dest, r);
    if (!fd) return;
    for (int i = 0; i < 4; i++) if (dest & (8 >> i)) c->vf[fd][i] = fclamp(r[i]);
}
VU0K void vu0k_ast(Ctx* c, int dest, const float r[4], int fl)
{
    if (fl) vu0k_flags(dest, r);
    for (int i = 0; i < 4; i++) if (dest & (8 >> i)) c->vacc[i] = fclamp(r[i]);
}

VU0K void vu0_op_k(Ctx* c, uint32_t w)
{
    if (!__builtin_constant_p(w)) { vu0_op(c, w); return; }
    const int dest = (w >> 21) & 15, ft = (w >> 16) & 31, fs = (w >> 11) & 31, fd = (w >> 6) & 31, bc = w & 3;
    const int funct = w & 0x3F;
    float* S = c->vf[fs]; float* T = c->vf[ft];
    float r[4];
    if (funct < 0x3C)
    {
        // which of these write the MAC/status flags (as g_mfl in ee_ops.c)
        const int fl = (funct < 0x10) || (funct >= 0x18 && funct <= 0x1C) || funct == 0x1E || (funct >= 0x20 && funct <= 0x2A) || funct == 0x2C || funct == 0x2D || funct == 0x2E;
        float b;
        switch (funct)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = S[i] + b; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x04: case 0x05: case 0x06: case 0x07: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = S[i] - b; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * b; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * b; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x10: case 0x11: case 0x12: case 0x13: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = fmaxf(S[i], b); vu0k_vst(c, fd, dest, r, fl); return;
        case 0x14: case 0x15: case 0x16: case 0x17: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = fminf(S[i], b); vu0k_vst(c, fd, dest, r, fl); return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: b = T[bc]; for (int i = 0; i < 4; i++) r[i] = S[i] * b; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x1C: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vq; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x1D: for (int i = 0; i < 4; i++) r[i] = fmaxf(S[i], c->vi_i); vu0k_vst(c, fd, dest, r, fl); return;
        case 0x1E: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vi_i; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x1F: for (int i = 0; i < 4; i++) r[i] = fminf(S[i], c->vi_i); vu0k_vst(c, fd, dest, r, fl); return;
        case 0x20: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vq; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x21: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vq; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x22: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vi_i; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x23: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vi_i; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x24: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vq; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x25: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vq; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x26: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vi_i; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x27: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vi_i; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x28: for (int i = 0; i < 4; i++) r[i] = S[i] + T[i]; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x29: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * T[i]; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x2A: for (int i = 0; i < 4; i++) r[i] = S[i] * T[i]; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x2B: for (int i = 0; i < 4; i++) r[i] = fmaxf(S[i], T[i]); vu0k_vst(c, fd, dest, r, fl); return;
        case 0x2C: for (int i = 0; i < 4; i++) r[i] = S[i] - T[i]; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x2D: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * T[i]; vu0k_vst(c, fd, dest, r, fl); return;
        case 0x2E:   // vopmsub
            r[0] = c->vacc[0] - S[1] * T[2]; r[1] = c->vacc[1] - S[2] * T[0]; r[2] = c->vacc[2] - S[0] * T[1]; r[3] = 0;
            vu0k_vst(c, fd, 0xE, r, fl); return;
        case 0x2F: for (int i = 0; i < 4; i++) r[i] = fminf(S[i], T[i]); vu0k_vst(c, fd, dest, r, fl); return;
        case 0x30: if (fd & 15) c->vi[fd & 15] = (uint16_t)(c->vi[fs & 15] + c->vi[ft & 15]); return;
        case 0x31: if (fd & 15) c->vi[fd & 15] = (uint16_t)(c->vi[fs & 15] - c->vi[ft & 15]); return;
        case 0x32: { int imm = (fd & 0x10) ? (int)(fd | ~0x1F) : fd; if (ft & 15) c->vi[ft & 15] = (uint16_t)(c->vi[fs & 15] + imm); return; }
        case 0x34: if (fd & 15) c->vi[fd & 15] = c->vi[fs & 15] & c->vi[ft & 15]; return;
        case 0x35: if (fd & 15) c->vi[fd & 15] = c->vi[fs & 15] | c->vi[ft & 15]; return;
        }
        vu0_op(c, w); return;   // VCALLMS and anything unknown
    }
    const int op = ((w >> 4) & 0x7C) | bc;
    const int fl = (op < 0x10) || (op >= 0x18 && op <= 0x1C) || op == 0x1E || (op >= 0x20 && op <= 0x2A) || op == 0x2C || op == 0x2D;
    switch (op)
    {
    case 0x00: case 0x01: case 0x02: case 0x03: for (int i = 0; i < 4; i++) r[i] = S[i] + T[bc]; vu0k_ast(c, dest, r, fl); return;
    case 0x04: case 0x05: case 0x06: case 0x07: for (int i = 0; i < 4; i++) r[i] = S[i] - T[bc]; vu0k_ast(c, dest, r, fl); return;
    case 0x08: case 0x09: case 0x0A: case 0x0B: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * T[bc]; vu0k_ast(c, dest, r, fl); return;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * T[bc]; vu0k_ast(c, dest, r, fl); return;
    case 0x10: case 0x11: case 0x12: case 0x13:   // ITOF
    {
        const float sc = (op & 3) == 0 ? 1.f : (op & 3) == 1 ? 1.f / 16 : (op & 3) == 2 ? 1.f / 4096 : 1.f / 32768;
        int32_t v[4]; memcpy(v, S, 16);
        for (int i = 0; i < 4; i++) r[i] = v[i] * sc;
        vu0k_vst(c, ft, dest, r, fl); return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17:   // FTOI
    {
        const float sc = (op & 3) == 0 ? 1.f : (op & 3) == 1 ? 16.f : (op & 3) == 2 ? 4096.f : 32768.f;
        if (!ft) return;
        for (int i = 0; i < 4; i++) if (dest & (8 >> i)) { int32_t v = f2i(S[i] * sc); memcpy(&c->vf[ft][i], &v, 4); }
        return;
    }
    case 0x18: case 0x19: case 0x1A: case 0x1B: for (int i = 0; i < 4; i++) r[i] = S[i] * T[bc]; vu0k_ast(c, dest, r, fl); return;
    case 0x1C: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vq; vu0k_ast(c, dest, r, fl); return;
    case 0x1D: for (int i = 0; i < 4; i++) r[i] = fabsf(S[i]); vu0k_vst(c, ft, dest, r, fl); return;
    case 0x1E: for (int i = 0; i < 4; i++) r[i] = S[i] * c->vi_i; vu0k_ast(c, dest, r, fl); return;
    case 0x1F:   // vclipw
    {
        float wv = fabsf(T[3]); uint32_t f = 0;
        if (S[0] > wv) f |= 1; if (S[0] < -wv) f |= 2;
        if (S[1] > wv) f |= 4; if (S[1] < -wv) f |= 8;
        if (S[2] > wv) f |= 16; if (S[2] < -wv) f |= 32;
        vu0_set_clip(f); return;
    }
    case 0x20: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vq; vu0k_ast(c, dest, r, fl); return;
    case 0x21: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vq; vu0k_ast(c, dest, r, fl); return;
    case 0x22: for (int i = 0; i < 4; i++) r[i] = S[i] + c->vi_i; vu0k_ast(c, dest, r, fl); return;
    case 0x23: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * c->vi_i; vu0k_ast(c, dest, r, fl); return;
    case 0x24: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vq; vu0k_ast(c, dest, r, fl); return;
    case 0x25: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vq; vu0k_ast(c, dest, r, fl); return;
    case 0x26: for (int i = 0; i < 4; i++) r[i] = S[i] - c->vi_i; vu0k_ast(c, dest, r, fl); return;
    case 0x27: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * c->vi_i; vu0k_ast(c, dest, r, fl); return;
    case 0x28: for (int i = 0; i < 4; i++) r[i] = S[i] + T[i]; vu0k_ast(c, dest, r, fl); return;
    case 0x29: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] + S[i] * T[i]; vu0k_ast(c, dest, r, fl); return;
    case 0x2A: for (int i = 0; i < 4; i++) r[i] = S[i] * T[i]; vu0k_ast(c, dest, r, fl); return;
    case 0x2C: for (int i = 0; i < 4; i++) r[i] = S[i] - T[i]; vu0k_ast(c, dest, r, fl); return;
    case 0x2D: for (int i = 0; i < 4; i++) r[i] = c->vacc[i] - S[i] * T[i]; vu0k_ast(c, dest, r, fl); return;
    case 0x2E:   // vopmula (always writes the flags)
        r[0] = S[1] * T[2]; r[1] = S[2] * T[0]; r[2] = S[0] * T[1]; r[3] = 0; vu0k_ast(c, 0xE, r, 1); return;
    case 0x2F: return;   // vnop
    case 0x30: for (int i = 0; i < 4; i++) r[i] = S[i]; vu0k_vst(c, ft, dest, r, fl); return;                   // vmove
    case 0x31: r[0] = S[1]; r[1] = S[2]; r[2] = S[3]; r[3] = S[0]; vu0k_vst(c, ft, dest, r, fl); return;      // vmr32
    case 0x38: { int fsf = (w >> 21) & 3, ftf = (w >> 23) & 3; c->vq = fdiv(S[fsf], T[ftf]); return; }       // vdiv
    case 0x39: { int ftf = (w >> 23) & 3; c->vq = sqrtf(fabsf(T[ftf])); return; }                              // vsqrt
    case 0x3A: { int fsf = (w >> 21) & 3, ftf = (w >> 23) & 3; c->vq = fdiv(S[fsf], sqrtf(fabsf(T[ftf]))); return; }   // vrsqrt
    case 0x3B: return;   // vwaitq
    case 0x3C: { int fsf = (w >> 21) & 3; int32_t v; memcpy(&v, &S[fsf], 4); if (ft & 15) c->vi[ft & 15] = (uint16_t)v; return; }   // vmtir
    case 0x3D: { int32_t v = (int16_t)c->vi[fs & 15]; for (int i = 0; i < 4; i++) if ((dest & (8 >> i)) && ft) memcpy(&c->vf[ft][i], &v, 4); return; }   // vmfir
    }
    vu0_op(c, w);   // vlqi/vsqi, random numbers, unknown
}
#define vu0_op(c, w) vu0_op_k(c, w)
#endif
