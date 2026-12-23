// ipu.c — o decodificador de imagem do PS2 (IPU), escrito a partir da norma MPEG-2.
// O tocador de vídeo do jogo (biblioteca libmpeg da Sony, já recompilada) conversa com o IPU como
// no console: manda o fluxo de bits pelo canal de DMA toIPU (canal 4), dá comandos (BDEC decodifica
// um macrobloco, VDEC/FDEC leem códigos, CSC converte YCbCr para RGB) e recebe o resultado pelo
// canal fromIPU (canal 3). A compensação de movimento é feita pelo próprio jogo.
// Cada comando roda inteiro quando há bits suficientes; se o fluxo acabar no meio, o comando
// é desfeito e repetido quando chegar mais dados (o jogo vê o IPU "ocupado" enquanto isso).
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <math.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif
#include "ipu_tab.h"
#define LOG(...) fprintf(stderr, __VA_ARGS__)

uint32_t* io_regs(void);                // registradores de E/S (ee_rt.c)
void dmac_raise(int ch);
unsigned long g_ipu_cmds[16];
unsigned long g_ipu_mb, g_ipu_csc_mb, g_ipu_waits;
static char g_ring[64][160]; static int g_ringpos, g_ringon = -1;
#define TR(...) do { if (g_ringon < 0) g_ringon = getenv("RDA_IPURING") ? 1 : 0; if (g_ringon) { snprintf(g_ring[g_ringpos & 63], 160, __VA_ARGS__); g_ringpos++; } } while (0)
static void ring_dump(void) { if (g_ringon != 1) return; for (int i = 0; i < 64; i++) LOG("  | %s", g_ring[(g_ringpos + i) & 63]); g_ringon = 2; }

// ------------------------------------------------------------------ tabelas de decodificação
typedef struct { int16_t v; uint8_t len; } Ent;
typedef struct { int16_t run, level; uint8_t len; } DEnt;
#define LUT_BITS 16
static Ent* lut_mbai; static Ent* lut_mbai1; static Ent* lut_mbt[5]; static Ent* lut_cbp; static Ent* lut_mv; static Ent* lut_dmv;
static Ent* lut_dcl; static Ent* lut_dcc; static DEnt* lut_dct0; static DEnt* lut_dct1;

static Ent* build(const VlcCode* t, const VlcCode* extra)
{
    Ent* l = calloc(1u << LUT_BITS, sizeof(Ent));
    for (int pass = 0; pass < 2; pass++)
        for (const VlcCode* c = pass ? extra : t; c && c->bits; c++)
        {
            int n = (int)strlen(c->bits); uint32_t code = 0;
            for (int i = 0; i < n; i++) code = (code << 1) | (c->bits[i] - '0');
            uint32_t base = code << (LUT_BITS - n);
            for (uint32_t k = 0; k < (1u << (LUT_BITS - n)); k++) { l[base + k].v = (int16_t)c->v; l[base + k].len = (uint8_t)n; }
        }
    return l;
}
static DEnt* build_dct(const DctCode* t)
{
    DEnt* l = calloc(1u << LUT_BITS, sizeof(DEnt));
    for (const DctCode* c = t; c->bits; c++)
    {
        int n = (int)strlen(c->bits); uint32_t code = 0;
        for (int i = 0; i < n; i++) code = (code << 1) | (c->bits[i] - '0');
        uint32_t base = code << (LUT_BITS - n);
        for (uint32_t k = 0; k < (1u << (LUT_BITS - n)); k++) { l[base + k].run = (int16_t)c->run; l[base + k].level = (int16_t)c->level; l[base + k].len = (uint8_t)n; }
    }
    return l;
}
static void tables_init(void)
{
    if (lut_mbai) return;
    lut_mbai = build(T_MBAI, 0); lut_mbai1 = build(T_MBAI, T_MBAI_STUFF);
    lut_mbt[1] = build(T_MBT_I, 0); lut_mbt[2] = build(T_MBT_P, 0); lut_mbt[3] = build(T_MBT_B, 0); lut_mbt[4] = build(T_MBT_D, 0);
    lut_cbp = build(T_CBP, 0); lut_mv = build(T_MV, 0); lut_dmv = build(T_DMV, 0);
    lut_dcl = build(T_DC_LUM, 0); lut_dcc = build(T_DC_CHR, 0);
    lut_dct0 = build_dct(T_DCT0); lut_dct1 = build_dct(T_DCT1);
}

// ------------------------------------------------------------------ fluxo de entrada
static uint8_t* ib; static size_t ilen, icap;   // bytes já trazidos do DMA (a partir do primeiro qword não consumido)
static uint64_t ipos;                            // posição em bits dentro de ib
typedef void* JB[5];
static JB* g_abort;   /* __builtin_setjmp: leve e seguro também no Windows */                         // falta de dados: volta ao início do comando
static int in_soft;                              // leitura sem desfazer (para IPU_TOP)

static void in_push(const uint8_t* p, size_t n)
{
    if (ilen + n > icap) { icap = (ilen + n) * 2 + 4096; ib = realloc(ib, icap); }
    memcpy(ib + ilen, p, n); ilen += n;
}

// endereço de DMA: com o bit 31 ligado é a scratchpad (memória rápida interna do EE)
static inline uint8_t* dma_ptr(uint32_t madr) { return (madr & 0x80000000u) ? host_ptr(0x70000000u | (madr & 0x3FF0u)) : host_ptr(madr & 0x01FFFFF0u); }

// canal 4 (toIPU): traz um qword da memória; 0 se o canal não tem mais nada agora
static int dma4_fetch(void)
{
    uint32_t* io = io_regs();
    uint32_t* r = &io[0xB400 / 4];   // CHCR, MADR(+0x10), QWC(+0x20), TADR(+0x30)
    for (int guard = 0; guard < 64; guard++)
    {
        if (!(r[0] & 0x100)) return 0;
        if (r[8] & 0xFFFF)
        {
            const uint8_t* p = dma_ptr(r[4]);
            uint8_t z[16] = { 0 };
            in_push(p ? p : z, 16);
            TR("fetch %08X qwc=%u\n", r[4], r[8]);
            r[4] += 16; r[8] = (r[8] - 1) & 0xFFFF;
            if (!(r[8] & 0xFFFF))
            {
                int chain = ((r[0] >> 2) & 3) == 1;
                uint32_t tagid = (r[0] >> 28) & 7;
                int irq = (r[0] >> 31) & 1, tie = (r[0] >> 7) & 1;
                if (!chain || tagid == 0 || tagid == 7 || (irq && tie)) { r[0] &= ~0x100u; dmac_raise(4); }
            }
            return 1;
        }
        // QWC = 0: em modo normal acabou; em cadeia, lê a próxima tag
        if (((r[0] >> 2) & 3) != 1) { r[0] &= ~0x100u; dmac_raise(4); return 0; }
        const uint8_t* tp = dma_ptr(r[12]);
        if (!tp) { r[0] &= ~0x100u; dmac_raise(4); return 0; }
        uint64_t tag; memcpy(&tag, tp, 8);
        uint32_t qwc = tag & 0xFFFF, id = (tag >> 28) & 7, addr = (uint32_t)(tag >> 32) & ~15u;
        r[0] = (r[0] & 0xFFFF) | ((uint32_t)(tag >> 16) & 0xFFFF0000u);   // TAG nos bits altos do CHCR
        switch (id)
        {
        case 0: r[4] = addr; r[12] += 16; break;                      // refe
        case 1: r[4] = r[12] + 16; r[12] = r[4] + qwc * 16; break;    // cnt
        case 2: r[4] = r[12] + 16; r[12] = addr; break;               // next
        case 3: case 4: r[4] = addr; r[12] += 16; break;              // ref / refs
        case 7: r[4] = r[12] + 16; break;                             // end
        default: r[4] = r[12] + 16; r[12] = r[4] + qwc * 16; break;   // call/ret: tratados como cnt
        }
        r[8] = qwc;
        if (!qwc && (id == 0 || id == 7)) { r[0] &= ~0x100u; dmac_raise(4); return 0; }
    }
    return 0;
}

static void need(int nbits)
{
    while (ilen * 8 < ipos + (uint64_t)nbits)
    {
        if (!dma4_fetch())
        {
            if (in_soft) { uint8_t z[16] = { 0 }; (void)z; return; }
            __builtin_longjmp(*g_abort, 1);
        }
    }
}
static uint32_t peek(int n)   // n <= 32
{
    need(n);
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
    {
        uint64_t b = ipos + i;
        int bit = (b >> 3) < ilen ? (ib[b >> 3] >> (7 - (b & 7))) & 1 : 0;
        v = (v << 1) | bit;
    }
    return v;
}
static inline void skip(int n) { need(n); ipos += n; }
static inline uint32_t getb(int n) { uint32_t v = peek(n); ipos += n; return v; }
static inline int32_t get_signed(int n) { int32_t v = (int32_t)getb(n); if (v & (1 << (n - 1))) v -= 1 << n; return v; }
static uint32_t peek_lut(void)   // 16 bits para as tabelas (com zeros no fim se o fluxo for curto)
{
    int saved = in_soft; in_soft = 1; uint32_t v = peek(16); in_soft = saved;
    return v;
}
static int vlc(const Ent* l, int* len)
{
    uint32_t c = peek_lut();
    const Ent* e = &l[c];
    if (!e->len && ilen * 8 < ipos + 16) { need(16); c = peek_lut(); e = &l[c]; }   // faltam bits: espera mais dados
    if (!e->len) { *len = 0; return 0; }
    skip(e->len); *len = e->len;
    return e->v;
}

// joga fora os qwords já consumidos
static void compact(void)
{
    size_t q = (size_t)(ipos >> 7) * 16;
    if (q > ilen) q = ilen & ~15u;
    if (q) { memmove(ib, ib + q, ilen - q); ilen -= q; ipos -= (uint64_t)q * 8; }
}

// ------------------------------------------------------------------ saída (canal 3, fromIPU)
static uint8_t* ob; static size_t olen, ocap, ohead;
static void out_push(const void* p, size_t n)
{
    if (olen + n > ocap) { ocap = (olen + n) * 2 + 4096; ob = realloc(ob, ocap); }
    memcpy(ob + olen, p, n); olen += n;
}
static void dma3_drain(void)
{
    uint32_t* io = io_regs();
    uint32_t* r = &io[0xB000 / 4];
    while ((r[0] & 0x100) && (r[8] & 0xFFFF) && olen - ohead >= 16)
    {
        uint8_t* p = dma_ptr(r[4]);
        if (p) memcpy(p, ob + ohead, 16);
        ohead += 16; r[4] += 16; r[8] = (r[8] - 1) & 0xFFFF;
        if (!(r[8] & 0xFFFF)) { r[0] &= ~0x100u; dmac_raise(3); }
    }
    if (ohead == olen) ohead = olen = 0;
    else if (ohead > 65536) { memmove(ob, ob + ohead, olen - ohead); olen -= ohead; ohead = 0; }
}

// ------------------------------------------------------------------ estado do IPU
static uint32_t ctrl;           // bits 16..31 vêm do jogo; 0..15 são estado
static uint32_t cmd_data, top;
static int busy; static uint32_t pending_cmd; static int pending;
static int dc_pred[3];
static uint8_t iq[64], niq[64];
static int th0, th1;
static uint8_t vqclut[32];

static inline int idp(void) { return (ctrl >> 16) & 3; }
static inline int as(void) { return (ctrl >> 20) & 1; }
static inline int ivf(void) { return (ctrl >> 21) & 1; }
static inline int qst(void) { return (ctrl >> 22) & 1; }
static inline int mp1(void) { return (ctrl >> 23) & 1; }
static inline int pct(void) { return (ctrl >> 24) & 7; }

// ------------------------------------------------------------------ IDCT 8x8 (separável, precisão de ponto flutuante)
static float idct_c[8][8];
#ifdef __SSE2__
static float idct_cols[8][8];
#endif
static void idct_init(void)
{
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            idct_c[x][u] = (float)((u ? 0.5 : 0.5 / sqrt(2.0)) * cos((2 * x + 1) * u * M_PI / 16.0));
#ifdef __SSE2__
    for (int u = 0; u < 8; ++u)
        for (int x = 0; x < 8; ++x)
            idct_cols[u][x] = idct_c[x][u];
#endif
}
static void idct(const int blk[64], int out[64])
{
#ifdef __SSE2__
    // Eight pixels per row, keeping the scalar accumulation order and lrintf rounding.
    __m128 tmp[8][2];
    for (int y = 0; y < 8; ++y)
    {
        __m128 lo = _mm_setzero_ps(), hi = _mm_setzero_ps();
        for (int u = 0; u < 8; ++u)
        {
            const __m128 f = _mm_set1_ps((float)blk[y * 8 + u]);
            lo = _mm_add_ps(lo, _mm_mul_ps(f, _mm_loadu_ps(idct_cols[u])));
            hi = _mm_add_ps(hi, _mm_mul_ps(f, _mm_loadu_ps(idct_cols[u] + 4)));
        }
        tmp[y][0] = lo;
        tmp[y][1] = hi;
    }
    for (int y = 0; y < 8; ++y)
    {
        __m128 lo = _mm_setzero_ps(), hi = _mm_setzero_ps();
        for (int v = 0; v < 8; ++v)
        {
            const __m128 c = _mm_set1_ps(idct_c[y][v]);
            lo = _mm_add_ps(lo, _mm_mul_ps(c, tmp[v][0]));
            hi = _mm_add_ps(hi, _mm_mul_ps(c, tmp[v][1]));
        }
        _mm_storeu_si128((__m128i*)(out + y * 8), _mm_cvtps_epi32(lo));
        _mm_storeu_si128((__m128i*)(out + y * 8 + 4), _mm_cvtps_epi32(hi));
    }
#else
    float tmp[64];
    for (int y = 0; y < 8; y++)          // linhas: tmp[y][x] = sum_u c[x][u]*F[y][u]
        for (int x = 0; x < 8; x++)
        {
            float s = 0; for (int u = 0; u < 8; u++) s += idct_c[x][u] * blk[y * 8 + u];
            tmp[y * 8 + x] = s;
        }
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++)
        {
            float s = 0; for (int v = 0; v < 8; v++) s += idct_c[y][v] * tmp[v * 8 + x];
            out[y * 8 + x] = (int)lrintf(s);
        }
#endif
}

// ------------------------------------------------------------------ blocos
static inline int sat12(int v) { return v < -2048 ? -2048 : v > 2047 ? 2047 : v; }

int g_trace;

static int dc_diff(int cc)
{
    int len; int size = vlc(cc ? lut_dcc : lut_dcl, &len);
    if (g_trace) LOG("  dc cc=%d size=%d len=%d @%llu\n", cc, size, len, (unsigned long long)ipos);
    TR("dc cc=%d size=%d len=%d @%llu ilen=%zu\n", cc, size, len, (unsigned long long)ipos, ilen);
    if (!len) return 0;
    if (!size) return 0;
    int d = (int)getb(size);
    if (!(d & (1 << (size - 1)))) d = d - (1 << size) + 1;
    return d;
}

// decodifica os coeficientes de um bloco (já com o DC para intra); devolve 0 em erro
static void block_coefs(int blk[64], int intra, int qscale)
{
    const uint8_t* scan = as() ? SCAN_ALT : SCAN_ZIGZAG;
    const uint8_t* W = intra ? iq : niq;
    const DEnt* tab = (intra && ivf() && !mp1()) ? lut_dct1 : lut_dct0;
    int i = intra ? 1 : 0;
    int first = !intra;
    int sum = blk[0];
    for (;;)
    {
        int run, level, len;
        if (first && peek(1)) { run = 0; level = 1; len = 1; }
        else
        {
            const DEnt* e = &tab[peek_lut()];
            if (!e->len && ilen * 8 < ipos + 16) { need(16); e = &tab[peek_lut()]; }   // faltam bits: espera mais dados
            if (!e->len) { static int k; if (k++ < 10) LOG("[ipu] código DCT inválido\n"); ring_dump(); ctrl |= 1u << 14; return; }
            run = e->run; level = e->level; len = e->len;
        }
        first = 0;
        if (g_trace) LOG("   coef run=%d level=%d len=%d @%llu\n", run, level, len, (unsigned long long)ipos);
        TR(" coef run=%d level=%d len=%d @%llu\n", run, level, len, (unsigned long long)ipos);
        skip(len);
        if (run == 64) break;   // fim de bloco
        int val;
        if (run == 65)          // escape
        {
            run = (int)getb(6);
            i += run;
            if (i >= 64) break;
            int lv;
            if (!mp1()) lv = get_signed(12);
            else { lv = get_signed(8); if (lv == -128) lv = (int)getb(8) - 256; else if (lv == 0) lv = (int)getb(8); }
            int mag = lv < 0 ? -lv : lv;
            if (intra) val = (mag * qscale * W[i]) >> 4; else val = ((2 * mag + 1) * qscale * W[i]) >> 5;
            if (mp1() && val) val = (val - 1) | 1;
            if (lv < 0) val = -val;
        }
        else
        {
            i += run;
            if (i >= 64) { static int k; if (k++ < 5) LOG("[ipu] bloco passou de 64 coeficientes (@%llu)\n", (unsigned long long)ipos); break; }
            if (intra) val = (level * qscale * W[i]) >> 4; else val = ((2 * level + 1) * qscale * W[i]) >> 5;
            if (mp1() && val) val = (val - 1) | 1;
            if (getb(1)) val = -val;
        }
        val = sat12(val);
        blk[scan[i]] = val;
        sum += val;
        i++;
    }
    if (!mp1() && !(sum & 1)) blk[63] ^= 1;   // controle de descasamento (MPEG-2)
}

// ------------------------------------------------------------------ comandos
typedef struct { int16_t Y[16][16]; int16_t Cb[8][8]; int16_t Cr[8][8]; } MB16;

static void end_check(void)
{
    // depois de um macrobloco: se vier um byte zero, alinha e procura um código de início
    int saved = in_soft; in_soft = 0;   // sem dados: o comando espera (e é refeito)
    if (peek(8) == 0)
    {
        ipos = (ipos + 7) & ~7ull;
        for (int guard = 0; guard < 4096; guard++)
        {
            if (ilen * 8 < ipos + 24) { need(24); if (ilen * 8 < ipos + 24) break; }
            uint32_t s = peek(24);
            if (s) { if (s == 1) ctrl |= 1u << 15; else ctrl |= 1u << 14; break; }
            ipos += 8;
        }
    }
    in_soft = saved;
}

static void cmd_bdec(uint32_t v)
{
    int fb = v & 0x3F, qsc = (v >> 16) & 31, dt = (v >> 25) & 1, dcr = (v >> 26) & 1, mbi = (v >> 27) & 1;
    { static long nb; static long lo = -2, hi; if (lo == -2) { const char* e = getenv("RDA_IPUTRACE"); lo = -1; if (e) sscanf(e, "%ld-%ld", &lo, &hi); }
      nb++; TR("BDEC #%ld %08X @%llu ilen=%zu\n", nb, v, (unsigned long long)ipos, ilen); g_trace = (lo >= 0 && nb >= lo && nb <= hi); if (g_trace) LOG("BDEC #%ld %08X @%llu ilen=%zu dc=%d,%d,%d\n", nb, v, (unsigned long long)ipos, ilen, dc_pred[0], dc_pred[1], dc_pred[2]); }
    skip(fb);
    int qscale = qst() ? QSCALE_NONLINEAR[qsc] : qsc << 1;
    if (dcr) dc_pred[0] = dc_pred[1] = dc_pred[2] = 128 << idp();
    ctrl &= ~((1u << 14) | (1u << 15) | (0x3Fu << 8));
    MB16 mb; memset(&mb, 0, sizeof mb);
    int cbp = 0x3F;
    if (!mbi) { int len; cbp = vlc(lut_cbp, &len); if (!len) { ctrl |= 1u << 14; cbp = 0; } }
    for (int b = 0; b < 6; b++)
    {
        if (!(cbp & (0x20 >> b))) continue;
        int blk[64] = { 0 }, px[64];
        if (mbi)
        {
            int cc = b < 4 ? 0 : b - 3;
            dc_pred[cc] += dc_diff(cc);
            blk[0] = dc_pred[cc] << (3 - idp());
        }
        block_coefs(blk, mbi, qscale);
        idct(blk, px);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
            {
                int p = px[y * 8 + x];
                if (mbi) p = p < 0 ? 0 : p > 255 ? 255 : p;
                else p = p < -32768 ? -32768 : p > 32767 ? 32767 : p;
                if (b < 4)
                {
                    int bx = (b & 1) * 8, by;
                    int yy;
                    if (dt) { by = (b >> 1); yy = by + y * 2; }    // DCT por campo: linhas alternadas
                    else { by = (b >> 1) * 8; yy = by + y; }
                    mb.Y[yy][bx + x] = (int16_t)p;
                }
                else if (b == 4) mb.Cb[y][x] = (int16_t)p;
                else mb.Cr[y][x] = (int16_t)p;
            }
    }
    ctrl = (ctrl & ~(0x3Fu << 8)) | ((uint32_t)cbp << 8);
    out_push(&mb, sizeof mb);
    g_ipu_mb++;
    end_check();
}

static void cmd_vdec(uint32_t v)
{
    skip(v & 0x3F);
    int tbl = (v >> 26) & 3, len = 0, val = 0;
    uint32_t data = 0;
    switch (tbl)
    {
    case 0:   // incremento de endereço de macrobloco
        val = vlc(mp1() ? lut_mbai1 : lut_mbai, &len);
        if (!len) data = 0;
        else if (val == 0x23 || val == 0x22) data = (uint32_t)val | (len << 16);
        else data = (uint32_t)val | (len << 16);
        break;
    case 1:   // tipo de macrobloco (conforme o tipo da imagem)
    {
        int t = pct(); if (t < 1 || t > 4) t = 1;
        val = vlc(lut_mbt[t], &len);
        data = len ? ((uint32_t)val | (len << 16)) : 0;
        break;
    }
    case 2:   // código de movimento
    {
        if (peek(1)) { skip(1); data = 0x00010000; break; }
        val = vlc(lut_mv, &len);
        if (!len) { data = 0; break; }
        int s = (int)getb(1);
        int d = s ? -val : val;
        data = ((uint32_t)d & 0xFFFF) | ((uint32_t)len << 16);
        break;
    }
    case 3:   // dmvector
        val = vlc(lut_dmv, &len);
        data = ((uint32_t)val & 0xFFFF) | ((uint32_t)len << 16);
        break;
    }
    cmd_data = data;
    if (data == 0) ctrl |= 1u << 14; else ctrl &= ~(1u << 14);
}

static void csc_one(const uint8_t* mb8, int ofm, int dte, uint8_t* out)
{
    const uint8_t* Y = mb8; const uint8_t* Cb = mb8 + 256; const uint8_t* Cr = mb8 + 320;
    uint32_t rgba[256];
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
        {
            int yy = Y[y * 16 + x] - 16; if (yy < 0) yy = 0;
            int cb = Cb[(y >> 1) * 8 + (x >> 1)] - 128, cr = Cr[(y >> 1) * 8 + (x >> 1)] - 128;
            int lum = (149 * yy) >> 6;                      // 1,164 em 1/64 (resultado em meia escala)
            int r = (lum + ((204 * cr) >> 6) + 1) >> 1;     // 1,596
            int g = (lum + ((-104 * cr) >> 6) + ((-50 * cb) >> 6) + 1) >> 1;   // -0,813 / -0,391
            int b = (lum + ((258 * cb) >> 6) + 1) >> 1;     // 2,016
            r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
            uint32_t a = 0x80;
            if (th0 && r < th0 && g < th0 && b < th0) { r = g = b = 0; a = 0; }
            else if (th1 && r < th1 && g < th1 && b < th1) a = 0x40;
            rgba[y * 16 + x] = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | (a << 24);
        }
    { static int t = -1; if (t < 0) t = getenv("RDA_IPU_CORES") ? 1 : 0; if (t) { static unsigned n; n++; for (int i = 0; i < 256; i++) rgba[i] = 0x80000000u | ((n * 7) & 0xFF) | ((uint32_t)(i & 0xF0) << 8) | ((uint32_t)((i & 15) << 4) << 16); } }
    if (!ofm) { memcpy(out, rgba, 1024); return; }
    static const int dith[4][4] = { { -4, 0, -3, 1 }, { 2, -2, 3, -1 }, { -3, 1, -4, 0 }, { 3, -1, 2, -2 } };
    uint16_t* o = (uint16_t*)out;
    for (int i = 0; i < 256; i++)
    {
        int r = rgba[i] & 0xFF, g = (rgba[i] >> 8) & 0xFF, b = (rgba[i] >> 16) & 0xFF, a = rgba[i] >> 24;
        if (dte) { int d = dith[(i >> 4) & 3][i & 3]; r += d; g += d; b += d; r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b; }
        o[i] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | (a ? 0x8000 : 0));
    }
}

static void cmd_csc(uint32_t v)
{
    int mbc = v & 0x7FF, dte = (v >> 26) & 1, ofm = (v >> 27) & 1;
    // lê todos os macroblocos antes (para poder desfazer sem saída parcial)
    need(mbc * 384 * 8);
    for (int m = 0; m < mbc; m++)
    {
        uint8_t mb8[384];
        for (int i = 0; i < 384; i++) mb8[i] = (uint8_t)getb(8);
        uint8_t out[1024];
        csc_one(mb8, ofm, dte, out);
        out_push(out, ofm ? 512 : 1024);
        g_ipu_csc_mb++;
    }
}

static void cmd_pack(uint32_t v)
{
    int mbc = v & 0x7FF, dte = (v >> 26) & 1, ofm = (v >> 27) & 1;
    need(mbc * 1024 * 8);
    for (int m = 0; m < mbc; m++)
    {
        uint8_t px[1024];
        for (int i = 0; i < 1024; i++) px[i] = (uint8_t)getb(8);
        uint16_t o[256];
        for (int i = 0; i < 256; i++)
        {
            int r = px[i * 4], g = px[i * 4 + 1], b = px[i * 4 + 2], a = px[i * 4 + 3];
            (void)dte;
            o[i] = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | (a ? 0x8000 : 0));
        }
        if (ofm) out_push(o, 512);
        else
        {
            // INDX4: cor mais próxima da tabela VQ (16 cores RGB 5:5:5)
            uint8_t idx[128];
            for (int i = 0; i < 256; i++)
            {
                int best = 0, bd = 1 << 30;
                for (int k = 0; k < 16; k++)
                {
                    uint16_t c; memcpy(&c, vqclut + k * 2, 2);
                    int dr = (o[i] & 31) - (c & 31), dg = ((o[i] >> 5) & 31) - ((c >> 5) & 31), db = ((o[i] >> 10) & 31) - ((c >> 10) & 31);
                    int d = dr * dr + dg * dg + db * db; if (d < bd) { bd = d; best = k; }
                }
                if (i & 1) idx[i >> 1] |= (uint8_t)(best << 4); else idx[i >> 1] = (uint8_t)best;
            }
            out_push(idx, 128);
        }
    }
}

// executa (ou tenta de novo) o comando pendente
static int g_starved; static size_t g_starved_ilen;
uint64_t g_t_ipu; unsigned long g_ipu_tentativas;
int ipu_faminto(void);   // tempo decodificando vídeo (diagnóstico)
static void run_pending_(void);
static void run_pending(void)
{
    if (!pending) return;
    uint64_t t0 = __builtin_ia32_rdtsc(); g_ipu_tentativas++;
    run_pending_();
    g_t_ipu += __builtin_ia32_rdtsc() - t0;
}
static void run_pending_(void)
{
    if (!pending) return;
    // esperando dados: só tenta de novo se chegou algo (evita refazer o comando a cada leitura de registrador)
    if (g_starved && ilen == g_starved_ilen && !(io_regs()[0xB400 / 4] & 0x100)) return;
    g_starved = 0;
    uint32_t v = pending_cmd;
    int code = v >> 28;
    // estado para desfazer
    uint64_t save_ipos = ipos; size_t save_olen = olen; uint32_t save_ctrl = ctrl; int save_dc[3]; memcpy(save_dc, dc_pred, sizeof dc_pred);
    JB jb; JB* prev = g_abort; g_abort = &jb;
    if (__builtin_setjmp(jb))
    {
        ipos = save_ipos; olen = save_olen; ctrl = save_ctrl; memcpy(dc_pred, save_dc, sizeof dc_pred);
        g_abort = prev; busy = 1; g_ipu_waits++; g_starved = 1; g_starved_ilen = ilen; TR("abort -> @%llu\n", (unsigned long long)ipos);
        return;
    }
    switch (code)
    {
    case 0x1: { static int k; if (k++ < 3) LOG("[ipu] IDEC ainda não implementado\n"); skip(v & 0x3F); ctrl |= 1u << 14; break; }
    case 0x2: cmd_bdec(v); break;
    case 0x3: cmd_vdec(v); break;
    case 0x4: skip(v & 0x3F); cmd_data = peek(32); break;   // FDEC: lê 32 bits sem consumir
    case 0x5: skip(v & 0x3F); { uint8_t* m = (v >> 27) & 1 ? niq : iq; for (int i = 0; i < 64; i++) m[i] = (uint8_t)getb(8); } break;   // SETIQ
    case 0x6: for (int i = 0; i < 32; i++) vqclut[i] = (uint8_t)getb(8); break;   // SETVQ
    case 0x7: cmd_csc(v); break;
    case 0x8: cmd_pack(v); break;
    default: break;
    }
    g_abort = prev;
    pending = 0; busy = 0;
    // topo do fluxo (IPU_TOP) depois do comando
    { int s = in_soft; in_soft = 1; top = peek(32); in_soft = s; }
    if (code == 0x4) top = cmd_data;
    compact();
    dma3_drain();
}

int ipu_faminto(void) { return pending && g_starved; }
int ipu_pendente(void) { return pending; }   // comando parado esperando dados do DMA

static void ipu_reset(void)
{
    ctrl = 0; cmd_data = top = 0; busy = pending = 0; ilen = 0; ipos = 0; olen = ohead = 0;
}

// ------------------------------------------------------------------ registradores
static int dbg(void) { static int d = -1; if (d < 0) d = getenv("RDA_IPULOG") ? 1 : 0; return d; }
void ipu_dma_kick(int ch)   // chamado quando o jogo liga o canal 3 ou 4
{
    if (dbg()) { uint32_t* r = &io_regs()[(ch == 3 ? 0xB000 : 0xB400) / 4]; static int k; if (k++ < 300) LOG("[ipulog] DMA%d CHCR=%08X MADR=%08X QWC=%u TADR=%08X\n", ch, r[0], r[4], r[8], r[12]); }
    tables_init();
    if (ch == 3) dma3_drain();
    run_pending();
    if (ch == 3) dma3_drain();
}

void ipu_write(uint32_t a, uint32_t v)
{
    tables_init();
    if (!idct_c[0][0]) idct_init();
    switch (a & 0xF0)
    {
    case 0x00:   // IPU_CMD
    {
        int code = v >> 28;
        g_ipu_cmds[code]++;
        TR("CMD %08X @%llu ilen=%zu\n", v, (unsigned long long)ipos, ilen);
        if (dbg()) { static int k; if (k++ < 3000) LOG("[ipulog] CMD %08X (ipos=%llu ilen=%zu)\n", v, (unsigned long long)ipos, ilen); }
        if (code == 0x0)   // BCLR: limpa a FIFO de entrada; o próximo dado começa no bit BP
        {
            ilen = 0; ipos = v & 0x7F; busy = 0; pending = 0; g_starved = 0;
            break;
        }
        if (code == 0x9) { th0 = v & 0x1FF; th1 = (v >> 16) & 0x1FF; break; }   // SETTH
        pending_cmd = v; pending = 1; busy = 1; g_starved = 0;
        run_pending();
        break;
    }
    case 0x10:   // IPU_CTRL
        if (dbg()) { static int k; if (k++ < 400) LOG("[ipulog] CTRL=%08X\n", v); }
        if (v & (1u << 30)) { ipu_reset(); ctrl = v & 0x0FFF0000u & ~(1u << 30); }
        else ctrl = (ctrl & 0xFFFF) | (v & 0x0FFF0000u);
        break;
    }
}

static uint32_t ctrl_value(void)
{
    if (pending) run_pending();
    uint32_t held = (uint32_t)((ilen * 8 > ipos) ? (ilen / 16) : 0);
    uint32_t fp = held > 2 ? 2 : held, ifc = held - fp; if (ifc > 8) ifc = 8;
    size_t oq = (olen - ohead) / 16; uint32_t ofc = oq > 8 ? 8 : (uint32_t)oq;
    return (ctrl & 0x0FFFFF00u) | ifc | (ofc << 4) | (busy ? 0x80000000u : 0);
}

// traz da DMA (se ela tiver dados) até haver 32 bits depois da posição atual; 1 se há
static int top_enche(void)
{
    while (ilen * 8 < ipos + 32) if (!dma4_fetch()) return 0;
    return 1;
}

uint32_t ipu_read(uint32_t a)
{
    tables_init();
    switch (a & 0xFF)
    {
    case 0x00: if (pending) run_pending(); return cmd_data;
    case 0x04: if (pending) run_pending(); return busy ? 0x80000000u : 0;
    case 0x10: return ctrl_value();
    case 0x14: return 0;
    case 0x20:   // IPU_BP: BP, IFC, FP
    {
        if (pending) run_pending();
        compact();
        uint32_t held = (uint32_t)(ilen / 16);
        uint32_t fp = held > 2 ? 2 : held, ifc = held - fp;
        return (uint32_t)(ipos & 0x7F) | (ifc << 8) | (fp << 16);
    }
    // IPU_TOP (64 bits): 32 bits seguintes do fluxo; o bit 63 (BUSY) diz que ainda não há 32 bits na FIFO.
    // Com BUSY o libmpeg usa só os bits válidos (32 - BP%32) e pede mais dados. Sem ele, o fim do bloco de
    // DMA virava zeros: um "00 00 01 | xx" partido entre dois blocos era lido como 0x00000100 (imagem) no
    // lugar de uma fatia, e o filme parava com "slice_start_code out of range" segundos depois de começar.
    case 0x30: if (pending) run_pending(); top_enche(); { int s = in_soft; in_soft = 1; top = peek(32); in_soft = s; } return top;
    case 0x34: if (pending) run_pending(); return (busy || !top_enche()) ? 0x80000000u : 0;
    }
    return 0;
}

// FIFOs diretas (0x10007000 saída, 0x10007010 entrada)
static uint32_t out_latch[4];
uint32_t ipu_fifo_read(uint32_t a)
{
    if ((a & 0xF) == 0)
    {
        if (pending) run_pending();
        memset(out_latch, 0, 16);
        if (olen - ohead >= 16) { memcpy(out_latch, ob + ohead, 16); ohead += 16; if (ohead == olen) ohead = olen = 0; }
    }
    return out_latch[(a >> 2) & 3];
}
void ipu_fifo_write(const uint8_t* qw)
{
    in_push(qw, 16);
    if (pending) run_pending();
}

void ipu_report(void)
{
    LOG("[ipu] macroblocos BDEC %lu, CSC %lu, esperas por dados %lu | comandos:", g_ipu_mb, g_ipu_csc_mb, g_ipu_waits);
    for (int i = 0; i < 16; i++) if (g_ipu_cmds[i]) LOG(" %X:%lu", i, g_ipu_cmds[i]);
    LOG("\n");
}
