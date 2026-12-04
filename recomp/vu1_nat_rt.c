// vu1_nat_rt.c — escolhe o microprograma do VU1 traduzido para C (vu1_nativo.c) que corresponde ao código
// que está agora na memória de programa do VU1. Se nenhum corresponde, o interpretador roda (mesmo resultado,
// só mais lento). Port nativo do Dead Aim por haaisexyz.
#include "vu.h"
#include <string.h>
typedef struct { uint16_t pc, nr; const uint16_t* r; const uint64_t* w; void (*fn)(VU*, int); } NatProg;
extern const NatProg g_vu1_nat[]; extern const int g_vu1_nat_n;
extern uint32_t g_vu1_code_ver;
unsigned long g_vu1_nat_runs, g_vu1_int_runs;
typedef VuNativeRun NatFn;
static VuNativeLookup native_lookup;

void vu_set_native_lookup(VuNativeLookup lookup)
{
    native_lookup = lookup;
}

NatFn vu1_nativo(const uint8_t* code, int pc)
{
    static uint32_t ver[2048]; static NatFn fn[2048];
    pc &= 2047;
    if (native_lookup)
    {
        NatFn prepared = native_lookup(1, code, pc);
        if (prepared) return prepared;
    }
    if (ver[pc] == g_vu1_code_ver) return fn[pc];
    ver[pc] = g_vu1_code_ver; fn[pc] = 0;
    for (int i = 0; i < g_vu1_nat_n; i++)
    {
        const NatProg* p = &g_vu1_nat[i];
        if (p->pc != pc) continue;
        const uint64_t* w = p->w; int ok = 1;
        for (int k = 0; k < p->nr && ok; k++) { int a = p->r[2 * k], l = p->r[2 * k + 1]; if (memcmp(code + a * 8, w, (size_t)l * 8)) ok = 0; w += l; }
        if (ok) { fn[pc] = p->fn; break; }
    }
    return fn[pc];
}

// ------------------------------------------------------------------ VU0 (thread do jogo)
// O jogo pode reescrever o código do VU0 a qualquer momento (inclusive direto pela CPU), então o programa
// traduzido é conferido contra a memória em toda chamada (poucos KB, custo desprezível).
extern const NatProg g_vu0_nat[]; extern const int g_vu0_nat_n;
unsigned long g_vu0_nat_runs, g_vu0_int_runs;
static int confere(const NatProg* p, const uint8_t* code)
{
    const uint64_t* w = p->w;
    for (int k = 0; k < p->nr; k++) { int a = p->r[2 * k], l = p->r[2 * k + 1]; if (memcmp(code + a * 8, w, (size_t)l * 8)) return 0; w += l; }
    return 1;
}
NatFn vu0_nativo(const uint8_t* code, int pc)
{
    static int ult[512];   // último programa que serviu nesta entrada (+1)
    pc &= 511;
    if (native_lookup)
    {
        NatFn prepared = native_lookup(0, code, pc);
        if (prepared) return prepared;
    }
    int i0 = ult[pc] - 1;
    if (i0 >= 0 && confere(&g_vu0_nat[i0], code)) return g_vu0_nat[i0].fn;
    for (int i = 0; i < g_vu0_nat_n; i++)
        if (g_vu0_nat[i].pc == pc && i != i0 && confere(&g_vu0_nat[i], code)) { ult[pc] = i + 1; return g_vu0_nat[i].fn; }
    return 0;
}
