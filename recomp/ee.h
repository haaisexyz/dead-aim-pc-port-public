// ee.h — contexto do processador principal (EE) para o código recompilado do Dead Aim.
// Port nativo por haaisexyz.
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef union Reg128 {
    struct { int64_t d; int64_t hi64; };
    struct { int32_t w; int32_t w1, w2, w3; };
    struct { uint32_t uw; uint32_t uw1, uw2, uw3; };
    uint64_t ud[2];
    uint32_t u32[4];
    int32_t s32[4];
    uint16_t u16[8];
    int16_t s16[8];
    uint8_t u8[16];
    int8_t s8[16];
} Reg128;

typedef struct Ctx {
    Reg128 r[32];
    int64_t hi, lo, hi1, lo1;
    uint64_t sa;
    union { float f[32]; uint32_t fu[32]; };
    float facc;
    uint32_t fcr31;
    int fcc;
    // VU0 (modo macro)
    float vf[32][4] __attribute__((aligned(16)));
    float vacc[4];
    float vq, vp, vi_i;
    uint32_t vi[16];
    uint32_t vr;          // registrador R (aleatório)
    uint32_t pc;          // usado por syscalls e mensagens
    uint32_t cop0[32];
    int thread;           // thread atual (HLE)
} Ctx;

typedef void (*FuncPtr)(Ctx*);
typedef struct { uint32_t addr, size; FuncPtr fn; } FuncEntry;

// ------------------------------------------------------------------ memória
#define RAM_SIZE (32u * 1024 * 1024)
extern uint8_t* ram;
extern uint8_t spr[16384];        // scratchpad (0x70000000)

uint32_t io_read32(uint32_t a);
void io_write32(uint32_t a, uint32_t v);
void io_write64(uint32_t a, uint64_t v);
void io_write128(uint32_t a, const Reg128* v);

extern uint8_t g_vu0_code[4096], g_vu0_mem[4096], g_vu1_code[16384], g_vu1_mem[16384];
void vu1_sync(void);
static inline uint8_t* host_ptr(uint32_t a)
{
    if ((a & 0xF0000000u) == 0x70000000u) return spr + (a & 0x3FFF);
    if ((a & 0xFFFF0000u) == 0x11000000u)   // memórias dos VUs
    {
        uint32_t o = a & 0xFFFF;
        if (o < 0x4000) return g_vu0_code + (o & 0xFFF);
        if (o < 0x8000) return g_vu0_mem + (o & 0xFFF);
        vu1_sync();   // o VU1 roda em thread própria: espera ele terminar antes do jogo ler/escrever a memória dele
        if (o < 0xC000) return g_vu1_code + (o & 0x3FFF);
        return g_vu1_mem + (o & 0x3FFF);
    }
    if (a < 0x10000000u || (a >= 0x20000000u && a < 0x40000000u) || (a >= 0x80000000u && a < 0xA0000000u))
        return ram + (a & (RAM_SIZE - 1));
    if (a >= 0xA0000000u && a < 0xC0000000u) return ram + (a & (RAM_SIZE - 1));
    return 0;
}

static inline uint8_t rd8(uint32_t a) { uint8_t* p = host_ptr(a); return p ? *p : (uint8_t)io_read32(a); }
static inline uint16_t rd16(uint32_t a) { uint8_t* p = host_ptr(a); uint16_t v; if (p) { memcpy(&v, p, 2); return v; } return (uint16_t)io_read32(a); }
static inline uint32_t rd32(uint32_t a) { uint8_t* p = host_ptr(a); uint32_t v; if (p) { memcpy(&v, p, 4); return v; } return io_read32(a); }
static inline uint64_t rd64(uint32_t a) { uint8_t* p = host_ptr(a); uint64_t v; if (p) { memcpy(&v, p, 8); return v; } return io_read32(a) | ((uint64_t)io_read32(a + 4) << 32); }
static inline void rd128(uint32_t a, Reg128* r) { uint8_t* p = host_ptr(a); if (p) memcpy(r, p, 16); else { for (int i = 0; i < 4; i++) r->u32[i] = io_read32(a + 4 * i); } }
#ifdef RDA_ABI_CHECK
extern uint32_t g_wwatch_lo, g_wwatch_hi; void wwatch_hit(uint32_t a, int n);
#define WWATCH(a, n) do { if ((uint32_t)((a) & 0x1FFFFFF) < g_wwatch_hi && (uint32_t)((a) & 0x1FFFFFF) + (n) > g_wwatch_lo) wwatch_hit(a, n); } while (0)
#else
#define WWATCH(a, n)
#endif
static inline void wr8(uint32_t a, uint8_t v) { WWATCH(a, 1); uint8_t* p = host_ptr(a); if (p) *p = v; else io_write32(a, v); }
static inline void wr16(uint32_t a, uint16_t v) { WWATCH(a, 2); uint8_t* p = host_ptr(a); if (p) memcpy(p, &v, 2); else io_write32(a, v); }
static inline void wr32(uint32_t a, uint32_t v) { WWATCH(a, 4); uint8_t* p = host_ptr(a); if (p) memcpy(p, &v, 4); else io_write32(a, v); }
static inline void wr64(uint32_t a, uint64_t v) { WWATCH(a, 8); uint8_t* p = host_ptr(a); if (p) memcpy(p, &v, 8); else io_write64(a, v); }
static inline void wr128(uint32_t a, const Reg128* r) { WWATCH(a, 16); uint8_t* p = host_ptr(a); if (p) memcpy(p, r, 16); else io_write128(a, r); }

// acessos desalinhados (little-endian)
static inline uint64_t ee_lwl(uint32_t a, uint64_t rt) { uint32_t sh = (a & 3) * 8; uint32_t w = rd32(a & ~3u); uint32_t mask = 0x00FFFFFFu >> sh; return (int64_t)(int32_t)(((uint32_t)rt & mask) | (w << (24 - sh))); }
static inline uint64_t ee_lwr(uint32_t a, uint64_t rt) { uint32_t sh = (a & 3) * 8; uint32_t w = rd32(a & ~3u); uint32_t mask = 0xFFFFFF00u << (24 - sh); uint32_t v = ((uint32_t)rt & mask) | (w >> sh); return sh == 0 ? (uint64_t)(int64_t)(int32_t)v : ((rt & 0xFFFFFFFF00000000ull) | v); }
static inline uint64_t ee_ldl(uint32_t a, uint64_t rt) { uint32_t sh = (a & 7) * 8; uint64_t w = rd64(a & ~7u); uint64_t mask = 0x00FFFFFFFFFFFFFFull >> sh; return (rt & mask) | (w << (56 - sh)); }
static inline uint64_t ee_ldr(uint32_t a, uint64_t rt) { uint32_t sh = (a & 7) * 8; uint64_t w = rd64(a & ~7u); uint64_t mask = sh ? (0xFFFFFFFFFFFFFF00ull << (56 - sh)) : 0; return (rt & mask) | (w >> sh); }
static inline void ee_swl(uint32_t a, uint64_t rt) { uint32_t sh = (a & 3) * 8; uint32_t w = rd32(a & ~3u); uint32_t mask = 0xFFFFFF00u << sh; wr32(a & ~3u, (w & mask) | ((uint32_t)rt >> (24 - sh))); }
static inline void ee_swr(uint32_t a, uint64_t rt) { uint32_t sh = (a & 3) * 8; uint32_t w = rd32(a & ~3u); uint32_t mask = sh ? (0x00FFFFFFu >> (24 - sh)) : 0; wr32(a & ~3u, (w & mask) | ((uint32_t)rt << sh)); }
static inline void ee_sdl(uint32_t a, uint64_t rt) { uint32_t sh = (a & 7) * 8; uint64_t w = rd64(a & ~7u); uint64_t mask = sh == 56 ? 0 : (0xFFFFFFFFFFFFFF00ull << sh); wr64(a & ~7u, (w & mask) | (rt >> (56 - sh))); }
static inline void ee_sdr(uint32_t a, uint64_t rt) { uint32_t sh = (a & 7) * 8; uint64_t w = rd64(a & ~7u); uint64_t mask = sh ? (0x00FFFFFFFFFFFFFFull >> (56 - sh)) : 0; wr64(a & ~7u, (w & mask) | (rt << sh)); }

// ------------------------------------------------------------------ FPU do EE (sem infinito/NaN: satura)
static inline float fclamp(float x) { if (isnan(x) || isinf(x)) return signbit(x) ? -3.4028235e38f : 3.4028235e38f; return x; }
static inline float fdiv(float a, float b) { if (b == 0.0f) return ((signbit(a) ^ signbit(b)) ? -3.4028235e38f : 3.4028235e38f); return fclamp(a / b); }
static inline int32_t f2i(float x) { if (x >= 2147483520.0f) return INT32_MAX; if (x <= -2147483648.0f) return INT32_MIN; return (int32_t)x; }

// rastro das últimas funções executadas (diagnóstico)
extern uint32_t g_trace_ring[256]; extern unsigned g_trace_pos;
extern uint8_t g_cov[1 << 20];
#ifdef RDA_ABI_CHECK   // diagnóstico: s0-s8 e sp precisam voltar iguais ao fim de cada função
void abi_fail(uint32_t fn, int r, uint32_t was, uint32_t now);
extern uint32_t g_abi_watch_fn; extern int32_t g_abi_watch_off;
#define ABI_ENTER(a) const uint32_t abi_fn_ = (a); uint32_t abi_s_[10]; if (abi_fn_ == g_abi_watch_fn) { g_wwatch_lo = (c->r[29].uw + g_abi_watch_off) & 0x1FFFFFF; g_wwatch_hi = g_wwatch_lo + 8; } { static const int rr_[10] = {16,17,18,19,20,21,22,23,29,30}; for (int k_ = 0; k_ < 10; k_++) abi_s_[k_] = c->r[rr_[k_]].uw; }
#define ABI_EXIT do { if (abi_fn_ == g_abi_watch_fn) g_wwatch_hi = 0; static const int rr_[10] = {16,17,18,19,20,21,22,23,29,30}; for (int k_ = 0; k_ < 10; k_++) if (c->r[rr_[k_]].uw != abi_s_[k_]) { abi_fail(abi_fn_, rr_[k_], abi_s_[k_], c->r[rr_[k_]].uw); break; } } while (0)
#else
#define ABI_ENTER(a)
#define ABI_EXIT
#endif
// g_cov = 2: função com gancho dos mods (mods.c mod_gancho), chamado na entrada dela
void mod_gancho(Ctx* c, uint32_t a);
int mod_keep_ammo(Ctx* c);
int mod_pula(Ctx* c, uint32_t a);   // 1: skip this game function (dev mode: frozen enemies)
int mod_replace_gunsight(Ctx* c);
int mod_replace_hud(Ctx* c, unsigned sprite);
void mod_scale_player_step(uint32_t player, uint32_t step);
int mod_keep_shoulder_aim(uint32_t player);
unsigned pc_menu_abre_consume(void);
#define EE_TRACE(a) (g_trace_ring[(g_trace_pos++) & 255] = (a), g_cov[((a) >> 2) & 0xFFFFF] == 2 ? mod_gancho(c, (a)) : (void)(g_cov[((a) >> 2) & 0xFFFFF] = 1))

// ------------------------------------------------------------------ funções nativas (C++ legível, fase 2)
// recomp.py põe NATIVO_GANCHO(endereço) na entrada de cada função traduzida. Quando há versão nativa
// registrada para o endereço (src/nativo/*.cpp), o despachante roda a nativa, ou as duas no teste
// diferencial (recomp/nativo.c). Para as outras funções g_nat_modo é 0: custa um byte lido por chamada.
extern uint8_t g_nat_modo[1 << 20];
extern uint32_t g_nat_bypass;
int nativo_despacha(Ctx* c, uint32_t a);
#define NATIVO_GANCHO(a) do { if (__builtin_expect(g_nat_modo[((a) >> 2) & 0xFFFFF], 0)) { \
        if (g_nat_bypass == (a)) g_nat_bypass = 0; else if (nativo_despacha(c, (a))) return; } } while (0)
// efeitos fora da RAM (syscall, registrador de hardware): o teste diferencial não pode repetir a função
extern volatile unsigned long g_nat_efeitos;

// ------------------------------------------------------------------ serviços do runtime
void ee_call(Ctx* c, uint32_t addr);               // chamada indireta (jalr, jr fora da função)
void ee_syscall(Ctx* c);
void ee_break(Ctx* c, uint32_t pc);
void ee_unknown(Ctx* c, uint32_t pc, const char* op);
uint64_t ee_mfc0(Ctx* c, int reg);
void ee_mtc0(Ctx* c, int reg, uint64_t v);
void vu0_op(Ctx* c, uint32_t insn);
uint32_t vu0_cfc(Ctx* c, int reg);
void vu0_ctc(Ctx* c, int reg, uint32_t v);
void mmi_op(Ctx* c, uint32_t insn);
// flag de diagnóstico lida do ambiente uma vez só (getenv a cada acesso ao hardware custava caro:
// ~16% do tempo da thread do jogo nos filmes, um getenv por escrita em registrador)
#define RDA_ENV(nome) ({ static int rda_env_ = -1; if (rda_env_ < 0) rda_env_ = getenv(nome) != 0; rda_env_; })
static inline void vf0_fix(Ctx* c) { c->vf[0][0] = c->vf[0][1] = c->vf[0][2] = 0; c->vf[0][3] = 1; }
#if !defined(RDA_VU0_SEM_INLINE) && !defined(__cplusplus)
#include "vu0_macro.h"   // VU0 macro instructions compiled in place (constant words)
#endif

#ifdef __cplusplus
}
#endif
