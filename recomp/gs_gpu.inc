// gs_gpu.inc — desenho do GS na placa de vídeo (compute shader, OpenGL 4.3). Incluído no fim de gs.c.
//
// A memória de vídeo do PS2 (4 MB) fica inteira na placa, no mesmo formato do PS2. As primitivas são
// juntadas em lotes (entre os pontos de sincronização que o desenho por software já usa) e, para cada
// lote, a tela é dividida em blocos de 16x16 pixels: cada pixel é uma thread da GPU que percorre, na
// ordem, as primitivas que tocam o seu bloco, com as mesmas regras do desenho por software (endereços,
// paletas, modos de textura, teste alfa e de Z, mistura, máscara). Envios de textura e cópias para os
// efeitos de tela também acontecem na placa, na ordem certa. Só a imagem final volta para a CPU.
// Port nativo do Dead Aim por haaisexyz.

#ifdef _WIN32
#include <windows.h>
#endif
#ifndef APIENTRY
#define APIENTRY
#endif
#include <stddef.h>
#include <math.h>
typedef ptrdiff_t gpu_sizeiptr; typedef ptrdiff_t gpu_intptr;
typedef unsigned int gpu_uint;
#define G_SSBO 0x90D2
#define G_COMPUTE 0x91B9
#define G_COPY_R 0x8F36
#define G_COPY_W 0x8F37
#define G_DYN 0x88E8
static struct
{
    gpu_uint (APIENTRY* CreateShader)(unsigned); void (APIENTRY* ShaderSource)(gpu_uint, int, const char* const*, const int*);
    void (APIENTRY* CompileShader)(gpu_uint); void (APIENTRY* GetShaderiv)(gpu_uint, unsigned, int*); void (APIENTRY* GetShaderInfoLog)(gpu_uint, int, int*, char*);
    gpu_uint (APIENTRY* CreateProgram)(void); void (APIENTRY* AttachShader)(gpu_uint, gpu_uint); void (APIENTRY* LinkProgram)(gpu_uint);
    void (APIENTRY* GetProgramiv)(gpu_uint, unsigned, int*); void (APIENTRY* GetProgramInfoLog)(gpu_uint, int, int*, char*); void (APIENTRY* UseProgram)(gpu_uint);
    void (APIENTRY* GenBuffers)(int, gpu_uint*); void (APIENTRY* BindBuffer)(unsigned, gpu_uint); void (APIENTRY* BufferData)(unsigned, gpu_sizeiptr, const void*, unsigned);
    void (APIENTRY* BufferSubData)(unsigned, gpu_intptr, gpu_sizeiptr, const void*); void (APIENTRY* GetBufferSubData)(unsigned, gpu_intptr, gpu_sizeiptr, void*);
    void (APIENTRY* BindBufferBase)(unsigned, gpu_uint, gpu_uint); void (APIENTRY* CopyBufferSubData)(unsigned, unsigned, gpu_intptr, gpu_intptr, gpu_sizeiptr);
    void (APIENTRY* DispatchCompute)(gpu_uint, gpu_uint, gpu_uint); void (APIENTRY* MemoryBarrier)(unsigned);
    int (APIENTRY* GetUniformLocation)(gpu_uint, const char*); void (APIENTRY* Uniform1ui)(int, gpu_uint); void (APIENTRY* Uniform4ui)(int, gpu_uint, gpu_uint, gpu_uint, gpu_uint);
    void (APIENTRY* Finish)(void);
    void (APIENTRY* GenQueries)(int, gpu_uint*); void (APIENTRY* BeginQuery)(unsigned, gpu_uint); void (APIENTRY* EndQuery)(unsigned); void (APIENTRY* GetQueryObjectui64v)(gpu_uint, unsigned, unsigned long long*);
    void* (APIENTRY* FenceSync)(unsigned, unsigned); unsigned (APIENTRY* ClientWaitSync)(void*, unsigned, unsigned long long); void (APIENTRY* DeleteSync)(void*);
} G;
void* (*gs_gpu_getproc)(const char*);   // quem cria o contexto OpenGL informa como achar as funções
static int g_gpu = -1;                   // -1 ainda não tentou, 0 desligado/indisponível, 1 ligado
static gpu_uint g_gpu_prog_raster, g_gpu_prog_envio, g_gpu_prog_tela, g_gpu_buf[8];
uint64_t g_t_gpu_cpu, g_t_gpu_tela; unsigned long g_gpu_por_mot[8], g_gpu_lista_n; double g_gpu_ms_soma; unsigned long g_gpu_ms_n;   // tempo da thread do GS preparando lotes / entregando a tela (diagnóstico)
enum { B_VRAM, B_SOMBRA, B_PRIMS, B_TILES, B_LISTA, B_DADOS, B_SAIDA0, B_SAIDA1 };
static uintptr_t g_gpu_thread;
unsigned long g_gpu_lotes, g_gpu_prims_n, g_gpu_envios_n, g_gpu_leituras;

// primitiva já decodificada para a placa (std430: 34 inteiros, 32 floats, 4 doubles = 296 bytes)
typedef struct { uint32_t f[34]; float g[32]; double z[4]; } GP;
enum { F_BITS, F_FBP, F_FBW, F_FPSM, F_FBMSK, F_ZBP, F_ZPSM, F_ZTST, F_ATST, F_AREF, F_AFAIL, F_ABCD, F_FIX, F_SCX, F_SCY,
       F_TBP, F_TBW, F_TPSM, F_TW, F_TH, F_TFX, F_CBP, F_CPSM, F_CSA, F_WM, F_MINU, F_MAXU, F_MINV, F_MAXV, F_AEM, F_TA0, F_TA1,
       F_BX, F_BY };
// bits de F_BITS
#define GB_TIPO(t) (t)            /* 0 ponto, 1 triângulo, 2 sprite */
#define GB_TME   (1u << 4)
#define GB_FST   (1u << 5)
#define GB_SOMBRA (1u << 6)
#define GB_ABE   (1u << 7)
#define GB_FBA   (1u << 8)
#define GB_ATE   (1u << 9)
#define GB_ZMSK  (1u << 10)
#define GB_TCC   (1u << 11)
#define GB_SXOK  (1u << 12)       /* sprite: x1 > x0 */
#define GB_SYOK  (1u << 13)

static const char* const GPU_SRC_COMUM =
"#version 430\n"
"layout(std430, binding = 0) buffer Vram { uint vram[]; };\n"
"layout(std430, binding = 1) buffer Sombra { uint sombra[]; };\n"
"uint rdw(bool s, uint i) { return s ? sombra[i & 0xFFFFFu] : vram[i & 0xFFFFFu]; }\n"
"uint addr32(uint bp, uint bw, int x, int y) { uint page = uint(x >> 6) + uint(y >> 5) * bw; uint blk = BLK32[((y >> 3) & 3) * 8 + ((x >> 3) & 7)];\n"
"  return ((page * 32u + bp + blk) * 64u + COL32[(y & 7) * 8 + (x & 7)]) & 0xFFFFFu; }\n"
"uint addr16(uint bp, uint bw, int x, int y) { uint page = uint(x >> 6) + uint(y >> 6) * bw; uint blk = BLK16[((y >> 3) & 7) * 4 + ((x >> 4) & 3)];\n"
"  return ((page * 32u + bp + blk) * 128u + COL16[(y & 7) * 16 + (x & 15)]) & 0x1FFFFFu; }\n"
"uint addr8(uint bp, uint bw, int x, int y) { uint page = uint(x >> 7) + uint(y >> 6) * (bw >> 1); uint blk = BLK32[((y >> 4) & 3) * 8 + ((x >> 4) & 7)];\n"
"  return ((page * 32u + bp + blk) * 256u + COL8[(y & 15) * 16 + (x & 15)]) & 0x3FFFFFu; }\n"
"uint addr4(uint bp, uint bw, int x, int y) { uint page = uint(x >> 7) + uint(y >> 7) * (bw >> 1); uint blk = BLK16[((y >> 4) & 7) * 4 + ((x >> 5) & 3)];\n"
"  return ((page * 32u + bp + blk) * 512u + COL4[(y & 15) * 32 + (x & 31)]) & 0x7FFFFFu; }\n"
"uint rd_px(bool s, uint bp, uint bw, uint psm, int x, int y) {\n"
"  if (psm == 0u || psm == 1u || psm == 48u || psm == 49u) return rdw(s, addr32(bp, bw, x, y));\n"
"  if (psm == 2u || psm == 10u || psm == 50u || psm == 58u) { uint a = addr16(bp, bw, x, y); return (rdw(s, a >> 1) >> ((a & 1u) * 16u)) & 0xFFFFu; }\n"
"  if (psm == 19u) { uint a = addr8(bp, bw, x, y); return (rdw(s, a >> 2) >> ((a & 3u) * 8u)) & 0xFFu; }\n"
"  if (psm == 20u) { uint a = addr4(bp, bw, x, y); return (rdw(s, a >> 3) >> ((a & 7u) * 4u)) & 15u; }\n"
"  if (psm == 27u) return rdw(s, addr32(bp, bw, x, y)) >> 24;\n"
"  if (psm == 36u) return (rdw(s, addr32(bp, bw, x, y)) >> 24) & 15u;\n"
"  if (psm == 44u) return rdw(s, addr32(bp, bw, x, y)) >> 28;\n"
"  return 0u; }\n"
"void wr_bits(uint w, uint sh, uint mask, uint v) { atomicAnd(vram[w], ~(mask << sh)); atomicOr(vram[w], (v & mask) << sh); }\n"
"void wr_px(uint bp, uint bw, uint psm, int x, int y, uint v) {\n"
"  if (psm == 0u || psm == 48u) { vram[addr32(bp, bw, x, y)] = v; return; }\n"
"  if (psm == 1u || psm == 49u) { wr_bits(addr32(bp, bw, x, y), 0u, 0xFFFFFFu, v); return; }\n"
"  if (psm == 2u || psm == 10u || psm == 50u || psm == 58u) { uint a = addr16(bp, bw, x, y); wr_bits(a >> 1, (a & 1u) * 16u, 0xFFFFu, v); return; }\n"
"  if (psm == 19u) { uint a = addr8(bp, bw, x, y); wr_bits(a >> 2, (a & 3u) * 8u, 0xFFu, v); return; }\n"
"  if (psm == 20u) { uint a = addr4(bp, bw, x, y); wr_bits(a >> 3, (a & 7u) * 4u, 15u, v); return; }\n"
"  if (psm == 27u) { wr_bits(addr32(bp, bw, x, y), 24u, 0xFFu, v); return; }\n"
"  if (psm == 36u) { wr_bits(addr32(bp, bw, x, y), 24u, 15u, v); return; }\n"
"  if (psm == 44u) { wr_bits(addr32(bp, bw, x, y), 28u, 15u, v); return; } }\n"
"uint c16to32(uint c, uint aem, uint ta0, uint ta1) {\n"
"  uint r = (c & 31u) << 3, g = ((c >> 5) & 31u) << 3, b = ((c >> 10) & 31u) << 3;\n"
"  uint a = (c & 0x8000u) != 0u ? ta1 : ((aem != 0u && (c & 0x7FFFu) == 0u) ? 0u : ta0);\n"
"  return r | (g << 8) | (b << 16) | (a << 24); }\n";

static const char* const GPU_SRC_RASTER =
"struct P { uint f[34]; float g[32]; double z[4]; };\n"
"layout(std430, binding = 2) readonly buffer Prims { P pr[]; };\n"
"layout(std430, binding = 3) readonly buffer Tiles { uint tl[]; };\n"
"layout(std430, binding = 4) readonly buffer Lista { uint li[]; };\n"
"layout(local_size_x = 8, local_size_y = 8) in;\n"
"int envolve(int x, uint mode, int size, int mn, int mx) {\n"
"  if (mode == 0u) return x & (size - 1); if (mode == 1u) return x < 0 ? 0 : (x >= size ? size - 1 : x);\n"
"  if (mode == 2u) return x < mn ? mn : (x > mx ? mx : x); return (x & mn) | mx; }\n"
"uint clut(uint k, uint i) {\n"
"  uint psm = pr[k].f[17]; int x, y;\n"
"  if (psm == 19u || psm == 27u) { x = int((i & 7u) | ((i & 0x10u) >> 1)); y = int(((i & 0x8u) >> 3) | ((i & 0xE0u) >> 4)); }\n"
"  else { i += pr[k].f[23] * 16u; x = int(i & 7u); y = int((i >> 3) & 1u); if (pr[k].f[23] != 0u) { x = int((i & 7u) | ((i & 0x10u) >> 1)); y = int(((i & 0x8u) >> 3) | ((i & 0xE0u) >> 4)); } }\n"
"  uint cpsm = pr[k].f[22], cbp = pr[k].f[21];\n"
"  if (cpsm == 0u || cpsm == 1u) return rd_px(false, cbp, 1u, 0u, x, y);\n"
"  return c16to32(rd_px(false, cbp, 1u, cpsm, x, y), pr[k].f[29], pr[k].f[30], pr[k].f[31]); }\n"
"uint texel(uint k, int x, int y) {\n"
"  uint wm = pr[k].f[24]; int w = 1 << pr[k].f[18], h = 1 << pr[k].f[19];\n"
"  x = envolve(x, wm & 3u, w, int(pr[k].f[25]), int(pr[k].f[26])); y = envolve(y, (wm >> 2) & 3u, h, int(pr[k].f[27]), int(pr[k].f[28]));\n"
"  uint tbw = pr[k].f[16]; if (tbw == 0u) tbw = 1u; uint psm = pr[k].f[17];\n"
"  uint v = rd_px((pr[k].f[0] & 64u) != 0u, pr[k].f[15], tbw, psm, x, y);\n"
"  if (psm == 0u) return v;\n"
"  if (psm == 1u) return (v & 0xFFFFFFu) | ((pr[k].f[29] != 0u && (v & 0xFFFFFFu) == 0u) ? 0u : pr[k].f[30] << 24);\n"
"  if (psm == 2u || psm == 10u) return c16to32(v, pr[k].f[29], pr[k].f[30], pr[k].f[31]);\n"
"  return clut(k, v & 255u); }\n"
"uint pack16(uint c) { return ((c >> 3) & 31u) | (((c >> 11) & 31u) << 5) | (((c >> 19) & 31u) << 10) | ((c >> 31) << 15); }\n"
"void put(uint k, int x, int y, uint z, uint c) {\n"
"  uint sx = pr[k].f[13], sy = pr[k].f[14];\n"
"  if (x < int(sx & 0xFFFFu) || x > int(sx >> 16) || y < int(sy & 0xFFFFu) || y > int(sy >> 16)) return;\n"
"  uint bits = pr[k].f[0], fbmsk = pr[k].f[4], a = c >> 24;\n"
"  bool gz = true, gc = true, ga = true;\n"
"  if ((bits & 512u) != 0u) { uint at = pr[k].f[8], ar = pr[k].f[9]; bool pass = true;\n"
"    if (at == 0u) pass = false; else if (at == 2u) pass = a < ar; else if (at == 3u) pass = a <= ar; else if (at == 4u) pass = a == ar;\n"
"    else if (at == 5u) pass = a >= ar; else if (at == 6u) pass = a > ar; else if (at == 7u) pass = a != ar;\n"
"    if (!pass) { uint af = pr[k].f[10]; if (af == 0u) return; if (af == 1u) gz = false; else if (af == 2u) gc = false; else { gz = false; ga = false; } } }\n"
"  uint zpsm = pr[k].f[6], zbp = pr[k].f[5], fbw = pr[k].f[2], ztst = pr[k].f[7];\n"
"  uint zmax = zpsm >= 50u ? 0xFFFFu : (zpsm == 49u ? 0xFFFFFFu : 0xFFFFFFFFu); if (z > zmax) z = zmax;\n"
"  if (ztst == 0u) return;\n"
"  if (ztst >= 2u) { uint zd = rd_px(false, zbp, fbw, zpsm, x, y); if (zpsm == 49u) zd &= 0xFFFFFFu;\n"
"    if (ztst == 2u && z < zd) return; if (ztst == 3u && z <= zd) return; }\n"
"  if ((bits & 1024u) == 0u && gz) wr_px(zbp, fbw, zpsm, x, y, z);\n"
"  if (!gc) return;\n"
"  uint fpsm = pr[k].f[3], fbp = pr[k].f[1]; bool f16 = fpsm == 2u || fpsm == 10u;\n"
"  uint dstb = rd_px(false, fbp, fbw, fpsm, x, y); uint dst = f16 ? c16to32(dstb, 0u, 0x80u, 0x80u) : dstb;\n"
"  if ((bits & 128u) != 0u) { uint abcd = pr[k].f[11]; uint A = abcd & 3u, B = (abcd >> 2) & 3u, C = (abcd >> 4) & 3u, D = (abcd >> 6) & 3u;\n"
"    uint ac = C == 0u ? a : (C == 1u ? dst >> 24 : pr[k].f[12]); uint o = 0u;\n"
"    for (uint s = 0u; s < 24u; s += 8u) { int cs = int((c >> s) & 255u), cd = int((dst >> s) & 255u);\n"
"      int va = A == 0u ? cs : (A == 1u ? cd : 0), vb = B == 0u ? cs : (B == 1u ? cd : 0), vd = D == 0u ? cs : (D == 1u ? cd : 0);\n"
"      int v = (((va - vb) * int(ac)) >> 7) + vd; v = clamp(v, 0, 255); o |= uint(v) << s; }\n"
"    c = o | (c & 0xFF000000u); }\n"
"  if ((bits & 256u) != 0u) c |= 0x80000000u;\n"
"  if (f16) c = pack16(c);\n"
"  if (!ga) fbmsk |= 0xFF000000u;\n"
"  if (f16) fbmsk = pack16(fbmsk);\n"
"  if (fbmsk != 0u) c = (c & ~fbmsk) | (dstb & fbmsk);\n"
"  wr_px(fbp, fbw, fpsm, x, y, c); }\n"
"void shade(uint k, int x, int y, float z, float u, float v, float q, float r, float g, float b, float a) {\n"
"  uint bits = pr[k].f[0];\n"
"  if ((bits & 16u) != 0u) {\n"
"    if ((bits & 32u) == 0u) { u = u / q * float(1 << pr[k].f[18]); v = v / q * float(1 << pr[k].f[19]); }\n"
"    uint tc = texel(k, int(floor(u)), int(floor(v)));\n"
"    float tr = float(tc & 255u), tg = float((tc >> 8) & 255u), tb = float((tc >> 16) & 255u), ta = float(tc >> 24);\n"
"    bool tcc = (bits & 2048u) != 0u; if (!tcc) ta = a; uint tfx = pr[k].f[20];\n"
"    if (tfx == 0u) { r = tr * r / 128.0; g = tg * g / 128.0; b = tb * b / 128.0; a = tcc ? ta * a / 128.0 : a; }\n"
"    else if (tfx == 1u) { r = tr; g = tg; b = tb; a = tcc ? ta : a; }\n"
"    else if (tfx == 2u) { r = tr * r / 128.0 + a; g = tg * g / 128.0 + a; b = tb * b / 128.0 + a; a = tcc ? ta + a : a; }\n"
"    else { r = tr * r / 128.0 + a; g = tg * g / 128.0 + a; b = tb * b / 128.0 + a; a = tcc ? ta : a; } }\n"
"  int ir = r > 255.0 ? 255 : (r < 0.0 ? 0 : int(r)), ig = g > 255.0 ? 255 : (g < 0.0 ? 0 : int(g));\n"
"  int ib = b > 255.0 ? 255 : (b < 0.0 ? 0 : int(b)), ia = a > 255.0 ? 255 : (a < 0.0 ? 0 : int(a));\n"
"  put(k, x, y, uint(z), uint(ir) | (uint(ig) << 8) | (uint(ib) << 16) | (uint(ia) << 24)); }\n"
"void main() {\n"
"  uint t = tl[gl_WorkGroupID.x * 3u], ini = tl[gl_WorkGroupID.x * 3u + 1u], n = tl[gl_WorkGroupID.x * 3u + 2u];\n"
"  int x = int((t & 255u) * 8u + gl_LocalInvocationID.x), y = int((t >> 8) * 8u + gl_LocalInvocationID.y);\n"
"  for (uint i = 0u; i < n; i++) {\n"
"    uint k = li[ini + i];\n"
"    uint bx = pr[k].f[32], by = pr[k].f[33];\n"
"    if (x < int(bx & 0xFFFFu) || x > int(bx >> 16) || y < int(by & 0xFFFFu) || y > int(by >> 16)) continue;\n"
"    uint tipo = pr[k].f[0] & 15u;\n"
"    if (tipo == 1u) {\n"
"      float dx = float(x) - pr[k].g[0], dy = float(y) - pr[k].g[1];\n"
"      float w0 = pr[k].g[2] + pr[k].g[3] * dx + pr[k].g[4] * dy, w1 = pr[k].g[5] + pr[k].g[6] * dx + pr[k].g[7] * dy, w2 = 1.0 - w0 - w1;\n"
"      if (w0 < -1e-5 || w1 < -1e-5 || w2 < -1e-5) continue;\n"
"      double zz = pr[k].z[0] + pr[k].z[1] * double(dx) + pr[k].z[2] * double(dy); float z = float(zz); if (z < 0.0) z = 0.0;\n"
"      #define AT(o) (pr[k].g[o] + pr[k].g[o + 1] * dx + pr[k].g[o + 2] * dy)\n"
"      shade(k, x, y, z, AT(8), AT(11), AT(14), AT(17), AT(20), AT(23), AT(26));\n"
"    } else if (tipo == 2u) {\n"
"      uint bits = pr[k].f[0];\n"
"      float fx = (bits & 4096u) != 0u ? (float(x) - pr[k].g[0]) / (pr[k].g[1] - pr[k].g[0]) : 0.0;\n"
"      float fy = (bits & 8192u) != 0u ? (float(y) - pr[k].g[2]) / (pr[k].g[3] - pr[k].g[2]) : 0.0;\n"
"      float u = pr[k].g[4] + (pr[k].g[5] - pr[k].g[4]) * fx, v = pr[k].g[6] + (pr[k].g[7] - pr[k].g[6]) * fy;\n"
"      if ((bits & 32u) == 0u) { u = (pr[k].g[8] + (pr[k].g[9] - pr[k].g[8]) * fx) * pr[k].g[12]; v = (pr[k].g[10] + (pr[k].g[11] - pr[k].g[10]) * fy) * pr[k].g[12]; }\n"
"      shade(k, x, y, float(pr[k].z[0]), u, v, pr[k].g[12], pr[k].g[13], pr[k].g[14], pr[k].g[15], pr[k].g[16]);\n"
"    } else {\n"
"      shade(k, x, y, float(pr[k].z[0]), pr[k].g[4], pr[k].g[6], pr[k].g[12], pr[k].g[13], pr[k].g[14], pr[k].g[15], pr[k].g[16]);\n"
"    }\n"
"  }\n"
"}\n";

static const char* const GPU_SRC_ENVIO =
"layout(std430, binding = 5) readonly buffer Dados { uint dd[]; };\n"
"layout(local_size_x = 256) in;\n"
"uniform uvec4 u_a;   // dbp, dbw, psm, npix\n"
"uniform uvec4 u_b;   // dsax, dsay, rrw, inicio (ty*rrw + tx)\n"
"uint byte_(uint b) { return (dd[b >> 2] >> ((b & 3u) * 8u)) & 255u; }\n"
"void main() {\n"
"  uint i = gl_GlobalInvocationID.x; if (i >= u_a.w) return;\n"
"  uint psm = u_a.z, bpp = (psm == 0u || psm == 48u) ? 32u : ((psm == 1u || psm == 49u) ? 24u : ((psm == 2u || psm == 10u || psm >= 50u) ? 16u : ((psm == 19u || psm == 27u) ? 8u : 4u)));\n"
"  uint bit = i * bpp, v;\n"
"  if (bpp == 32u) v = dd[bit >> 5];\n"
"  else if (bpp == 24u) { uint b = bit >> 3; v = byte_(b) | (byte_(b + 1u) << 8) | (byte_(b + 2u) << 16); }\n"
"  else if (bpp == 16u) v = (dd[bit >> 5] >> (bit & 31u)) & 0xFFFFu;\n"
"  else if (bpp == 8u) v = (dd[bit >> 5] >> (bit & 31u)) & 0xFFu;\n"
"  else v = (dd[bit >> 5] >> (bit & 31u)) & 15u;\n"
"  uint lin = u_b.w + i, px = lin % u_b.z, py = lin / u_b.z;\n"
"  uint bw = u_a.y; if (bw == 0u) bw = 1u;\n"
"  wr_px(u_a.x, bw, psm, int(u_b.x + px), int(u_b.y + py), v);\n"
"}\n";

static const char* const GPU_SRC_TELA =
"layout(std430, binding = 6) writeonly buffer Saida { uint saida[]; };\n"
"layout(local_size_x = 16, local_size_y = 16) in;\n"
"uniform uvec4 u_a;   // fbp, fbw, psm, W\n"
"uniform uvec4 u_b;   // dbx, dby, H, 0\n"
"void main() {\n"
"  uint x = gl_GlobalInvocationID.x, y = gl_GlobalInvocationID.y; if (x >= u_a.w || y >= u_b.z) return;\n"
"  uint c = rd_px(false, u_a.x, u_a.y, u_a.z, int(u_b.x + x), int(u_b.y + y));\n"
"  if (u_a.z == 2u || u_a.z == 10u) c = c16to32(c, 0u, 0x80u, 0x80u);\n"
"  saida[y * u_a.w + x] = c | 0xFF000000u;\n"
"}\n";
static char* gpu_tabelas(void)
{   // as tabelas de endereçamento do PS2 como constantes do shader (as mesmas do desenho por software)
    static char buf[16384]; size_t n = 0;
    #define TAB(nome, arr, cnt) { n += snprintf(buf + n, sizeof buf - n, "const uint %s[%d] = uint[](", nome, cnt); const void* pa = arr; \
        for (int i = 0; i < cnt; i++) { uint32_t v = sizeof(*arr[0]) == 1 ? ((const uint8_t*)pa)[i] : ((const uint16_t*)pa)[i]; n += snprintf(buf + n, sizeof buf - n, "%u%s", v, i + 1 < cnt ? "u," : "u"); } \
        n += snprintf(buf + n, sizeof buf - n, ");\n"); }
    TAB("BLK32", blk32, 32); TAB("BLK16", blk16, 32); TAB("COL32", col32, 64); TAB("COL16", col16, 128); TAB("COL8", col8, 256); TAB("COL4", col4, 512);
    #undef TAB
    return buf;
}
static gpu_uint gpu_compila(const char* corpo)
{
    const char* tab = gpu_tabelas();
    // "#version" tem que ser a primeira linha: as tabelas entram logo depois dela
    const char* comum = GPU_SRC_COMUM; const char* nl = strchr(comum, '\n') + 1;
    size_t lv = (size_t)(nl - comum);
    char* src = (char*)malloc(strlen(comum) + strlen(tab) + strlen(corpo) + 16);
    memcpy(src, comum, lv); src[lv] = 0; strcat(src, tab); strcat(src, nl); strcat(src, corpo);
    gpu_uint sh = G.CreateShader(G_COMPUTE); const char* s1 = src; G.ShaderSource(sh, 1, &s1, 0); G.CompileShader(sh);
    int ok = 0; G.GetShaderiv(sh, 0x8B81, &ok);
    if (!ok) { char log[4096] = { 0 }; G.GetShaderInfoLog(sh, sizeof log, 0, log); LOG("[gpu-gs] shader não compilou: %s\n", log); free(src); return 0; }
    free(src);
    gpu_uint p = G.CreateProgram(); G.AttachShader(p, sh); G.LinkProgram(p);
    G.GetProgramiv(p, 0x8B82, &ok);
    if (!ok) { char log[4096] = { 0 }; G.GetProgramInfoLog(p, sizeof log, 0, log); LOG("[gpu-gs] shader não ligou: %s\n", log); return 0; }
    return p;
}
static void gpu_buf(int i, size_t n, const void* d)
{
    G.BindBuffer(G_SSBO, g_gpu_buf[i]); G.BufferData(G_SSBO, (gpu_sizeiptr)n, d, G_DYN); G.BindBufferBase(G_SSBO, (gpu_uint)i, g_gpu_buf[i]);
}
static uintptr_t gpu_esta_thread(void);
static int gpu_inicia(void)
{
    if (!gs_gpu_getproc) return 0;
    #define C(campo, nome) *(void**)&G.campo = gs_gpu_getproc(nome); if (!G.campo) { LOG("[gpu-gs] sem %s: desenho pelo processador\n", nome); return 0; }
    C(CreateShader, "glCreateShader"); C(ShaderSource, "glShaderSource"); C(CompileShader, "glCompileShader"); C(GetShaderiv, "glGetShaderiv");
    C(GetShaderInfoLog, "glGetShaderInfoLog"); C(CreateProgram, "glCreateProgram"); C(AttachShader, "glAttachShader"); C(LinkProgram, "glLinkProgram");
    C(GetProgramiv, "glGetProgramiv"); C(GetProgramInfoLog, "glGetProgramInfoLog"); C(UseProgram, "glUseProgram"); C(GenBuffers, "glGenBuffers");
    C(BindBuffer, "glBindBuffer"); C(BufferData, "glBufferData"); C(BufferSubData, "glBufferSubData"); C(GetBufferSubData, "glGetBufferSubData");
    C(BindBufferBase, "glBindBufferBase"); C(CopyBufferSubData, "glCopyBufferSubData"); C(DispatchCompute, "glDispatchCompute"); C(MemoryBarrier, "glMemoryBarrier");
    C(GetUniformLocation, "glGetUniformLocation"); C(Uniform1ui, "glUniform1ui"); C(Uniform4ui, "glUniform4ui"); C(Finish, "glFinish");
    C(GenQueries, "glGenQueries"); C(BeginQuery, "glBeginQuery"); C(EndQuery, "glEndQuery"); C(GetQueryObjectui64v, "glGetQueryObjectui64v");
    C(FenceSync, "glFenceSync"); C(ClientWaitSync, "glClientWaitSync"); C(DeleteSync, "glDeleteSync");
    #undef C
    if (!vram) { vram = calloc(1, 4 << 20); gen_tables(); }
    g_gpu_prog_raster = gpu_compila(GPU_SRC_RASTER);
    g_gpu_prog_envio = gpu_compila(GPU_SRC_ENVIO);
    g_gpu_prog_tela = gpu_compila(GPU_SRC_TELA);
    if (!g_gpu_prog_raster || !g_gpu_prog_envio || !g_gpu_prog_tela) return 0;
    G.GenBuffers(8, g_gpu_buf);
    gpu_buf(B_VRAM, 4u << 20, vram);          // a memória de vídeo atual vai inteira para a placa
    gpu_buf(B_SOMBRA, 4u << 20, 0);
    gpu_buf(B_PRIMS, 1 << 20, 0); gpu_buf(B_TILES, 1 << 16, 0); gpu_buf(B_LISTA, 1 << 20, 0); gpu_buf(B_DADOS, 1 << 16, 0);
    gpu_buf(B_SAIDA0, 1024 * 1024 * 4, 0); gpu_buf(B_SAIDA1, 1024 * 1024 * 4, 0);
    g_gpu_thread = gpu_esta_thread();
    LOG("[gpu-gs] desenho do jogo pela placa de vídeo ligado\n");
    return 1;
}

// ------------------------------------------------------------------ lote de primitivas (lado da CPU)
#define TILES (256 * 256)   /* blocos de 8x8 pixels (até 2048x2048) */
static GP* g_gp; static int g_ngp, g_capgp;
static uint32_t g_tcnt[TILES], g_toff[TILES], g_tpos[TILES]; static uint32_t g_tat[TILES]; static int g_nat;
static uint32_t* g_lista; static size_t g_caplista; static uint32_t* g_trip; static size_t g_captrip;
static size_t g_cap_gpu[8];
static void gpu_sobe(int i, const void* d, size_t n)
{   // manda dados para um buffer da placa (cresce quando precisa)
    G.BindBuffer(G_SSBO, g_gpu_buf[i]);
    G.BufferData(G_SSBO, (gpu_sizeiptr)(n ? n : 4), d, G_DYN);   // memória nova do tamanho exato (o driver não espera a placa largar a anterior)
    G.BindBufferBase(G_SSBO, (gpu_uint)i, g_gpu_buf[i]);
}
// o triângulo pode cobrir algum pixel do bloco (tx, ty)? Os 3 pesos são lineares: se em algum deles o
// maior valor nos 4 cantos do bloco é negativo (com a mesma folga do shader), nenhum pixel do bloco entra.
static int gpu_bloco_cruza(const GP* q, int tx, int ty)
{
    double ox = q->g[0], oy = q->g[1];
    double ax = tx * 8 - ox, bx = tx * 8 + 7 - ox, ay = ty * 8 - oy, by = ty * 8 + 7 - oy;
    double e0 = q->g[2], d0x = q->g[3], d0y = q->g[4], e1 = q->g[5], d1x = q->g[6], d1y = q->g[7];
    double e2 = 1.0 - e0 - e1, d2x = -d0x - d1x, d2y = -d0y - d1y;
    #define MX(e, dx, dy) ((e) + (dx * ax > dx * bx ? dx * ax : dx * bx) + (dy * ay > dy * by ? dy * ay : dy * by))
    const double tol = -1e-4;
    if (MX(e0, d0x, d0y) < tol || MX(e1, d1x, d1y) < tol || MX(e2, d2x, d2y) < tol) return 0;
    #undef MX
    return 1;
}
static void gpu_flush(void)
{
    if (g_gpu != 1 || !g_ngp) return;
    if (gpu_esta_thread() != g_gpu_thread) return;
    uint64_t tf0 = __builtin_ia32_rdtsc();
    // 1) quantas primitivas por bloco 8x8 (na ordem); triângulos só nos blocos que eles realmente cruzam
    g_nat = 0;
    for (int i = 0; i < g_ngp; i++)
    {
        const GP* q = &g_gp[i];
        uint32_t bx = q->f[F_BX], by = q->f[F_BY];
        int x0 = (bx & 0xFFFF) >> 3, x1 = (bx >> 16) >> 3, y0 = (by & 0xFFFF) >> 3, y1 = (by >> 16) >> 3;
        int tri = (q->f[F_BITS] & 15) == 1 && (x1 > x0 || y1 > y0);
        for (int ty = y0; ty <= y1; ty++) for (int tx = x0; tx <= x1; tx++)
        {
            if (tri && !gpu_bloco_cruza(q, tx, ty)) continue;
            uint32_t t = (uint32_t)(ty * 256 + tx); if (!g_tcnt[t]++) g_tat[g_nat++] = t;
        }
    }
    size_t total = 0;
    for (int k = 0; k < g_nat; k++) { uint32_t t = g_tat[k]; g_toff[t] = g_tpos[t] = (uint32_t)total; total += g_tcnt[t]; }
    if (total > g_caplista) { g_caplista = total * 2; g_lista = (uint32_t*)realloc(g_lista, g_caplista * 4); }
    if ((size_t)g_nat * 3 > g_captrip) { g_captrip = (size_t)g_nat * 6; g_trip = (uint32_t*)realloc(g_trip, g_captrip * 4); }
    for (int i = 0; i < g_ngp; i++)
    {
        const GP* q = &g_gp[i];
        uint32_t bx = q->f[F_BX], by = q->f[F_BY];
        int x0 = (bx & 0xFFFF) >> 3, x1 = (bx >> 16) >> 3, y0 = (by & 0xFFFF) >> 3, y1 = (by >> 16) >> 3;
        int tri = (q->f[F_BITS] & 15) == 1 && (x1 > x0 || y1 > y0);
        for (int ty = y0; ty <= y1; ty++) for (int tx = x0; tx <= x1; tx++)
        {
            if (tri && !gpu_bloco_cruza(q, tx, ty)) continue;
            g_lista[g_tpos[ty * 256 + tx]++] = (uint32_t)i;
        }
    }
    for (int k = 0; k < g_nat; k++) { uint32_t t = g_tat[k]; g_trip[k * 3] = t; g_trip[k * 3 + 1] = g_toff[t]; g_trip[k * 3 + 2] = g_tcnt[t]; g_tcnt[t] = 0; }
    // 2) manda e desenha
    gpu_sobe(B_PRIMS, g_gp, (size_t)g_ngp * sizeof(GP));
    gpu_sobe(B_TILES, g_trip, (size_t)g_nat * 12);
    gpu_sobe(B_LISTA, g_lista, total * 4);
    G.UseProgram(g_gpu_prog_raster);
    G.DispatchCompute((gpu_uint)g_nat, 1, 1);
    G.MemoryBarrier(0x2000u | 0x200u);   /* SHADER_STORAGE | BUFFER_UPDATE */
    g_gpu_lotes++; g_gpu_prims_n += (unsigned long)g_ngp; g_gpu_lista_n += (unsigned long)total; g_gpu_por_mot[g_gpu_mot & 7]++; g_gpu_mot = 0;
    g_ngp = 0;
    g_t_gpu_cpu += __builtin_ia32_rdtsc() - tf0;
}
static GP* gpu_nova(void)
{
    if (g_ngp >= g_capgp) { g_capgp = g_capgp ? g_capgp * 2 : 8192; g_gp = (GP*)realloc(g_gp, (size_t)g_capgp * sizeof(GP)); }
    GP* q = &g_gp[g_ngp]; memset(q, 0, sizeof *q); return q;
}
// estado de desenho -> campos (como monta_dc)
static void gpu_estado(GP* q, const RS* st, uint32_t prim, int ctx, int tme, int fst, int sombra)
{
    uint64_t frame = st->reg[0x4C + ctx], zbuf = st->reg[0x4E + ctx], test = st->reg[0x47 + ctx], alpha = st->reg[0x42 + ctx], sc = st->reg[0x40 + ctx];
    uint32_t* f = q->f;
    f[F_FBP] = (frame & 0x1FF) * 32; f[F_FBW] = (frame >> 16) & 0x3F; f[F_FPSM] = (frame >> 24) & 0x3F; f[F_FBMSK] = (uint32_t)(frame >> 32);
    f[F_ZBP] = (zbuf & 0x1FF) * 32; f[F_ZPSM] = ((zbuf >> 24) & 15) | 0x30;
    f[F_ZTST] = ((test >> 16) & 1) ? (uint32_t)((test >> 17) & 3) : 1;
    f[F_ATST] = (test >> 1) & 7; f[F_AREF] = (test >> 4) & 0xFF; f[F_AFAIL] = (test >> 12) & 3;
    f[F_ABCD] = (uint32_t)(alpha & 0xFF); f[F_FIX] = (alpha >> 32) & 0xFF;
    f[F_SCX] = (uint32_t)(sc & 0x7FF) | (uint32_t)(((sc >> 16) & 0x7FF) << 16); f[F_SCY] = (uint32_t)((sc >> 32) & 0x7FF) | (uint32_t)(((sc >> 48) & 0x7FF) << 16);
    uint32_t b = 0;
    if (tme) b |= GB_TME; if (fst) b |= GB_FST; if (sombra) b |= GB_SOMBRA; if ((prim >> 6) & 1) b |= GB_ABE;
    if (st->reg[0x4A + ctx] & 1) b |= GB_FBA; if (test & 1) b |= GB_ATE; if ((zbuf >> 32) & 1) b |= GB_ZMSK;
    if (tme)
    {
        Tex0 t = tex0(st, ctx);
        f[F_TBP] = t.tbp; f[F_TBW] = t.tbw; f[F_TPSM] = t.psm; f[F_TW] = t.tw; f[F_TH] = t.th; f[F_TFX] = t.tfx; f[F_CBP] = t.cbp; f[F_CPSM] = t.cpsm; f[F_CSA] = t.csa;
        if (t.tcc) b |= GB_TCC;
        uint64_t cl = st->reg[0x08 + ctx];
        f[F_WM] = (uint32_t)(cl & 15); f[F_MINU] = (cl >> 4) & 0x3FF; f[F_MAXU] = (cl >> 14) & 0x3FF; f[F_MINV] = (cl >> 24) & 0x3FF; f[F_MAXV] = (cl >> 34) & 0x3FF;
        f[F_AEM] = (st->reg[0x3B] >> 15) & 1; f[F_TA0] = st->reg[0x3B] & 0xFF; f[F_TA1] = (st->reg[0x3B] >> 32) & 0xFF;
    }
    f[F_BITS] = b;
}
static void gpu_prim(const Prim* p)
{
    const RS* st = p->st; int ctx = p->ctx;
    uint64_t sc = st->reg[0x40 + ctx];
    int sx0 = (int)(sc & 0x7FF), sx1 = (int)((sc >> 16) & 0x7FF), sy0 = (int)((sc >> 32) & 0x7FF), sy1 = (int)((sc >> 48) & 0x7FF);
    GP* q = gpu_nova();
    int x0, x1, y0, y1;
    if (p->tipo == 1)
    {   // triângulo: pesos baricêntricos e atributos como funções lineares a partir do canto (ox, oy)
        const PV *a = &p->v[0], *b = &p->v[1], *c = &p->v[2];
        float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
        if (fabsf(area) < 1e-6f) return;
        x0 = (int)floorf(fminf(a->x, fminf(b->x, c->x))); x1 = (int)ceilf(fmaxf(a->x, fmaxf(b->x, c->x)));
        y0 = (int)floorf(fminf(a->y, fminf(b->y, c->y))); y1 = (int)ceilf(fmaxf(a->y, fmaxf(b->y, c->y)));
        if (x0 < sx0) x0 = sx0; if (x1 > sx1) x1 = sx1; if (y0 < sy0) y0 = sy0; if (y1 > sy1) y1 = sy1;
        if (x0 > x1 || y0 > y1) return;
        const double inv = 1.0 / area, ox = x0, oy = y0;
        const double w0dx = (b->y - c->y) * inv, w0dy = (c->x - b->x) * inv, w1dx = (c->y - a->y) * inv, w1dy = (a->x - c->x) * inv;
        q->g[0] = (float)ox; q->g[1] = (float)oy;
        q->g[2] = (float)(((b->x - ox) * (c->y - oy) - (b->y - oy) * (c->x - ox)) * inv); q->g[3] = (float)w0dx; q->g[4] = (float)w0dy;
        q->g[5] = (float)(((c->x - ox) * (a->y - oy) - (c->y - oy) * (a->x - ox)) * inv); q->g[6] = (float)w1dx; q->g[7] = (float)w1dy;
        #define GRAD(campo, o) { double dx = (a->campo - c->campo) * w0dx + (b->campo - c->campo) * w1dx, dy = (a->campo - c->campo) * w0dy + (b->campo - c->campo) * w1dy; \
            q->g[o] = (float)(c->campo + dx * (ox - c->x) + dy * (oy - c->y)); q->g[o + 1] = (float)dx; q->g[o + 2] = (float)dy; }
        GRAD(u, 8); GRAD(v, 11); GRAD(q, 14);
        if (p->iip) { GRAD(r, 17); GRAD(g, 20); GRAD(b, 23); GRAD(a, 26); }
        else { q->g[17] = c->r; q->g[20] = c->g; q->g[23] = c->b; q->g[26] = c->a; }
        { double dx = (a->z - c->z) * w0dx + (b->z - c->z) * w1dx, dy = (a->z - c->z) * w0dy + (b->z - c->z) * w1dy;
          q->z[0] = c->z + dx * (ox - c->x) + dy * (oy - c->y); q->z[1] = dx; q->z[2] = dy; }
        #undef GRAD
    }
    else if (p->tipo == 2)
    {   // sprite (retângulo): cobre ceil(x0)..ceil(x1)-1, atributos do segundo vértice
        const PV *a = &p->v[0], *b = &p->v[1];
        float fx0 = a->x < b->x ? a->x : b->x, fx1 = a->x < b->x ? b->x : a->x, fy0 = a->y < b->y ? a->y : b->y, fy1 = a->y < b->y ? b->y : a->y;
        const PV* L = a->x <= b->x ? a : b; const PV* R = L == a ? b : a;
        const PV* Tp = a->y <= b->y ? a : b; const PV* Bt = Tp == a ? b : a;
        x0 = (int)ceilf(fx0); x1 = (int)ceilf(fx1) - 1; y0 = (int)ceilf(fy0); y1 = (int)ceilf(fy1) - 1;
        if (x0 < sx0) x0 = sx0; if (x1 > sx1) x1 = sx1; if (y0 < sy0) y0 = sy0; if (y1 > sy1) y1 = sy1;
        if (x0 > x1 || y0 > y1) return;
        q->g[0] = L->x; q->g[1] = R->x; q->g[2] = Tp->y; q->g[3] = Bt->y; q->g[4] = L->u; q->g[5] = R->u; q->g[6] = Tp->v; q->g[7] = Bt->v;
        q->g[8] = L->u / L->q; q->g[9] = R->u / R->q; q->g[10] = Tp->v / Tp->q; q->g[11] = Bt->v / Bt->q;
        q->g[12] = b->q; q->g[13] = b->r; q->g[14] = b->g; q->g[15] = b->b; q->g[16] = b->a; q->z[0] = b->z;
        if (fx1 > fx0) q->f[F_BITS] |= GB_SXOK; if (fy1 > fy0) q->f[F_BITS] |= GB_SYOK;
    }
    else
    {   // ponto
        const PV* a = &p->v[0];
        x0 = x1 = (int)a->x; y0 = y1 = (int)a->y;
        if (x0 < sx0 || x0 > sx1 || y0 < sy0 || y0 > sy1 || x0 < 0 || y0 < 0) return;
        q->g[4] = a->u; q->g[6] = a->v; q->g[12] = a->q; q->g[13] = a->r; q->g[14] = a->g; q->g[15] = a->b; q->g[16] = a->a; q->z[0] = a->z;
    }
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > 2047) x1 = 2047; if (y1 > 2047) y1 = 2047;
    if (x0 > x1 || y0 > y1) return;
    uint32_t sprite_bits = q->f[F_BITS];
    gpu_estado(q, st, p->prim, ctx, p->tme, p->fst, p->sombra);
    q->f[F_BITS] |= (uint32_t)p->tipo | (sprite_bits & (GB_SXOK | GB_SYOK));
    q->f[F_BX] = (uint32_t)x0 | ((uint32_t)x1 << 16); q->f[F_BY] = (uint32_t)y0 | ((uint32_t)y1 << 16);
    g_ngp++;
    if (g_ngp >= 60000) gpu_flush();
}
// envio de textura: grava os pixels na memória da placa (mesma regra do xfer_pixels)
static void gpu_envio(const XferJob* j)
{
    // sem conflito com os desenhos ainda não mandados: o envio vai antes deles (eles não usam essa área)
    // e o lote continua juntando; com conflito, os desenhos pendentes vão primeiro
    if (j->conf) { g_gpu_mot = 5; gpu_flush(); }
    if (gpu_esta_thread() != g_gpu_thread || !j->bytes || !j->rrw) return;
    int psm = (int)j->psm, bpp = xfer_bpp(psm);
    uint64_t n = (uint64_t)j->bytes * 8 / bpp, rest = (uint64_t)(j->rrh > j->ty ? j->rrh - j->ty : 0) * j->rrw - j->tx;
    if (j->ty >= j->rrh) return;
    if (n > rest) n = rest;
    if (!n) return;
    gpu_sobe(B_DADOS, j->d, (j->bytes + 3) & ~3u);
    G.UseProgram(g_gpu_prog_envio);
    G.Uniform4ui(G.GetUniformLocation(g_gpu_prog_envio, "u_a"), j->dbp, j->dbw, (gpu_uint)psm, (gpu_uint)n);
    G.Uniform4ui(G.GetUniformLocation(g_gpu_prog_envio, "u_b"), j->dsax, j->dsay, j->rrw, j->ty * j->rrw + j->tx);
    G.DispatchCompute((gpu_uint)((n + 255) / 256), 1, 1);
    G.MemoryBarrier(0x2000u | 0x200u);   /* SHADER_STORAGE | BUFFER_UPDATE */
    g_gpu_envios_n++;
}
static void gpu_copia_sombra(uint32_t ini, uint32_t fim)
{   // cópia da área da tela para os efeitos que leem a própria tela (na placa, sem voltar à CPU)
    g_gpu_mot = 6; gpu_flush();
    if (gpu_esta_thread() != g_gpu_thread || fim <= ini) return;
    if (fim > 16384) fim = 16384;
    G.BindBuffer(G_COPY_R, g_gpu_buf[B_VRAM]); G.BindBuffer(G_COPY_W, g_gpu_buf[B_SOMBRA]);
    G.CopyBufferSubData(G_COPY_R, G_COPY_W, (gpu_intptr)ini * 256, (gpu_intptr)ini * 256, (gpu_sizeiptr)(fim - ini) * 256);
    G.MemoryBarrier(0x2000u | 0x200u);   /* SHADER_STORAGE | BUFFER_UPDATE */
}
// traz a memória de vídeo [ini, fim) (em blocos de 256 bytes) da placa para a cópia da CPU
static void gpu_le(uint32_t ini, uint32_t fim)
{
    if (g_gpu != 1) return;
    gpu_flush();
    if (gpu_esta_thread() != g_gpu_thread) return;
    if (fim > 16384) fim = 16384; if (fim <= ini) return;
    G.BindBuffer(G_SSBO, g_gpu_buf[B_VRAM]);
    G.GetBufferSubData(G_SSBO, (gpu_intptr)ini * 256, (gpu_sizeiptr)(fim - ini) * 256, (uint8_t*)vram + (size_t)ini * 256);
    g_gpu_leituras++;
}
// imagem da tela montada na própria placa, entregue com 1 quadro de atraso: a thread do desenho não espera
// a placa terminar (antes parava ~10 ms por quadro esperando). Devolve 1 se "out" recebeu uma imagem.
static int gpu_tela(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t dbx, uint32_t dby, int W, int H, uint32_t* out)
{
    static void* cerca[2]; static int wq[2], hq[2], k, tem[2];
    static gpu_uint qy[2]; static int qk, qaberta, qtem[2];
    if (g_gpu != 1 || gpu_esta_thread() != g_gpu_thread) return 0;
    if (!qy[0]) G.GenQueries(2, qy);
    uint64_t t0 = __builtin_ia32_rdtsc();
    g_gpu_mot = 7; gpu_flush();
    G.UseProgram(g_gpu_prog_tela);
    G.BindBufferBase(G_SSBO, 6, g_gpu_buf[B_SAIDA0 + k]);
    G.Uniform4ui(G.GetUniformLocation(g_gpu_prog_tela, "u_a"), fbp, fbw ? fbw : 1, psm, (gpu_uint)W);
    G.Uniform4ui(G.GetUniformLocation(g_gpu_prog_tela, "u_b"), dbx, dby, (gpu_uint)H, 0);
    G.DispatchCompute((gpu_uint)((W + 15) / 16), (gpu_uint)((H + 15) / 16), 1);
    G.MemoryBarrier(0x2000u | 0x200u);   /* SHADER_STORAGE | BUFFER_UPDATE */
    // tempo da placa neste quadro (do fim da imagem anterior até aqui)
    if (qaberta) { G.EndQuery(0x88BF); qtem[qk] = 1; qaberta = 0; qk ^= 1; }
    if (qtem[qk]) { unsigned long long ns = 0; G.GetQueryObjectui64v(qy[qk], 0x8866 /*RESULT*/, &ns); g_gpu_ms_soma += ns / 1e6; g_gpu_ms_n++; qtem[qk] = 0; }
    G.BeginQuery(0x88BF /*TIME_ELAPSED*/, qy[qk]); qaberta = 1;
    if (cerca[k]) G.DeleteSync(cerca[k]);
    cerca[k] = G.FenceSync(0x9117 /*GPU_COMMANDS_COMPLETE*/, 0); wq[k] = W; hq[k] = H; tem[k] = 1;
    int ant = k ^ 1; k ^= 1;
    int usa = tem[ant] ? ant : (k ^ 1);   // primeiro quadro: usa o atual (espera)
    if (cerca[usa]) G.ClientWaitSync(cerca[usa], 1 /*FLUSH*/, 100000000ull);
    G.BindBuffer(G_SSBO, g_gpu_buf[B_SAIDA0 + usa]);
    G.GetBufferSubData(G_SSBO, 0, (gpu_sizeiptr)wq[usa] * hq[usa] * 4, out);
    g_t_gpu_tela += __builtin_ia32_rdtsc() - t0;
    return wq[usa] == W && hq[usa] == H;
}
static void gpu_escreve_tudo(void)
{   // a cópia da CPU mudou (cópia local feita na CPU): manda de volta inteira
    if (g_gpu != 1 || gpu_esta_thread() != g_gpu_thread) return;
    gpu_flush();
    G.BindBuffer(G_SSBO, g_gpu_buf[B_VRAM]); G.BufferSubData(G_SSBO, 0, 4u << 20, vram);
    G.MemoryBarrier(0x2000u | 0x200u);   /* SHADER_STORAGE | BUFFER_UPDATE */
}

// ------------------------------------------------------------------ contexto OpenGL próprio (Windows)
#ifdef _WIN32
static uintptr_t gpu_esta_thread(void) { return (uintptr_t)GetCurrentThreadId(); }
static PROC (WINAPI* p_wglGetProcAddress)(LPCSTR);
static void* gpu_getproc_win(const char* n)
{
    void* p = p_wglGetProcAddress ? (void*)p_wglGetProcAddress(n) : 0;
    if (!p || p == (void*)1 || p == (void*)2 || p == (void*)3 || p == (void*)-1) { HMODULE m = GetModuleHandleA("opengl32.dll"); p = m ? (void*)GetProcAddress(m, n) : 0; }
    return p;
}
static LRESULT CALLBACK gpu_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static int gpu_contexto(void)
{   // janela invisível só para ter um contexto OpenGL nesta thread (a do desenho)
    HMODULE gl = LoadLibraryA("opengl32.dll"); if (!gl) return 0;
    HGLRC (WINAPI* cria)(HDC) = (HGLRC (WINAPI*)(HDC))GetProcAddress(gl, "wglCreateContext");
    BOOL (WINAPI* usa)(HDC, HGLRC) = (BOOL (WINAPI*)(HDC, HGLRC))GetProcAddress(gl, "wglMakeCurrent");
    *(void**)&p_wglGetProcAddress = (void*)GetProcAddress(gl, "wglGetProcAddress");
    if (!cria || !usa || !p_wglGetProcAddress) return 0;
    WNDCLASSA wc = { 0 }; wc.lpfnWndProc = gpu_wndproc; wc.hInstance = GetModuleHandleA(0); wc.lpszClassName = "rda_gpu_gs";
    RegisterClassA(&wc);
    HWND h = CreateWindowA("rda_gpu_gs", "", WS_POPUP, 0, 0, 1, 1, 0, 0, wc.hInstance, 0);
    if (!h) return 0;
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    int pf = ChoosePixelFormat(dc, &pfd); if (!pf || !SetPixelFormat(dc, pf, &pfd)) return 0;
    HGLRC rc = cria(dc); if (!rc || !usa(dc, rc)) return 0;
    const char* (WINAPI* gs_)(unsigned) = (const char* (WINAPI*)(unsigned))GetProcAddress(gl, "glGetString");
    if (gs_) LOG("[gpu-gs] placa: %s | OpenGL %s\n", gs_(0x1F01), gs_(0x1F02));
    gs_gpu_getproc = gpu_getproc_win;
    return 1;
}
#else
#include <pthread.h>
static uintptr_t gpu_esta_thread(void) { return (uintptr_t)pthread_self(); }
static int gpu_contexto(void) { return gs_gpu_getproc != 0; }   // teste: quem chama já criou o contexto
#endif

// liga o desenho pela placa (na thread que vai desenhar). RDA_GPU=0 desliga.
static int gpu_tenta(void)
{
    if (g_gpu >= 0) return g_gpu;
    g_gpu = 0;
    const char* e = getenv("RDA_GPU");
    if (e && *e == '0') { LOG("[gpu-gs] desligado (RDA_GPU=0): desenho pelo processador\n"); return 0; }
    if (!gpu_contexto() || !gpu_inicia()) { LOG("[gpu-gs] placa indisponível: desenho pelo processador\n"); return 0; }
    g_gpu = 1;
    return 1;
}
