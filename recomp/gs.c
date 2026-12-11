// gs.c — chip gráfico do PS2 (GS) reimplementado: recebe os pacotes GIF do jogo, guarda a
// memória de vídeo de 4 MB no formato do PS2 e desenha as primitivas (pontos, linhas,
// triângulos e sprites) com textura, paleta, mistura alfa, teste de profundidade e recorte.
// Esta é a versão de referência por software; o backend Direct3D 11 seguirá a mesma lógica.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)

// ------------------------------------------------------------------ memória de vídeo e endereçamento
static uint32_t* vram;   // 4 MB = 1M palavras de 32 bits

static const uint8_t blk32[4][8] = { {0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31} };
static const uint8_t blk16[8][4] = { {0,2,8,10},{1,3,9,11},{4,6,12,14},{5,7,13,15},{16,18,24,26},{17,19,25,27},{20,22,28,30},{21,23,29,31} };
static const uint8_t col32[8][8] = { {0,1,4,5,8,9,12,13},{2,3,6,7,10,11,14,15},{16,17,20,21,24,25,28,29},{18,19,22,23,26,27,30,31},
                                     {32,33,36,37,40,41,44,45},{34,35,38,39,42,43,46,47},{48,49,52,53,56,57,60,61},{50,51,54,55,58,59,62,63} };
static const uint8_t col16[8][16] = {
    {0,2,8,10,16,18,24,26,1,3,9,11,17,19,25,27},{4,6,12,14,20,22,28,30,5,7,13,15,21,23,29,31},
    {32,34,40,42,48,50,56,58,33,35,41,43,49,51,57,59},{36,38,44,46,52,54,60,62,37,39,45,47,53,55,61,63},
    {64,66,72,74,80,82,88,90,65,67,73,75,81,83,89,91},{68,70,76,78,84,86,92,94,69,71,77,79,85,87,93,95},
    {96,98,104,106,112,114,120,122,97,99,105,107,113,115,121,123},{100,102,108,110,116,118,124,126,101,103,109,111,117,119,125,127} };
static uint16_t col8[16][16], col4[16][32];

static void gen_tables(void)
{
    // regra das colunas de 8 e 4 bits (conferida contra o algoritmo de swizzle de 8 bits: 256/256)
    for (int pass = 0; pass < 2; pass++)
    {
        int nx = pass ? 32 : 16, big = pass ? 32 : 16, step = pass ? 8 : 4, rowadd = pass ? 16 : 8, span = pass ? 128 : 64;
        for (int g = 0; g < 4; g++)
            for (int r = 0; r < 4; r++)
                for (int x = 0; x < nx; x++)
                {
                    int rotated = (g % 2 == 0) ? (r >= 2) : (r < 2);
                    int xx = rotated ? (x ^ 4) : x;
                    int v = ((xx % 8) / 2) * big + (xx % 2) * step + (xx / 8) * 2 + (r % 2) * rowadd + (r >= 2 ? 1 : 0);
                    if (pass) col4[g * 4 + r][x] = g * span + v; else col8[g * 4 + r][x] = g * span + v;
                }
    }
}

// endereços: bp em blocos (256 bytes), bw em unidades de 64 pixels
static inline __attribute__((always_inline)) uint32_t addr32(uint32_t bp, uint32_t bw, int x, int y)   // em palavras
{
    uint32_t page = (x >> 6) + (y >> 5) * bw;
    uint32_t block = blk32[(y >> 3) & 3][(x >> 3) & 7];
    return ((page * 32 + bp + block) * 64 + col32[y & 7][x & 7]) & 0xFFFFF;
}
static inline __attribute__((always_inline)) uint32_t addr16(uint32_t bp, uint32_t bw, int x, int y)   // em meias-palavras
{
    uint32_t page = (x >> 6) + (y >> 6) * bw;
    uint32_t block = blk16[(y >> 3) & 7][(x >> 4) & 3];
    return ((page * 32 + bp + block) * 128 + col16[y & 7][x & 15]) & 0x1FFFFF;
}
static inline __attribute__((always_inline)) uint32_t addr8(uint32_t bp, uint32_t bw, int x, int y)    // em bytes
{
    uint32_t page = (x >> 7) + (y >> 6) * (bw >> 1);
    uint32_t block = blk32[(y >> 4) & 3][(x >> 4) & 7];
    return ((page * 32 + bp + block) * 256 + col8[y & 15][x & 15]) & 0x3FFFFF;
}
static inline __attribute__((always_inline)) uint32_t addr4(uint32_t bp, uint32_t bw, int x, int y)    // em nibbles
{
    uint32_t page = (x >> 7) + (y >> 7) * (bw >> 1);
    uint32_t block = blk16[(y >> 4) & 7][(x >> 5) & 3];
    return ((page * 32 + bp + block) * 512 + col4[y & 15][x & 31]) & 0x7FFFFF;
}

enum { PSMCT32 = 0, PSMCT24 = 1, PSMCT16 = 2, PSMCT16S = 10, PSMT8 = 19, PSMT4 = 20, PSMT8H = 27, PSMT4HL = 36, PSMT4HH = 44,
       PSMZ32 = 48, PSMZ24 = 49, PSMZ16 = 50, PSMZ16S = 58 };

static inline __attribute__((always_inline)) uint32_t read_px(uint32_t bp, uint32_t bw, int psm, int x, int y)
{
    switch (psm)
    {
    case PSMCT32: case PSMCT24: case PSMZ32: case PSMZ24: return vram[addr32(bp, bw, x, y)];
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return ((uint16_t*)vram)[addr16(bp, bw, x, y)];
    case PSMT8: return ((uint8_t*)vram)[addr8(bp, bw, x, y)];
    case PSMT4: { uint32_t a = addr4(bp, bw, x, y); return (((uint8_t*)vram)[a >> 1] >> ((a & 1) * 4)) & 15; }
    case PSMT8H: return vram[addr32(bp, bw, x, y)] >> 24;
    case PSMT4HL: return (vram[addr32(bp, bw, x, y)] >> 24) & 15;
    case PSMT4HH: return vram[addr32(bp, bw, x, y)] >> 28;
    }
    return 0;
}
static inline __attribute__((always_inline)) uint32_t read_px_b(const uint32_t* vb, uint32_t bp, uint32_t bw, int psm, int x, int y)   // lê de outra cópia da memória de vídeo
{
    switch (psm)
    {
    case PSMCT32: case PSMCT24: case PSMZ32: case PSMZ24: return vb[addr32(bp, bw, x, y)];
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return ((const uint16_t*)vb)[addr16(bp, bw, x, y)];
    case PSMT8: return ((const uint8_t*)vb)[addr8(bp, bw, x, y)];
    case PSMT4: { uint32_t a = addr4(bp, bw, x, y); return (((const uint8_t*)vb)[a >> 1] >> ((a & 1) * 4)) & 15; }
    case PSMT8H: return vb[addr32(bp, bw, x, y)] >> 24;
    case PSMT4HL: return (vb[addr32(bp, bw, x, y)] >> 24) & 15;
    case PSMT4HH: return vb[addr32(bp, bw, x, y)] >> 28;
    }
    return 0;
}
static inline __attribute__((always_inline)) void write_px(uint32_t bp, uint32_t bw, int psm, int x, int y, uint32_t v)
{
    switch (psm)
    {
    case PSMCT32: case PSMZ32: vram[addr32(bp, bw, x, y)] = v; break;
    case PSMCT24: case PSMZ24: { uint32_t* p = &vram[addr32(bp, bw, x, y)]; *p = (*p & 0xFF000000u) | (v & 0xFFFFFF); break; }
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: ((uint16_t*)vram)[addr16(bp, bw, x, y)] = (uint16_t)v; break;
    case PSMT8: ((uint8_t*)vram)[addr8(bp, bw, x, y)] = (uint8_t)v; break;
    case PSMT4: { uint32_t a = addr4(bp, bw, x, y); uint8_t* p = &((uint8_t*)vram)[a >> 1]; *p = (a & 1) ? (*p & 0x0F) | (v << 4) : (*p & 0xF0) | (v & 15); break; }
    case PSMT8H: { uint32_t* p = &vram[addr32(bp, bw, x, y)]; *p = (*p & 0x00FFFFFF) | (v << 24); break; }
    case PSMT4HL: { uint32_t* p = &vram[addr32(bp, bw, x, y)]; *p = (*p & 0xF0FFFFFF) | ((v & 15) << 24); break; }
    case PSMT4HH: { uint32_t* p = &vram[addr32(bp, bw, x, y)]; *p = (*p & 0x0FFFFFFF) | ((v & 15) << 28); break; }
    }
}

// cor de 16 bits (RGB5A1) -> 32 bits
static inline uint32_t c16to32(uint32_t c, int aem, uint32_t ta0, uint32_t ta1)
{
    uint32_t r = (c & 31) << 3, g = ((c >> 5) & 31) << 3, b = ((c >> 10) & 31) << 3;
    uint32_t a = (c & 0x8000) ? ta1 : ((aem && !(c & 0x7FFF)) ? 0 : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

// ------------------------------------------------------------------ registradores
typedef struct { uint32_t tbp, tbw, psm, tw, th, tcc, tfx, cbp, cpsm, csm, csa, cld; } Tex0;
static struct
{
    uint64_t reg[0x80];
    uint32_t prim, prmode_ctxt;
    uint32_t prim_reg, prmode_reg, ac_desligado;   // PRIM e PRMODE como escritos; PRMODECONT.AC=0 -> atributos vêm do PRMODE
    // vértices
    struct V { float x, y, z, s, t, q, u, v; uint32_t rgba; float fog; } vq[4];
    int nv;
    float q;
    uint32_t rgbaq;
    float s, t; uint32_t u, v;
    // transferência host -> memória de vídeo
    uint32_t dbp, dbw, dpsm, dsax, dsay, rrw, rrh, tx, ty, xdir;
    int xfer;
} gs;

uint64_t gs_priv[0x200];   // registradores privilegiados (0x12000000): PMODE, DISPFB, DISPLAY...
unsigned long g_gs_prims, g_gs_pixels, g_tri_degen, g_tri_ok;

typedef struct { uint64_t reg[0x80]; } RS;   // estado de desenho (cópia dos registradores do GS)
static Tex0 tex0(const RS* st, int ctx)
{
    uint64_t r = st->reg[0x06 + ctx];
    Tex0 t;
    t.tbp = r & 0x3FFF; t.tbw = (r >> 14) & 0x3F; t.psm = (r >> 20) & 0x3F; t.tw = (r >> 26) & 15; t.th = (r >> 30) & 15;
    t.tcc = (r >> 34) & 1; t.tfx = (r >> 35) & 3; t.cbp = (r >> 37) & 0x3FFF; t.cpsm = (r >> 51) & 15; t.csm = (r >> 55) & 1;
    t.csa = (r >> 56) & 31; t.cld = (r >> 61) & 7;
    return t;
}

// ------------------------------------------------------------------ amostragem de textura (com paleta)
static uint32_t clut_entry(const RS* st, const Tex0* t, uint32_t i)
{
    int x, y;
    if (t->psm == PSMT8 || t->psm == PSMT8H) { x = (i & 7) | ((i & 0x10) >> 1); y = ((i & 0x8) >> 3) | ((i & 0xE0) >> 4); }
    else { i += t->csa * 16; x = i & 7; y = (i >> 3) & 1; if (t->csa) { x = (i & 7) | ((i & 0x10) >> 1); y = ((i & 0x8) >> 3) | ((i & 0xE0) >> 4); } }
    uint32_t aem = (st->reg[0x3B] >> 15) & 1, ta0 = st->reg[0x3B] & 0xFF, ta1 = (st->reg[0x3B] >> 32) & 0xFF;
    if (t->cpsm == PSMCT32 || t->cpsm == PSMCT24) return read_px(t->cbp, 1, PSMCT32, x, y);
    return c16to32(read_px(t->cbp, 1, t->cpsm, x, y), aem, ta0, ta1);
}

static uint32_t texel(const RS* st, const Tex0* t, int x, int y, int ctx)
{
    uint64_t clamp = st->reg[0x08 + ctx];
    int w = 1 << t->tw, h = 1 << t->th;
    int wms = clamp & 3, wmt = (clamp >> 2) & 3;
    if (wms == 1) x = x < 0 ? 0 : x >= w ? w - 1 : x; else x &= w - 1;
    if (wmt == 1) y = y < 0 ? 0 : y >= h ? h - 1 : y; else y &= h - 1;
    uint32_t aem = (st->reg[0x3B] >> 15) & 1, ta0 = st->reg[0x3B] & 0xFF, ta1 = (st->reg[0x3B] >> 32) & 0xFF;
    uint32_t v = read_px(t->tbp, t->tbw ? t->tbw : 1, t->psm, x, y);
    switch (t->psm)
    {
    case PSMCT32: return v;
    case PSMCT24: return (v & 0xFFFFFF) | ((aem && !(v & 0xFFFFFF)) ? 0 : ta0 << 24);
    case PSMCT16: case PSMCT16S: return c16to32(v, aem, ta0, ta1);
    default: return clut_entry(st, t, v);
    }
}

// ------------------------------------------------------------------ desenho de um pixel (testes, mistura, escrita)
unsigned long g_px_rej[4];   // diagnóstico: pixels rejeitados (tesoura, teste alfa, teste Z)
// sonda de pixel (RDA_SONDA=x,y; só na reprodução gs_replay, que desenha sem trabalhadores)
static int g_sx = -2, g_sy; static long g_sonda_id; static int g_sonda_tipo; static float g_sonda_v[3][6]; static uint32_t g_sonda_prog;
static void sonda(const RS* st, uint32_t prim, int ctx, uint32_t z, uint32_t c, const char* oque)
{
    uint64_t r6 = st->reg[0x06 + ctx];
    LOG("[sonda] #%ld %s tipo %d prog %u prim=%03X ctx%d cor=%08X z=%u | FRAME=%llX ZBUF=%llX TEST=%llX ALPHA=%llX TEX0=%llX CLAMP=%llX\n", g_sonda_id, oque, g_sonda_tipo, g_sonda_prog, prim, ctx, c, z,
        (unsigned long long)st->reg[0x4C + ctx], (unsigned long long)st->reg[0x4E + ctx], (unsigned long long)st->reg[0x47 + ctx], (unsigned long long)st->reg[0x42 + ctx], (unsigned long long)r6, (unsigned long long)st->reg[0x08 + ctx]);
    for (int k = 0; k < (g_sonda_tipo == 1 ? 3 : g_sonda_tipo == 2 ? 2 : 1); k++) LOG("[sonda]     v%d (%.2f,%.2f) z=%.0f uv=(%.4f,%.4f) q=%.4f\n", k, g_sonda_v[k][0], g_sonda_v[k][1], g_sonda_v[k][2], g_sonda_v[k][3], g_sonda_v[k][4], g_sonda_v[k][5]);
}
// estado de desenho já decodificado (montado uma vez por primitiva/estado, não a cada pixel)
typedef struct
{
    const RS* st; uint64_t ver; uint32_t prim; int ctx, tme, fst;
    uint32_t fbp, fbw, fpsm, fbmsk; int f16;
    uint32_t zbp, zpsm, zmax; int zmsk, ztst;
    int ate, atst; uint32_t aref; int afail;
    int abe, A, B, C, D; uint32_t fix; int fba;
    int sx0, sx1, sy0, sy1;
    Tex0 t; int w, h, wms, wmt, minu, maxu, minv, maxv; uint32_t aem, ta0, ta1; int clut;
    const uint32_t* pal;
} DC;
// paleta (CLUT) decodificada: guardada até mudar a paleta ou chegar um envio novo de textura
typedef struct { uint64_t chave, gen; uint32_t pal[256]; } PalCache;
#ifdef _WIN32
#define TLS __thread   /* __declspec(thread) é ignorado pelo GCC do MinGW: as threads dividiam a mesma variável */
#else
#define TLS __thread
#endif
// área de trabalho de cada thread de desenho, passada direto (sem variáveis por thread: no Windows o
// compilador transforma cada acesso a elas numa chamada de função — várias por pixel)
typedef struct
{
    DC dc;                      // estado decodificado da primitiva atual
    PalCache pal[4]; unsigned pal_rr;
    unsigned long px_local;
    const uint32_t* tbase;      // de onde as texturas são lidas nesta primitiva (memória de vídeo ou a cópia)
    char pad[64];
} Trab;
static Trab g_trab[17];
static void monta_dc(Trab* T, DC* d, const RS* st, uint32_t prim, int ctx, int tme, int fst)
{
    d->st = st; d->ver = st->reg[0x7E]; d->prim = prim; d->ctx = ctx; d->tme = tme; d->fst = fst;
    uint64_t frame = st->reg[0x4C + ctx], zbuf = st->reg[0x4E + ctx], test = st->reg[0x47 + ctx], alpha = st->reg[0x42 + ctx], sc = st->reg[0x40 + ctx];
    d->fbp = (frame & 0x1FF) * 32; d->fbw = (frame >> 16) & 0x3F; d->fpsm = (frame >> 24) & 0x3F; d->fbmsk = (uint32_t)(frame >> 32);
    d->f16 = d->fpsm == PSMCT16 || d->fpsm == PSMCT16S;
    d->zbp = (zbuf & 0x1FF) * 32; d->zpsm = ((zbuf >> 24) & 15) | 0x30; d->zmsk = (zbuf >> 32) & 1;
    d->zmax = d->zpsm >= PSMZ16 ? 0xFFFF : d->zpsm == PSMZ24 ? 0xFFFFFF : 0xFFFFFFFFu;
    d->ztst = ((test >> 16) & 1) ? (int)((test >> 17) & 3) : 1;
    d->ate = test & 1; d->atst = (test >> 1) & 7; d->aref = (test >> 4) & 0xFF; d->afail = (test >> 12) & 3;
    d->abe = (prim >> 6) & 1; d->A = alpha & 3; d->B = (alpha >> 2) & 3; d->C = (alpha >> 4) & 3; d->D = (alpha >> 6) & 3; d->fix = (alpha >> 32) & 0xFF;
    d->fba = st->reg[0x4A + ctx] & 1;
    d->sx0 = sc & 0x7FF; d->sx1 = (sc >> 16) & 0x7FF; d->sy0 = (sc >> 32) & 0x7FF; d->sy1 = (sc >> 48) & 0x7FF;
    if (!tme) return;
    d->t = tex0(st, ctx); d->w = 1 << d->t.tw; d->h = 1 << d->t.th;
    uint64_t clamp = st->reg[0x08 + ctx];
    d->wms = clamp & 3; d->wmt = (clamp >> 2) & 3;
    d->minu = (clamp >> 4) & 0x3FF; d->maxu = (clamp >> 14) & 0x3FF; d->minv = (clamp >> 24) & 0x3FF; d->maxv = (clamp >> 34) & 0x3FF;
    d->aem = (st->reg[0x3B] >> 15) & 1; d->ta0 = st->reg[0x3B] & 0xFF; d->ta1 = (st->reg[0x3B] >> 32) & 0xFF;
    int psm = d->t.psm;
    d->clut = !(psm == PSMCT32 || psm == PSMCT24 || psm == PSMCT16 || psm == PSMCT16S);
    d->pal = 0;
    if (d->clut)
    {
        int n = (psm == PSMT8 || psm == PSMT8H) ? 256 : 16;
        uint64_t chave = ((uint64_t)d->t.cbp) | ((uint64_t)d->t.cpsm << 14) | ((uint64_t)d->t.csa << 18) | ((uint64_t)(n == 256) << 23) | ((uint64_t)d->t.csm << 24)
                       | ((uint64_t)d->aem << 25) | ((uint64_t)d->ta0 << 26) | ((uint64_t)d->ta1 << 34) | (1ull << 63);
        uint64_t gen = st->reg[0x7D];
        for (int k = 0; k < 4; k++) if (T->pal[k].chave == chave && T->pal[k].gen == gen) { d->pal = T->pal[k].pal; return; }
        PalCache* pc = &T->pal[T->pal_rr++ & 3];
        for (int i = 0; i < n; i++) pc->pal[i] = clut_entry(st, &d->t, i);
        pc->chave = chave; pc->gen = gen; d->pal = pc->pal;
    }
}
static inline int envolve(int x, int mode, int size, int mn, int mx)
{
    switch (mode)
    {
    case 0: return x & (size - 1);
    case 1: return x < 0 ? 0 : x >= size ? size - 1 : x;
    case 2: return x < mn ? mn : x > mx ? mx : x;            // REGION_CLAMP
    default: return (x & mn) | mx;                           // REGION_REPEAT
    }
}
static inline uint32_t texel_dc(const Trab* T, const DC* d, int x, int y)
{
    x = envolve(x, d->wms, d->w, d->minu, d->maxu);
    y = envolve(y, d->wmt, d->h, d->minv, d->maxv);
    uint32_t v = read_px_b(T->tbase ? T->tbase : vram, d->t.tbp, d->t.tbw ? d->t.tbw : 1, d->t.psm, x, y);
    switch (d->t.psm)
    {
    case PSMCT32: return v;
    case PSMCT24: return (v & 0xFFFFFF) | ((d->aem && !(v & 0xFFFFFF)) ? 0 : d->ta0 << 24);
    case PSMCT16: case PSMCT16S: return c16to32(v, d->aem, d->ta0, d->ta1);
    default: return d->pal[v & 255];
    }
}
static inline void put_dc(Trab* T, const DC* d, int x, int y, uint32_t z, uint32_t c)
{
    if (x < d->sx0 || x > d->sx1 || y < d->sy0 || y > d->sy1) return;
    uint32_t fbmsk = d->fbmsk;
    uint32_t a = c >> 24;
    if (g_sx != -1) { if (g_sx == -2) { const char* e = getenv("RDA_SONDA"); g_sx = -1; if (e) sscanf(e, "%d,%d", &g_sx, &g_sy); }
                     if (x == g_sx && y == g_sy && (d->fbp / 32) == (gs_priv[0x70 / 8] & 0x1FF)) sonda(d->st, d->prim, d->ctx, z, c, "pixel"); }
    int grava_z = 1, grava_cor = 1, grava_alfa = 1;
    if (d->ate)
    {
        int pass = 1;
        switch (d->atst) { case 0: pass = 0; break; case 2: pass = a < d->aref; break; case 3: pass = a <= d->aref; break; case 4: pass = a == d->aref; break;
                           case 5: pass = a >= d->aref; break; case 6: pass = a > d->aref; break; case 7: pass = a != d->aref; break; }
        if (!pass)
        {
            if (d->afail == 0) return;
            if (d->afail == 1) grava_z = 0;
            else if (d->afail == 2) grava_cor = 0;
            else { grava_z = 0; grava_alfa = 0; }
        }
    }
    if (z > d->zmax) z = d->zmax;
    if (d->ztst == 0) return;
    const uint32_t fbw = d->fbw;
    if (d->zpsm == PSMZ32 || d->zpsm == PSMZ24)
    {   // Z de 32/24 bits: endereço calculado uma vez para ler e gravar (mesmo resultado do caminho geral)
        uint32_t* zp = &vram[addr32(d->zbp, fbw, x, y)];
        if (d->ztst >= 2)
        {
            uint32_t zd = *zp;
            if (d->zpsm == PSMZ24) zd &= 0xFFFFFF;
            if (d->ztst == 2 && z < zd) return;
            if (d->ztst == 3 && z <= zd) return;
        }
        if (!d->zmsk && grava_z) *zp = d->zpsm == PSMZ32 ? z : (*zp & 0xFF000000u) | (z & 0xFFFFFF);
    }
    else
    {
        if (d->ztst >= 2)
        {
            uint32_t zd = read_px(d->zbp, fbw, d->zpsm, x, y);
            if (d->zpsm == PSMZ24) zd &= 0xFFFFFF;
            if (d->ztst == 2 && z < zd) return;
            if (d->ztst == 3 && z <= zd) return;
        }
        if (!d->zmsk && grava_z) write_px(d->zbp, fbw, d->zpsm, x, y, z);
    }
    if (!grava_cor) return;
    uint32_t* cp32 = (d->fpsm == PSMCT32 || d->fpsm == PSMCT24) ? &vram[addr32(d->fbp, fbw, x, y)] : 0;
    const uint32_t dst_bruto = cp32 ? *cp32 : read_px(d->fbp, fbw, d->fpsm, x, y);
    uint32_t dst = d->f16 ? c16to32(dst_bruto, 0, 0x80, 0x80) : dst_bruto;
    if (d->abe)
    {
        uint32_t ac = d->C == 0 ? a : d->C == 1 ? dst >> 24 : d->fix;
        uint32_t out = 0;
        for (int k = 0; k < 24; k += 8)
        {
            int sel[4]; sel[0] = (c >> k) & 255; sel[1] = (dst >> k) & 255; sel[2] = 0; sel[3] = 0;   // A/B/D: 0 = fonte, 1 = destino, 2/3 = zero
            int va = sel[d->A], vb = sel[d->B], vd = sel[d->D];
            int v = ((va - vb) * (int)ac >> 7) + vd;
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            out |= (uint32_t)v << k;
        }
        c = out | (c & 0xFF000000u);
    }
    if (d->fba) c |= 0x80000000u;
    if (d->f16) c = ((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10) | ((c >> 31) << 15);
    if (!grava_alfa) fbmsk |= 0xFF000000u;
    if (d->f16) fbmsk = ((fbmsk >> 3) & 31) | (((fbmsk >> 11) & 31) << 5) | (((fbmsk >> 19) & 31) << 10) | (((fbmsk >> 31) & 1) << 15);
    if (fbmsk) c = (c & ~fbmsk) | (dst_bruto & fbmsk);
    if (cp32) *cp32 = d->fpsm == PSMCT32 ? c : (*cp32 & 0xFF000000u) | (c & 0xFFFFFF);
    else write_px(d->fbp, fbw, d->fpsm, x, y, c);
    if (++T->px_local >= 4096) { __atomic_add_fetch(&g_gs_pixels, T->px_local, __ATOMIC_RELAXED); T->px_local = 0; }
}

// ------------------------------------------------------------------ primitivas
typedef struct { float x, y, z, u, v, q; float r, g, b, a; } PV;

int g_gs_skip;   // pulando o desenho deste quadro (o desenho está atrasado em relação ao jogo)
uint32_t g_gs_fbp_tela = 0xFFFFFFFFu;   // FBP do buffer exibido: só o desenho nele pode ser pulado
// quando o desenho está atrasado, pula só o que vai para a tela; desenho em outras áreas (texturas
// geradas pelo próprio jogo, sombras, efeitos) continua, senão essas texturas ficariam faltando
int g_gs_pressao;   // fila do GS quase cheia
int g_gs_forca;     // este quadro tem que ser desenhado (já pulou 2 seguidos)
static inline int pula_desenho(int ctx) { return !g_gs_forca && (g_gs_skip || g_gs_pressao) && (gs.reg[0x4C + ctx] & 0x1FF) == g_gs_fbp_tela; }
static int g_nodraw = -1;
static inline void shade(Trab* T, const RS* st, uint32_t prim, const PV* p, int ctx, int tme, int fst, int x, int y)
{
    DC* dcp = &T->dc;
    if (dcp->st != st || dcp->ver != st->reg[0x7E] || dcp->prim != prim || dcp->ctx != ctx || dcp->tme != tme || dcp->fst != fst) monta_dc(T, dcp, st, prim, ctx, tme, fst);
    const DC* d = dcp;
    float r = p->r, g = p->g, b = p->b, a = p->a;
    if (tme)
    {
        float u = p->u, v = p->v;
        if (!fst) { u = u / p->q * d->w; v = v / p->q * d->h; }
        uint32_t tc = texel_dc(T, d, (int)floorf(u), (int)floorf(v));
        float tr = tc & 255, tg = (tc >> 8) & 255, tb = (tc >> 16) & 255, ta = tc >> 24;
        if (!d->t.tcc) ta = a;
        switch (d->t.tfx)
        {
        case 0: r = tr * r / 128; g = tg * g / 128; b = tb * b / 128; a = d->t.tcc ? ta * a / 128 : a; break;   // MODULATE
        case 1: r = tr; g = tg; b = tb; a = d->t.tcc ? ta : a; break;                                            // DECAL
        case 2: r = tr * r / 128 + a; g = tg * g / 128 + a; b = tb * b / 128 + a; a = d->t.tcc ? ta + a : a; break;   // HIGHLIGHT
        case 3: r = tr * r / 128 + a; g = tg * g / 128 + a; b = tb * b / 128 + a; a = d->t.tcc ? ta : a; break;   // HIGHLIGHT2
        }
    }
    int ir = r > 255 ? 255 : r < 0 ? 0 : (int)r, ig = g > 255 ? 255 : g < 0 ? 0 : (int)g, ib = b > 255 ? 255 : b < 0 ? 0 : (int)b, ia = a > 255 ? 255 : a < 0 ? 0 : (int)a;
    put_dc(T, d, x, y, (uint32_t)p->z, ir | (ig << 8) | (ib << 16) | ((uint32_t)ia << 24));
}

static inline void scissor_clip(const RS* st, int ctx, int* minx, int* miny, int* maxx, int* maxy)
{
    uint64_t sc = st->reg[0x40 + ctx];
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    if (*minx < sx0) *minx = sx0; if (*maxx > sx1) *maxx = sx1; if (*miny < sy0) *miny = sy0; if (*maxy > sy1) *maxy = sy1;
}

static void raster_sprite(Trab* T, const RS* st, uint32_t prim, const PV* a, const PV* b, int ctx, int tme, int fst, int bk, int bn)
{
    float x0 = a->x < b->x ? a->x : b->x, x1 = a->x < b->x ? b->x : a->x, y0 = a->y < b->y ? a->y : b->y, y1 = a->y < b->y ? b->y : a->y;
    const PV* L = a->x <= b->x ? a : b; const PV* R = L == a ? b : a;
    const PV* Tp = a->y <= b->y ? a : b; const PV* Bt = Tp == a ? b : a;
    // o GS amostra no canto do pixel: cobre x0 <= x < x1 (coordenadas 12.4 depois do XYOFFSET)
    int sx0 = (int)ceilf(x0), sx1 = (int)ceilf(x1) - 1, sy0 = (int)ceilf(y0), sy1 = (int)ceilf(y1) - 1;
    scissor_clip(st, ctx, &sx0, &sy0, &sx1, &sy1);
    for (int y = sy0; y <= sy1; y++)
    {
        if (bn > 1 && ((y >> 3) % bn) != bk) continue;   // linha de outro trabalhador
        for (int x = sx0; x <= sx1; x++)
        {
            PV p = *b;
            float fx = (x1 > x0) ? (x - L->x) / (R->x - L->x) : 0, fy = (y1 > y0) ? (y - Tp->y) / (Bt->y - Tp->y) : 0;
            p.u = L->u + (R->u - L->u) * fx; p.v = Tp->v + (Bt->v - Tp->v) * fy;
            if (!fst) { p.u = (L->u / L->q + (R->u / R->q - L->u / L->q) * fx) * b->q; p.v = (Tp->v / Tp->q + (Bt->v / Bt->q - Tp->v / Tp->q) * fy) * b->q; }
            shade(T, st, prim, &p, ctx, tme, fst, x, y);
        }
    }
}

static void raster_tri(Trab* T, const RS* st, uint32_t prim, const PV* a, const PV* b, const PV* c, int ctx, int tme, int fst, int iip, int bk, int bn)
{
    float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (bk == 0) { extern unsigned long g_tri_degen, g_tri_ok; if (fabsf(area) < 0.5f) g_tri_degen++; else g_tri_ok++; }   // só um trabalhador conta (contador dividido entre threads deixava todas lentas)
    if (fabsf(area) < 1e-6f) return;
    int minx = (int)floorf(fminf(a->x, fminf(b->x, c->x))), maxx = (int)ceilf(fmaxf(a->x, fmaxf(b->x, c->x)));
    int miny = (int)floorf(fminf(a->y, fminf(b->y, c->y))), maxy = (int)ceilf(fmaxf(a->y, fmaxf(b->y, c->y)));
    scissor_clip(st, ctx, &minx, &miny, &maxx, &maxy);
    if (minx > maxx || miny > maxy) return;
    // gradientes (os atributos variam linearmente na tela): calculados uma vez por triângulo
    const double inv = 1.0 / area;
    const double w0dx = (b->y - c->y) * inv, w0dy = (c->x - b->x) * inv, w1dx = (c->y - a->y) * inv, w1dy = (a->x - c->x) * inv;
    #define GRAD(f, dx, dy) const double dx = (a->f - c->f) * w0dx + (b->f - c->f) * w1dx, dy = (a->f - c->f) * w0dy + (b->f - c->f) * w1dy
    GRAD(z, zdx, zdy); GRAD(u, udx, udy); GRAD(v, vdx, vdy); GRAD(q, qdx, qdy);
    GRAD(r, rdx, rdy); GRAD(g, gdx, gdy); GRAD(b, bdx, bdy); GRAD(a, adx, ady);
    #undef GRAD
    const double sg = area > 0 ? 1.0 : -1.0;
    for (int y = miny; y <= maxy; y++)
    {
        if (bn > 1 && ((y >> 3) % bn) != bk) continue;   // linha de outro trabalhador
        const double py = y;
        // pesos no início da linha (x = minx)
        double e0 = ((b->x - minx) * (c->y - py) - (b->y - py) * (c->x - minx)) * inv;
        double e1 = ((c->x - minx) * (a->y - py) - (c->y - py) * (a->x - minx)) * inv;
        double e2 = 1.0 - e0 - e1;
        const double e2dx = -w0dx - w1dx;
        // trecho da linha onde os 3 pesos são >= 0 (resolve as 3 desigualdades lineares)
        double lo = minx, hi = maxx;
        const double ev[3] = { e0, e1, e2 }, dv[3] = { w0dx, w1dx, e2dx };
        int vazio = 0;
        for (int k = 0; k < 3; k++)
        {
            if (dv[k] > 1e-12) { double t = minx - ev[k] / dv[k]; if (t > lo) lo = t; }
            else if (dv[k] < -1e-12) { double t = minx - ev[k] / dv[k]; if (t < hi) hi = t; }
            else if (ev[k] < -1e-9) { vazio = 1; break; }
        }
        if (vazio) continue;
        int x0 = (int)ceil(lo - 1e-7), x1 = (int)floor(hi + 1e-7);
        if (x0 < minx) x0 = minx; if (x1 > maxx) x1 = maxx;
        (void)sg;
        for (int x = x0; x <= x1; x++)
        {
            const double dx = x - minx;
            double w0 = e0 + w0dx * dx, w1 = e1 + w1dx * dx, w2 = 1.0 - w0 - w1;
            if (w0 < -1e-6 || w1 < -1e-6 || w2 < -1e-6) continue;
            PV p;
            double fx = x - c->x, fy = py - c->y;   // atributos relativos ao vértice c
            p.z = (float)(c->z + zdx * fx + zdy * fy);
            p.u = (float)(c->u + udx * fx + udy * fy); p.v = (float)(c->v + vdx * fx + vdy * fy); p.q = (float)(c->q + qdx * fx + qdy * fy);
            if (iip) { p.r = (float)(c->r + rdx * fx + rdy * fy); p.g = (float)(c->g + gdx * fx + gdy * fy); p.b = (float)(c->b + bdx * fx + bdy * fy); p.a = (float)(c->a + adx * fx + ady * fy); }
            else { p.r = c->r; p.g = c->g; p.b = c->b; p.a = c->a; }
            if (p.z < 0) p.z = 0;
            shade(T, st, prim, &p, ctx, tme, fst, x, y);
        }
    }
}


// ------------------------------------------------------------------ desenho em paralelo (todos os núcleos do processador)
// A thread do GS decodifica os pacotes e enfileira as primitivas; cada trabalhador desenha as mesmas
// primitivas, na mesma ordem, mas só nas faixas de 8 linhas que são dele (y/8 % N). Assim cada pixel é
// sempre desenhado pelo mesmo trabalhador, na ordem certa, sem travas.
typedef struct { uint8_t tipo, ctx, tme, fst, iip, sombra; uint16_t faixas; uint32_t prim; const RS* st; PV v[3];
                 volatile int chegou, feito; uint32_t cini, cfim; void* job; } Prim;
// tipo 0 ponto, 1 triângulo, 2 retângulo, 3 BARREIRA: todos os trabalhadores param ali, o último a chegar
// copia [cini, cfim) da memória de vídeo para a cópia-sombra, e todos seguem (a thread do GS não espera)
// faixas: quais trabalhadores têm linhas desta primitiva
static uint32_t* g_vram_sombra;   // cópia da área de tela lida como textura (efeitos que leem a própria tela)
static int g_sombra_ok; static uint32_t g_sombra_ini, g_sombra_fim; static uint64_t g_sombra_ver, g_desenhos_ver;   // a cópia ainda vale?
// área da tela desenhada desde a última cópia (em pixels da tela fbp/fbw/fpsm da cópia): um efeito que lê
// só fora dela pode reaproveitar a cópia (o jogo aplica efeitos em faixas de 64 px; antes cada faixa
// parava todos os trabalhadores e copiava 2,6 MB — 20 vezes por quadro)
static uint32_t g_sombra_fb, g_sombra_fbw, g_sombra_fpsm; static int g_suja_x0, g_suja_y0, g_suja_x1, g_suja_y1;   // vazia: x0 > x1
unsigned long g_n_sombra_copias;
#define QN 65536
#define NST 4096
#define MAXW 16
static Prim* g_q;
static volatile uint64_t g_qh;
static struct { volatile uint64_t t; char pad[56]; } g_qt[MAXW];
struct TTrab { volatile uint64_t v; char pad[56]; } g_t_trab[MAXW];   // tempo desenhando, por trabalhador (diagnóstico)
uint64_t g_t_fila;   // thread do GS esperando espaço na fila dos trabalhadores
static int g_nw = -1;
static RS* g_st; static unsigned g_sti; static int g_st_sujo = 1;
static struct { uint32_t ini, fim; } g_reg_rec[16]; static int g_nreg_rec;   // áreas desenhadas desde a última sincronização
static struct { uint32_t ini, fim; } g_reg_lei[64]; static int g_nreg_lei;   // texturas/paletas lidas por desenhos pendentes
static struct { uint32_t ini, fim; } g_reg_env[16]; static int g_nreg_env;   // envios na fila ainda não gravados
extern void gs_cria_thread(void* (*fn)(void*), void* arg);
extern void gs_cede(int* n);
extern int gs_ncpu(void);

// envio de textura que entrou na fila (tipo 4): os pixels são gravados pelo último trabalhador que chega
// à barreira, na ordem certa em relação aos desenhos. A thread do GS não precisa esperar ninguém.
typedef struct { uint32_t dbp, dbw, psm, dsax, dsay, rrw, rrh, tx, ty, bytes, conf; uint8_t d[]; } XferJob;
static void xfer_grava(XferJob* j);
// desenho pela placa de vídeo (gs_gpu.inc, no fim deste arquivo)
static int g_gl;   // renderizador gsgl (definido mais abaixo)
static int g_replay_gl;   // o arquivo reproduzido foi gravado com o renderizador gsgl
uint32_t gsgl_download(uint8_t* dst, uint32_t bytes);
static int g_gpu; static int g_gpu_mot; static int gpu_tenta(void); static void gpu_flush(void); static void gpu_prim(const Prim* p);
static void gpu_envio(const XferJob* j); static void gpu_copia_sombra(uint32_t ini, uint32_t fim); static void gpu_le(uint32_t ini, uint32_t fim);
static void gpu_escreve_tudo(void); static uintptr_t gpu_esta_thread(void); static uintptr_t g_gpu_thread;
static int gpu_tela(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t dbx, uint32_t dby, int W, int H, uint32_t* out);
static void executa(const Prim* p, int bk, int bn)
{
    Trab* T = &g_trab[bk]; T->tbase = p->sombra ? g_vram_sombra : vram;
    if (g_sx >= 0) { g_sonda_id++; g_sonda_tipo = p->tipo; for (int k = 0; k < 3; k++) { g_sonda_v[k][0] = p->v[k].x; g_sonda_v[k][1] = p->v[k].y; g_sonda_v[k][2] = p->v[k].z; g_sonda_v[k][3] = p->v[k].u; g_sonda_v[k][4] = p->v[k].v; g_sonda_v[k][5] = p->v[k].q; } }
    switch (p->tipo)
    {
    case 0: { int x = (int)p->v[0].x, y = (int)p->v[0].y; if (bn > 1 && ((y >> 3) % bn) != bk) return;
              int sx0 = x, sy0 = y, sx1 = x, sy1 = y; scissor_clip(p->st, p->ctx, &sx0, &sy0, &sx1, &sy1); if (sx0 > sx1 || sy0 > sy1) return;
              shade(T, p->st, p->prim, &p->v[0], p->ctx, p->tme, p->fst, x, y); return; }
    case 1: raster_tri(T, p->st, p->prim, &p->v[0], &p->v[1], &p->v[2], p->ctx, p->tme, p->fst, p->iip, bk, bn); return;
    case 2: raster_sprite(T, p->st, p->prim, &p->v[0], &p->v[1], p->ctx, p->tme, p->fst, bk, bn); return;
    }
}

extern void gs_trab_dorme(int k); extern void gs_trab_acorda(void);
extern volatile int* gs_trab_flag(int k); extern volatile int* gs_trab_ndormindo(void);
static void* trabalhador(void* arg)
{
    int k = (int)(intptr_t)arg, gira = 0;
    uint64_t t = 0;
    volatile int* dorm = gs_trab_flag(k); volatile int* ndorm = gs_trab_ndormindo();
    for (;;)
    {
        uint64_t h = __atomic_load_n(&g_qh, __ATOMIC_ACQUIRE);
        if (t == h)
        {
            if (++gira < 2000) { __builtin_ia32_pause(); continue; }   // ~alguns microssegundos girando
            *dorm = 1; __atomic_add_fetch(ndorm, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&g_qh, __ATOMIC_SEQ_CST) == t) gs_trab_dorme(k);
            *dorm = 0; __atomic_sub_fetch(ndorm, 1, __ATOMIC_SEQ_CST);
            continue;
        }
        gira = 0;
        uint64_t tt0 = __builtin_ia32_rdtsc();
        while (t < h)
        {
            Prim* p = &g_q[t % QN];
            if (p->tipo == 3 || p->tipo == 4)
            {   // barreira: todos terminaram o que vinha antes -> o último copia a área (3) ou grava o envio (4) e libera os outros
                __atomic_store_n(&g_qt[k].t, t, __ATOMIC_RELEASE);
                if (__atomic_add_fetch(&p->chegou, 1, __ATOMIC_ACQ_REL) == g_nw)
                {
                    if (p->tipo == 3) memcpy((uint8_t*)g_vram_sombra + (size_t)p->cini * 256, (uint8_t*)vram + (size_t)p->cini * 256, (size_t)(p->cfim - p->cini) * 256);
                    else { xfer_grava((XferJob*)p->job); free(p->job); }
                    __atomic_store_n(&p->feito, 1, __ATOMIC_RELEASE);
                }
                else { int n = 0; while (!__atomic_load_n(&p->feito, __ATOMIC_ACQUIRE)) gs_cede(&n); }
            }
            else if ((p->faixas >> k) & 1) executa(p, k, g_nw);   // só desenha se a primitiva passa pelas linhas deste trabalhador
            t++;
            if ((t & 15) == 0 || t == h) __atomic_store_n(&g_qt[k].t, t, __ATOMIC_RELEASE);
        }
        g_t_trab[k].v += __builtin_ia32_rdtsc() - tt0;
    }
    return 0;
}

static void raster_inicia(void)
{
    if (g_nw >= 0) return;
    if (g_nodraw < 0) g_nodraw = getenv("RDA_SEM_DESENHO") != 0;
    const char* e = getenv("RDA_THREADS_GS");
    // núcleos lógicos / 2 = núcleos físicos; deixa um núcleo inteiro para o jogo, o VU1 e o GS (as três threads
    // que seguram o ritmo) e usa os outros para desenhar. Ryzen 7 7800X3D (16 lógicos): 7 trabalhadores.
    // com SMT (16 threads no Ryzen 7 7800X3D): 12 trabalhadores, deixando 4 threads para o jogo, o VU1,
    // a thread do GS e a janela/som. Sem SMT ou poucos núcleos: núcleos físicos menos 1.
    int nc = gs_ncpu();
    int n = e ? atoi(e) : nc >= 12 ? nc - 4 : nc / 2 - 1;
    if (n > 14 && !e) n = 14;
    if (n > MAXW) n = MAXW;
    if (n < 2) n = 0;   // poucos núcleos: desenha na própria thread do GS
    if (gpu_tenta())
    {   // desenho pela placa: sem trabalhadores; a "fila" vira lotes para a GPU (g_nw = 1 só para a lógica de ordem)
        g_st = (RS*)calloc(NST, sizeof(RS));
        if (g_st) { g_nw = 1; LOG("[gs] desenho pela placa de vídeo (GPU)\n"); return; }
        g_gpu = 0;
    }
    if (n)
    {
        g_q = (Prim*)calloc(QN, sizeof(Prim)); g_st = (RS*)calloc(NST, sizeof(RS));
        if (!g_q || !g_st) n = 0;
    }
    g_nw = n;
    for (int k = 0; k < n; k++) gs_cria_thread(trabalhador, (void*)(intptr_t)k);
    LOG("[gs] desenho em paralelo: %d trabalhadores (%d núcleos)\n", n, gs_ncpu());
}

// espera os trabalhadores terminarem tudo o que foi enfileirado (antes de mexer na memória de vídeo)
static unsigned long g_n_motivo[8]; static unsigned long g_n_sync, g_n_propria, g_n_sobre; static uint64_t g_t_propria; uint64_t g_t_sync;
extern unsigned long g_n_envio_fila, g_n_pedacos;
void gs_contadores(void) { LOG("[gs] motivos: estados %lu, regiões %lu, envios %lu (na fila %lu), cópias %lu\n", g_n_motivo[0], g_n_motivo[1], g_n_motivo[2], g_n_envio_fila, g_n_motivo[3]); LOG("[gs] sincronizações %lu, desenhos na própria tela %lu (%.1f Mciclos), por sobreposição %lu, espera nas sincronizações %.1f Mciclos\n", g_n_sync, g_n_propria, g_t_propria / 1e6, g_n_sobre, g_t_sync / 1e6); { extern unsigned long g_n_sombra_copias; LOG("[gs] cópias da tela para efeitos: %lu | pedaços de envio na fila: %lu\n", g_n_sombra_copias, g_n_pedacos); { extern unsigned long g_gpu_lotes, g_gpu_envios_n; LOG("[gs] lotes na placa: %lu, envios na placa: %lu\n", g_gpu_lotes, g_gpu_envios_n); } } }
static void job_envia(void);
void raster_sync(void)
{
    if (g_gpu == 1)
    {   // placa: manda o lote pendente (a ordem dentro da placa é garantida); de outra thread não mexe em nada
        if (gpu_esta_thread() != g_gpu_thread) return;
        job_envia(); gpu_flush();
        g_nreg_rec = 0; g_nreg_lei = 0; g_nreg_env = 0; g_n_sync++;
        return;
    }
    job_envia();   // envio acumulado ainda fora da fila: entra antes de esperar
    g_nreg_rec = 0; g_nreg_lei = 0; g_nreg_env = 0; g_n_sync++;
    if (g_nw <= 0) return;
    uint64_t h = g_qh; uint64_t t0 = __builtin_ia32_rdtsc();
    for (int k = 0; k < g_nw; k++) { int n = 0; while (__atomic_load_n(&g_qt[k].t, __ATOMIC_ACQUIRE) < h) gs_cede(&n); }
    g_t_sync += __builtin_ia32_rdtsc() - t0;
}

static const RS* estado_atual(void)
{
    if (g_nw <= 0) return (const RS*)gs.reg;
    if (g_st_sujo)
    {
        g_sti = (g_sti + 1) % NST;
        if (g_sti == 0) { g_n_motivo[0]++; g_gpu_mot = 1; raster_sync(); }   // a fila de estados deu a volta: ninguém pode estar usando os antigos
        memcpy(g_st[g_sti].reg, gs.reg, sizeof gs.reg);
        g_st_sujo = 0;
    }
    return &g_st[g_sti];
}

static int sobrepoe(uint32_t blk)
{
    for (int i = 0; i < g_nreg_rec; i++) if (blk >= g_reg_rec[i].ini && blk < g_reg_rec[i].fim) return 1;
    return 0;
}
static void anota_regiao(uint32_t ini, uint32_t fim)
{   // junta com uma área que já encosta/sobrepõe (as áreas são as linhas de páginas realmente desenhadas)
    for (int i = 0; i < g_nreg_rec; i++)
        if (ini <= g_reg_rec[i].fim && g_reg_rec[i].ini <= fim)
        { if (ini < g_reg_rec[i].ini) g_reg_rec[i].ini = ini; if (fim > g_reg_rec[i].fim) g_reg_rec[i].fim = fim; return; }
    if (g_nreg_rec >= 16) { g_n_motivo[1]++; g_gpu_mot = 2; raster_sync(); }
    g_reg_rec[g_nreg_rec].ini = ini; g_reg_rec[g_nreg_rec].fim = fim; g_nreg_rec++;
}

// tamanho (em blocos de 256 bytes) de uma área de largura bw (x64 px) e altura h, no formato psm
static uint32_t blocos_area(uint32_t bw, uint32_t psm, uint32_t h)
{
    uint32_t pw = 64, ph = 32;
    if (psm == PSMCT16 || psm == PSMCT16S || psm == PSMZ16 || psm == PSMZ16S) ph = 64;
    else if (psm == PSMT8) { pw = 128; ph = 64; }
    else if (psm == PSMT4) { pw = 128; ph = 128; }
    if (!bw) bw = 1;
    return ((bw * 64 + pw - 1) / pw) * ((h + ph - 1) / ph) * 32 + 32;
}
static void anota_leitura(uint32_t ini, uint32_t fim)
{
    for (int i = 0; i < g_nreg_lei; i++) if (g_reg_lei[i].ini == ini) { if (fim > g_reg_lei[i].fim) g_reg_lei[i].fim = fim; return; }
    if (g_nreg_lei >= 64) { g_gpu_mot = 3; raster_sync(); }
    g_reg_lei[g_nreg_lei].ini = ini; g_reg_lei[g_nreg_lei].fim = fim; g_nreg_lei++;
}
// um envio para [ini, fim) precisa esperar os trabalhadores? só se algum desenho pendente lê ou escreve ali
static int envio_conflita(uint32_t ini, uint32_t fim)
{
    for (int i = 0; i < g_nreg_rec; i++) if (ini < g_reg_rec[i].fim && g_reg_rec[i].ini < fim) return 1;
    for (int i = 0; i < g_nreg_lei; i++) if (ini < g_reg_lei[i].fim && g_reg_lei[i].ini < fim) return 1;
    for (int i = 0; i < g_nreg_env; i++) if (ini < g_reg_env[i].fim && g_reg_env[i].ini < fim) return 1;
    return 0;
}

// põe um item na fila dos trabalhadores (espera espaço se ela estiver cheia)
static XferJob* g_job; static uint32_t g_job_cap;   // envio sendo acumulado (pedaços juntos numa entrada só da fila)
static void fila_poe(const Prim* pp)
{
    if (g_job && pp->tipo != 4) job_envia();   // mantém a ordem: o envio pendente entra antes deste item
    if (g_gpu == 1)
    {
        if (pp->tipo <= 2) gpu_prim(pp);
        else if (pp->tipo == 3) gpu_copia_sombra(pp->cini, pp->cfim);
        else if (pp->tipo == 4) { gpu_envio((const XferJob*)pp->job); free(pp->job); }
        return;
    }
    uint64_t h = g_qh;
    static uint64_t min_t;
    if (h - min_t >= QN)
        for (uint64_t tq0 = __builtin_ia32_rdtsc();; )
        {
            uint64_t m = ~0ull; for (int k = 0; k < g_nw; k++) { uint64_t t = __atomic_load_n(&g_qt[k].t, __ATOMIC_ACQUIRE); if (t < m) m = t; }
            min_t = m; if (h - m < QN) { g_t_fila += __builtin_ia32_rdtsc() - tq0; break; }
            int n = 0; gs_cede(&n);
        }
    g_q[h % QN] = *pp;
    __atomic_store_n(&g_qh, h + 1, __ATOMIC_SEQ_CST);
    { static volatile int* nd; if (!nd) nd = gs_trab_ndormindo(); if (__atomic_load_n(nd, __ATOMIC_SEQ_CST)) gs_trab_acorda(); }
}

static void enfileira(int tipo, const PV* a, const PV* b, const PV* c, int ctx, int tme, int fst, int iip)
{
    if (g_nw < 0) raster_inicia();
    if (g_nodraw || pula_desenho(ctx)) return;
    { static int sp = -1; if (sp < 0) sp = getenv("RDA_SO_PARSE") != 0; if (sp) { estado_atual(); return; } }
    Prim p; p.tipo = (uint8_t)tipo; p.ctx = (uint8_t)ctx; p.tme = (uint8_t)tme; p.fst = (uint8_t)fst; p.iip = (uint8_t)iip; p.prim = gs.prim;
    p.v[0] = *a; if (b) p.v[1] = *b; if (c) p.v[2] = *c;
    if (g_nw <= 0) { p.sombra = 0; p.st = (const RS*)gs.reg; executa(&p, 0, 1); return; }
    // textura lida de uma área que os trabalhadores ainda podem estar desenhando: sincroniza antes
    uint64_t fr = gs.reg[0x4C + ctx], zb = gs.reg[0x4E + ctx];
    uint32_t fbw = (fr >> 16) & 0x3F; if (!fbw) fbw = 1;
    // tamanho REAL da área desenhada: largura x altura (tesoura), em páginas de 8 KB (32 blocos).
    // Antes era fbw*1024 blocos (~2,6 MB, quase a memória de vídeo inteira): quase toda textura parecia
    // "estar na tela" e cada uma fazia os trabalhadores pararem — o desenho virava uma thread só.
    uint32_t alt = (uint32_t)((gs.reg[0x40 + ctx] >> 48) & 0x7FF) + 1;
    uint32_t fpsm = (fr >> 24) & 0x3F, zpsm = ((zb >> 24) & 15) | 0x30;
    uint32_t pag_f = (fpsm == PSMCT16 || fpsm == PSMCT16S) ? 64 : 32, pag_z = zpsm >= PSMZ16 ? 64 : 32;
    uint32_t fini = (fr & 0x1FF) * 32, ffim = fini + fbw * ((alt + pag_f - 1) / pag_f) * 32;
    uint32_t zini = (zb & 0x1FF) * 32, zfim = zini + fbw * ((alt + pag_z - 1) / pag_z) * 32;
    if (tme)
    {
        uint64_t t0 = gs.reg[0x06 + ctx];
        uint32_t tbp = t0 & 0x3FFF, cbp = (t0 >> 37) & 0x3FFF;
        if (tbp >= fini && tbp < ffim)
        {   // lê a própria tela (efeitos de imagem): espera os trabalhadores, copia a área lida e todos desenham
            // em paralelo lendo da cópia (antes desenhava numa thread só — dezenas de ms por quadro)
            g_n_propria++;
            if (!g_vram_sombra) g_vram_sombra = (uint32_t*)calloc(1, 4u << 20);
            uint32_t tbw = (t0 >> 14) & 0x3F, th = (t0 >> 30) & 15, tpsm = (t0 >> 20) & 0x3F; if (!tbw) tbw = 1;
            uint32_t ini = tbp < fini ? tbp : fini, fim = tbp + tbw * (((1u << th) + 31) / 32) * 32; if (fim < ffim) fim = ffim;
            // retângulo lido (em pixels da tela), quando dá para saber: coordenadas de texel diretas (fst), a textura
            // começa no início da tela e tem o mesmo leiaute (largura e formato)
            int rast = 0, rx0 = 0, ry0 = 0, rx1 = -1, ry1 = -1;
            if (fst && tbp == fini && tbw == fbw && tpsm == fpsm && (tpsm == PSMCT32 || tpsm == PSMCT24 || tpsm == PSMCT16 || tpsm == PSMCT16S))
            {
                const PV* vv[3] = { a, b, c }; int nv = tipo == 1 ? 3 : tipo == 2 ? 2 : 1;
                float u0 = a->u, u1 = a->u, w0 = a->v, w1 = a->v;
                for (int i = 1; i < nv; i++) { if (vv[i]->u < u0) u0 = vv[i]->u; if (vv[i]->u > u1) u1 = vv[i]->u; if (vv[i]->v < w0) w0 = vv[i]->v; if (vv[i]->v > w1) w1 = vv[i]->v; }
                if (u0 > -4096 && u1 < 4096 && w0 > -4096 && w1 < 4096)
                {
                    // o amostrador lê o texel floor(u) com u entre os extremos dos vértices; sprite: limites exatos,
                    // triângulo: 1 texel de folga para cada lado
                    int f = tipo == 2 ? 0 : 1;
                    rx0 = (int)floorf(u0) - f; ry0 = (int)floorf(w0) - f; rx1 = (int)ceilf(u1) + f; ry1 = (int)ceilf(w1) + f;
                    if (rx0 < 0) rx0 = 0; if (ry0 < 0) ry0 = 0;
                    uint32_t pagh = (tpsm == PSMCT16 || tpsm == PSMCT16S) ? 64 : 32;
                    if (ry1 >= 0 && ry1 < 2048 && (uint32_t)ry1 / pagh < (1u << th) / pagh + 1)
                    {   // copia só as linhas de páginas lidas
                        rast = 1; ini = fini + ((uint32_t)ry0 / pagh) * fbw * 32; fim = fini + ((uint32_t)ry1 / pagh + 1) * fbw * 32;
                    }
                }
            }
            if (fim > 16384) fim = 16384;
            int vale = g_sombra_ok && g_sombra_ver == g_desenhos_ver && ini >= g_sombra_ini && fim <= g_sombra_fim;
            if (vale && g_suja_x0 <= g_suja_x1)
            {   // algo foi desenhado na tela desde a cópia: só serve se o que vamos ler está fora disso
                if (!rast || g_sombra_fb != fini || g_sombra_fbw != fbw || g_sombra_fpsm != fpsm) vale = 0;
                else if (!(rx1 < g_suja_x0 || rx0 > g_suja_x1 || ry1 < g_suja_y0 || ry0 > g_suja_y1)) vale = 0;
            }
            if (!vale)
            {
                Prim bb; memset(&bb, 0, sizeof bb); bb.tipo = 3; bb.cini = ini; bb.cfim = fim; bb.faixas = (uint16_t)((1u << g_nw) - 1);
                fila_poe(&bb); g_n_sombra_copias++;
                g_sombra_ok = 1; g_sombra_ini = ini; g_sombra_fim = fim; g_sombra_ver = g_desenhos_ver;
                g_sombra_fb = fini; g_sombra_fbw = fbw; g_sombra_fpsm = fpsm; g_suja_x0 = 1; g_suja_x1 = 0;
            }
            p.sombra = 1;
            goto enfileira_ja;
        }
        if (sobrepoe(tbp) || sobrepoe(cbp))
        {
            g_n_sobre++; g_gpu_mot = 4;
            { static int k; if (k++ < 25) { LOG("[haz] tbp %u cbp %u tpsm %u | tela fbp %u fbw %u alt %u | áreas:", tbp, cbp, (unsigned)((t0 >> 20) & 0x3F), fini / 32, fbw, alt); for (int i = 0; i < g_nreg_rec; i++) LOG(" [%u,%u)", g_reg_rec[i].ini, g_reg_rec[i].fim); LOG("\n"); } }
            raster_sync();
        }
    }
    p.sombra = 0;
enfileira_ja:
    if (tme)
    {   // anota a textura e a paleta que esta primitiva vai ler (para os envios saberem se podem seguir)
        uint64_t t0 = gs.reg[0x06 + ctx];
        uint32_t tbp = t0 & 0x3FFF, tbw = (t0 >> 14) & 0x3F, tpsm = (t0 >> 20) & 0x3F, th = (t0 >> 30) & 15, cbp = (t0 >> 37) & 0x3FFF;
        anota_leitura(tbp, tbp + blocos_area(tbw, tpsm, 1u << th));
        if (tpsm == PSMT8 || tpsm == PSMT4 || tpsm == PSMT8H || tpsm == PSMT4HL || tpsm == PSMT4HH) anota_leitura(cbp, cbp + 32);
    }
    p.st = estado_atual();
    {   // área realmente gravada: só as linhas de páginas que a primitiva toca (antes: a tela inteira até o fim da
        // tesoura — com tesoura grande cobria quase toda a memória e toda textura parecia "recém-desenhada")
        float my0 = p.v[0].y, my1 = p.v[0].y; int nv = tipo == 1 ? 3 : tipo == 2 ? 2 : 1;
        for (int i = 1; i < nv; i++) { if (p.v[i].y < my0) my0 = p.v[i].y; if (p.v[i].y > my1) my1 = p.v[i].y; }
        uint64_t scr = gs.reg[0x40 + ctx]; int ry0 = (int)((scr >> 32) & 0x7FF), ry1 = (int)((scr >> 48) & 0x7FF);
        int py0 = my0 < -4096 ? -4096 : (int)floorf(my0) - 1, py1 = my1 > 4096 ? 4096 : (int)ceilf(my1) + 1;
        if (py0 < ry0) py0 = ry0; if (py1 > ry1) py1 = ry1;
        if (py0 <= py1)
        {
            anota_regiao(fini + ((uint32_t)py0 / pag_f) * fbw * 32, fini + ((uint32_t)py1 / pag_f + 1) * fbw * 32);
            if ((gs.reg[0x47 + ctx] >> 16) & 1) anota_regiao(zini + ((uint32_t)py0 / pag_z) * fbw * 32, zini + ((uint32_t)py1 / pag_z + 1) * fbw * 32);   // Z só conta se o teste de Z está ligado
        }
    }
    {   // linhas que a primitiva pode tocar (com folga) -> trabalhadores que precisam vê-la
        float y0 = p.v[0].y, y1 = p.v[0].y; int nv = tipo == 1 ? 3 : tipo == 2 ? 2 : 1;
        for (int i = 1; i < nv; i++) { if (p.v[i].y < y0) y0 = p.v[i].y; if (p.v[i].y > y1) y1 = p.v[i].y; }
        uint64_t sc = gs.reg[0x40 + ctx]; int sy0 = (int)((sc >> 32) & 0x7FF), sy1 = (int)((sc >> 48) & 0x7FF);
        int a0 = (int)floorf(y0) - 1, a1 = (int)ceilf(y1) + 1;
        if (tipo == 2) { a0 = (int)floorf(y0 < y1 ? y0 : y1) - 1; a1 = (int)ceilf(y0 > y1 ? y0 : y1) + 1; }
        if (a0 < sy0) a0 = sy0; if (a1 > sy1) a1 = sy1;
        uint32_t m = 0;
        if (a0 > a1) m = 1;   // fora da tesoura: ninguém desenha (um só confere, por segurança)
        else if (((a1 >> 3) - (a0 >> 3) + 1) >= g_nw) m = (1u << g_nw) - 1;
        else for (int b = a0 >> 3; b <= (a1 >> 3); b++) m |= 1u << (b % g_nw);
        p.faixas = (uint16_t)m;
    }
    p.chegou = p.feito = 0;
    fila_poe(&p);
    if (g_sombra_ok)
    {   // este desenho grava dentro da área copiada? mesma tela: só aumenta a área suja; outra coisa: a cópia não vale mais
        if (fini < g_sombra_fim && g_sombra_ini < ffim)
        {
            if (fini == g_sombra_fb && fbw == g_sombra_fbw && fpsm == g_sombra_fpsm)
            {
                float x0 = p.v[0].x, x1 = p.v[0].x, y0 = p.v[0].y, y1 = p.v[0].y; int nv = tipo == 1 ? 3 : tipo == 2 ? 2 : 1;
                for (int i = 1; i < nv; i++) { if (p.v[i].x < x0) x0 = p.v[i].x; if (p.v[i].x > x1) x1 = p.v[i].x; if (p.v[i].y < y0) y0 = p.v[i].y; if (p.v[i].y > y1) y1 = p.v[i].y; }
                uint64_t sc = gs.reg[0x40 + ctx];
                // pixels gravados: sprite cobre ceil(x0)..ceil(x1)-1 (como em raster_sprite); triângulo: com folga
                int ix0, ix1, iy0, iy1;
                if (x0 < -8192) x0 = -8192; if (x1 > 8192) x1 = 8192; if (y0 < -8192) y0 = -8192; if (y1 > 8192) y1 = 8192;
                if (tipo == 2) { ix0 = (int)ceilf(x0); ix1 = (int)ceilf(x1) - 1; iy0 = (int)ceilf(y0); iy1 = (int)ceilf(y1) - 1; }
                else { ix0 = (int)floorf(x0) - 1; ix1 = (int)ceilf(x1) + 1; iy0 = (int)floorf(y0) - 1; iy1 = (int)ceilf(y1) + 1; }
                int sx0 = (int)(sc & 0x7FF), sx1 = (int)((sc >> 16) & 0x7FF), sy0 = (int)((sc >> 32) & 0x7FF), sy1 = (int)((sc >> 48) & 0x7FF);
                if (ix0 < sx0) ix0 = sx0; if (ix1 > sx1) ix1 = sx1; if (iy0 < sy0) iy0 = sy0; if (iy1 > sy1) iy1 = sy1;
                if (ix0 <= ix1 && iy0 <= iy1)
                {
                    if (g_suja_x0 > g_suja_x1) { g_suja_x0 = ix0; g_suja_x1 = ix1; g_suja_y0 = iy0; g_suja_y1 = iy1; }
                    else { if (ix0 < g_suja_x0) g_suja_x0 = ix0; if (ix1 > g_suja_x1) g_suja_x1 = ix1; if (iy0 < g_suja_y0) g_suja_y0 = iy0; if (iy1 > g_suja_y1) g_suja_y1 = iy1; }
                }
            }
            else g_desenhos_ver++;
        }
        if (!((zb >> 32) & 1) && zini < g_sombra_fim && g_sombra_ini < zfim) g_desenhos_ver++;   // grava Z dentro da cópia
    }
}

static int g_gif_path = 3;   // caminho do GIF sendo lido agora (1, 2 ou 3)
static void draw_tri(const PV* a, const PV* b, const PV* c, int ctx, int tme, int fst, int iip)
{
    {   // RDA_TRILOG=N: mostra alguns triângulos depois de N primitivas (diagnóstico)
        static long lim = -2; static int shown; if (lim == -2) { const char* e = getenv("RDA_TRILOG"); lim = e ? atol(e) : -1; }
        if (lim >= 0 && (long)g_gs_prims >= lim && shown < 40 && (a->z > 0 || b->z > 0) && fabsf((b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x)) > 20 && ((g_gs_prims % 7) == 0))
        {
            shown++;
            LOG("[tri] (%.1f,%.1f,z%.0f) (%.1f,%.1f,z%.0f) (%.1f,%.1f,z%.0f) tme=%d ctx=%d | FRAME=%llX ZBUF=%llX TEST=%llX TEX0=%llX PRIM=%X\n",
                a->x, a->y, a->z, b->x, b->y, b->z, c->x, c->y, c->z, tme, ctx,
                (unsigned long long)gs.reg[0x4C + ctx], (unsigned long long)gs.reg[0x4E + ctx], (unsigned long long)gs.reg[0x47 + ctx], (unsigned long long)gs.reg[0x06 + ctx], gs.prim);
        }
    }
    if (0) {   // RDA_TRIFORA=1 (com RDA_GS_SYNC=1): triângulos do VU1 com vértices muito fora da tela, por microprograma
        static int on = -1; if (on < 0) on = getenv("RDA_TRIFORA") != 0;
        if (on && g_gif_path == 1)
        {
            extern uint32_t g_vu1_prog_gs, g_vu1_kick; extern unsigned long g_vsync_count; const uint32_t g_vu1_prog = g_vu1_prog_gs;
            static unsigned long tot[2048], fora[2048]; static unsigned long ult; static int nlog;
            int f = 0; const PV* vv[3] = { a, b, c };
            for (int k = 0; k < 3; k++) if (vv[k]->z >= 8388608.f && vv[k]->z < 16777216.f) f = 1;   // z negativo (24 bits)
            tot[g_vu1_prog & 2047]++; if (f) fora[g_vu1_prog & 2047]++;
            if (f && g_vsync_count > 4000 && nlog < 40) { nlog++; LOG("[fora] v%lu prog %u kick %u: (%.0f,%.0f,%.0f) (%.0f,%.0f,%.0f) (%.0f,%.0f,%.0f) tme=%d prim=%X\n", g_vsync_count, g_vu1_prog, g_vu1_kick, a->x, a->y, a->z, b->x, b->y, b->z, c->x, c->y, c->z, tme, gs.prim); }
            if (g_vsync_count / 600 != ult) { ult = g_vsync_count / 600; LOG("[fora] v%lu por programa (total/fora):", g_vsync_count); for (int i = 0; i < 2048; i++) if (tot[i]) LOG(" %d:%lu/%lu", i, tot[i], fora[i]); LOG("\n"); memset(tot, 0, sizeof tot); memset(fora, 0, sizeof fora); }
        }
    }
    enfileira(1, a, b, c, ctx, tme, fst, iip);
}
static void draw_sprite(const PV* a, const PV* b, int ctx, int tme, int fst) { enfileira(2, a, b, 0, ctx, tme, fst, 0); }
static void draw_point(const PV* a, int ctx, int tme, int fst) { enfileira(0, a, 0, 0, ctx, tme, fst, 0); }

static uint32_t gif_flg_dbg, gif_nreg_dbg; static uint64_t gif_regs_dbg;
static unsigned long g_fbp_hist[512], g_tex_psm_hist[64], g_tme_count, g_type_hist[8];
static void kick(int drawing)
{
    int type = gs.prim & 7, iip = (gs.prim >> 3) & 1, tme = (gs.prim >> 4) & 1, fst = (gs.prim >> 8) & 1, ctx = (gs.prim >> 9) & 1;
    uint64_t ofs = gs.reg[0x18 + ctx];
    float ox = (ofs & 0xFFFF) / 16.0f, oy = ((ofs >> 32) & 0xFFFF) / 16.0f;
    PV v;
    uint64_t xyz = gs.reg[0x7F];   // vértice atual (guardado em write_reg)
    v.x = (xyz & 0xFFFF) / 16.0f - ox; v.y = ((xyz >> 16) & 0xFFFF) / 16.0f - oy; v.z = (float)(uint32_t)(xyz >> 32);
    v.r = gs.rgbaq & 255; v.g = (gs.rgbaq >> 8) & 255; v.b = (gs.rgbaq >> 16) & 255; v.a = gs.rgbaq >> 24;
    v.q = gs.q == 0 ? 1 : gs.q;
    if (fst) { v.u = gs.u / 16.0f; v.v = gs.v / 16.0f; } else { v.u = gs.s; v.v = gs.t; }
    {   // RDA_ACHAR_Z=1 com RDA_GS_SYNC=1: de onde vêm os vértices do mundo 3D (diagnóstico)
        static int on = -1, shown; if (on < 0) on = getenv("RDA_ACHAR_Z") != 0;
        if (on && shown < 3 && v.z > 2.6e8f)
        {
            shown++; extern uint32_t g_dma_cur_addr; extern int g_dma_cur_ch;
            LOG("[acharz] vértice (%.1f,%.1f,%.0f) gif flg=%u nreg=%u regs=%llX | DMA canal %d origem %08X\n", v.x, v.y, v.z, gif_flg_dbg, gif_nreg_dbg, (unsigned long long)gif_regs_dbg, g_dma_cur_ch, g_dma_cur_addr);
            extern uint32_t g_trace_ring[256]; extern unsigned g_trace_pos; LOG("[acharz] funções recentes:"); for (int k = 48; k > 0; k--) LOG(" %X", g_trace_ring[(g_trace_pos - k) & 255]); LOG("\n");
        }
    }
    static PV buf[3]; static int n;
    if (gs.nv == 0) n = 0;
    if (n > 2 || n < 0) { buf[0] = buf[1]; buf[1] = buf[2]; n = 2; }   // fila de vértices nunca passa de 3
    buf[n++] = v; gs.nv++;
    if (!drawing) { if (n > 2) { buf[0] = buf[1]; buf[1] = buf[2]; n = 2; } return; }
    if (drawing && tme && ((gs.reg[0x06 + ctx] >> 20) & 0x3F) == PSMT4 && type == 6 && n == 2)
    {
        static int k; if (k++ < 6)
        {
            Tex0 t = tex0((const RS*)gs.reg, ctx);
            LOG("[gs4] TEX0 tbp=%u tbw=%u tw=%u th=%u tcc=%u tfx=%u cbp=%u cpsm=%u csm=%u csa=%u cld=%u | ALPHA=%llX TEST=%llX FRAME=%llX | v0 (%.1f,%.1f uv %.1f,%.1f) v1 (%.1f,%.1f uv %.1f,%.1f) rgba=%08X fst=%d abe=%d\n",
                t.tbp, t.tbw, t.tw, t.th, t.tcc, t.tfx, t.cbp, t.cpsm, t.csm, t.csa, t.cld, (unsigned long long)gs.reg[0x42 + ctx], (unsigned long long)gs.reg[0x47 + ctx], (unsigned long long)gs.reg[0x4C + ctx],
                buf[0].x, buf[0].y, buf[0].u, buf[0].v, v.x, v.y, v.u, v.v, gs.rgbaq, fst, (gs.prim >> 6) & 1);
            raster_sync(); uint32_t pal[16]; for (int i = 0; i < 16; i++) pal[i] = clut_entry((const RS*)gs.reg, &t, i);
            LOG("[gs4] paleta:"); for (int i = 0; i < 16; i++) LOG(" %08X", pal[i]); LOG("\n");
            int u0 = (int)buf[0].u, v0 = (int)buf[0].v; LOG("[gs4] texels:");
            for (int i = 0; i < 16; i++) LOG(" %X", read_px(t.tbp, t.tbw ? t.tbw : 1, PSMT4, u0 + i * 3, v0 + i)); LOG("\n");
        }
    }
    if (drawing) { uint64_t fr = gs.reg[0x4C + ctx]; g_fbp_hist[fr & 0x1FF]++; g_type_hist[type]++; if (tme) { g_tme_count++; g_tex_psm_hist[(gs.reg[0x06 + ctx] >> 20) & 0x3F]++; } }
    switch (type)
    {
    case 0: draw_point(&v, ctx, tme, fst); n = 0; g_gs_prims++; break;
    case 1: case 2: if (n == 2) { g_gs_prims++; /* linhas: raras no jogo; desenhadas como pontos nas pontas */ draw_point(&buf[1], ctx, tme, fst); if (type == 1) n = 0; else { buf[0] = buf[1]; n = 1; } } break;
    case 3: if (n == 3) { draw_tri(&buf[0], &buf[1], &buf[2], ctx, tme, fst, iip); n = 0; g_gs_prims++; } break;
    case 4: if (n == 3) { draw_tri(&buf[0], &buf[1], &buf[2], ctx, tme, fst, iip); buf[0] = buf[1]; buf[1] = buf[2]; n = 2; g_gs_prims++; } break;
    case 5: if (n == 3) { draw_tri(&buf[0], &buf[1], &buf[2], ctx, tme, fst, iip); buf[1] = buf[2]; n = 2; g_gs_prims++; } break;
    case 6: if (n >= 2) { draw_sprite(&buf[n - 2], &buf[n - 1], ctx, tme, fst); n = 0; g_gs_prims++; } break;
    default: n = 0;
    }
}

// ------------------------------------------------------------------ transferência host -> memória de vídeo (IMAGE)
static unsigned long g_xfer_bytes;
static int g_xfer_sinc;   // já decidiu como fazer este envio
static int g_xfer_fila;   // este envio vai pela fila dos trabalhadores
static int g_xfer_conf = 1;   // (placa) o destino é lido/desenhado por algo pendente
unsigned long g_n_envio_fila, g_n_pedacos;
static inline int xfer_bpp(int psm)
{
    return psm == PSMCT32 || psm == PSMZ32 ? 32 : psm == PSMCT24 || psm == PSMZ24 ? 24 : (psm == PSMCT16 || psm == PSMCT16S || psm >= PSMZ16) ? 16 : (psm == PSMT8 || psm == PSMT8H) ? 8 : 4;
}
// grava os pixels de um pedaço de envio a partir da posição (tx, ty); devolve a posição final
static void xfer_pixels(uint32_t dbp, uint32_t dbw, int psm, uint32_t dsax, uint32_t dsay, uint32_t rrw, uint32_t rrh,
                        uint32_t* ptx, uint32_t* pty, const uint8_t* d, uint32_t bytes, int grava)
{
    int bpp = xfer_bpp(psm);
    uint32_t bits = bytes * 8, pos = 0, tx = *ptx, ty = *pty;
    if (!dbw) dbw = 1;
    if (!grava)
    {   // só avança a posição (o envio será gravado depois, pela fila)
        uint64_t n = bits / bpp, rest = rrw ? (uint64_t)(rrh - ty) * rrw - tx : 0;
        if (ty >= rrh) n = 0; else if (n > rest) n = rest;
        uint64_t lin = tx + n; *pty = ty + (uint32_t)(lin / rrw); *ptx = (uint32_t)(lin % rrw);
        return;
    }
    while (pos + bpp <= bits && ty < rrh)
    {
        uint32_t v;
        if (bpp == 32) { memcpy(&v, d + pos / 8, 4); }
        else if (bpp == 24) { v = d[pos / 8] | (d[pos / 8 + 1] << 8) | (d[pos / 8 + 2] << 16); }
        else if (bpp == 16) { uint16_t h; memcpy(&h, d + pos / 8, 2); v = h; }
        else if (bpp == 8) v = d[pos / 8];
        else v = (d[pos / 8] >> (pos & 4)) & 15;
        write_px(dbp, dbw, psm, dsax + tx, dsay + ty, v);
        pos += bpp;
        if (++tx >= rrw) { tx = 0; ty++; }
    }
    *ptx = tx; *pty = ty;
}
static void xfer_grava(XferJob* j)
{
    uint32_t tx = j->tx, ty = j->ty;
    xfer_pixels(j->dbp, j->dbw, (int)j->psm, j->dsax, j->dsay, j->rrw, j->rrh, &tx, &ty, j->d, j->bytes, 1);
}
static void job_envia(void)
{
    if (!g_job) return;
    XferJob* j = g_job; g_job = 0;
    if (!j->bytes) { free(j); return; }
    Prim b; memset(&b, 0, sizeof b); b.tipo = 4; b.job = j; b.faixas = (uint16_t)((1u << g_nw) - 1);
    fila_poe(&b); g_n_pedacos++;
    g_desenhos_ver++;
}
static void xfer_data(const uint8_t* d, uint32_t bytes)
{
    if (!gs.xfer) { g_xfer_bytes += bytes; return; }
    if (!g_xfer_sinc)
    {   // o destino está sendo lido ou desenhado por algo pendente? então o envio entra na fila, na ordem,
        // em vez de parar a thread do GS esperando os trabalhadores (eram ~16 paradas por quadro)
        uint32_t fim = gs.dbp + blocos_area(gs.dbw, gs.dpsm, gs.dsay + gs.rrh);
        g_xfer_fila = 0;
        if (g_gpu == 1) { g_xfer_fila = 1; g_xfer_conf = envio_conflita(gs.dbp, fim); }   // placa: todo envio vai para a placa; só espera os desenhos pendentes se mexe no que eles usam
        else if (g_nw > 0 && envio_conflita(gs.dbp, fim))
        {
            static int modo = -1; if (modo < 0) modo = getenv("RDA_ENVIO_ESPERA") == 0;   // RDA_ENVIO_ESPERA=1: jeito antigo
            if (modo)
            {   // os desenhos que vierem depois leem a textura depois da barreira (sem parada); outro envio direto
                // para a mesma área precisa esperar este (lista própria, não conta como desenho pendente)
                g_xfer_fila = 1; g_n_envio_fila++;
                if (g_nreg_env >= 16) raster_sync();
                g_reg_env[g_nreg_env].ini = gs.dbp; g_reg_env[g_nreg_env].fim = fim; g_nreg_env++;
            }
            else { g_n_motivo[2]++; raster_sync(); }
        }
        g_xfer_sinc = 1;
    }
    if (g_xfer_fila)
    {
        if (gs.ty >= gs.rrh || !gs.rrw) return;
        int bpp = xfer_bpp(gs.dpsm);
        uint32_t util = (uint32_t)(((uint64_t)bytes * 8 / bpp) * bpp / 8);   // como no envio direto: sobra de pixel no fim do pedaço é descartada
        if (!g_job)
        {
            g_job_cap = util > 65536 ? util * 2 : 65536;
            g_job = (XferJob*)malloc(sizeof(XferJob) + g_job_cap);
            if (!g_job) { raster_sync(); g_xfer_fila = 0; goto direto; }
            g_job->dbp = gs.dbp; g_job->dbw = gs.dbw; g_job->psm = gs.dpsm; g_job->dsax = gs.dsax; g_job->dsay = gs.dsay; g_job->rrw = gs.rrw; g_job->rrh = gs.rrh;
            g_job->tx = gs.tx; g_job->ty = gs.ty; g_job->bytes = 0; g_job->conf = g_gpu == 1 ? (uint32_t)g_xfer_conf : 1;
        }
        if (g_job->bytes + util > g_job_cap)
        {
            uint32_t nc = (g_job->bytes + util) * 2;
            XferJob* nj = (XferJob*)realloc(g_job, sizeof(XferJob) + nc);
            if (!nj) { job_envia(); raster_sync(); g_xfer_fila = 0; goto direto; }
            g_job = nj; g_job_cap = nc;
        }
        memcpy(g_job->d + g_job->bytes, d, util); g_job->bytes += util;
        uint32_t tx = gs.tx, ty = gs.ty;
        xfer_pixels(gs.dbp, gs.dbw, gs.dpsm, gs.dsax, gs.dsay, gs.rrw, gs.rrh, &tx, &ty, d, bytes, 0);
        gs.tx = tx; gs.ty = ty;
        if (gs.ty >= gs.rrh) { gs.xfer = 0; job_envia(); }
        return;
    }
direto:;
    int psm = gs.dpsm;
    { uint32_t tx = gs.tx, ty = gs.ty; xfer_pixels(gs.dbp, gs.dbw, psm, gs.dsax, gs.dsay, gs.rrw, gs.rrh, &tx, &ty, d, bytes, 1); gs.tx = tx; gs.ty = ty; }
    if (gs.ty >= gs.rrh && gs.xfer)
    {
        gs.xfer = 0;
        if (psm == PSMT4) { static int k; if (k++ < 4) { int nz = 0; for (uint32_t y = 0; y < gs.rrh; y++) for (uint32_t x = 0; x < gs.rrw; x++) nz += read_px(gs.dbp, gs.dbw, psm, gs.dsax + x, gs.dsay + y) != 0; LOG("[gsx] fim do envio 4 bits: %d de %u pixels não-zero\n", nz, gs.rrw * gs.rrh); } }
    }
}


static uint64_t g_taglog[4][16][2]; static uint32_t g_taglog_a[4][16]; static unsigned g_taglog_n[4];
// ------------------------------------------------------------------ memória de vídeo -> EE (download)
static struct { int on; uint32_t sbp, sbw, spsm, sx, sy, w, h, x, y; } g_dl;
// chamado pela thread do jogo (com a thread do GS parada em gs_sync): entrega os pixels pedidos
uint32_t gs_download(uint8_t* dst, uint32_t bytes)
{
    if (g_gl == 1) return gsgl_download(dst, bytes);
    raster_sync();
    memset(dst, 0, bytes);
    if (!g_dl.on || !vram) return 0;
    int psm = g_dl.spsm;
    int bpp = psm == PSMCT32 || psm == PSMZ32 ? 32 : psm == PSMCT24 || psm == PSMZ24 ? 24 : (psm == PSMCT16 || psm == PSMCT16S || psm >= PSMZ16) ? 16 : (psm == PSMT8 || psm == PSMT8H) ? 8 : 4;
    uint64_t bits = (uint64_t)bytes * 8, pos = 0;
    while (pos + bpp <= bits && g_dl.y < g_dl.h)
    {
        uint32_t v = read_px(g_dl.sbp, g_dl.sbw ? g_dl.sbw : 1, psm, g_dl.sx + g_dl.x, g_dl.sy + g_dl.y);
        uint32_t o = (uint32_t)(pos / 8);
        if (bpp == 32) memcpy(dst + o, &v, 4);
        else if (bpp == 24) { dst[o] = v; dst[o + 1] = v >> 8; dst[o + 2] = v >> 16; }
        else if (bpp == 16) { uint16_t h = (uint16_t)v; memcpy(dst + o, &h, 2); }
        else if (bpp == 8) dst[o] = (uint8_t)v;
        else dst[o] |= (uint8_t)((v & 15) << (pos & 4));
        pos += bpp;
        if (++g_dl.x >= g_dl.w) { g_dl.x = 0; g_dl.y++; }
    }
    if (g_dl.y >= g_dl.h) g_dl.on = 0;
    return (uint32_t)(pos / 8);
}

// ------------------------------------------------------------------ escrita de registradores
// atributos de desenho (sombreamento, textura, transparência, contexto...): vêm do PRIM, a não ser que o
// jogo desligue PRMODECONT.AC — aí vêm do PRMODE. Escrever PRMODE com AC=1 NÃO muda nada no desenho.
static inline void prim_efetivo(void)
{
    gs.prim = (gs.prim_reg & 7u) | ((gs.ac_desligado ? gs.prmode_reg : gs.prim_reg) & 0x7F8u);
}
static void write_reg(int r, uint64_t v)
{
    switch (r)
    {
    case 0x00: gs.prim_reg = (uint32_t)v & 0x7FF; prim_efetivo(); gs.nv = 0; break;      // PRIM
    case 0x01: gs.rgbaq = (uint32_t)v; { uint32_t qq = v >> 32; memcpy(&gs.q, &qq, 4); } break;   // RGBAQ
    case 0x02: { uint32_t a = (uint32_t)v, b = v >> 32; memcpy(&gs.s, &a, 4); memcpy(&gs.t, &b, 4); } break;   // ST
    case 0x03: gs.u = v & 0x3FFF; gs.v = (v >> 16) & 0x3FFF; break;                    // UV
    case 0x04: case 0x0C: gs.reg[0x7F] = (v & 0xFFFFFFFF) | ((v >> 32 & 0xFFFFFF) << 32); kick(r == 0x04); break;   // XYZF2 / XYZF3
    case 0x05: case 0x0D: gs.reg[0x7F] = v; kick(r == 0x05); break;                        // XYZ2 / XYZ3
    case 0x1A: gs.ac_desligado = !(v & 1); prim_efetivo(); { static int k; if (k++ < 5) LOG("[gs] PRMODECONT AC=%d\n", (int)(v & 1)); } break;   // PRMODECONT
    case 0x1B: gs.prmode_reg = (uint32_t)v & 0x7F8u; prim_efetivo(); { static int k; if (k++ < 5) LOG("[gs] PRMODE %03X (AC=%d)\n", (unsigned)(v & 0x7F8), !gs.ac_desligado); } break;   // PRMODE
    case 0x50:   // BITBLTBUF
        gs.dbp = (v >> 32) & 0x3FFF; gs.dbw = (v >> 48) & 0x3F; gs.dpsm = (v >> 56) & 0x3F; break;
    case 0x51: gs.dsax = (v >> 32) & 0x7FF; gs.dsay = (v >> 48) & 0x7FF; break;          // TRXPOS
    case 0x52: gs.rrw = v & 0xFFF; gs.rrh = (v >> 32) & 0xFFF; break;                     // TRXREG
    case 0x53:   // TRXDIR
        if ((v & 3) == 0)
        {
            job_envia(); gs.xfer = 1; gs.tx = gs.ty = 0; g_xfer_sinc = 0; gs.reg[0x7D]++; g_desenhos_ver++;   // 0x7D: geração dos envios (invalida paletas guardadas)
            static int k; if (k++ < 40) LOG("[gsx] envio: dbp=%u dbw=%u dpsm=%u pos=(%u,%u) tam=%ux%u\n", gs.dbp, gs.dbw, gs.dpsm, gs.dsax, gs.dsay, gs.rrw, gs.rrh);
            if (RDA_ENV("RDA_GIFLOG") && (gs.dpsm == 17 || gs.dbw > 32))
            {
                static int k3; if (k3++ < 2) { LOG("[giflog] BITBLTBUF estranho no PATH%d; últimos GIFtags:\n", g_gif_path);
                for (int t = 16; t > 0; t--) { unsigned j = (g_taglog_n[g_gif_path] - t) & 15; LOG("   tag %016llX %016llX (EE %08X)\n", (unsigned long long)g_taglog[g_gif_path][j][0], (unsigned long long)g_taglog[g_gif_path][j][1], g_taglog_a[g_gif_path][j]); }
                LOG("[giflog] RAM em 0x0087DDD0:"); for (int q = 0; q < 12; q++) LOG(" %016llX", (unsigned long long)rd64(0x0087DDB0 + q * 8)); LOG("\n");
                LOG("[giflog] SPR em 0x70001DD0:"); for (int q = 0; q < 12; q++) LOG(" %016llX", (unsigned long long)rd64(0x70001DB0 + q * 8)); LOG("\n"); }
            }
            { static int k2; extern unsigned long g_vsync_count; if (gs.dbp >= 2560 && gs.dbp < 7360 && k2++ < 40) LOG("[gsx] envio na área da tela! v%lu dbp=%u dbw=%u dpsm=%u pos=(%u,%u) tam=%ux%u path%d\n", g_vsync_count, gs.dbp, gs.dbw, gs.dpsm, gs.dsax, gs.dsay, gs.rrw, gs.rrh, g_gif_path); }
        }
        else if ((v & 3) == 1)   // memória de vídeo -> EE (o jogo lê depois pelo DMA do VIF1 em sentido inverso)
        {
            uint64_t bb = gs.reg[0x50], tp = gs.reg[0x51];
            g_dl.on = 1; g_dl.sbp = bb & 0x3FFF; g_dl.sbw = (bb >> 16) & 0x3F; g_dl.spsm = (bb >> 24) & 0x3F;
            g_dl.sx = tp & 0x7FF; g_dl.sy = (tp >> 16) & 0x7FF; g_dl.w = gs.rrw; g_dl.h = gs.rrh; g_dl.x = g_dl.y = 0;
            if (g_gpu == 1) { raster_sync(); gpu_le(g_dl.sbp, g_dl.sbp + blocos_area(g_dl.sbw, g_dl.spsm, g_dl.sy + g_dl.h)); }   // o jogo vai ler: traz da placa
            static int k; if (k++ < 20) LOG("[gsx] leitura da memória de vídeo (PATH%d): sbp=%u sbw=%u psm=%u pos=(%u,%u) tam=%ux%u\n", g_gif_path, g_dl.sbp, g_dl.sbw, g_dl.spsm, g_dl.sx, g_dl.sy, g_dl.w, g_dl.h);
        }
        else if ((v & 3) == 2)   // cópia local -> local
        {
            g_n_motivo[3]++; raster_sync(); g_desenhos_ver++;
            if (g_gpu == 1) gpu_le(0, 16384);   // cópia feita na CPU: traz tudo e devolve depois
            uint64_t bb = gs.reg[0x50], tp = gs.reg[0x51];
            uint32_t sbp = bb & 0x3FFF, sbw = (bb >> 16) & 0x3F, spsm = (bb >> 24) & 0x3F, sx = tp & 0x7FF, sy = (tp >> 16) & 0x7FF;
            for (uint32_t y = 0; y < gs.rrh; y++) for (uint32_t x = 0; x < gs.rrw; x++)
                write_px(gs.dbp, gs.dbw, gs.dpsm, gs.dsax + x, gs.dsay + y, read_px(sbp, sbw, spsm, sx + x, sy + y));
            if (g_gpu == 1) gpu_escreve_tudo();
        }
        break;
    }
    if ((r == 0x18 || r == 0x19) && RDA_ENV("RDA_GSLOG")) { static uint64_t seen[32]; static int n; int f = 0; for (int i = 0; i < n; i++) if (seen[i] == v) f = 1; if (!f && n < 32) { seen[n++] = v; LOG("[xyoffset] ctx%d x=%.4f y=%.4f\n", r - 0x18, (v & 0xFFFF) / 16.0, ((v >> 32) & 0xFFFF) / 16.0); } }
    if (r < 0x7D) gs.reg[r] = v;
    if (r > 0x05 && r != 0x0A && r != 0x0C && r != 0x0D && r != 0x1B) { g_st_sujo = 1; gs.reg[0x7E]++; }   // mudou estado de desenho (0x7E: versão do estado)
}

// ------------------------------------------------------------------ GIF
// estado do GIF separado por caminho (PATH1 = XGKICK do VU1, PATH2 = DIRECT do VIF1, PATH3 = DMA do GIF):
// um pacote cortado num caminho não pode bagunçar a leitura dos outros (era a origem do "lixo" na tela:
// registradores do GS recebendo dados de vértice e vice-versa)
typedef struct { uint32_t left, nreg, flg, nloop, cur; uint64_t regs; } GifSt;
static GifSt g_gifp[4];
#define gif g_gifp[g_gif_path]
unsigned long g_gif_tags, g_gif_image_qw, g_vif_mscal, g_vif_unpack_qw, g_vif_direct_qw, g_vif_codes;

// processa pacotes GIF (chamado pela thread do GS — ver gs_thread.c)
// desenho pela placa com o renderizador do recvx-enhanced-port (gsgl/, MIT): os pacotes vão direto para ele
int gsgl_inicia(int escala); int gsgl_ativo(void); void gsgl_gif(int path, const uint8_t* qw, uint32_t qwc, int novo);
const uint32_t* gsgl_quadro_hd(int W, int H, uint32_t fbp_pag, uint32_t fbw, uint32_t psm, int* ow, int* oh);
uint32_t gsgl_download(uint8_t* dst, uint32_t bytes);
static int g_gl = -1, g_gl_novo;
static int gl_tenta(void)
{
    if (g_gl >= 0) return g_gl;
    g_gl = 0;
    const char* e = getenv("RDA_DESENHO");   // "gl" (padrão no Windows), "gpu" (compute), "cpu"
#ifdef _WIN32
    int quer = !e || !strcmp(e, "gl");
#else
    int quer = e && !strcmp(e, "gl");
#endif
    if (!quer) return 0;
    const char* es = getenv("RDA_ESCALA");
    (void)es; if (gsgl_inicia(1)) g_gl = 1;   // a leitura da imagem usa o tamanho do PS2
    else LOG("[gs] renderizador gl indisponível: usando o desenho anterior\n");
    return g_gl;
}
int gs_gl_ativo(void) { return g_gl == 1; }
// gs_replay: o estado gravado no início do quadro (memória de vídeo e registradores) vai para o gsgl
void gs_gl_carrega_estado(void)
{
    extern uint8_t gs_mem[]; void gs_exec_reg(int reg, uint64_t v);
    if (g_replay_gl || !gl_tenta() || !vram) return;
    memcpy(gs_mem, vram, 4u << 20);
    for (int r = 0; r < 0x63; r++)
    {
        if (r >= 0x02 && r <= 0x05) continue; if (r >= 0x0C && r <= 0x0F) continue;   // vértices e coordenadas
        if (r == 0x53 || r == 0x54 || r >= 0x60) continue;                            // transferências / sinais
        gs_exec_reg(r, gs.reg[r]);
    }
}
void gs_gif_process_path(int path, const uint8_t* qw, uint32_t count)
{
    void gs_gif_process(const uint8_t* qw, uint32_t count);
    int p = path & 3; if (!p) p = 3;
    if (gl_tenta()) { gsgl_gif(p, qw, count, (path & 0x10) != 0); return; }
    if (path & 0x10) memset(&g_gifp[p], 0, sizeof g_gifp[p]);   // XGKICK começa sempre num GIFtag
    int ant = g_gif_path; g_gif_path = p;
    gs_gif_process(qw, count);
    g_gif_path = ant;
}
void gs_gif_process(const uint8_t* qw, uint32_t count)
{
    if (gl_tenta()) { gsgl_gif(g_gif_path, qw, count, 0); return; }
    if (!vram) { vram = calloc(1, 4 << 20); gen_tables(); }
    for (uint32_t i = 0; i < count; i++, qw += 16)
    {
        uint64_t lo, hi; memcpy(&lo, qw, 8); memcpy(&hi, qw + 8, 8);
        if (gif.left == 0)
        {
            {   // diagnóstico: últimos GIFtags de cada caminho
                extern uint32_t g_dma_cur_addr; static int on = -1; if (on < 0) on = getenv("RDA_GIFLOG") != 0;
                if (on) { g_taglog[g_gif_path][g_taglog_n[g_gif_path] & 15][0] = lo; g_taglog[g_gif_path][g_taglog_n[g_gif_path] & 15][1] = hi; g_taglog_a[g_gif_path][g_taglog_n[g_gif_path] & 15] = g_dma_cur_addr + i * 16; g_taglog_n[g_gif_path]++; }
            }
            gif.nloop = lo & 0x7FFF; gif.flg = (lo >> 58) & 3; gif.nreg = (lo >> 60) & 15; if (!gif.nreg) gif.nreg = 16;
            gif.regs = hi; gif.cur = 0; g_gif_tags++; gif_flg_dbg = gif.flg; gif_nreg_dbg = gif.nreg; gif_regs_dbg = gif.regs;
            if ((lo >> 46) & 1) { gs.prim_reg = (lo >> 47) & 0x7FF; prim_efetivo(); gs.nv = 0; }
            if (gif.flg == 0) gif.left = gif.nloop * gif.nreg;
            else if (gif.flg == 1) gif.left = (gif.nloop * gif.nreg + 1) / 2;
            else gif.left = gif.nloop;
            continue;
        }
        if (gif.flg == 2) { g_gif_image_qw++; xfer_data(qw, 16); gif.left--; continue; }
        if (gif.flg == 1)   // REGLIST: dois registradores de 64 bits por qword
        {
            for (int h = 0; h < 2; h++)
            {
                uint64_t val = h ? hi : lo;
                int reg = (gif.regs >> ((gif.cur % gif.nreg) * 4)) & 15;
                if (gif.cur < gif.nloop * gif.nreg && reg != 0xE && reg != 0xF) write_reg(reg == 0xA ? 0x0A : reg, val);
                gif.cur++;
            }
            gif.left--; continue;
        }
        // PACKED
        int reg = (gif.regs >> ((gif.cur % gif.nreg) * 4)) & 15;
        gif.cur++;
        switch (reg)
        {
        case 0x0: write_reg(0x00, lo & 0x7FF); break;                                                           // PRIM
        case 0x1: gs.rgbaq = (lo & 0xFF) | ((lo >> 32 & 0xFF) << 8) | ((hi & 0xFF) << 16) | ((hi >> 32 & 0xFF) << 24); break;   // RGBA (Q fica)
        case 0x2: { uint32_t a = (uint32_t)lo, b = lo >> 32, q = (uint32_t)hi; memcpy(&gs.s, &a, 4); memcpy(&gs.t, &b, 4); memcpy(&gs.q, &q, 4); } break;   // STQ
        case 0x3: gs.u = lo & 0x3FFF; gs.v = (lo >> 32) & 0x3FFF; break;                                       // UV
        case 0x4:   // XYZF2
        {
            uint64_t v = (lo & 0xFFFF) | ((lo >> 32 & 0xFFFF) << 16) | ((uint64_t)((hi >> 4) & 0xFFFFFF) << 32);
            gs.reg[0x7F] = v; kick(!((hi >> 47) & 1)); break;
        }
        case 0x5:   // XYZ2
        {
            uint64_t v = (lo & 0xFFFF) | ((lo >> 32 & 0xFFFF) << 16) | ((uint64_t)(uint32_t)hi << 32);
            gs.reg[0x7F] = v; kick(!((hi >> 47) & 1)); break;
        }
        case 0xA: break;   // FOG
        case 0xE: write_reg(hi & 0xFF, lo); break;   // A+D
        case 0xF: break;   // NOP
        default: write_reg(reg, lo); break;
        }
        gif.left--;
    }
}

// ------------------------------------------------------------------ saída: o quadro que a TV mostraria
static const uint32_t* g_hd_ret; static int g_hd_rw, g_hd_rh, g_hd_quer, g_tex_k; static unsigned int g_tex_ret;
unsigned int gsgl_quadro_tex(int k, int W, int H, uint32_t fbp_pag, uint32_t fbw, uint32_t psm, int* ow, int* oh);
// janela (win_main.c): a imagem do quadro numa textura da placa, compartilhada com a janela (slot k de 3)
unsigned int gs_frame_tex(int k, int* w, int* h)
{
    if (g_gl != 1) return 0;
    static uint32_t lixo[1];
    g_hd_quer = 2; g_tex_k = k; g_tex_ret = 0;
    gs_frame_rgba(lixo, w, h);
    g_hd_quer = 0;
    if (!g_tex_ret) return 0;
    *w = g_hd_rw; *h = g_hd_rh; return g_tex_ret;
}
// janela (win_main.c): a imagem do quadro na resolução interna do renderizador gsgl, em BGRA (0 sem gsgl)
const uint32_t* gs_frame_hd(int* w, int* h)
{
    if (g_gl != 1) return 0;
    static uint32_t lixo[1];
    g_hd_quer = 1; g_hd_ret = 0;
    gs_frame_rgba(lixo, w, h);
    g_hd_quer = 0;
    if (!g_hd_ret) return 0;
    *w = g_hd_rw; *h = g_hd_rh; return g_hd_ret;
}
int gs_frame_rgba(uint32_t* out, int* w, int* h)
{
    if (!vram && g_gl != 1) return 0;
    if (g_gl != 1) raster_sync();
    extern const uint64_t* g_disp_regs; const uint64_t* pr = g_disp_regs ? g_disp_regs : gs_priv;   // cópia dos registradores feita na troca de quadro
    uint64_t pmode = pr[0];
    int circ = (pr[0] & 2) ? 2 : 1;   // PMODE.EN2 -> circuito 2
    uint64_t dispfb = pr[circ == 2 ? 0x90 / 8 : 0x70 / 8], display = pr[circ == 2 ? 0xA0 / 8 : 0x80 / 8];
    (void)pmode;
    uint32_t fbp = (dispfb & 0x1FF) * 32, fbw = (dispfb >> 9) & 0x3F, psm = (dispfb >> 15) & 0x1F, dbx = (dispfb >> 32) & 0x7FF, dby = (dispfb >> 43) & 0x7FF;
    int magh = ((display >> 23) & 15) + 1, dw = (int)((display >> 32) & 0xFFF) + 1, dh = (int)((display >> 44) & 0x7FF) + 1;
    int W = dw / magh, H = dh;
    if (W <= 0 || W > 1024) W = 640; if (H <= 0 || H > 1024) H = 448;
    // SMODE2: entrelaçado em modo campo (INT=1, FFMD=1) -> o buffer tem só metade das linhas
    if ((pr[0x20 / 8] & 3) == 3) H = (H + 1) / 2;
    if (!fbw) fbw = 10;
    if (getenv("RDA_FBP")) { fbp = (uint32_t)atoi(getenv("RDA_FBP")) * 32; fbw = 10; psm = 0; dbx = dby = 0; }
    *w = W; *h = H;
    { extern uint32_t gsgl_disp_dbx, gsgl_disp_dby, gsgl_disp_fbp; gsgl_disp_dbx = dbx; gsgl_disp_dby = dby; gsgl_disp_fbp = fbp; { extern int gsgl_disp_h; gsgl_disp_h = H; } }   // gsgl: início da área mostrada (fbp em blocos)
    if (g_gl == 1 && g_hd_quer == 2)
    {
        int hw, hh; unsigned int t = gsgl_quadro_tex(g_tex_k, W, H, (uint32_t)(dispfb & 0x1FF), fbw, psm, &hw, &hh);
        g_tex_ret = t; g_hd_rw = hw; g_hd_rh = hh; return t != 0;
    }
    if (g_gl == 1)
    {   // renderizador gsgl: a imagem vem na resolução interna (BGRA); aqui volta ao tamanho do PS2 (diagnóstico)
        int hw, hh; const uint32_t* hd = gsgl_quadro_hd(W, H, (uint32_t)(dispfb & 0x1FF), fbw, psm, &hw, &hh);
        if (g_hd_quer) { g_hd_ret = hd; g_hd_rw = hw; g_hd_rh = hh; return hd != 0; }
        if (!hd) { memset(out, 0, (size_t)W * H * 4); return 1; }
        int s = hw / W; if (s < 1) s = 1;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { uint32_t c = hd[(size_t)y * s * hw + (size_t)x * s]; out[y * W + x] = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
        return 1;
    }
    if (g_gpu == 1 && gpu_tela(fbp, fbw, psm, dbx, dby, W, H, out)) return 1;   // imagem montada na placa (1 quadro de atraso)
    if (g_gpu == 1) gpu_le(fbp, fbp + blocos_area(fbw, psm, dby + H));
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            uint32_t c = read_px(fbp, fbw, psm, dbx + x, dby + y);
            if (psm == PSMCT16 || psm == PSMCT16S) c = c16to32(c, 0, 0x80, 0x80);
            out[y * W + x] = c | 0xFF000000u;
        }
    return 1;
}

void gfx_report(void)
{
    LOG("[gs] triângulos: normais %lu, degenerados (linha) %lu\n", g_tri_ok, g_tri_degen);
    { extern void vu1_report(void); vu1_report(); }
    LOG("[gs] DISPFB1=%016llX DISPLAY1=%016llX DISPFB2=%016llX DISPLAY2=%016llX PMODE=%016llX\n", (unsigned long long)gs_priv[0x70/8], (unsigned long long)gs_priv[0x80/8], (unsigned long long)gs_priv[0x90/8], (unsigned long long)gs_priv[0xA0/8], (unsigned long long)gs_priv[0]);
    LOG("[gs] vértices por FBP:"); for (int i = 0; i < 512; i++) if (g_fbp_hist[i]) LOG(" %d:%lu", i, g_fbp_hist[i]); LOG("\n");
    LOG("[gs] tipos:"); for (int i = 0; i < 8; i++) LOG(" %d:%lu", i, g_type_hist[i]); LOG(" | com textura %lu, PSM:", g_tme_count); for (int i = 0; i < 64; i++) if (g_tex_psm_hist[i]) LOG(" %d:%lu", i, g_tex_psm_hist[i]); LOG("\n");
    LOG("[gs] GIFtags %lu, primitivas %lu, pixels %lu, imagem %lu qw | VIF: microprogramas %lu, unpack %lu qw, direct %lu qw\n",
        g_gif_tags, g_gs_prims, g_gs_pixels, g_gif_image_qw, g_vif_mscal, g_vif_unpack_qw, g_vif_direct_qw);
}


// ------------------------------------------------------------------ gravação/reprodução de quadros do GS (diagnóstico)
// RDA_GSDUMP=arquivo:vsync:quadros grava o estado do GS e todos os pacotes de alguns quadros; a ferramenta
// gs_replay reproduz o quadro fora do jogo, sempre igual, para investigar um pixel de cada vez.
void gsgl_estado_grava(FILE* f); int gsgl_estado_carrega(FILE* f);
void gs_dump_estado(FILE* f)
{
    if (g_gl == 1) { gsgl_estado_grava(f); return; }
    if (!vram) { vram = calloc(1, 4 << 20); gen_tables(); }
    if (g_gpu == 1) { raster_sync(); gpu_le(0, 16384); }
    raster_sync();
    fwrite("RDAGSD1", 1, 8, f);
    fwrite(vram, 1, 4 << 20, f);
    fwrite(&gs, sizeof gs, 1, f);
    fwrite(g_gifp, sizeof g_gifp, 1, f);
    fwrite(gs_priv, sizeof gs_priv, 1, f);
}
int gs_replay_carrega(FILE* f)
{
    char m[8]; if (fread(m, 1, 8, f) != 8) return 0;
    if (!memcmp(m, "RDAGSG1", 8))
    {   // gravado com o renderizador gsgl: só ele reproduz (RDA_DESENHO=gl)
        if (!gl_tenta()) return 0;
        if (!vram) { vram = calloc(1, 4 << 20); gen_tables(); }
        g_replay_gl = 1; return gsgl_estado_carrega(f);
    }
    if (memcmp(m, "RDAGSD1", 8)) return 0;
    if (!vram) { vram = calloc(1, 4 << 20); gen_tables(); }
    if (fread(vram, 1, 4 << 20, f) != (4u << 20)) return 0;
    if (fread(&gs, sizeof gs, 1, f) != 1) return 0;
    if (fread(g_gifp, sizeof g_gifp, 1, f) != 1) return 0;
    if (fread(gs_priv, sizeof gs_priv, 1, f) != 1) return 0;
    return 1;
}
void gs_replay_sync(void) { raster_sync(); }

int gs_n_trab(void) { return g_nw > 0 ? g_nw : 0; }

#include "gs_gpu.inc"
