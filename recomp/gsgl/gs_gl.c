/*
 * GS rasterization on OpenGL 3.3.
 *
 * Render targets: one per framebuffer (FBP/FBW/PSM) the game draws to, rendered
 * at `scale` x native resolution. Colors are stored as RGBA16F with rgb = C/255
 * and a = A/128, so GS blend factors (A/128, FIX/128, up to ~2.0) map directly
 * to GL blend factors without clamping.
 *
 * Textures: decoded from emulated GS memory (gs_mem.c) and cached per TEX0/CLUT,
 * invalidated by page write generations. A texture whose base pointer is a render
 * target samples that render target directly (render-to-texture effects, the
 * frame-blend copy in PS2_swap, ...).
 */
#include "gs.h"
#include "native.h"
#include "textures.h"
#include "hdpack.h"
#define XXH_INLINE_ALL
#include <xxhash.h>
#include "costumes.h"
#include "costumes_render.h"
#include "host/prof.h"
#include "stream.h"
#include "ps2_platform.h"
#include "render/gl_loader.h"
#include "movie/movie.h"
#include "../port_hud.h"
#include "pc_parse.h"   /* pc_fopen (aquece_gl.txt) */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

extern SDL_Window* g_window;

/* ---------------- configuration ---------------- */
static float g_scale = 2.0f;        /* internal resolution multiplier */
static int   g_margin_x = 0;        /* extra GS pixels on each side (widescreen) */

/* ---------------- render targets ---------------- */
static int psm_is16(uint32_t psm) { return psm == PSMCT16 || psm == PSMCT16S || psm == PSMZ16 || psm == PSMZ16S; }

#define MAX_RT 32
#define RT_COLOR_BUDGET ((size_t)256 * 1024 * 1024)
typedef struct {
    int used;
    uint32_t fbp, fbw, psm;
    int vw, vh;            /* virtual GS size covered */
    int pw, ph;            /* physical texture size */
    GLuint tex, fbo, depth;
    uint32_t zbp;
    uint64_t last_use;
    int stale;             /* GS memory under it was overwritten by a transfer */
    int pending_reload;    /* reload from GS memory before the next draw unless it is fully overwritten */
    int has_box, bx0, by0, bx1, by1;   /* area drawn since it last mirrored GS memory (GS pixels);
                                          outside it GS memory is the authoritative copy */
    int zrow;              /* GS rows zrow.. are 0 across the whole width in every channel (fast_clear) */
    int ld0, ld1;          /* port do Dead Aim: faixa de linhas que os envios à memória mudaram (recarga só dela) */
    uint64_t seq;          /* port do Dead Aim: número do último lote desenhado nele (o mais novo vale quando alvos se sobrepõem) */
} RenderTarget;
static RenderTarget rts[MAX_RT];
static uint64_t rt_use_clock;
/* what the executed frame did first to each target (replay targets, below) */
enum { FIRST_NONE, FIRST_COVER, FIRST_READ };
static struct { int how, x0, y0, x1, y1; } first[MAX_RT];   /* COVER: area overwritten (physical pixels, x0..x1-1) */
static uint64_t frame_no;
static int scene_smooth, scene_dith;   /* Dithering: the 3D scene being drawn keeps its fraction; the image is dithered (gs_scene_begin) */
static uint32_t stat_prims, stat_flushes, stat_reloads, stat_reload_hits, stat_decodes, stat_decode_px;
static uint32_t stat_prims_tot, stat_flushes_tot;   /* port do Dead Aim: somas para o log de desempenho (os de cima zeram a cada quadro) */
/* RECVX_GPU_TIME=2: the kind of GPU work that follows (gp_mark, below) */
enum { GP_OTHER, GP_3D_OPAQUE, GP_3D_BLEND, GP_GS_RTREAD, GP_GS_TEX, GP_GS_FLAT, GP_FINAL_COPY, GP_REPLAY_START, GP_CAPTURE,
       GP_RELOAD, GP_AA, GP_PRESENT, GP_OVERLAY, GP_CLEAR, GP_N };
void gp_mark(int cat);
/* RECVX_AB=mask (test aid, with RECVX_GPU_TIME): the optimizations in mask (1 fast clear, 8 the
   whole-target clear, 16 the capture pool, 32 same-value rewrites kept in the batch,
   64 triangle separation for reflective models) are off in
   every other 2-second log interval ("gputime: ab 0" on, "ab 1" off), so one run compares both
   under the same load */
static int ab_mask = -1, ab_phase;
static int ab_off(int bit)
{
    if (ab_mask < 0) ab_mask = SDL_getenv("RECVX_AB") ? SDL_atoi(SDL_getenv("RECVX_AB")) : 0;
    return (ab_mask & bit) && ab_phase;
}
int gs_ab_off(int bit) { return ab_off(bit); }
uint64_t gs_frame_count(void) { extern uint64_t stream_game_frames(void); return stream_game_frames(); }

/* ---------------- texture cache ---------------- */
#define MAX_TEX 512
typedef struct {
    int used;
    uint64_t tex0_key, texa;
    uint32_t clut_hash;
    uint32_t page0, page1;
    uint64_t content;   /* hash of the GS pages the texture spans */
    int w, h;
    GLuint tex;
    uint64_t last_use;
} TexEntry;
static TexEntry texcache[MAX_TEX];
/* One-based links keep zero-initialized buckets empty. Only the GS
   thread owns these entries. Unlink the victim before clearing it. */
static uint16_t tex_head[1024], tex_next[MAX_TEX], tex_bucket[MAX_TEX];
static void tex_unlink(unsigned i)
{
    uint16_t* link = &tex_head[tex_bucket[i]];
    while (*link && *link != i + 1) link = &tex_next[*link - 1];
    if (*link) *link = tex_next[i];
}
static void tex_link(unsigned i, unsigned bucket)
{
    tex_bucket[i] = bucket;
    tex_next[i] = tex_head[bucket];
    tex_head[bucket] = i + 1;
}
static int tex_matches(const TexEntry* t, uint64_t key, uint64_t content, uint32_t ch, uint32_t psm, uint64_t texa)
{
    return t->used && t->tex0_key == key && t->content == content && t->clut_hash == ch &&
           ((!psm_is16(psm) && psm != PSMCT24) || t->texa == texa);
}
/* texture cache is content-addressed: games stream different textures through the same
   VRAM slots, so entries are keyed on a hash of the pages they cover */
static uint64_t page_hash[512];
static uint8_t page_dirty[512];
static int page_hash_init;
static uint64_t memory_revision, page_revision[512], reload_revision;

static void memory_changed(uint32_t first, uint32_t count)
{
    if (count > 512) count = 512;
    const uint64_t revision = ++memory_revision;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t page = (first + i) & 511;
        page_dirty[page] = 1;
        page_revision[page] = revision;
    }
}

void gsgl_memory_replaced(void) { memory_changed(0, 512); }

static uint64_t rows_revision(const RenderTarget* rt, int y0, int y1)
{
    const unsigned page_height = psm_is16(rt->psm) ? 64 : 32;
    const unsigned first = rt->fbp + y0 / page_height * rt->fbw;
    const unsigned end = rt->fbp + ((y1 - 1) / page_height + 1) * rt->fbw;
    uint64_t revision = reload_revision;
    for (unsigned p = first; p < end; p++)
        if (page_revision[p & 511] > revision) revision = page_revision[p & 511];
    return revision;
}

static uint64_t page_hash_get(uint32_t p)
{
    if (!page_hash_init) { memset(page_dirty, 1, sizeof(page_dirty)); page_hash_init = 1; }
    if (page_dirty[p]) {
        page_hash[p] = XXH3_64bits(gs_mem + (size_t)p * 8192, 8192);
        page_dirty[p] = 0;
    }
    return page_hash[p];
}

/* ---------------- batching ---------------- */
#define GROW_TO(ptr, need, cap) do { if ((need) > (cap)) { (cap) = (need) * 2 + 1024; (ptr) = realloc((ptr), (cap) * sizeof(*(ptr))); \
                                       if (!(ptr)) host_fatal("Not enough graphics memory (%zu entries).", (size_t)(cap)); } } while (0)
typedef struct {
    float x, y, z, w;     /* GS pixel position and depth; homogeneous (times w) for native 3D, else w = 1 */
    float s, t, q;
    float r, g, b, a;
    float fog;
    float clip[2];        /* native 3D: near/far clip distances (others: always inside) */
    float box[4];         /* port do Dead Aim: a fixed-UV sprite's texel centres (u lo, u hi, v lo, v hi): the 2D filter's
                             taps stay inside it (others: unbounded) */
} GlVertex;

#define MAX_VERTS 65536
static GlVertex vertex_store[MAX_VERTS];
static GlVertex* vbuf = vertex_store;
static int vcount;
/* vertex stream: batches are appended and the buffer orphaned when full, so a batch never
   overwrites data the GPU may still be drawing from (no implicit sync per batch) */
#define VBO_VERTS (MAX_VERTS * 8)
static int vbo_first;
/* parts of the batch drawn from the executed frame's vertices on the GPU (svbo, a replay's
   unblended native strips, gs_draw_native_cached) instead of vbuf: batch positions
   start..start+count-1 (vbuf has a gap there), static vertex first */
typedef struct { int start, count, first; } StaticRun;
static StaticRun* sruns; static int nsruns, csruns;
/* a two-pass batch's groups (gs_batch_rewrite): batch positions where the next one starts */
static int* pgrp; static int npgrp, cpgrp;
static GLenum batch_mode = GL_TRIANGLES;
enum { DRAW_UI = 1, DRAW_GEOMETRY = 2, DRAW_WORLD = 4 };
static uint8_t target_draws[512], previous_target_draws[512];
static int original_ui = -1;
static int ui_filter_enabled(void)
{
    if (original_ui < 0) original_ui = SDL_getenv("RDA_ORIGINAL_UI_FILTER") != NULL;
    return !original_ui && g_scale > 1.0f;
}
static int batch_tri;          /* port do Dead Aim: o lote tem triângulos (modelo 3D), não só sprites */
static float batch_field_end;
static int batch_full_cover; /* batch is a single opaque sprite covering x 0..fbw*64, y 0..>=448 */
static int batch_sprite_first; /* batch starts with a sprite, no alpha test, no FBMSK (rt_first_draw) */

typedef struct {
    uint64_t prim;      /* attribute bits of PRIM */
    GsContext ctx;
    uint64_t texa, fogcol, pabe, colclamp;
    uint32_t epoch;     /* gs_tex_epoch when set up: a batch never spans a change (replay resources) */
} DrawState;
static DrawState batch_state;
static int batch_valid;

static GLuint vao, vbo, present_vao, svao, svbo;
/* the GS program in variants, compiled at start: the shader with only the branches a draw takes
   (V_ATEST alpha test, V_TEX texture, V_REGION region clamp/repeat, V_FOG fog; Dithering's finer
   colour, gs_scene_begin: V_SMOOTH the 3D scene, V_RTMIX a render-target read while dithering;
   compiled at start with the setting on, else a family of 16 at once when first used). Without the alpha
   test the shader has no discard, so the GPU tests depth before shading (hidden pixels cost
   nothing); the others save the work and registers of the branches. The arithmetic of a taken
   branch is the same in every variant. */
enum { V_ATEST = 1, V_TEX = 2, V_REGION = 4, V_FOG = 8, V_SMOOTH = 16, V_RTMIX = 32, NPROG = 64 };
typedef struct { GLint live_lens, live_pivot, live_view, rt_size, rt_margin, meio, meio_tex, rt_texel, field_last, tme, tfx, tcc, fst, texsize, fge, fogcol, ate, atst, aref,
                 tex, tex_alpha_scale, texofs, premul, zscale, clamp_mode, clamp_vals, afail_pass, rt16; } ProgUni;
static GLuint progs[NPROG];
static ProgUni pu[NPROG], *pcur = &pu[0];
static GLuint present_progs[2];   /* without, with DITH */
static GLint up_tex[2], up_rect[2], up_pic[2], up_ss[2];

static const char* vs_src =
    "#version 330 core\n"

    "layout(location=0) in vec4 a_pos;\n"
    "layout(location=1) in vec3 a_stq;\n"
    "layout(location=2) in vec4 a_col;\n"
    "layout(location=3) in float a_fog;\n"
    "layout(location=4) in vec2 a_clip;\n"
    "layout(location=5) in vec4 a_box;\n"
    "uniform vec4 u_live_lens,u_live_pivot; uniform vec2 u_live_view; uniform vec2 u_rt_size; uniform float u_rt_margin; uniform float u_zscale; uniform float u_meio;\n"
    /* everything perspective-correct: for GS vertices w = 1, so that is the GS's screen-space
       interpolation; native 3D triangles stay whole where VU1 would have cut them at the guard
       band, and screen-linear colour/fog across a triangle reaching far off-screen near the
       camera is wrong (walls came out fully fogged in third-person view) */
    "out vec3 v_stq; out vec4 v_col; out float v_fog; flat out vec4 v_box;\n"
    "void main(){\n"
    "  float w = a_pos.w;\n"
    /* port do Dead Aim: o GS amostra cada pixel na coordenada inteira e o OpenGL no meio do pixel (+0.5).
       Deslocando a geometria meio pixel da imagem (meio pixel do GS em 1x; em Nx, 0.5/N do GS: cada pixel do
       GS vira N x N pixels que amostram de i até i + (N-1)/N, sem passar do pixel), cobertura e coordenadas de textura ficam iguais às do GS:
       sem isso, sprites com coordenadas .5 (texto, efeitos de tela em faixas) ganhavam uma linha/coluna a
       mais e liam o texel vizinho (linhas na tela, fantasmas embaixo do texto). */
    "  vec2 p = (vec2(a_pos.x + (u_rt_margin + u_meio) * w, a_pos.y + u_meio * w) / u_rt_size) * 2.0 - w;\n"
    /* port do Dead Aim: como no GS, um Z maior que o formato do buffer de profundidade fica no máximo dele
       (o HUD e a mira vêm com Z 0xFFFFFF num buffer de 16 bits: o OpenGL cortava tudo pelo plano de trás) */
    "  float zz = a_pos.z * u_zscale; if (w == 1.0) zz = min(zz, 1.0 - u_zscale);\n"
    "  if(any(notEqual(u_live_view,vec2(0.)))) {\n"
    "    vec2 focal=2.*u_live_lens.xy/u_rt_size;\n"
    "    float invZ=(a_pos.z-u_live_lens.z*w)/u_live_lens.w;\n"
    "    vec3 center=vec3(u_live_pivot.x,0.,u_live_pivot.y)*invZ;\n"
    "    vec3 v=vec3(p/focal,w)-center;\n"
    "    float s=u_live_pivot.z,c=u_live_pivot.w;\n"
    "    float yaw=u_live_view.x,pitch=u_live_view.y;\n"
    "    v+=vec3(yaw*(s*v.y-c*v.z),-yaw*s*v.x-pitch*v.z,yaw*c*v.x+pitch*v.y);\n"
    "    v+=center;\n"
    "    zz+=(v.z-w)*u_live_lens.z*u_zscale;\n"
    "    w=v.z;p=v.xy*focal;\n"
    "  }\n"
    "  gl_Position = vec4(p, zz * 2.0 - w, w);\n"
    "  gl_ClipDistance[0] = a_clip.x; gl_ClipDistance[1] = a_clip.y;\n"
    "  v_stq = a_stq; v_col = a_col; v_fog = a_fog; v_box = a_box;\n"
    "}\n";

static const char* fs_src =   /* (after "#version" and the variant's #defines) */
    "in vec3 v_stq; in vec4 v_col; in float v_fog; flat in vec4 v_box;\n"
    "uniform sampler2D u_tex;\n"
    "uniform int u_tme, u_tfx, u_tcc, u_fst, u_fge, u_ate, u_atst, u_premul, u_afail_pass;\n"
    "uniform float u_aref, u_tex_alpha_scale;\n"
    "uniform vec2 u_texsize; uniform vec4 u_texofs; uniform vec4 u_fogcol;\n"
    "uniform ivec4 u_clamp_mode; uniform vec4 u_clamp_vals; uniform vec4 u_rt16; uniform float u_meio_tex;\n"
    "uniform float u_field_last, u_rt_texel;\n"
    "layout(location=0) out vec4 o_col;\n"
    "vec2 wrap(vec2 tc){\n"
    "  vec2 t = tc;\n"
    "#if REGION\n"
    /* port do Dead Aim: com filtro bilinear o GS prende cada uma das 4 amostras dentro da região; prender só o
       ponto central deixava a amostra vizinha (fora da região) entrar: linhas/fantasmas na borda do texto */
    "  vec2 lo = u_clamp_mode.z != 0 ? vec2(0.5) : vec2(0.0), hi = u_clamp_mode.z != 0 ? vec2(0.5) : vec2(0.999);\n"
    "  if (u_clamp_mode.x == 2) t.x = clamp(t.x, u_clamp_vals.x + lo.x, u_clamp_vals.y + hi.x);\n"
    "  if (u_clamp_mode.y == 2) t.y = clamp(t.y, u_clamp_vals.z + lo.y, u_clamp_vals.w + hi.y);\n"
    "  if (u_clamp_mode.x == 3) t.x = float((int(floor(t.x)) & int(u_clamp_vals.x)) | int(u_clamp_vals.y)) + fract(t.x);\n"
    "  if (u_clamp_mode.y == 3) t.y = float((int(floor(t.y)) & int(u_clamp_vals.z)) | int(u_clamp_vals.w)) + fract(t.y);\n"
    "#endif\n"
    "  return t;\n"
    "}\n"
    "void main(){\n"
    "  vec4 c = v_col * 255.0;\n"     /* GS 0..255 integer domain */
    "#if SMOOTH == 2\n"
    "  vec3 tfr = vec3(0.0), tsl = vec3(0.0);\n"
    "#endif\n"
    "#if TEX\n"
    "  {\n"
    "    vec2 tc = (u_fst != 0) ? v_stq.xy : (v_stq.xy / v_stq.z) * u_texsize;\n"
    /* port do Dead Aim: em resolução interna N, a geometria fica no grade do GS (u_meio) e a textura é lida
       no centro de cada um dos N x N pedaços do pixel do GS: nunca passa meio texel além do que o GS lê */
    "    tc += u_meio_tex * (dFdx(tc) + dFdy(tc));\n"
    /* 2D art (text, logos, menu panels) magnified on screen: Catmull-Rom reconstruction, then each edge is
       narrowed to about one screen pixel around its interpolated position. Curves keep their shape from the
       bicubic surface, so text reads like a vector font instead of a blurred low-resolution image; soft
       gradients (low local contrast) keep the plain bicubic result. Values stay inside the local range. */
    "    bool crisp = false; vec4 ct = vec4(0.0);\n"
    "    float tpp = max(length(dFdx(tc)), length(dFdy(tc)));\n"
    "    if (u_clamp_mode.w != 0 && tpp < 0.9) {\n"
    "      vec2 cell = tc - vec2(0.5), i0 = floor(cell), f = cell - i0;\n"
    "      vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "      vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);\n"
    "      vec4 sum = vec4(0.0), mn = vec4(1.0), mx = vec4(0.0);\n"
    "      for (int j = -1; j <= 2; j++) {\n"
    "        float wy = j == -1 ? w0.y : j == 0 ? w1.y : j == 1 ? w2.y : w3.y;\n"
    "        for (int i = -1; i <= 2; i++) {\n"
    "          float wx = i == -1 ? w0.x : i == 0 ? w1.x : i == 1 ? w2.x : w3.x;\n"
    /* only texels of the sprite itself: the 4x4 kernel reaches 2 texels out, and beside a logo in an atlas that
       picked up its neighbour (a dotted line next to the Capcom logo's mark) */
    "          vec2 tp = clamp(i0 + vec2(float(i), float(j)) + vec2(0.5), v_box.xz, v_box.yw);\n"
    "          vec4 s = texture(u_tex, wrap(tp) * u_texofs.xy + u_texofs.zw);\n"
    "          sum += s * (wx * wy);\n"
    "          if (i >= 0 && i <= 1 && j >= 0 && j <= 1) { mn = min(mn, s); mx = max(mx, s); }\n"
    "        }\n"
    "      }\n"
    "      vec4 v = clamp(sum, mn, mx), rng = mx - mn;\n"
    "      vec4 n = (v - mn) / max(rng, vec4(1e-4));\n"
    "      float hw = clamp(0.55 * tpp, 0.035, 0.5);\n"
    "      vec4 e = smoothstep(vec4(0.05), vec4(0.22), rng);\n"
    "      ct = mn + rng * mix(n, smoothstep(vec4(0.5 - hw), vec4(0.5 + hw), n), e);\n"
    "      crisp = true;\n"
    "    }\n"
    "    tc = wrap(tc);\n"
    /* GS CLAMP applies to the TEX0 image even if that image points into a
       larger framebuffer allocation. Keep bilinear taps inside that image. */
    "    if (u_rt_texel > 0.0) {\n"
    "      if (u_clamp_mode.x == 1) tc.x = clamp(tc.x, u_rt_texel, u_texsize.x - u_rt_texel);\n"
    "      if (u_clamp_mode.y == 1) tc.y = clamp(tc.y, u_rt_texel, u_texsize.y - u_rt_texel);\n"
    "    }\n"
    "    if (u_field_last > 0.0) tc.y = min(tc.y, u_field_last);\n"
    "    vec4 t = crisp ? ct : texture(u_tex, tc * u_texofs.xy + u_texofs.zw);\n"
    "    t.rgb *= 255.0; t.a *= u_tex_alpha_scale;\n"
    "    if (u_rt16.x != 0.0) {\n"                     /* render target read as 16-bit texels */
    "      t.rgb = floor(clamp(t.rgb, 0.0, 255.0) / 8.0) * 8.0;\n"
    "      t.a = (t.a >= 127.5) ? u_rt16.z : ((u_rt16.w != 0.0 && t.r + t.g + t.b == 0.0) ? 0.0 : u_rt16.y);\n"
    "    }\n"
    "#if SMOOTH == 2\n"
    "    tfr = t.rgb - floor(t.rgb + 0.07);\n"
    "    tsl = (u_tfx == 1) ? vec3(1.0) : c.rgb / 128.0;\n"
    "#endif\n"
    "    vec4 r;\n"
    "    if (u_tfx == 0) { r.rgb = t.rgb * c.rgb / 128.0; r.a = (u_tcc != 0) ? t.a * c.a / 128.0 : c.a; }\n"
    "    else if (u_tfx == 1) { r.rgb = t.rgb; r.a = (u_tcc != 0) ? t.a : c.a; }\n"
    "    else if (u_tfx == 2) { r.rgb = t.rgb * c.rgb / 128.0 + c.a; r.a = (u_tcc != 0) ? t.a + c.a : c.a; }\n"
    "    else { r.rgb = t.rgb * c.rgb / 128.0 + c.a; r.a = (u_tcc != 0) ? t.a : c.a; }\n"
    "    c = min(r, vec4(255.0));\n"
    "  }\n"
    "#endif\n"
    "#if FOG\n"
    "  { float f = clamp(v_fog, 0.0, 255.0); c.rgb = (f * c.rgb + (255.0 - f) * u_fogcol.rgb) / 256.0;\n"
    "#if SMOOTH == 2\n"
    "    tsl *= f / 256.0;\n"
    "#endif\n"
    "  }\n"
    "#endif\n"
    /* SMOOTH (Dithering, gs_scene_begin; a variant, so the GPU branches on nothing more): 0 the GS's
       truncation to whole levels (also the 2D over a dithered scene). 1 (the 3D scene):
       a value between two levels keeps its fraction, half a level lower, so a gradient runs through
       the middle of the steps the truncation makes (the same brightness on average); a whole value
       stays. 2 (a draw reading a render target, e.g. the display copy): the texel's fraction from 1
       blends the results of its two levels, each as the GS computes it (a whole texel: as 0, with
       the 16F target's rounding of k/255 below k snapped back to k). Alpha, which tests compare,
       stays whole. */
    "#if SMOOTH == 1\n"
    "  c.a = floor(c.a + 0.0001);\n"
    "  c.rgb = mix(max(c.rgb - 0.5, 0.0), floor(c.rgb + 0.0001), lessThan(abs(c.rgb - floor(c.rgb + 0.5)), vec3(0.001)));\n"
    "#elif SMOOTH == 2\n"
    "  c.a = floor(c.a + 0.0001);\n"
    "  c.rgb = mix(floor(c.rgb - tfr * tsl + 0.0001), floor(c.rgb + (1.0 - tfr) * tsl + 0.0001), tfr * step(0.07, tfr));\n"
    "#else\n"
    "  c = floor(c + 0.0001);\n"
    "#endif\n"
    "#if ATEST\n"
    "  if (u_ate != 0) {\n"
    "    bool pass = true;\n"
    "    if (u_atst == 0) pass = false;\n"
    "    else if (u_atst == 2) pass = c.a < u_aref;\n"
    "    else if (u_atst == 3) pass = c.a <= u_aref;\n"
    "    else if (u_atst == 4) pass = c.a == u_aref;\n"
    "    else if (u_atst == 5) pass = c.a >= u_aref;\n"
    "    else if (u_atst == 6) pass = c.a > u_aref;\n"
    "    else if (u_atst == 7) pass = c.a != u_aref;\n"
    "    if (u_afail_pass == 0 && !pass) discard;\n"
    "    if (u_afail_pass == 1 && pass) discard;\n"
    "  }\n"
    "#endif\n"
    "  float as = c.a / 128.0;\n"
    "  vec3 rgb = c.rgb / 255.0;\n"
    "  if (u_premul == 1) rgb *= (1.0 + as);\n"
    "  o_col = vec4(rgb, as);\n"
    "}\n";

static const char* present_vs =
    "#version 330 core\n"
    "uniform vec4 u_rect;\n"
    "out vec2 v_uv;\n"
    "void main(){\n"
    "  vec2 c = vec2((gl_VertexID & 1) != 0 ? 1.0 : 0.0, (gl_VertexID & 2) != 0 ? 1.0 : 0.0);\n"
    "  v_uv = vec2(mix(u_rect.x, u_rect.z, c.x), mix(u_rect.y, u_rect.w, c.y));\n"
    "  gl_Position = vec4(c.x * 2.0 - 1.0, 1.0 - c.y * 2.0, 0.0, 1.0);\n"
    "}\n";
/* u_pic: picture calibration (brightness offset, contrast, 1 / gamma, on); off at the neutral
   values, so the image is the same as without it. gs_picture is the same on the CPU.
   u_ss: taps across and down, the step between them (draw_display): one bilinear tap per window
   pixel while the picture is enlarged; reduced (an Internal Resolution above the window), an even
   grid over the pixel's footprint, so every texel counts (supersampling) instead of a bilinear
   sample of every few.
   DITH (Dithering, a frame with a 3D scene: gs_scene_begin; the second program): a threshold per
   window pixel (interleaved gradient noise, Jimenez 2014: evenly spread, no visible grid), fixed on the screen (no crawl, the same in in-between images), rounds the fraction a 3D
   draw kept (SMOOTH) up or down, so the gradient between two 8-bit levels shows as a fine
   pattern instead of a step. A pixel already on an 8-bit level before the calibration (text, menus,
   2D, flat colours: integer GS output) is written as without it. */
static const char* present_fs =   /* (after "#version" and DITH) */
    "in vec2 v_uv; uniform sampler2D u_tex; uniform vec4 u_pic, u_ss; out vec4 o;\n"
    "void main(){\n"
    "  vec3 c = vec3(0.0);\n"
    "  int nx = int(u_ss.x), ny = int(u_ss.y);\n"
    "  for (int j = 0; j < ny; j++)\n"
    "    for (int i = 0; i < nx; i++)\n"
    "      c += clamp(texture(u_tex, v_uv + vec2(float(i) - 0.5 * float(nx - 1), float(j) - 0.5 * float(ny - 1)) * u_ss.zw).rgb, 0.0, 1.0);\n"
    "  c /= float(nx * ny);\n"
    "#if DITH\n"
    "  vec3 lv = abs(c * 255.0 - floor(c * 255.0 + 0.5));\n"   /* off an 8-bit level (16F keeps k/255 to 0.07) */
    "#endif\n"
    "  if (u_pic.w != 0.0) c = clamp((pow(c, vec3(u_pic.z)) - 0.5) * u_pic.y + 0.5 + u_pic.x, 0.0, 1.0);\n"
    "#if DITH\n"
    "  float t = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));\n"
    "  c = mix(c, floor(c * 255.0 + t) / 255.0, step(0.1, lv));\n"
    "#endif\n"
    "  o = vec4(c, 1.0);\n"
    "}\n";

static int picture(float* b, float* k, float* ig)
{
    *b = g_config.brightness / 200.0f; *k = g_config.contrast / 100.0f; *ig = 10.0f / (g_config.gamma > 0 ? g_config.gamma : 10);
    return g_config.brightness != 0 || g_config.contrast != 100 || g_config.gamma != 10;
}
float gs_picture(float c)
{
    float b, k, ig;
    if (!picture(&b, &k, &ig)) return c;
    c = (SDL_powf(c, ig) - 0.5f) * k + 0.5f + b;
    return c < 0 ? 0 : c > 1 ? 1 : c;
}

static GLuint compile(const char* vs, const char* fs)
{
    GLuint p = glCreateProgram(), s[2];
    const char* src[2] = { vs, fs };
    GLenum type[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    for (int i = 0; i < 2; i++) {
        GLint ok;
        s[i] = glCreateShader(type[i]);
        glShaderSource(s[i], 1, &src[i], NULL);
        glCompileShader(s[i]);
        glGetShaderiv(s[i], GL_COMPILE_STATUS, &ok);
        if (!ok) { char log[2048]; glGetShaderInfoLog(s[i], sizeof(log), NULL, log); host_fatal("Cannot load graphics effects: %s", log); }
        glAttachShader(p, s[i]);
    }
    glLinkProgram(p);
    {
        GLint ok; glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { char log[2048]; glGetProgramInfoLog(p, sizeof(log), NULL, log); host_fatal("Cannot prepare graphics effects: %s", log); }
    }
    glDeleteShader(s[0]); glDeleteShader(s[1]);
    return p;
}

unsigned int gs_gl_compile(const char* vs, const char* fs) { return compile(vs, fs); }   /* aa.c */

static void* gl_getproc(const char* name) { return (void*)SDL_GL_GetProcAddress(name); }

static void prog_build(int v)
{
    static char fs[8192];
    if ((v & V_REGION) && !(v & V_TEX)) return;
    SDL_snprintf(fs, sizeof(fs), "#version 330 core\n#define ATEST %d\n#define TEX %d\n#define REGION %d\n#define FOG %d\n#define SMOOTH %d\n%s",
                 !!(v & V_ATEST), !!(v & V_TEX), !!(v & V_REGION), !!(v & V_FOG), v & V_RTMIX ? 2 : !!(v & V_SMOOTH), fs_src);
    progs[v] = compile(vs_src, fs);
#define U(n) pu[v].n = glGetUniformLocation(progs[v], "u_" #n)
    U(live_lens); U(live_pivot); U(live_view); U(rt_size); U(rt_margin); U(meio); U(meio_tex); U(rt_texel); U(field_last); U(tme); U(tfx); U(tcc); U(fst); U(texsize); U(fge); U(fogcol); U(ate); U(atst); U(aref);
    U(tex); U(tex_alpha_scale); U(texofs); U(premul); U(zscale); U(clamp_mode); U(clamp_vals); U(afail_pass); U(rt16);
#undef U
}

void gs_renderer_init(void)
{
    if (!gl_load(gl_getproc)) host_fatal("OpenGL 3.3 is required. Update your graphics driver.");
    host_log("gl: %s / %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    if (!gs_mem_selftest()) host_fatal("Graphics setup failed. Restart the game.");
    gs_reset();

    for (int v = 0; v < (g_config.dithering ? NPROG : V_SMOOTH); v++) if (!(v & V_SMOOTH) || !(v & V_RTMIX)) prog_build(v);   /* (Dithering's too when on: no pause in play) */
    for (int d = 0; d < 2; d++) {
        static char fs[4096];
        SDL_snprintf(fs, sizeof(fs), "#version 330 core\n#define DITH %d\n%s", d, present_fs);
        present_progs[d] = compile(present_vs, fs);
        up_tex[d] = glGetUniformLocation(present_progs[d], "u_tex");
        up_rect[d] = glGetUniformLocation(present_progs[d], "u_rect");
        up_pic[d] = glGetUniformLocation(present_progs[d], "u_pic");
        up_ss[d] = glGetUniformLocation(present_progs[d], "u_ss");
    }

    glGenVertexArrays(1, &vao);
    glGenVertexArrays(1, &svao);
    glGenVertexArrays(1, &present_vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &svbo);
    for (int i = 0; i < 2; i++) {   /* the vertex stream, the executed frame's native strips */
        glBindVertexArray(i ? svao : vao);
        glBindBuffer(GL_ARRAY_BUFFER, i ? svbo : vbo);
        if (!i) glBufferData(GL_ARRAY_BUFFER, VBO_VERTS * sizeof(GlVertex), NULL, GL_STREAM_DRAW);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)offsetof(GlVertex, x));
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)offsetof(GlVertex, s));
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)offsetof(GlVertex, r));
        glEnableVertexAttribArray(3); glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)offsetof(GlVertex, fog));
        glEnableVertexAttribArray(4); glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)offsetof(GlVertex, clip));
        glEnableVertexAttribArray(5); glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void*)offsetof(GlVertex, box));
    }
    glBindVertexArray(vao);

    g_scale = gs_wanted_scale();
    if (g_config.anti_aliasing || g_config.dithering == 2) {
        extern void aa_prepare(void);
        aa_prepare();
        glUseProgram(0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}
/* native 3D: near/far clipping by clip distances (the clip volume of the VU1 programs).
   Not GL_DEPTH_CLAMP: it disables near-plane clipping, and some drivers then drop
   triangles reaching behind the camera instead of clipping them. On for game draws only:
   the present quad and the overlay (ImGui) write no gl_ClipDistance, and enabled distances
   a shader does not write are undefined. */
static int clip_on;
int rt_sinc_para_leitura(uint32_t tbp, uint32_t tw, uint32_t th, uint32_t tpsm);
void (*gsgl_ao_ler_misturado)(void);   /* port do Dead Aim: diagnóstico do glitch (win_main.c grava os quadros) */
static int g_conflito_quadro; static uint32_t g_conflito_fbp;
static int sc_box[4];   /* a tesoura do lote atual, em pixels do alvo (port: cópia do alvo que lê a si mesmo) */
static void clip_distances(int on)
{
    if (clip_on == on) return;
    if (on) { glEnable(GL_CLIP_DISTANCE0); glEnable(GL_CLIP_DISTANCE1); }
    else { glDisable(GL_CLIP_DISTANCE0); glDisable(GL_CLIP_DISTANCE1); }
    clip_on = on;
}

/* ---------------- render target management ---------------- */

static struct { uint32_t zbp; int pw, ph; GLuint tex; uint64_t last; int zrow; } dz[8];   /* zrow: GS rows zrow.. hold depth 0 */
// The AA pass can replace the color FBO and detach depth. Track the
// world draw's attachment, never assume the scanout FBO still has one.
static struct { GLuint tex; int slot; uint32_t zbp; } world_depth[512];
static int dz_cur;   /* dz[] of the last depth_for */
static uint64_t dz_clock;
/* the depth texture attached to each FBO: attaching it again on every flush made the driver
   revalidate the framebuffer per draw. Forgotten whenever an FBO or depth texture is deleted
   (GL reuses names). */
static struct { GLuint fbo, dt; } att[32];
static int natt;
static void fb_forget(void) { natt = 0; }
static void attach_depth(GLuint fbo, GLuint dt)
{
    int i;
    for (i = 0; i < natt && att[i].fbo != fbo; i++) {}
    if (i < natt && att[i].dt == dt) return;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, dt, 0);
    if (i == natt) { if (natt == 32) { natt = 0; i = 0; } natt++; }
    att[i].fbo = fbo; att[i].dt = dt;
}
/* port do Dead Aim: objetos da placa reaproveitados. Criar uma textura ou um alvo novo custa de 1,5 a 9 ms no
   driver (medido na entrada de sala: dezenas deles nos primeiros quadros, as travadas das áreas não visitadas).
   Os que saem de uso ficam guardados (por formato e tamanho) para o próximo pedido igual, e os tamanhos usados
   ficam anotados em aquece_gl.txt: na sessão seguinte são criados durante os logos, antes de fazerem falta. */
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
enum { GPOOL = 64, RTPOOL = 24, AQ_MAX = 1000, P8POOL = 512 };
static int gq_ligado(void);
#define POOL_MAX_BYTES ((size_t)160 << 20)
static struct { GLuint tex; GLenum fmt; int w, h; } gpool[GPOOL];
static int gpool_n; static size_t gpool_bytes;
static struct { GLuint tex, fbo; int w, h; } rtpool[RTPOOL];
static int rtpool_n; static size_t rtpool_bytes;
/* RGBA8 textures of the decoded-texture cache (tex_get), 2026-12-06: creating one (glGenTextures + glTexImage2D)
   cost ~50 us in the driver, 55 of them on the first frame of a room (2.8 ms). Evicted ones come back here (at the
   next frame, as gs_tex_delete) and are taken again by size; the sizes the last session made are created during the
   logos ('c' lines in aquece_gl.txt). OFF by default, RDA_TEXCACHE_POOL=1 turns it on: it cut the render thread's
   work on a room's first frame (texture cache 3.8 -> 1.2 ms) but not the frame interval (room 2 of stage 1: 21.2-21.7 ms
   without, 22.0-22.9 with, 4 runs each), which follows when the game's frame arrives. */
#define P8_MAX_BYTES ((size_t)96 << 20)
static struct { GLuint tex; int w, h; } p8[P8POOL];
static int p8_n; static size_t p8_bytes;
static struct { GLuint tex; int w, h; } *d8; static size_t nd8, cd8;
static struct { char k; unsigned fmt; int w, h; float s; } aq[AQ_MAX];
static int aq_n, aq_lido, aq_saved;
static size_t px_bytes(GLenum fmt, int w, int h) { return (size_t)w * h * (fmt == GL_RGBA16F ? 8 : 4); }
static void aq_caminho(char* p, size_t n) { SDL_snprintf(p, n, "%s/aquece_gl.txt", g_config.save_dir[0] ? g_config.save_dir : "."); }
static void aq_le(void)
{
    char p[1100], linha[128]; FILE* f;
    aq_lido = 1;
    aq_caminho(p, sizeof p);
    if (!(f = pc_fopen(p, "r"))) return;
    while (aq_n < AQ_MAX && fgets(linha, sizeof linha, f)) {
        char k; unsigned fmt; int w, h; float s;
        if (sscanf(linha, "%c %u %d %d %f", &k, &fmt, &w, &h, &s) == 5 && (k == 'r' || k == 't' || k == 'c') && w > 0 && h > 0 && w <= 8192 && h <= 8192)
            { aq[aq_n].k = k; aq[aq_n].fmt = fmt; aq[aq_n].w = w; aq[aq_n].h = h; aq[aq_n].s = s; aq_n++; }
    }
    fclose(f);
    aq_saved = aq_n;
}
/* um tamanho criado agora: anotado uma vez (para o aquecimento da próxima sessão) */
static void aq_anota(char k, GLenum fmt, int w, int h)
{
    /* quantos deste tamanho a sessão já criou x quantas linhas iguais há na lista: uma linha por objeto */
    static struct { char k; unsigned fmt; int w, h; float s; int n; } ses[AQ_MAX]; static int ses_n;
    int i, linhas = 0, *n = NULL;
    if (!aq_lido) aq_le();
    for (i = 0; i < ses_n; i++) if (ses[i].k == k && ses[i].fmt == fmt && ses[i].w == w && ses[i].h == h && ses[i].s == g_scale) { n = &ses[i].n; break; }
    if (!n) {
        if (ses_n == AQ_MAX) return;
        ses[ses_n].k = k; ses[ses_n].fmt = fmt; ses[ses_n].w = w; ses[ses_n].h = h; ses[ses_n].s = g_scale; ses[ses_n].n = 0;
        n = &ses[ses_n++].n;
    }
    ++*n;
    for (i = 0; i < aq_n; i++) if (aq[i].k == k && aq[i].fmt == fmt && aq[i].w == w && aq[i].h == h && aq[i].s == g_scale) linhas++;
    if (*n <= linhas || aq_n == AQ_MAX) return;
    aq[aq_n].k = k; aq[aq_n].fmt = fmt; aq[aq_n].w = w; aq[aq_n].h = h; aq[aq_n].s = g_scale; aq_n++;
}
/* Coalesce room allocations and keep file opens out of the initial burst. */
static void aq_flush(void)
{
    static int pending;
    static unsigned quiet;
    if (aq_saved == aq_n) return;
    if (pending != aq_n) { pending = aq_n; quiet = 0; }
    if (++quiet < 30) return;
    char p[1100]; aq_caminho(p, sizeof p);
    FILE* f = pc_fopen(p, "a");
    if (f) {
        for (int i = aq_saved; i < aq_n; i++)
            fprintf(f, "%c %u %d %d %.3f\n", aq[i].k, aq[i].fmt, aq[i].w, aq[i].h, aq[i].s);
        fclose(f);
    }
    aq_saved = aq_n;
}
static GLuint gpool_new(GLenum fmt, int w, int h)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    if (fmt == GL_RGBA16F) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    else glTexImage2D(GL_TEXTURE_2D, 0, fmt, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}
static void gpool_put(GLuint t, GLenum fmt, int w, int h)
{
    const size_t b = px_bytes(fmt, w, h);
    if (!t) return;
    if (b > POOL_MAX_BYTES) { glDeleteTextures(1, &t); return; }
    while (gpool_n && (gpool_n == GPOOL || gpool_bytes + b > POOL_MAX_BYTES)) {   /* (cheio: os mais antigos saem) */
        glDeleteTextures(1, &gpool[0].tex); gpool_bytes -= px_bytes(gpool[0].fmt, gpool[0].w, gpool[0].h);
        memmove(&gpool[0], &gpool[1], (size_t)--gpool_n * sizeof gpool[0]);
    }
    gpool[gpool_n].tex = t; gpool[gpool_n].fmt = fmt; gpool[gpool_n].w = w; gpool[gpool_n].h = h; gpool_n++;
    gpool_bytes += b;
}
static GLuint gpool_get(GLenum fmt, int w, int h)
{
    for (int i = gpool_n - 1; i >= 0; i--)
        if (gpool[i].fmt == fmt && gpool[i].w == w && gpool[i].h == h) {
            GLuint t = gpool[i].tex;
            gpool_bytes -= px_bytes(fmt, w, h);
            memmove(&gpool[i], &gpool[i + 1], (size_t)(--gpool_n - i) * sizeof gpool[0]);
            return t;
        }
    aq_anota('t', fmt, w, h);
    if (gq_ligado()) { extern unsigned long g_vsync_count; fprintf(stderr, "[gpool] novo v%lu fmt %u %dx%d (estoque %d, %zu MB)\n", g_vsync_count, (unsigned)fmt, w, h, gpool_n, gpool_bytes >> 20); }
    return gpool_new(fmt, w, h);
}
static GLuint p8_new(int w, int h)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}
static void p8_put(GLuint t, int w, int h)
{
    const size_t b = (size_t)w * h * 4;
    if (!t) return;
    if (b > P8_MAX_BYTES) { glDeleteTextures(1, &t); return; }
    while (p8_n && (p8_n == P8POOL || p8_bytes + b > P8_MAX_BYTES)) {
        glDeleteTextures(1, &p8[0].tex); p8_bytes -= (size_t)p8[0].w * p8[0].h * 4;
        memmove(&p8[0], &p8[1], (size_t)--p8_n * sizeof p8[0]);
    }
    p8[p8_n].tex = t; p8[p8_n].w = w; p8[p8_n].h = h; p8_n++; p8_bytes += b;
}
static GLuint p8_take(int w, int h)
{
    for (int i = p8_n - 1; i >= 0; i--)
        if (p8[i].w == w && p8[i].h == h) {
            GLuint t = p8[i].tex;
            p8_bytes -= (size_t)w * h * 4;
            memmove(&p8[i], &p8[i + 1], (size_t)(--p8_n - i) * sizeof p8[0]);
            return t;
        }
    return 0;
}
static GLuint p8_get(int w, int h)
{
    GLuint ready = p8_take(w, h);
    if (ready) return ready;
    aq_anota('c', GL_RGBA8, w, h);
    return p8_new(w, h);
}
static int p8_antigo(void) { static int v = -1; if (v < 0) v = SDL_getenv("RDA_TEXCACHE_POOL") == NULL; return v; }   /* off by default: see above */

/* Reserve common RGBA8 storage a little at a time during the logos. A normal
   cache entry takes exclusive ownership on first upload, including HD tracking.
   This is independent of render scale and does not enable eviction recycling. */
static void warm_room_textures(void)
{
    static const struct { int w, h, count; } sizes[] = {
        {256,256,48}, {128,128,20}, {128,64,8}, {128,256,3}, {64,64,4}
    };
    static unsigned group;
    static int remaining, disabled = -1;
    if (disabled < 0) disabled = SDL_getenv("RDA_SEM_AQUECE_GL") != NULL || !p8_antigo();
    if (disabled || group >= sizeof sizes / sizeof sizes[0]) return;
    const int w = sizes[group].w, h = sizes[group].h;
    if (!remaining) remaining = sizes[group].count;
    GLuint tex = p8_new(w,h);
    p8_put(tex,w,h);
    if (!--remaining) group++;
}

static void rtpool_new(int w, int h, GLuint* tex, GLuint* fbo)
{
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
}
static void rtpool_put(GLuint tex, GLuint fbo, int w, int h)
{
    const size_t b = px_bytes(GL_RGBA16F, w, h);
    if (b > POOL_MAX_BYTES) { glDeleteTextures(1, &tex); glDeleteFramebuffers(1, &fbo); return; }
    while (rtpool_n && (rtpool_n == RTPOOL || rtpool_bytes + b > POOL_MAX_BYTES)) {
        glDeleteTextures(1, &rtpool[0].tex); glDeleteFramebuffers(1, &rtpool[0].fbo);
        rtpool_bytes -= px_bytes(GL_RGBA16F, rtpool[0].w, rtpool[0].h);
        memmove(&rtpool[0], &rtpool[1], (size_t)--rtpool_n * sizeof rtpool[0]);
    }
    rtpool[rtpool_n].tex = tex; rtpool[rtpool_n].fbo = fbo; rtpool[rtpool_n].w = w; rtpool[rtpool_n].h = h; rtpool_n++;
    rtpool_bytes += b;
}
/* 1: tex/fbo vêm do estoque; 0: criados agora */
static int rtpool_get(int w, int h, GLuint* tex, GLuint* fbo)
{
    for (int i = rtpool_n - 1; i >= 0; i--)
        if (rtpool[i].w == w && rtpool[i].h == h) {
            *tex = rtpool[i].tex; *fbo = rtpool[i].fbo;
            rtpool_bytes -= px_bytes(GL_RGBA16F, w, h);
            memmove(&rtpool[i], &rtpool[i + 1], (size_t)(--rtpool_n - i) * sizeof rtpool[0]);
            return 1;
        }
    aq_anota('r', GL_RGBA16F, w, h);
    if (gq_ligado()) { extern unsigned long g_vsync_count; fprintf(stderr, "[rtpool] novo v%lu %dx%d (estoque %d, %zu MB)\n", g_vsync_count, w, h, rtpool_n, rtpool_bytes >> 20); }
    rtpool_new(w, h, tex, fbo);
    return 0;
}
/* tudo o que está guardado sai (mudou o tamanho dos alvos: resolução interna ou margens) */
static void pools_esvazia(void)
{
    for (int i = 0; i < gpool_n; i++) glDeleteTextures(1, &gpool[i].tex);
    for (int i = 0; i < rtpool_n; i++) { glDeleteTextures(1, &rtpool[i].tex); glDeleteFramebuffers(1, &rtpool[i].fbo); }
    gpool_n = rtpool_n = 0; gpool_bytes = rtpool_bytes = 0;
}
/* durante os logos: cria o que a última sessão usou nesta resolução interna (RDA_SEM_AQUECE_GL=1: não) */
static void pools_aquece(void)
{
    static int feito;
    if (feito++ || SDL_getenv("RDA_SEM_AQUECE_GL")) return;
    if (!aq_lido) aq_le();
    uint64_t t0 = SDL_GetTicksNS(); int n = 0;
    /* First run: prepare the small targets used together when entering a room.
       Fill only missing slots. Keep the disk history limited to observed sizes. */
    const int history = aq_n;
    if (g_scale >= 1 && g_scale <= 4) {
        const int scale = (int)g_scale;
        const struct { char kind; unsigned fmt; int w, h, count; } seed[] = {
            {'r', GL_RGBA16F, 64 * scale, 512 * scale, 8},
            {'r', GL_RGBA16F, 128 * scale, 512 * scale, 4},
            {'r', GL_RGBA16F, 256 * scale, 512 * scale, 2},
            {'t', GL_DEPTH_COMPONENT32F, 64 * scale, 512 * scale, 1},
            {'t', GL_DEPTH_COMPONENT32F, 128 * scale, 512 * scale, 1},
            {'t', GL_DEPTH_COMPONENT32F, 256 * scale, 512 * scale, 1},
            {'t', GL_RGBA16F, 64, 512, 8}, {'t', GL_RGBA16F, 256, 256, 2},
            {'t', GL_RGBA16F, 128, 512, 4}, {'t', GL_RGBA16F, 256, 512, 2},
            {'t', GL_RGBA16F, 128, 192, 1}, {'t', GL_RGBA16F, 64, 32, 1},
            {'t', GL_RGBA16F, 64, 448, 3},
            /* First room transition, before any local allocation history exists. */
            {'t', GL_RGBA16F, 128, 384, 3}, {'t', GL_RGBA16F, 128, 320, 2},
            {'t', GL_RGBA16F, 64, 288, 1}, {'t', GL_RGBA16F, 64, 96, 1},
            {'t', GL_RGBA16F, 768, 384, 1}, {'t', GL_RGBA16F, 640, 32, 1}
        };
        for (size_t j = 0; j < sizeof seed / sizeof seed[0]; j++) {
            int missing = seed[j].count;
            for (int i = 0; i < history; i++)
                if (aq[i].k == seed[j].kind && aq[i].fmt == seed[j].fmt && aq[i].s == g_scale &&
                    aq[i].w == seed[j].w && aq[i].h == seed[j].h) missing--;
            while (missing-- > 0 && aq_n < AQ_MAX) {
                aq[aq_n].k = seed[j].kind; aq[aq_n].fmt = seed[j].fmt; aq[aq_n].s = g_scale;
                aq[aq_n].w = seed[j].w; aq[aq_n].h = seed[j].h; aq_n++;
            }
        }
    }
    static GLuint tmp_fbo;
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    for (int i = 0; i < aq_n; i++) {
        if (aq[i].k == 'c') {   /* (any scale: the decoded textures keep the GS size) */
            if (p8_antigo() || p8_n == P8POOL || p8_bytes + (size_t)aq[i].w * aq[i].h * 4 > P8_MAX_BYTES) continue;
            GLuint t = p8_new(aq[i].w, aq[i].h);
            if (!tmp_fbo) glGenFramebuffers(1, &tmp_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tmp_fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0); glClear(GL_COLOR_BUFFER_BIT); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            p8_put(t, aq[i].w, aq[i].h); n++;
            continue;
        }
        if (aq[i].s != g_scale) continue;
        if (aq[i].k == 'r') {
            if (rtpool_n == RTPOOL || rtpool_bytes + px_bytes(GL_RGBA16F, aq[i].w, aq[i].h) > POOL_MAX_BYTES) continue;
            GLuint t, f; rtpool_new(aq[i].w, aq[i].h, &t, &f);
            glClear(GL_COLOR_BUFFER_BIT);   /* (o driver só reserva a memória no primeiro uso: que seja agora) */
            rtpool_put(t, f, aq[i].w, aq[i].h); n++;
        } else {
            if (gpool_n == GPOOL || gpool_bytes + px_bytes(aq[i].fmt, aq[i].w, aq[i].h) > POOL_MAX_BYTES) continue;
            GLuint t = gpool_new(aq[i].fmt, aq[i].w, aq[i].h);
            if (!tmp_fbo) glGenFramebuffers(1, &tmp_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tmp_fbo);
            if (aq[i].fmt == GL_RGBA16F) { glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0); glClear(GL_COLOR_BUFFER_BIT); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0); }
            else { glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t, 0); glDepthMask(GL_TRUE); glClear(GL_DEPTH_BUFFER_BIT); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0); }
            gpool_put(t, aq[i].fmt, aq[i].w, aq[i].h); n++;
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    fb_forget();
    aq_n = history;
    if (n) host_log("gs: %d objetos da placa criados antes do uso (aquece_gl.txt) em %.1f ms\n", n, (SDL_GetTicksNS() - t0) / 1e6);
}

/* the depth texture for ZBP at this size, attached to fbo (bound, its colour target of the same size) */
static void depth_for(uint32_t zbp, GLuint fbo, int pw, int ph)
{
    int e = 0;
    dz_clock++;
    for (int i = 0; i < 8; i++) if (dz[i].tex && dz[i].zbp == zbp && dz[i].pw == pw && dz[i].ph == ph) { dz[i].last = dz_clock; dz_cur = i; attach_depth(fbo, dz[i].tex); return; }
    for (int i = 0; i < 8; i++)   /* a free one, else the least recently used */
        if (!dz[i].tex) { e = i; break; }
        else if (dz[i].last < dz[e].last) e = i;
    if (dz[e].tex) { gpool_put(dz[e].tex, GL_DEPTH_COMPONENT32F, dz[e].pw, dz[e].ph); fb_forget(); }   /* (a depth of another size would cut the draws) */
    dz[e].tex = gpool_get(GL_DEPTH_COMPONENT32F, pw, ph);
    attach_depth(fbo, dz[e].tex);
    /* cleared to depth 0 on the GPU (was undefined), so fast_clear may clear all of it. The scissor
       and depth mask are left as gs_flush, the one caller, sets both for its draw right after;
       the clear depth is fast_clear's too */
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glClearDepth(0.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    dz[e].zbp = zbp; dz[e].pw = pw; dz[e].ph = ph; dz[e].last = dz_clock; dz[e].zrow = 0; dz_cur = e;
}

#define GL_RGBA16F 0x881A
#define GL_HALF_FLOAT 0x140B

static RenderTarget* rt_find(uint32_t fbp, uint32_t fbw)
{
    for (int i = 0; i < MAX_RT; i++) if (rts[i].used && rts[i].fbp == fbp && rts[i].fbw == fbw) return &rts[i];
    return NULL;
}

/* initial contents from emulated GS memory (e.g. data uploaded before the first draw) */
static const float* u8_unit(void);
static void rt_load_rows(RenderTarget* rt, int y0, int y1);
static int rows_want_z, rows_z;   /* rt_load_from_mem asks rt_load_rows for the last non-zero row */
static void rt_load_from_mem(RenderTarget* rt)
{
    static int inteira = -1; if (inteira < 0) inteira = SDL_getenv("RDA_RECARGA_INTEIRA") != NULL;   /* (lido uma vez) */
    if (rt->ld1 > rt->ld0 && !inteira) {
        /* port do Dead Aim: só as linhas que os envios mudaram. Recarregar o alvo inteiro da memória
           apagava o que só a placa tinha desenhado (a memória não tem): flashes de imagens antigas */
        int y0 = rt->ld0, y1 = rt->ld1;
        rt->ld0 = rt->ld1 = 0;
        rt_load_rows(rt, y0, y1);
        return;
    }
    rt->ld0 = rt->ld1 = 0;
    rt->has_box = 0;   /* mirrors GS memory again */
    /* The whole target. It used to go through 4 floats per pixel (5 MB for a 640x512 target) that the driver
       converted to half floats again, with fresh buffers every time: 40+ ms frames on the GS thread when a
       new area loads (the game waited for the picture). Now it is the row path over every row: half floats
       from tables, reused buffers. The rows that loaded as 0 from the bottom up still set zrow. */
    const int zr = rt->zrow;
    rows_want_z = 1; rows_z = -1;
    rt_load_rows(rt, 0, rt->vh);
    rows_want_z = 0;
    rt->zrow = rows_z >= 0 ? (rows_z > zr ? rows_z : zr) : rt->zrow;
}

/* port do Dead Aim: as linhas y0..y1-1 do alvo voltam da memória do GS; o resto fica como a placa desenhou */
/* port do Dead Aim: meia precisão (half float) com arredondamento ao mais próximo, igual à conversão que o
   driver fazia ao receber os floats; tabelas por byte (cores e alfa). */
static uint16_t f2h(float f)
{
    union { float f; uint32_t u; } v = { f };
    uint32_t x = v.u, sinal = (x >> 16) & 0x8000, man = x & 0x7FFFFF; int e = (int)((x >> 23) & 0xFF) - 127 + 15;
    if (e <= 0) {
        if (e < -10) return (uint16_t)sinal;
        man |= 0x800000; { uint32_t sh = (uint32_t)(14 - e), h = man >> sh, resto = man & ((1u << sh) - 1), meio = 1u << (sh - 1);
            if (resto > meio || (resto == meio && (h & 1))) h++; return (uint16_t)(sinal | h); }
    }
    if (e >= 31) return (uint16_t)(sinal | 0x7C00);
    { uint32_t h = ((uint32_t)e << 10) | (man >> 13), resto = man & 0x1FFF;
      if (resto > 0x1000 || (resto == 0x1000 && (h & 1))) h++; return (uint16_t)(sinal | h); }
}

/* The game uploads identical texture data over its framebuffer aliases every
   frame. Keep the native-size staging image while its GS pages are unchanged.
   The destination still needs the blit because drawing has modified it. */
enum { RELOAD_SLOTS = 16, RELOAD_MAX_BYTES = 2 * 1024 * 1024 };
typedef struct {
    GLuint tex;
    uint32_t fbp, fbw, psm;
    int y0, y1, z;
    uint64_t revision, last_use, content;
    int w, h;   /* the texture's size (reused for the next upload of the same size) */
} ReloadImage;
static ReloadImage reload_images[RELOAD_SLOTS];
static uint64_t reload_use;

#ifndef GL_PIXEL_UNPACK_BUFFER
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#endif
/* port do Dead Aim: texturas de envio livres (RGBA16F), por tamanho: criar uma é o que custa no driver */
static GLuint tex_pool_get(int w, int h) { return gpool_get(GL_RGBA16F, w, h); }
static void tex_pool_put(GLuint t, int w, int h) { gpool_put(t, GL_RGBA16F, w, h); }

/* port do Dead Aim: os filmes (PSS, 640x352) chegam à memória do GS já convertidos pela IPU e vão para o alvo
   pela recarga abaixo. Em resolução interna a cópia ampliava por vizinho mais próximo: pixels duros e de
   tamanhos desiguais (escala não inteira). Enquanto um filme toca, a ampliação é Catmull-Rom (bicúbica),
   presa ao intervalo dos 2x2 texels vizinhos para não criar halos em volta das bordas. */
static int filme_tocando(void)
{
    extern unsigned long g_vsync_count, g_ipu_csc_mb;
    static unsigned long ult_csc, em;
    if (g_ipu_csc_mb != ult_csc) { ult_csc = g_ipu_csc_mb; em = g_vsync_count ? g_vsync_count : 1; }
    return em && g_vsync_count - em < 12;
}
static float filme_con = -1.0f;   /* força do RCAS na chamada atual (<0 = a de RDA_FILME_NITIDEZ) */
static float filme_sr[4];          /* retângulo da fonte em texels (largura 0 = textura inteira) */
static int amplia_bicubica(GLuint src, int sw, int sh, GLuint fbo, int dx0, int dy0, int dx1, int dy1)
{
    static GLuint prog; static GLint u_dst, u_sr, u_conl; static float con_pad;
    static int off = -1; if (off < 0) off = SDL_getenv("RDA_FILME_PIXEL") != NULL;   /* (comparação: o caminho antigo) */
    if (off || dx1 <= dx0 || dy1 <= dy0) return 0;
    if (!prog) {
        static const char* fs =
            "#version 330 core\n"
            "uniform sampler2D u_src; uniform vec4 u_dst;\n"
            "out vec4 o;\n"
            "uniform float u_con; uniform vec4 u_sr;\n"
            "ivec2 sz;\n"
            "vec4 bic(vec2 tc){\n"
            "  vec2 cell = tc - 0.5, i0 = floor(cell), f = cell - i0;\n"
            "  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
            "  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);\n"
            "  vec4 sum = vec4(0.0), mn = vec4(1e9), mx = vec4(-1e9);\n"
            "  for (int j = -1; j <= 2; j++) {\n"
            "    float wy = j == -1 ? w0.y : j == 0 ? w1.y : j == 1 ? w2.y : w3.y;\n"
            "    for (int i = -1; i <= 2; i++) {\n"
            "      float wx = i == -1 ? w0.x : i == 0 ? w1.x : i == 1 ? w2.x : w3.x;\n"
            "      vec4 s = texelFetch(u_src, clamp(ivec2(i0) + ivec2(i, j), ivec2(0), sz - 1), 0);\n"
            "      sum += s * (wx * wy);\n"
            "      if (i >= 0 && i <= 1 && j >= 0 && j <= 1) { mn = min(mn, s); mx = max(mx, s); }\n"
            "    }\n"
            "  }\n"
            "  return clamp(sum, mn, mx);\n"
            "}\n"
            /* RCAS (FSR 1): nitidez adaptativa ao contraste sobre a imagem ampliada, sem halos (lobo limitado). */
            "void main(){\n"
            "  sz = textureSize(u_src, 0);\n"
            "  vec2 k = u_sr.zw / u_dst.zw, tc = u_sr.xy + (gl_FragCoord.xy - u_dst.xy) * k;\n"
            "  vec4 e = bic(tc);\n"
            "  if (u_con <= 0.0) { o = e; return; }\n"
            "  vec3 b = bic(tc - vec2(0.0, k.y)).rgb, d = bic(tc - vec2(k.x, 0.0)).rgb;\n"
            "  vec3 f = bic(tc + vec2(k.x, 0.0)).rgb, h = bic(tc + vec2(0.0, k.y)).rgb;\n"
            "  vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n"
            "  vec3 hmin = min(mn4, e.rgb) / (4.0 * mx4 + 1e-5);\n"
            "  vec3 hmax = (1.0 - max(mx4, e.rgb)) / (4.0 * mn4 - 4.0 - 1e-5);\n"
            "  vec3 l = max(-hmin, hmax);\n"
            "  float lobe = max(-0.1875, min(max(l.r, max(l.g, l.b)), 0.0)) * u_con;\n"
            "  o = vec4(clamp((lobe * (b + d + f + h) + e.rgb) / (4.0 * lobe + 1.0), 0.0, 1.0), e.a);\n"
            "}\n";
        prog = compile(present_vs, fs);
        glUseProgram(prog);
        glUniform1i(glGetUniformLocation(prog, "u_src"), 0);
        glUniform4f(glGetUniformLocation(prog, "u_rect"), 0, 0, 1, 1);
        u_dst = glGetUniformLocation(prog, "u_dst");
        /* RDA_FILME_NITIDEZ: força do RCAS de 0 (só bicúbica) a 1 (máximo do FSR); padrão 0.7 (= 0.5 "stop") */
        const char* s = SDL_getenv("RDA_FILME_NITIDEZ");
        float con = s ? (float)SDL_atof(s) : 0.7f;
        con_pad = con < 0.0f ? 0.0f : con > 1.0f ? 1.0f : con;
        u_sr = glGetUniformLocation(prog, "u_sr"); u_conl = glGetUniformLocation(prog, "u_con");
    }
    glUseProgram(prog);
    glUniform1f(u_conl, filme_con >= 0.0f ? filme_con : con_pad);
    if (filme_sr[2] > 0.0f) glUniform4f(u_sr, filme_sr[0], filme_sr[1], filme_sr[2], filme_sr[3]);
    else glUniform4f(u_sr, 0.0f, 0.0f, (float)sw, (float)sh);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(dx0, dy0, dx1 - dx0, dy1 - dy0);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
    clip_distances(0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(prog);
    glUniform4f(u_dst, (float)dx0, (float)dy0, (float)(dx1 - dx0), (float)(dy1 - dy0));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);   /* sem mipmaps: senão a textura fica incompleta (preta) */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindVertexArray(present_vao);
    glDrawArrays(0x0005 /* GL_TRIANGLE_STRIP */, 0, 4);
    glBindVertexArray(vao);
    return 1;
}

/* Pacote HD dos filmes (mods/movies/<setor>.mp4, ampliados por IA): o quadro HD do filme que está tocando é
   desenhado por cima da parte do vídeo de cada recarga. O vídeo fica no quadro do GS em (DBX, DBY), 640 de
   largura. Sem pacote, nada muda. Decodificação em filme_hd.c (Media Foundation). */
const unsigned char* filme_hd_quadro(int* w, int* h, int* novo);
extern uint32_t gsgl_disp_dbx, gsgl_disp_dby, gsgl_disp_fbp;
static void filme_hd_sobre(GLuint fbo, int y0, int y1, uint32_t rfbp, uint32_t rfbw)
{
    /* os dois quadros do tocador (FBP 0 e 180) são alvos próprios, com o vídeo no mesmo lugar em cada um */
    (void)rfbp; (void)rfbw;
    extern int gsgl_disp_h;
    static GLuint tex; static int tw, th; static float con = -2.0f;
    int w, h, novo; const unsigned char* px = filme_hd_quadro(&w, &h, &novo);
    if (!px) return;
    if (con < -1.0f) { const char* s = SDL_getenv("RDA_FILME_HD_NITIDEZ"); con = s ? (float)SDL_atof(s) : 0.2f; }
    if (!tex || tw != w || th != h) {
        if (!tex) glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, 0x8E45 /* GL_TEXTURE_SWIZZLE_A */, 1 /* GL_ONE */);
        tw = w; th = h; novo = 1;
    }
    if (novo) {
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, 0x80E1, GL_UNSIGNED_BYTE, px);
    }
    /* posição medida na abertura: o 640x352 fica 24 linhas abaixo de DBY numa tela de 448 ((448-352)/4);
       RDA_FILME_HD_Y força outro deslocamento */
    static int ydes = -9999; if (ydes == -9999) { const char* s = SDL_getenv("RDA_FILME_HD_Y"); ydes = s ? SDL_atoi(s) : -1; }
    int margem = w == 1920 && h == 1080 ? 12 : 0;
    int vw = 640, vh = (640 * (h - 2 * margem) + w / 2) / w, vx = (int)gsgl_disp_dbx;
    int vy = (int)gsgl_disp_dby + (ydes >= 0 ? ydes : gsgl_disp_h > vh ? (gsgl_disp_h - vh) / 4 : 0);
    { static int n; if (n < 2 && SDL_getenv("RDA_FILME_HD_LOG")) { n++; FILE* f = fopen("logs/filme_hd.txt", "a"); if (f) { fprintf(f, "disp dby %u h %d -> vy %d, recarga %d-%d\n", gsgl_disp_dby, gsgl_disp_h, vy, y0, y1); fclose(f); } } }
    int a = y0 > vy ? y0 : vy, b = y1 < vy + vh ? y1 : vy + vh;
    if (a >= b) return;
    a = vy; b = vy + vh;   /* o vídeo inteiro: as faixas chegam em recargas separadas e a última sobrescreveria a borda */
    filme_sr[0] = 0.0f; filme_sr[1] = (float)margem;
    filme_sr[2] = (float)w; filme_sr[3] = (float)(h - 2 * margem);
    filme_con = con < 0.0f ? 0.0f : con;
    amplia_bicubica(tex, w, h, fbo, (GLint)((g_margin_x + vx) * g_scale), (GLint)(a * g_scale), (GLint)((g_margin_x + vx + vw) * g_scale), (GLint)(b * g_scale));
    filme_sr[2] = 0.0f; filme_con = -1.0f;
}

/* RDA_GPU_QUADROS: time per frame in the render thread's slow paths (gq_t0 / gq_acc, gs_gl.c): 0 rt_load_rows,
   1 texture cache miss, 2 native texture decode, 3 HD pack note, 4 GS memory upload */
long long gq_t0(void); void gq_acc(int k, long long t0);
static void rt_load_rows_0(RenderTarget* rt, int y0, int y1);
static void rt_load_rows(RenderTarget* rt, int y0, int y1) { long long t = gq_t0(); rt_load_rows_0(rt, y0, y1); gq_acc(0, t); }
static void rt_load_rows_0(RenderTarget* rt, int y0, int y1)
{
    /* port do Dead Aim: as recargas acontecem de 5 a 7 vezes por quadro nas salas com o efeito de luz/brilho
       (o jogo carrega texturas a cada quadro na memória dos alvos). Antes cada uma convertia os pixels para
       4 floats (16 bytes por pixel) e o driver convertia de novo para meia precisão; os buffers da CPU eram
       alocados a cada vez. Agora: meia precisão direto por tabela (8 bytes por pixel, sem conversão no driver)
       e buffers da CPU reaproveitados. */
    extern void gs_read_rows(int psm, uint32_t bp, uint32_t bw, uint32_t w, uint32_t y0, uint32_t h, uint32_t* out);
    static uint16_t hc[256], ha[256], h5[32]; static int tab;
    static GLuint read_fbo;
    GLuint tmp;
    static uint16_t* buf; static uint32_t* pxb; static size_t cap;
    if (y0 < 0) y0 = 0; if (y1 > rt->vh) y1 = rt->vh; if (y1 <= y0) return;
    gp_mark(GP_RELOAD);
    ntex_before_access(0, 511);
    int w = rt->vw - 2 * g_margin_x, h = y1 - y0;
    const size_t pixels = (size_t)w * h;
    ReloadImage* image = NULL;
    uint64_t revision = 0, content = 0;
    tmp = 0;
    if (pixels <= RELOAD_MAX_BYTES / 8 && gs_memp == gs_mem && !gs.xfer_active) {
        revision = rows_revision(rt, y0, y1);
        /* Repeated uploads into the same pages invalidate the write generation
           even when the bytes are identical. Hash complete GS page rows, only
           for full-width, non-wrapping targets. Keep generation checks elsewhere. */
        unsigned ph = psm_is16(rt->psm) ? 64 : 32;
        unsigned first = rt->fbp + (y0 / ph) * rt->fbw;
        unsigned end = rt->fbp + ((y1-1) / ph + 1) * rt->fbw;
        const int can_hash = w == rt->fbw * 64 && end <= 512 && first < end;
        image = &reload_images[0];
        for (int i = 0; i < RELOAD_SLOTS; i++) {
            ReloadImage* slot = &reload_images[i];
            if (slot->tex && slot->fbp == rt->fbp && slot->fbw == rt->fbw && slot->psm == rt->psm &&
                slot->y0 == y0 && slot->y1 == y1) {
                image = slot;
                if (slot->revision != revision && can_hash)
                    content = XXH3_64bits(gs_mem + first * 8192u, (end-first) * 8192u);
                if (slot->w == w && slot->h == h &&
                    (slot->revision == revision || (content && slot->content == content))) {
                    slot->revision = revision;
                    tmp = slot->tex;
                    stat_reload_hits++;
                    if (rows_want_z) rows_z = slot->z;
                }
                break;
            }
            if (slot->last_use < image->last_use) image = slot;
        }
        if (!tmp && !content && can_hash)
            content = XXH3_64bits(gs_mem + first * 8192u, (end-first) * 8192u);
    }
    if (!tmp) {
        if (!tab) {
            const float* u = u8_unit();
            for (int i = 0; i < 256; i++) { hc[i] = f2h(u[i]); ha[i] = f2h(i / 128.0f); }
            for (int i = 0; i < 32; i++) h5[i] = f2h(u[i << 3]);
            tab = 1;
        }
        if (pixels > cap) { cap = pixels; free(buf); free(pxb); buf = malloc(cap * 8); pxb = malloc(cap * 4); }
        if (!buf || !pxb) { cap = 0; return; }
        int is16 = psm_is16(rt->psm);
        gs_read_rows(is16 ? (int)rt->psm : rt->psm == PSMCT24 ? PSMCT24 : PSMCT32, rt->fbp * 32, rt->fbw, (uint32_t)w, (uint32_t)y0, (uint32_t)h, pxb);
        {
            const uint16_t one = f2h(1.0f), zero = 0;
            for (size_t i = 0; i < pixels; i++) {
                uint16_t* o = &buf[i * 4]; uint32_t c = pxb[i];
                if (is16) { o[0] = h5[c & 0x1F]; o[1] = h5[(c >> 5) & 0x1F]; o[2] = h5[(c >> 10) & 0x1F]; o[3] = (c & 0x8000) ? one : zero; }
                else { o[0] = hc[c & 0xFF]; o[1] = hc[(c >> 8) & 0xFF]; o[2] = hc[(c >> 16) & 0xFF]; o[3] = ha[c >> 24]; }
            }
        }
        if (rows_want_z) {   /* last row (from the bottom) with a pixel that is not all 0, plus one */
            const uint32_t mask = is16 ? 0xFFFFu : 0xFFFFFFFFu;
            int z = h;
            while (z > 0) {
                const uint32_t* r = &pxb[(size_t)(z - 1) * w];
                int k = 0;
                while (k < w && !(r[k] & mask)) k++;
                if (k < w) break;
                z--;
            }
            rows_z = y0 + z;
        }
        /* port do Dead Aim: criar uma textura nova a cada recarga (glGenTextures + glTexImage2D) parava a thread
           do desenho 2 a 9 ms no driver, até para 256x256: eram as travadas ao entrar numa área (dezenas de
           recargas nos primeiros quadros). Agora a textura do mesmo tamanho é reaproveitada e os dados vão por um
           buffer de pixels (PBO) renovado a cada envio: a cópia corre na placa, na ordem dos comandos, sem esperar
           o que ainda lê a imagem anterior. RDA_RECARGA_ANTIGA=1: o caminho antigo (comparação). */
        static int antiga = -1; if (antiga < 0) antiga = SDL_getenv("RDA_RECARGA_ANTIGA") != NULL;
        static GLuint pbo;
        const size_t bytes = pixels * 8;
        if (!antiga && !pbo) glGenBuffers(1, &pbo);
        GLuint reuse = 0;
        if (!antiga && image && image->tex && image->w == w && image->h == h) reuse = image->tex;
        if (antiga) {
            glGenTextures(1, &tmp);
            glBindTexture(GL_TEXTURE_2D, tmp);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, buf);
        } else {
            tmp = reuse;
            if (!tmp) {
                tmp = tex_pool_get(w, h);
            }
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
            glBufferData(GL_PIXEL_UNPACK_BUFFER, (GLsizeiptr)bytes, NULL, GL_STREAM_DRAW);   /* renova: sem esperar o envio anterior */
            glBufferSubData(GL_PIXEL_UNPACK_BUFFER, 0, (GLsizeiptr)bytes, buf);
            glBindTexture(GL_TEXTURE_2D, tmp);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_HALF_FLOAT, (const void*)0);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        if (image) {
            if (image->tex && image->tex != tmp) { if (antiga) glDeleteTextures(1, &image->tex); else tex_pool_put(image->tex, image->w, image->h); }
            *image = (ReloadImage){tmp, rt->fbp, rt->fbw, rt->psm, y0, y1, rows_want_z ? rows_z : y1, revision, 0, content, w, h};
        }
    }
    if (image) image->last_use = ++reload_use;
    // A partial upload can write any of these rows, including a band entirely below zrow.
    if (y1 > rt->zrow) rt->zrow = y1;
    if (g_scale > 1.0f && filme_tocando() &&
        amplia_bicubica(tmp, w, h, rt->fbo, (GLint)(g_margin_x * g_scale), (GLint)(y0 * g_scale), (GLint)((g_margin_x + w) * g_scale), (GLint)(y1 * g_scale))) {
        filme_hd_sobre(rt->fbo, y0, y1, rt->fbp, rt->fbw);
        fb_forget();
        if (!image) { static int antiga2 = -1; if (antiga2 < 0) antiga2 = SDL_getenv("RDA_RECARGA_ANTIGA") != NULL; if (antiga2) glDeleteTextures(1, &tmp); else tex_pool_put(tmp, w, h); }
        return;
    }
    if (!read_fbo) glGenFramebuffers(1, &read_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tmp, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rt->fbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, w, h, (GLint)(g_margin_x * g_scale), (GLint)(y0 * g_scale), (GLint)((g_margin_x + w) * g_scale), (GLint)(y1 * g_scale),
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    fb_forget();
    if (!image) { static int antiga2 = -1; if (antiga2 < 0) antiga2 = SDL_getenv("RDA_RECARGA_ANTIGA") != NULL; if (antiga2) glDeleteTextures(1, &tmp); else tex_pool_put(tmp, w, h); }
}

static RenderTarget* rt_get(uint32_t fbp, uint32_t fbw, uint32_t psm)
{
    uint32_t width = fbw ? fbw : 1;
    RenderTarget* rt = rt_find(fbp, width);
    if (rt) {
        rt->last_use = ++rt_use_clock;
        if (rt->stale) { rt->stale = 0; rt->psm = psm; rt->pending_reload = 1; }
        return rt;
    }
    int vw = (int)width * 64 + 2 * g_margin_x;
    int pw = (int)(vw * g_scale), ph = (int)(512 * g_scale);
    size_t needed = (size_t)pw * ph * 8, resident = 0;
    for (int i = 0; i < MAX_RT; i++) {
        if (rts[i].used) resident += (size_t)rts[i].pw * rts[i].ph * 8;
        else if (!rt) rt = &rts[i];
    }
    // Leave room for small GS aliases without allowing many large targets
    // to fill VRAM at high internal scales.
    while (!rt || (resident && resident + needed > RT_COLOR_BUDGET)) {
        RenderTarget* oldest = NULL;
        for (int i = 0; i < MAX_RT; i++)
            if (rts[i].used && (!oldest || rts[i].last_use < oldest->last_use))
                oldest = &rts[i];
        resident -= (size_t)oldest->pw * oldest->ph * 8;
        rtpool_put(oldest->tex, oldest->fbo, oldest->pw, oldest->ph);   /* (guardado: volta sem custo) */
        fb_forget();
        oldest->used = 0;
        if (!rt) rt = oldest;
    }
    memset(rt, 0, sizeof(*rt));
    first[rt - rts].how = FIRST_NONE;
    rt->used = 1; rt->fbp = fbp; rt->fbw = width; rt->psm = psm;
    rt->vw = vw;
    rt->vh = 512;
    rt->pw = pw; rt->ph = ph;
    // A single frame can touch every slot. Keep ordering within the frame so
    // alternating targets don't evict each other while older slots survive.
    rt->last_use = ++rt_use_clock;
    rtpool_get(rt->pw, rt->ph, &rt->tex, &rt->fbo);   /* port do Dead Aim: do estoque se houver (criar custa ms no driver) */
    fb_forget();
    glBindTexture(GL_TEXTURE_2D, rt->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
    glDisable(GL_SCISSOR_TEST);   /* all of it 0 (zrow): not the last draw's scissor and FBMSK (gs_flush sets its own) */
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    rt_load_from_mem(rt);
    host_log("gs: new render target FBP=%u FBW=%u PSM=%u (%dx%d)\n", fbp, rt->fbw, psm, rt->pw, rt->ph);
    return rt;
}

/* internal resolution: the configured multiplier, or (auto) enough to cover the window, with
   dyn_res at most the dynamic resolution's cap (drs_update) */
static float auto_scale(void)
{
    int ww, wh;
    float s;
    SDL_GetWindowSizeInPixels(g_window, &ww, &wh);
    s = floorf((float)wh / 448.0f + 0.5f);
    return s < 1.0f ? 1.0f : s > 8.0f ? 8.0f : s;
}
static int drs_cap(void);
static int port_drs_teto = 8;   /* port's dynamic resolution (port_drs_fim): at most this scale */
int gs_escala_real(void) { return (int)g_scale; }   /* the scale the frames are drawn at now */
float gs_wanted_scale(void)
{
    float s;
    static int ceiling=-1;
    if(ceiling<0) ceiling=getenv("RDA_LIVE_SCALE2") && atoi(getenv("RDA_LIVE_SCALE2"))==1;
    if(ceiling && g_config.scale>2 && port_drs_teto>=2) return 2.f;
    if (g_config.scale > 0) return (float)(g_config.scale < port_drs_teto ? g_config.scale : port_drs_teto);
    s = auto_scale();
    return g_config.dyn_res && s > (float)drs_cap() ? (float)drs_cap() : s;
}

static void cpool_trim(uint64_t age);
/* change the internal resolution; existing render targets are resampled, not lost */
void gs_set_scale(float scale)
{
    if (scale == g_scale) return;
    gs_flush();
    cpool_trim(0);
    pools_esvazia();
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* rt = &rts[i];
        GLuint tex, fbo;
        int pw = (int)(rt->vw * scale), ph = (int)(rt->vh * scale);
        if (!rt->used) continue;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, pw, ph, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, rt->pw, rt->ph, 0, 0, pw, ph, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glDeleteFramebuffers(1, &rt->fbo); fb_forget();
        glDeleteTextures(1, &rt->tex);
        rt->tex = tex; rt->fbo = fbo; rt->pw = pw; rt->ph = ph;
        if (rt->zrow < rt->vh) rt->zrow++;   /* (the linear resample reaches a row further) */
    }
    for (int i = 0; i < 8; i++) if (dz[i].tex) { glDeleteTextures(1, &dz[i].tex); dz[i].tex = 0; }
    fb_forget();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_scale = scale;
}

/* ---------------- hor+ widescreen ---------------- */
/* The view is widened by GS margins on both sides of every render target; the game's
   clip volume and culling cone are widened to match (pc_hor_scale), the projection is
   unchanged, so 2D drawn at 0..639 stays 4:3 in the middle. The render thread changes the
   margin and the guard band (below) between frames and publishes them; the game thread takes
   them at its frame hand-off (gs_take_view_change), so a game frame sees one value. */
static SDL_AtomicInt view_change, view_margin, view_guard;
static int game_margin, game_guard;   /* game thread */
int gs_take_view_change(void)
{
    int c = SDL_SetAtomicInt(&view_change, 0);
    if (c) { game_margin = SDL_GetAtomicInt(&view_margin); game_guard = SDL_GetAtomicInt(&view_guard); }
    return c;
}
float pc_hor_scale(void) { return (640.0f + 2.0f * game_margin) / 640.0f; }   /* game thread */
float gs_hor_scale(void) { return (640.0f + 2.0f * g_margin_x) / 640.0f; }    /* render thread */

static int wanted_margin(void)
{
    int ww, wh;
    float k;
    if (g_config.aspect != ASPECT_WIDE) return 0;
    SDL_GetWindowSizeInPixels(g_window, &ww, &wh);
    k = (ww * 3.0f) / (wh * 4.0f);
    if (k <= 1.0f) return 0;
    if (k > 3.0f) k = 3.0f;
    return (int)(320.0f * (k - 1.0f) + 0.5f);
}

/* Enhanced mode: the game's clip volume reaches into the GS guard band (the whole drawing
   area is +-2048 pixels around the screen centre), so geometry crossing a screen edge is
   no longer cut into differently shaped strips every frame, which keeps it matchable for
   interpolation; OpenGL clips it instead. Stays inside +-1900 pixels in any aspect. */
static int guard_on;
float pc_clip_guard(void)   /* game thread */
{
    float g = 1900.0f / (320.0f * pc_hor_scale());
    return game_guard ? (g > 2.5f ? 2.5f : g) : 1.0f;
}

void gs_update_widescreen(void)
{
    int m = wanted_margin();
    static int no_guard = -1;
    if (no_guard < 0) no_guard = SDL_getenv("RECVX_NO_GUARD") != NULL;   /* diagnosis: enhanced without the widened clip volume */
    if (guard_on != (g_config.interpolate != 0 && !no_guard)) {
        guard_on = g_config.interpolate != 0 && !no_guard;
        SDL_SetAtomicInt(&view_guard, guard_on);
        SDL_SetAtomicInt(&view_change, 1);
    }
    if (m == g_margin_x) return;
    gs_flush();
    cpool_trim(0);
    pools_esvazia();
    for (int i = 0; i < MAX_RT; i++)   /* recreated (and reloaded from GS memory) at the new width */
        if (rts[i].used) { glDeleteTextures(1, &rts[i].tex); glDeleteFramebuffers(1, &rts[i].fbo); fb_forget(); rts[i].used = 0; }
    for (int i = 0; i < 8; i++) if (dz[i].tex) { glDeleteTextures(1, &dz[i].tex); dz[i].tex = 0; }
    fb_forget();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_margin_x = m;
    SDL_SetAtomicInt(&view_margin, m);
    SDL_SetAtomicInt(&view_change, 1);   /* the game thread re-derives its culling volumes */
}

/* render target containing block address tbp (for render-to-texture) */



/* GS pages covered by a render target: [fbp, fbp + count) */
static uint32_t rt_page_count(const RenderTarget* rt)
{
    uint32_t ph = psm_is16(rt->psm) ? 64 : 32;
    return rt->fbw * (uint32_t)((rt->vh + (int)ph - 1) / (int)ph);
}

/* Does a page range touch what was drawn into the render target? A write elsewhere (e.g. a
   CLUT stored beside a small render-to-texture image in the same pages) leaves it valid. */
static int rt_pages_drawn(const RenderTarget* rt, uint32_t p0, uint32_t p1)
{
    uint32_t ph = psm_is16(rt->psm) ? 64 : 32, end = rt->fbp + rt_page_count(rt);
    if (!rt->has_box) return 1;   /* mirrors GS memory: any write makes it out of date */
    if (p0 < rt->fbp) p0 = rt->fbp;
    for (uint32_t p = p0; p <= p1 && p < end; p++) {
        int x = (int)((p - rt->fbp) % rt->fbw) * 64, y = (int)((p - rt->fbp) / rt->fbw * ph);
        if (x <= rt->bx1 && x + 63 >= rt->bx0 && y <= rt->by1 && y + (int)ph - 1 >= rt->by0) return 1;
    }
    return 0;
}

/* Render target that a texture at block address tbp reads from (render-to-texture). */
/* port do Dead Aim: alvos podem ocupar a mesma memória com larguras diferentes (o Dead Aim desenha o brilho
   num alvo de 256 de largura, FBP=320, que fica dentro da camada do personagem, FBP=310, de 320 de largura).
   No PS2 a memória é uma só: uma leitura vê o que foi desenhado por último ali. Antes valia o primeiro alvo
   da lista que contivesse o endereço: a leitura do brilho (TBP=10240, largura 256) caía na camada do
   personagem, com outra largura e com restos de textura no fim, e esse lixo era esticado sobre a tela toda.
   Agora: entre os alvos que contêm o endereço, o desenhado por último; com a mesma largura da leitura
   quando a textura ocupa mais de uma fileira de páginas. */
static uint64_t g_lote_seq;
static RenderTarget* rt_for_texture_tbw(uint32_t tbp, uint32_t tbw, uint32_t psm, float* ox, float* oy, int* is16)
{
    /* Indexed reads always decode GS memory. Never let an incompatible
       or unaligned newer target hide a valid overlapping texture. */
    if (psm == PSMT8 || psm == PSMT4 || psm == PSMT8H ||
        psm == PSMT4HL || psm == PSMT4HH || (tbp & 31)) return NULL;
    RenderTarget *melhor = NULL, *stale = NULL;
    const uint32_t page0 = tbp / 32;
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* rt = &rts[i];
        if (!rt->used || !rt->fbw || page0 < rt->fbp ||
            page0 >= rt->fbp + rt_page_count(rt)) continue;
        if (psm_is16(psm) != psm_is16(rt->psm) ||
            !rt_pages_drawn(rt, page0, page0)) continue;
        /* Resolve all aliases before reporting a conflict. The title screen's
           12-page surfaces overlap gameplay targets with different strides.
           Choose by stride, then draw order, regardless of slot order. */
        RenderTarget** slot = rt->stale ? &stale : &melhor;
        RenderTarget* old = *slot;
        int match = tbw && rt->fbw == tbw;
        int old_match = old && tbw && old->fbw == tbw;
        if (!old || match > old_match || (match == old_match && rt->seq > old->seq))
            *slot = rt;
    }
    /* A stale exact layout cannot be replaced with an unrelated surface
       of a different stride. Fall back to GS memory instead. */
    if (stale && (!melhor || (tbw && stale->fbw == tbw &&
        (melhor->fbw != tbw || stale->seq > melhor->seq)))) {
        g_conflito_quadro = 1;
        g_conflito_fbp = stale->fbp;
        return NULL;
    }
    if (melhor) {
        RenderTarget* rt = melhor;
        uint32_t base = rt->fbp * 32, page, ph;
        ph = psm_is16(rt->psm) ? 64 : 32;
        page = (tbp - base) / 32;
        *ox = (float)((page % rt->fbw) * 64);
        *oy = (float)((page / rt->fbw) * ph);
        *is16 = psm_is16(psm);
        return rt;
    }
    return NULL;
}
static RenderTarget* rt_for_texture(uint32_t tbp, uint32_t psm, float* ox, float* oy, int* is16) { return rt_for_texture_tbw(tbp, 0, psm, ox, oy, is16); }

/* A transfer overwrote GS memory: render targets over that memory no longer hold it. */
static int rt_invalidate_pages(uint32_t p0, uint32_t p1)
{
    int n = 0;
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* rt = &rts[i];
        if (rt->used && p0 < rt->fbp + rt_page_count(rt) && p1 >= rt->fbp && (rt->stale || rt_pages_drawn(rt, p0, p1))) {
            uint32_t ph = psm_is16(rt->psm) ? 64 : 32, fw = rt->fbw ? rt->fbw : 1;
            uint32_t a = p0 > rt->fbp ? p0 : rt->fbp, b = p1 < rt->fbp + rt_page_count(rt) - 1 ? p1 : rt->fbp + rt_page_count(rt) - 1;
            int r0 = (int)(((a - rt->fbp) / fw) * ph), r1 = (int)(((b - rt->fbp) / fw + 1) * ph);
            if (r1 > rt->vh) r1 = rt->vh;
            if (!rt->stale || rt->ld1 <= rt->ld0) { rt->ld0 = r0; rt->ld1 = r1; }
            else { if (r0 < rt->ld0) rt->ld0 = r0; if (r1 > rt->ld1) rt->ld1 = r1; }
            if (!rt->stale) n++;
            rt->stale = 1;
        }
    }
    return n;
}
/* port do Dead Aim (diagnóstico de desempenho): que envios à memória mais invalidam alvos de desenho */
static struct { uint32_t bp, bw, psm, w, h, rtfbp, n; } inv_tab[16];
static int inv_pend;   /* invalidações por páginas, durante o envio que ainda vai terminar */
static void inv_nota(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t w, uint32_t h, uint32_t p0)
{
    int k = -1, menor = 0;
    for (int i = 0; i < 16; i++) {
        if (inv_tab[i].n && inv_tab[i].bp == bp && inv_tab[i].psm == psm && inv_tab[i].w == w && inv_tab[i].h == h) { inv_tab[i].n++; return; }
        if (inv_tab[i].n < inv_tab[menor].n) menor = i;
    }
    k = menor;
    inv_tab[k].bp = bp; inv_tab[k].bw = bw; inv_tab[k].psm = psm; inv_tab[k].w = w; inv_tab[k].h = h; inv_tab[k].rtfbp = p0; inv_tab[k].n = 1;
}
void gsgl_invalidacoes_log(void)
{
    for (int r = 0; r < 3; r++) {
        int b = -1;
        for (int i = 0; i < 16; i++) if (inv_tab[i].n && (b < 0 || inv_tab[i].n > inv_tab[b].n)) b = i;
        if (b < 0) break;
        host_log("desempenho: envio dbp=%u dbw=%u psm=%u %ux%u (página %u) invalidou alvos %u vezes\n", inv_tab[b].bp, inv_tab[b].bw, inv_tab[b].psm, inv_tab[b].w, inv_tab[b].h, inv_tab[b].rtfbp, inv_tab[b].n);
        inv_tab[b].n = 0;
    }
    memset(inv_tab, 0, sizeof(inv_tab));
}

/* ---------------- texture cache ---------------- */

void gs_notify_mem_write(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    // Local-to-local copies can wrap VRAM or change pixel format.
    reload_revision = ++memory_revision;
    /* conservative: mark the pages spanned by the rectangle's rows */
    uint32_t a0 = gs_pixel_addr(psm, bp, bw, x, y), a1 = gs_pixel_addr(psm, bp, bw, x + w - 1, y + h - 1);
    uint32_t div = (psm == PSMT4) ? 2 : 1;
    uint32_t p0 = (a0 / div) / 8192, p1 = (a1 / div) / 8192;
    uint32_t pb = bp / 32;
    if (p0 > pb) p0 = pb;
    if (p1 < p0) p1 = p0;
    p1 = p1 + (bw ? bw : 1) + 1; /* swizzled rows can reach further */
    if (p0 < 512) memory_changed(p0, (p1 < 512 ? p1 : 511) - p0 + 1);
    if (rt_invalidate_pages(p0, p1) + inv_pend) inv_nota(bp, bw, (uint32_t)psm, w, h, p0);
    inv_pend = 0;
}

void gs_notify_pages(const uint64_t* pages, int changed)
{
    int inv0 = inv_pend;
    for (uint32_t wi = 0; wi < 8; wi++)   /* the set bits only, in order */
        for (uint64_t m = pages[wi]; m; m &= m - 1) {
            uint32_t p = wi * 64 + (uint32_t)__builtin_ctzll(m);
            if (changed) memory_changed(p, 1);
            inv_pend += rt_invalidate_pages(p, p);   /* render targets do not mirror GS memory: always reload */
        }
    if (inv_pend > inv0)   /* (diagnóstico do port: o envio que acabou, pelos registradores dele) */
        inv_nota((uint32_t)((gs.bitbltbuf >> 32) & 0x3FFF), (uint32_t)((gs.bitbltbuf >> 48) & 0x3F), (uint32_t)((gs.bitbltbuf >> 56) & 0x3F),
                 (uint32_t)(gs.trxreg & 0xFFF), (uint32_t)((gs.trxreg >> 32) & 0xFFF), 0);
    inv_pend = 0;
}

static uint32_t clut_hash(uint64_t tex0, uint64_t texa)
{
    uint32_t psm = (tex0 >> 20) & 0x3F, n, h = 2166136261u;
    uint32_t tmp[256];
    if (psm == PSMT8 || psm == PSMT8H) n = 256;
    else if (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) n = 16;
    else return 0;
    /* clut_lookup depends on CPSM, CSA, TEXA and the loaded palette. */
    static uint64_t last_gen, last_format, last_alpha;
    static uint32_t last_n, last_hash;
    const uint64_t format = (tex0 >> 51) & 0x3ff;
    if (last_n == n && last_gen == gs_palette_generation &&
        last_format == format && last_alpha == texa) return last_hash;
    gs_get_palette(tex0, texa, tmp, (int)n);
    for (uint32_t i = 0; i < n; i++) { h ^= tmp[i]; h *= 16777619u; }
    last_n = n; last_gen = gs_palette_generation;
    last_format = format; last_alpha = texa; last_hash = h;
    return h;
}

static uint32_t mv_tbp = UINT32_MAX;   /* gs_movie_bind */
static GLuint mv_rgb;

static GLuint tex_get(uint64_t tex0, uint64_t texa, int* out_w, int* out_h, float* ascale)
{
    *ascale = 255.0f;
    if ((tex0 & 0x3FFF) == mv_tbp && mv_rgb) { *out_w = *out_h = 512; return mv_rgb; }   /* the movie frame */
    {   /* native texture bound to this slot (textures.c) */
        unsigned int nt;
        int r = ntex_lookup(tex0, texa, &nt, out_w, out_h);
        if (r == 2) *ascale = 128.0f;   /* a capture: render-target alpha (A/128) */
        if (r) return nt;
    }
    uint32_t tw = (tex0 >> 26) & 0xF, th = (tex0 >> 30) & 0xF;
    uint32_t w = 1u << (tw > 10 ? 10 : tw), h = 1u << (th > 10 ? 10 : th);
    uint32_t tbp = tex0 & 0x3FFF, psm = (tex0 >> 20) & 0x3F;
    uint64_t key = tex0 & 0x1FFFFFFFFFFFFFull; /* TBP0..CSA; CLD excluded */
    unsigned outfits = costume_selection();
    key |= (uint64_t)outfits << 62;
    uint32_t ch = clut_hash(tex0, texa);
    uint32_t page0 = tbp / 32, page1 = gs_pixel_addr(psm, tbp, (tex0 >> 14) & 0x3F, w - 1, h - 1) / ((psm == PSMT4) ? 2 : 1) / 8192 + 1;
    TexEntry* e = NULL;
    uint64_t content = 0;
    /* GS addresses wrap at 4 MiB. Include both sides in the cache key. */
    if (page1 <= page0) page1 += 512;
    if (page1 > page0 + 511) page1 = page0 + 511;
    ntex_before_access(page0, page1 < 512 ? page1 : 511);
    if (page1 >= 512) ntex_before_access(0, page1 - 512);
    ntex_before_access(((tex0 >> 37) & 0x3FFF) / 32, ((tex0 >> 37) & 0x3FFF) / 32 + 1);
    for (uint32_t p = page0; p <= page1; p++) content = (content ^ page_hash_get(p & 511)) * 0x9E3779B97F4A7C15ull + p;

    const unsigned bucket = (unsigned)(((key ^ content ^ ch) * 0x9E3779B97F4A7C15ull) >> 54);
    TexEntry* hit = NULL;
    for (unsigned id = tex_head[bucket]; id; id = tex_next[id-1]) {
        TexEntry* candidate = &texcache[id-1];
        if (tex_matches(candidate, key, content, ch, psm, texa)) { hit = candidate; break; }
    }
    if (hit) {
        hit->last_use = frame_no; *out_w = hit->w; *out_h = hit->h; return hit->tex;
    }
    long long tq = gq_t0();
    {
        for (int i = 0; i < MAX_TEX; i++) if (!texcache[i].used) { e = &texcache[i]; break; }
        if (!e) {
            e = &texcache[0];
            for (int i = 1; i < MAX_TEX; i++) if (texcache[i].last_use < e->last_use) e = &texcache[i];
        }
        if (e->used) tex_unlink((unsigned)(e - texcache));
        if (e->tex && p8_antigo()) gs_tex_delete(e->tex);
        else if (e->tex) {   /* back to the pool at the next frame (a batched draw may still use it) */
            if (nd8 == cd8) { cd8 = cd8 ? cd8 * 2 : 64; d8 = realloc(d8, cd8 * sizeof *d8); }
            d8[nd8].tex = e->tex; d8[nd8].w = e->w; d8[nd8].h = e->h; nd8++;
        }
        memset(e, 0, sizeof(*e));
        if (p8_antigo()) e->tex = p8_take((int)w,(int)h);
    }
    {
        /* One synchronous decoder/upload on this GL context. Keep the common
           sizes in bounded scratch storage. hdpack_note copies before return. */
        static uint32_t scratch[256*256];
        uint32_t* px = (size_t)w*h <= 256*256 ? scratch : malloc((size_t)w*h*4);
        stat_decodes++; stat_decode_px += w * h;
        int dressed;
        { long long td = gq_t0(); gs_decode_texture(tex0, texa, w, h, px); dressed = costume_apply(px,w,h,outfits); gq_acc(3, td); }   /* (k3: also the decode of a cache miss) */
        {
            static const char* dd; static int chk, ndump;
            if (!chk++) dd = SDL_getenv("RECVX_DUMP_TEX");
            if (dd && ndump < 40) {
                char path[1024];
                SDL_Surface* sf = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, px, (int)w * 4);
                SDL_snprintf(path, sizeof(path), "%s/tex%03d_%llx.bmp", dd, ndump++, (unsigned long long)tex0);
                SDL_SaveBMP(sf, path);
                SDL_DestroySurface(sf);
            }
        }
        if (p8_antigo() && !e->tex) {
            glGenTextures(1, &e->tex);
            glBindTexture(GL_TEXTURE_2D, e->tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        } else {
            if (!e->tex) e->tex = p8_get((int)w, (int)h);
            glBindTexture(GL_TEXTURE_2D, e->tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, px);
        }
        if (dressed) hdpack_forget(e->tex);
        else hdpack_note(e->tex, tex0, texa, 0, tw <= 10 && th <= 10 ? px : NULL);
        if (px!=scratch) free(px);
    }
    gq_acc(1, tq);
    e->used = 1; e->tex0_key = key; e->texa = texa; e->clut_hash = ch; e->page0 = page0; e->page1 = page1;
    e->content = content; e->w = (int)w; e->h = (int)h; e->last_use = frame_no;
    tex_link((unsigned)(e - texcache), bucket);
    *out_w = e->w; *out_h = e->h;
    return e->tex;
}

/* ---------------- state application ---------------- */

static RenderTarget* cur_rt;

/* once per ALPHA value (it was a line per flush) */
static void blend_log(const char* what, uint64_t al)
{
    static uint8_t seen[256];
    if (!seen[al & 0xFF]) { seen[al & 0xFF] = 1; host_log("gs: %s blend %02x\n", what, (unsigned)(al & 0xFF)); }
}

static void apply_blend(const DrawState* st, int* premul)
{
    uint64_t al = st->ctx.alpha;
    int a = al & 3, b = (al >> 2) & 3, c = (al >> 4) & 3, d = (al >> 6) & 3;
    float fix = (float)((al >> 32) & 0xFF) / 128.0f;
    GLenum cf = c == 0 ? GL_SRC_ALPHA : c == 1 ? GL_DST_ALPHA : GL_CONSTANT_COLOR;
    GLenum cf1 = c == 0 ? GL_ONE_MINUS_SRC_ALPHA : c == 1 ? GL_ONE_MINUS_DST_ALPHA : GL_ONE_MINUS_CONSTANT_COLOR;
    GLenum sf = GL_ONE, df = GL_ZERO, eq = GL_FUNC_ADD;
    *premul = 0;
    if (!((st->prim >> 6) & 1)) { glDisable(GL_BLEND); return; }
    glEnable(GL_BLEND);
    glBlendColor(fix, fix, fix, fix);
    if (a == b) {
        if (d == 0) { sf = GL_ONE; df = GL_ZERO; }
        else if (d == 1) { sf = GL_ZERO; df = GL_ONE; }
        else { sf = GL_ZERO; df = GL_ZERO; }
    } else if (a == 0 && b == 1) {           /* (Cs-Cd)*C + D */
        if (d == 1) { sf = cf; df = cf1; }
        else if (d == 0) { sf = GL_ONE; df = cf; eq = GL_FUNC_SUBTRACT; *premul = c == 0 ? 1 : 0; if (c != 0) blend_log("unhandled", al); }
        else { sf = cf; df = cf; eq = GL_FUNC_SUBTRACT; }
    } else if (a == 0 && b == 2) {           /* Cs*C + D */
        if (d == 1) { sf = cf; df = GL_ONE; }
        else if (d == 0) { sf = GL_ONE; df = GL_ZERO; *premul = c == 0 ? 1 : 0; }
        else { sf = cf; df = GL_ZERO; }
    } else if (a == 1 && b == 0) {           /* (Cd-Cs)*C + D */
        if (d == 0) { sf = cf1; df = cf; }
        else if (d == 2) { sf = cf; df = cf; eq = GL_FUNC_REVERSE_SUBTRACT; }
        else { sf = cf; df = GL_ONE; eq = GL_FUNC_REVERSE_SUBTRACT; blend_log("approximated", al); }
    } else if (a == 1 && b == 2) {           /* Cd*C + D */
        if (d == 0) { sf = GL_ONE; df = cf; }
        else if (d == 2) { sf = GL_ZERO; df = cf; }
        else { sf = GL_ZERO; df = GL_ONE; blend_log("approximated", al); }
    } else if (a == 2 && b == 0) {           /* D - Cs*C */
        if (d == 1) { sf = cf; df = GL_ONE; eq = GL_FUNC_REVERSE_SUBTRACT; }
        else if (d == 0) { sf = cf1; df = GL_ZERO; }
        else { sf = GL_ZERO; df = GL_ZERO; }
    } else if (a == 2 && b == 1) {           /* D - Cd*C */
        if (d == 0) { sf = GL_ONE; df = cf; eq = GL_FUNC_SUBTRACT; }
        else if (d == 1) { sf = GL_ZERO; df = cf1; }
        else { sf = GL_ZERO; df = GL_ZERO; }
    }
    glBlendEquationSeparate(eq, GL_FUNC_ADD);
    glBlendFuncSeparate(sf, df, GL_ONE, GL_ZERO);
}

/* the GS programs' uniforms are set only when their value changes (program object state: kept
   across program switches, and only gs_flush sets theirs), per variant */
static uint32_t ucache[NPROG][64][4];
static uint8_t uknown[NPROG][64];
static int uni_changed(GLint loc, const void* v, int n)
{
    int p = (int)(pcur - pu);
    if (loc < 0) return 0;
    if (loc >= 64) return 1;
    if (uknown[p][loc] && !memcmp(ucache[p][loc], v, (size_t)n * 4)) return 0;
    memcpy(ucache[p][loc], v, (size_t)n * 4);
    uknown[p][loc] = 1;
    return 1;
}
static void uni1i(GLint l, int a) { if (uni_changed(l, &a, 1)) glUniform1i(l, a); }
static void uni1f(GLint l, float a) { if (uni_changed(l, &a, 1)) glUniform1f(l, a); }
static void uni2f(GLint l, float a, float b) { float v[2] = { a, b }; if (uni_changed(l, v, 2)) glUniform2f(l, a, b); }
static void uni4f(GLint l, float a, float b, float c, float d) { float v[4] = { a, b, c, d }; if (uni_changed(l, v, 4)) glUniform4f(l, a, b, c, d); }
static void uni4i(GLint l, int a, int b, int c, int d) { int v[4] = { a, b, c, d }; if (uni_changed(l, v, 4)) glUniform4i(l, a, b, c, d); }

/* the pending batch is drawn in two passes (alpha test with a fail mode that still writes) */
static int two_pass(uint64_t test) { return (test & 1) && ((test >> 12) & 3) != 0 && ((test >> 1) & 7) != 1; }

/* the batch: vbuf's vertices from vbo_first on, with the static runs in their places (one draw
   call each part, in order: the same primitives in the same order as one call) */
static uint32_t gt_cnt[4];   /* RECVX_GPU_TIME: GL draws (at most), GS-path sprites, other GS-path primitives, native triangles */
/* batch positions v0..v1-1 (whole primitives): the uploaded parts and the static runs among them */
static void draw_batch(int afail_pass, int v0, int v1)
{
    int at = v0;
    uni1i(pcur->afail_pass, afail_pass);
    gt_cnt[0] += 1 + 2 * (uint32_t)nsruns;
    if (!nsruns) { glDrawArrays(batch_mode, vbo_first + v0, v1 - v0); return; }
    for (int r = 0; r <= nsruns && at < v1; r++) {
        int end = r < nsruns && sruns[r].start < v1 ? sruns[r].start : v1, s0, s1;
        if (end > at) { glBindVertexArray(vao); glDrawArrays(batch_mode, vbo_first + at, end - at); }
        if (r == nsruns) break;
        s0 = sruns[r].start > at ? sruns[r].start : at;
        s1 = sruns[r].start + sruns[r].count < v1 ? sruns[r].start + sruns[r].count : v1;
        if (s1 > s0) { glBindVertexArray(svao); glDrawArrays(batch_mode, sruns[r].first + (s0 - sruns[r].start), s1 - s0); }
        if (s1 > at) at = s1;
    }
    glBindVertexArray(vao);
}

/* gs.c: a draw-state register written with the value it has. The batch goes on (the game rewrites
   TEX0, CLAMP, ALPHA, TEST before most strips: over the exhibition hall's water hundreds of
   blended strips a frame, each its own batch before); a two-pass alpha-test batch starts a group
   there instead, and draws each group's two passes before the next group's: the order of the
   separate batches it had, the same picture. RECVX_AB bit 32: a batch each. */
void gs_batch_rewrite(void)
{
    if (!batch_valid || !vcount || !two_pass(batch_state.ctx.test)) return;
    if (ab_off(32)) { gs_flush(); return; }
    if (npgrp && pgrp[npgrp - 1] == vcount) return;
    GROW_TO(pgrp, (size_t)npgrp + 1, cpgrp);
    pgrp[npgrp++] = vcount;
}

/* ---------------- RECVX_GPU_TIME (test aid) ----------------
   GPU timestamps (glQueryCounter) around each executed frame and each presented image, read
   back a few images later (no stall); every 2 s one log line with the CPU (render thread,
   wall time without the swap) and GPU milliseconds per executed frame, per in-between image
   and per plain present, and the images per second. */
enum { GT_EXEC0, GT_EXEC1, GT_PRES0, GT_RB, GT_RD, GT_DD, GT_PRES1, GT_N };   /* RB/RD/DD: in-between only */
#define GT_RING 16
typedef void (GLAPIENTRY *PFN_QueryCounter)(GLuint, GLenum);
typedef void (GLAPIENTRY *PFN_GetQueryObjectui64v)(GLuint, GLenum, uint64_t*);
typedef void (GLAPIENTRY *PFN_GetQueryObjectiv)(GLuint, GLenum, GLint*);
typedef void (GLAPIENTRY *PFN_GenQueries)(GLsizei, GLuint*);
static struct {
    int on;                     /* timing this slot: RECVX_GPU_TIME (log) or the dynamic resolution (drs) */
    int log, ok;                /* RECVX_GPU_TIME's level; the query functions exist */
    PFN_QueryCounter counter; PFN_GetQueryObjectui64v get64; PFN_GetQueryObjectiv geti; PFN_GenQueries gen;
    GLuint q[GT_RING][GT_N];
    int kind[GT_RING];          /* 0 free, 1 present (in-between), 2 present (frame), +4 with exec */
    int slot;
    uint64_t cpu_exec0, cpu_exec, cpu_pres0;
    double sum_cpu[3], sum_gpu[3];   /* exec, in-between, frame image */
    double part[4];                  /* in-between: start copy, replay draws, display + overlay, restore */
    double cnt[2][4];                /* gt_cnt summed: executed frames, in-between images */
    int n_cpu[3], n_gpu[3];
    uint64_t last_log;
} gt;
static int drs_wanted(void);
static void drs_reset(void);
static void drs_sample(int exec, double ms);
static void drs_exec(void);
static void drs_update(uint64_t now);
/* the slot's timing on: for the log, or for the dynamic resolution (each slot keeps its choice) */
static void gt_init(void)
{
    static int done;
    if (!done++) {
        gt.log = SDL_getenv("RECVX_GPU_TIME") ? SDL_atoi(SDL_getenv("RECVX_GPU_TIME")) : 0;
        gt.counter = (PFN_QueryCounter)SDL_GL_GetProcAddress("glQueryCounter");
        gt.get64 = (PFN_GetQueryObjectui64v)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
        gt.geti = (PFN_GetQueryObjectiv)SDL_GL_GetProcAddress("glGetQueryObjectiv");
        gt.gen = (PFN_GenQueries)SDL_GL_GetProcAddress("glGenQueries");
        gt.ok = gt.counter && gt.get64 && gt.geti && gt.gen;
        if (gt.ok) for (int i = 0; i < GT_RING; i++) gt.gen(GT_N, gt.q[i]);
    }
    gt.on = gt.ok && (gt.log || drs_wanted());
    if (!drs_wanted()) drs_reset();   /* (drs_update does not run while gt.on is off) */
}
#define GL_TIMESTAMP 0x8E28
#define GL_QUERY_RESULT 0x8866
#define GL_QUERY_RESULT_AVAILABLE 0x8867
static void gt_mark(int which) { if (gt.on) gt.counter(gt.q[gt.slot][which], GL_TIMESTAMP); }

/* RECVX_GPU_TIME=2 (test aid): also a timestamp and a samples-passed count at every pass
   boundary (gp_mark: each GS draw, copy, filter, present), summed per kind of pass, so the log
   says where the GPU time goes and how many pixels each kind writes (overdraw). Costs a query
   pair per draw; the totals above stay comparable only roughly. */
#define GP_MAX 4096
static const char* const gp_name[GP_N] = { "other", "3d-opaque", "3d-blend", "gs-rtread", "gs-tex", "gs-flat", "final-copy",
                                           "replay-start", "capture", "reload", "aa", "present", "overlay", "clear" };
static struct {
    int on, active;
    void (GLAPIENTRY *begin)(GLenum, GLuint); void (GLAPIENTRY *end)(GLenum);
    GLuint (*ts)[GP_MAX], (*sp)[GP_MAX];
    uint8_t (*cat)[GP_MAX], (*ph)[GP_MAX];
    int n[GT_RING];
    int phase;                  /* 0 executed frame, 1 in-between image, 2 frame image */
    double ms[3][GP_N], px[3][GP_N];
} gp;
#define GL_SAMPLES_PASSED 0x8914
static void gp_init(void)
{
    if (!gt.on || gp.ts || gt.log < 2) return;
    gp.begin = (void (GLAPIENTRY *)(GLenum, GLuint))SDL_GL_GetProcAddress("glBeginQuery");
    gp.end = (void (GLAPIENTRY *)(GLenum))SDL_GL_GetProcAddress("glEndQuery");
    if (!gp.begin || !gp.end) return;
    gp.ts = calloc(GT_RING, sizeof(*gp.ts)); gp.sp = calloc(GT_RING, sizeof(*gp.sp));
    gp.cat = calloc(GT_RING, sizeof(*gp.cat)); gp.ph = calloc(GT_RING, sizeof(*gp.ph));
    for (int i = 0; i < GT_RING; i++) { gt.gen(GP_MAX, gp.ts[i]); gt.gen(GP_MAX, gp.sp[i]); }
    gp.on = 1;
}
static void gp_close(void) { if (gp.active) { gp.end(GL_SAMPLES_PASSED); gp.active = 0; } }
void gp_mark(int cat)
{
    int s = gt.slot, i;
    if (!gp.on || (i = gp.n[s]) >= GP_MAX - 1) return;
    gp_close();
    gt.counter(gp.ts[s][i], GL_TIMESTAMP);
    gp.begin(GL_SAMPLES_PASSED, gp.sp[s][i]); gp.active = 1;
    gp.cat[s][i] = (uint8_t)cat; gp.ph[s][i] = (uint8_t)gp.phase;
    gp.n[s] = i + 1;
}
static void gp_finish(void)   /* the slot's last mark: the end time of the pass before it */
{
    int s = gt.slot, i = gp.n[s];
    if (!gp.on || !i) return;
    gp_close();
    gt.counter(gp.ts[s][i], GL_TIMESTAMP);
}
static void gp_collect(int s)
{
    uint64_t t0, t1, px;
    if (!gp.on || !gp.n[s]) return;
    gt.get64(gp.ts[s][0], GL_QUERY_RESULT, &t0);
    for (int i = 0; i < gp.n[s]; i++, t0 = t1) {
        gt.get64(gp.ts[s][i + 1], GL_QUERY_RESULT, &t1);
        gt.get64(gp.sp[s][i], GL_QUERY_RESULT, &px);
        gp.ms[gp.ph[s][i]][gp.cat[s][i]] += (t1 - t0) / 1e6;
        gp.px[gp.ph[s][i]][gp.cat[s][i]] += px / 1e6;
    }
    gp.n[s] = 0;
}
static void gp_log(const int* n)
{
    static const char* const what[3] = { "per frame", "per in-between", "per frame image" };
    char line[1024];
    if (!gp.on) return;
    for (int p = 0; p < 3; p++) {
        int at = 0;
        if (!n[p]) continue;
        for (int c = 0; c < GP_N; c++)
            if (gp.ms[p][c] / n[p] >= 0.005)
                at += SDL_snprintf(line + at, sizeof(line) - (size_t)at, " %s %.2f/%.1f", gp_name[c], gp.ms[p][c] / n[p], gp.px[p][c] / n[p]);
        host_log("gpupass: %s (ms/Mpx):%s\n", what[p], line);
    }
    memset(gp.ms, 0, sizeof(gp.ms)); memset(gp.px, 0, sizeof(gp.px));
}

static void gt_collect(int s, int wait)
{
    GLint avail = 1;
    uint64_t t[GT_N];
    int k = gt.kind[s];
    if (!k) return;
    if (!wait) gt.geti(gt.q[s][GT_PRES1], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (!avail) return;
    gp_collect(s);
    for (int i = (k & 4) ? GT_EXEC0 : GT_PRES0; i < GT_N; i++)
        if ((k & 3) == 1 || i < GT_RB || i == GT_PRES1) gt.get64(gt.q[s][i], GL_QUERY_RESULT, &t[i]);
    if ((k & 3) == 1) for (int i = 0; i < 4; i++) gt.part[i] += (t[GT_RB + i] - t[GT_PRES0 + i]) / 1e6;
    if (k & 4) { gt.sum_gpu[0] += (t[GT_EXEC1] - t[GT_EXEC0]) / 1e6; gt.n_gpu[0]++; drs_sample(1, (t[GT_EXEC1] - t[GT_EXEC0]) / 1e6); }
    gt.sum_gpu[k & 3] += (t[GT_PRES1] - t[GT_PRES0]) / 1e6; gt.n_gpu[k & 3]++;
    drs_sample(0, (t[GT_PRES1] - t[GT_PRES0]) / 1e6);
    gt.kind[s] = 0;
}
static void gt_exec_begin(void)
{
    if (gt.kind[gt.slot] == 4) gt.kind[gt.slot] = 0;   /* executed, never presented (skipped): no GPU time */
    gt_collect(gt.slot, 1);
    gt_init();
    if (!gt.on) return;
    gp_init(); gp.n[gt.slot] = 0; gp.phase = 0;
    gt_mark(GT_EXEC0);
    memset(gt_cnt, 0, sizeof(gt_cnt));
    gt.cpu_exec0 = SDL_GetTicksNS();
}
static void gt_exec_end(void)
{
    if (!gt.on) return;
    gt_mark(GT_EXEC1);
    for (int i = 0; i < 4; i++) gt.cnt[0][i] += gt_cnt[i];
    gt.kind[gt.slot] = 4;
    drs_exec();
    gt.sum_cpu[0] += (SDL_GetTicksNS() - gt.cpu_exec0) / 1e6; gt.n_cpu[0]++;
}
static void gt_present_begin(void)
{
    if (!(gt.kind[gt.slot] & 4)) { gt_collect(gt.slot, 1); gp.n[gt.slot] = 0; gt_init(); }
    if (!gt.on) return;
    gt_mark(GT_PRES0);
    memset(gt_cnt, 0, sizeof(gt_cnt));
    gt.cpu_pres0 = SDL_GetTicksNS();
}
static void gt_present_end(int inbetween)
{
    uint64_t now;
    if (!gt.on) return;
    now = SDL_GetTicksNS();
    gp_finish();
    gt_mark(GT_PRES1);
    gt.kind[gt.slot] = (gt.kind[gt.slot] & 4) | (inbetween ? 1 : 2);
    gt.sum_cpu[inbetween ? 1 : 2] += (now - gt.cpu_pres0) / 1e6; gt.n_cpu[inbetween ? 1 : 2]++;
    if (inbetween) for (int i = 0; i < 4; i++) gt.cnt[1][i] += gt_cnt[i];
    gt.slot = (gt.slot + 1) % GT_RING;
    for (int i = 1; i < GT_RING / 2; i++) gt_collect((gt.slot + i) % GT_RING, 0);
    drs_update(now);
    if (!gt.log) return;
    if (!gt.last_log) gt.last_log = now;
    if (now - gt.last_log >= 2000000000ull) {
        double s = (now - gt.last_log) / 1e9;
#define A(x, n) ((n) ? (x) / (n) : 0.0)
        if (ab_mask > 0) host_log("gputime: ab %d\n", ab_phase);
        host_log("gputime: exec %.1f/s cpu %.2f gpu %.2f ms | in-between %.1f/s cpu %.2f gpu %.2f ms (start %.2f draw %.2f display %.2f restore %.2f) | frame image %.1f/s cpu %.2f gpu %.2f ms\n",
                 gt.n_cpu[0] / s, A(gt.sum_cpu[0], gt.n_cpu[0]), A(gt.sum_gpu[0], gt.n_gpu[0]),
                 gt.n_cpu[1] / s, A(gt.sum_cpu[1], gt.n_cpu[1]), A(gt.sum_gpu[1], gt.n_gpu[1]),
                 A(gt.part[0], gt.n_gpu[1]), A(gt.part[1], gt.n_gpu[1]), A(gt.part[2], gt.n_gpu[1]), A(gt.part[3], gt.n_gpu[1]),
                 gt.n_cpu[2] / s, A(gt.sum_cpu[2], gt.n_cpu[2]), A(gt.sum_gpu[2], gt.n_gpu[2]));
        for (int k = 0; k < 2; k++)
            host_log("gputime: %s draws %.0f, GS-path sprites %.0f, other GS-path primitives %.0f, native triangles %.0f\n", k ? "per in-between" : "per frame",
                     A(gt.cnt[k][0], gt.n_cpu[k]), A(gt.cnt[k][1], gt.n_cpu[k]), A(gt.cnt[k][2], gt.n_cpu[k]), A(gt.cnt[k][3], gt.n_cpu[k]));
        gp_log(gt.n_gpu);
        ab_phase ^= 1;
#undef A
        memset(gt.sum_cpu, 0, sizeof(gt.sum_cpu)); memset(gt.sum_gpu, 0, sizeof(gt.sum_gpu));
        memset(gt.n_cpu, 0, sizeof(gt.n_cpu)); memset(gt.n_gpu, 0, sizeof(gt.n_gpu)); memset(gt.part, 0, sizeof(gt.part));
        memset(gt.cnt, 0, sizeof(gt.cnt));
        gt.last_log = now;
    }
}

/* ---------------- dynamic resolution (dyn_res, with Internal Resolution Auto) ----------------
   Auto's scale (enough to cover the window) is lowered while the GPU cannot keep up and raised
   again when the next step up fits, measured with the timestamps above: the GPU milliseconds of
   an executed frame and of a presented image, averaged over a second, give the share of the GPU
   that 30 executed frames and the display's images (render.c present rate) need. Down after 2
   seconds above 90 % in which images were also missing (below 95 % of the present rate, or the
   game below 28.5 frames a second: on a GPU shared with other programs the timestamps also
   count their work), up after 5 seconds in which the next scale would need below 70 % (its cost
   taken as growing with the pixel count): no back and forth. A change resamples the render
   targets (gs_set_scale) at a frame boundary. */
static struct { int cap; double ms[2]; int n[2], over, under, skip, presents, execs; uint64_t t0; } drs = { 8 };
static int drs_wanted(void) { return g_config.dyn_res && g_config.scale == 0; }
static int drs_cap(void) { return drs.cap; }
/* off: back to the top, and on again the first interval starts fresh (no counts from before) */
static void drs_reset(void) { memset(&drs, 0, sizeof(drs)); drs.cap = 8; }
static void drs_sample(int exec, double ms) { drs.ms[exec] += ms; drs.n[exec]++; }
static void drs_exec(void) { drs.execs++; }
static float auto_scale(void);
static void drs_update(uint64_t now)
{
    extern double render_present_hz(void);
    double u, f;
    int s, top, missing;
    if (!drs_wanted()) { drs_reset(); return; }
    drs.presents++;
    if (!drs.t0) { drs.t0 = now; drs.ms[0] = drs.ms[1] = 0; drs.n[0] = drs.n[1] = 0; drs.presents = drs.execs = 0; return; }
    if (now - drs.t0 < 1000000000ull) return;
    missing = drs.presents < 0.95 * render_present_hz() * (now - drs.t0) / 1e9 || drs.execs < 28.5 * (now - drs.t0) / 1e9;
    top = (int)auto_scale();
    s = drs.cap < top ? drs.cap : top;
    u = (30.0 * (drs.n[1] ? drs.ms[1] / drs.n[1] : 0.0) + render_present_hz() * (drs.n[0] ? drs.ms[0] / drs.n[0] : 0.0)) / 1000.0;
    f = (double)(s + 1) * (s + 1) / ((double)s * s);
    drs.t0 = now; drs.ms[0] = drs.ms[1] = 0; drs.n[0] = drs.n[1] = 0; drs.presents = drs.execs = 0;
    if (drs.skip) { drs.skip--; return; }   /* the second after a change: resampled targets, new shaders' warm-up */
    if (u > 0.9 && missing && s > 1) { drs.under = 0; if (++drs.over < 2) return; }
    else if (s < top && u * f < 0.7) { drs.over = 0; if (++drs.under < 5) return; }
    else { drs.over = drs.under = 0; return; }
    drs.cap = drs.over ? s - 1 : s + 1;
    host_log("gs: dynamic resolution %dx -> %dx (GPU %.0f %% at %dx)\n", s, drs.cap, u * 100.0, s);
    drs.over = drs.under = 0; drs.skip = 1;
}

int gs_flush_blocked;
   /* native texture decode/materialize, which runs inside a flush (tex_get) */

/* ---------------- replay resources ----------------
   GS memory, the CLUT and native texture slots change during a frame (a page can hold several
   textures and a render target in turn), and an in-between frame replays the events after the
   frame has run. So the executed frame resolves what each draw reads, and its replays reuse
   that instead of resolving again:
   - textures: kept under (epoch, TEX0, TEXA): the GL texture, or the render target (by slot)
     that was sampled; a replay binds the same texture, or that render target as it is now (the
     replay redraws it);
   - render-target reloads from GS memory: the reloaded image is kept and put back when the
     replay reaches the same draw; replays never reload from GS memory nor write it. */
#define MEMO_SIZE 16384
typedef struct { uint64_t tex0, texa; uint32_t epoch, gen; int rt; uint32_t fbp, fbw; GLuint tex; int w, h; float ox, oy, ascale; int is16; } TexMemo;
static TexMemo memo[MEMO_SIZE];
static uint32_t memo_gen = 1;
#define MAX_RELOADS 8
typedef struct { uint32_t epoch, fbp; int pw, ph, applied, zrow; GLuint tex, fbo; int tw, th; } Reload;   /* zrow: the target's after the reload */
static Reload reloads[MAX_RELOADS];
static int nreloads;
/* Full, same-format RGBA16F copies only. Keep the framebuffer path on
   older GL contexts and for any operation that scales or converts pixels. */
typedef void (GLAPIENTRY *CopyImageFn)(GLuint,GLenum,GLint,GLint,GLint,GLint,
                                      GLuint,GLenum,GLint,GLint,GLint,GLint,GLsizei,GLsizei,GLsizei);
static void copy_target(GLuint src, GLuint dst, GLuint src_fbo, GLuint dst_fbo, int w, int h)
{
    static CopyImageFn copy;
    static int checked;
    if (!checked) {
        GLint major = 0, minor = 0;
        glGetIntegerv(0x821B, &major);
        glGetIntegerv(0x821C, &minor);
        if ((major > 4 || (major == 4 && minor >= 3)) && !SDL_getenv("RDA_LEGACY_BLIT"))
            copy = (CopyImageFn)SDL_GL_GetProcAddress("glCopyImageSubData");
        checked = 1;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
    glDisable(GL_SCISSOR_TEST);
    if (copy && src && dst && src != dst) {
        copy(src, GL_TEXTURE_2D, 0, 0, 0, 0, dst, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
    } else
        glBlitFramebuffer(0,0,w,h,0,0,w,h,GL_COLOR_BUFFER_BIT,GL_NEAREST);
}

static void ensure_target(GLuint* tex, GLuint* fbo, int* cw, int* ch, int w, int h);

/* textures deleted while a frame executes stay alive until the next one: its replays still
   bind them (a definition used early in a frame can be forgotten later in it) */
static GLuint* doomed; static size_t ndoomed, cdoomed;
void gs_tex_delete(unsigned int gl_tex)
{
    if (ndoomed == cdoomed) { GROW_TO(doomed, ndoomed + 1, cdoomed); }
    doomed[ndoomed++] = gl_tex;
}
static TexMemo* memo_slot(uint64_t tex0, uint64_t texa, uint32_t epoch, int create)
{
    uint64_t h = (tex0 ^ (texa * 0x94D049BB133111EBull) ^ ((uint64_t)epoch * 0x9E3779B97F4A7C15ull)) * 0xBF58476D1CE4E5B9ull;
    for (int k = 0; k < 32; k++) {
        TexMemo* m = &memo[((uint32_t)(h >> 40) + (uint32_t)k) & (MEMO_SIZE - 1)];
        if (m->gen != memo_gen) {
            if (!create) return NULL;
            m->gen = memo_gen; m->tex0 = tex0; m->texa = texa; m->epoch = epoch; m->rt = -1; m->tex = 0;
            return m;
        }
        if (m->tex0 == tex0 && m->texa == texa && m->epoch == epoch) return m;
    }
    return NULL;
}
static int fb_antigo_on(void) { static int v = -1; if (v < 0) v = SDL_getenv("RDA_FEEDBACK_ANTIGO") != NULL; return v; }
/* the memo's render target is still in its slot (not evicted and reused for another one) */
static int memo_rt_ok(const TexMemo* m) { return rts[m->rt].used && rts[m->rt].fbp == m->fbp && rts[m->rt].fbw == m->fbw; }
/* RECVX_ZROW_CHECK=1 (test aid): before each whole-target clear, and after a replay puts back a
   reload, the rows that the target's (and before a clear its depth's) zrow say are 0 are read back;
   a row holding anything else is logged ("zrow: ... not 0"). =2: also the draw target reloaded
   from GS memory at the draw after each executed frame's whole-target clear (the pictures change),
   so replays put back reloads (clear, reload, clear) */
static int zrow_check(void)
{
    static int on = -1;
    if (on < 0) on = SDL_getenv("RECVX_ZROW_CHECK") ? SDL_atoi(SDL_getenv("RECVX_ZROW_CHECK")) : 0;
    return on;
}
static void zrow_verify(int depth)
{
    if (!zrow_check()) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, cur_rt->fbo);
    for (int d = 0; d <= depth; d++) {
        int z = d ? dz[dz_cur].zrow : cur_rt->zrow, y0 = (int)ceilf(z * g_scale), n = cur_rt->ph - y0, c = d ? 1 : 4;
        size_t cnt = (size_t)cur_rt->pw * (n > 0 ? n : 0) * c, i = 0;
        float* px;
        if (!cnt || !(px = malloc(cnt * sizeof(float)))) continue;
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, y0, cur_rt->pw, n, d ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, px);
        while (i < cnt && px[i] == 0.0f) i++;
        if (i < cnt)
            host_log("zrow: FBP %u %s row %d not 0 (zrow %d, %s frame %llu)\n", cur_rt->fbp, d ? "depth" : "colour",
                     y0 + (int)(i / c / (size_t)cur_rt->pw), z, gs_replaying ? "replay" : "executed", (unsigned long long)frame_no);
        free(px);
    }
}
/* executed frame: a render target was reloaded from GS memory for a draw in this epoch */
static void reload_record(const RenderTarget* rt, uint32_t epoch)
{
    Reload* r;
    if (nreloads == MAX_RELOADS) return;
    r = &reloads[nreloads++];
    ensure_target(&r->tex, &r->fbo, &r->tw, &r->th, rt->pw, rt->ph);
    copy_target(rt->tex, r->tex, rt->fbo, r->fbo, rt->pw, rt->ph);
    r->epoch = epoch; r->fbp = rt->fbp; r->pw = rt->pw; r->ph = rt->ph; r->applied = 0; r->zrow = rt->zrow;
}
/* replay: put back what the executed frame reloaded up to this point */
static void reload_replay(RenderTarget* rt, uint32_t epoch)
{
    for (int i = 0; i < nreloads; i++) {
        Reload* r = &reloads[i];
        if (r->applied || r->fbp != rt->fbp || r->epoch > epoch || r->pw != rt->pw || r->ph != rt->ph) continue;
        copy_target(r->tex, rt->tex, r->fbo, rt->fbo, rt->pw, rt->ph);
        if (r->zrow > rt->zrow) rt->zrow = r->zrow;   /* (the image's rows above it are not known to be 0) */
        r->applied = 1;
        zrow_verify(0);   /* (rt is cur_rt: gs_flush) */
    }
}
/* the display target as the frame found it: PS2_swap blends the new image over it, so a
   replay starts from it, not from the executed frame's result (that would add a pre-echo of
   the executed frame). RECVX_REPLAY_RTSTART=0: the old behaviour. */
/* Two images: the executed frame's final image (presented) and the start image. The display
   target as the next frame finds it is the previous frame's final image (nothing draws into
   it in between: replays draw into their own targets), so that image becomes the start image
   and the next final image goes into the other one. A copy only when that does not hold (a
   partial frame drew into it, the scale, the margins or the display buffer changed). */
static struct { GLuint tex, fbo; int pw, ph, dith; } img[2];   /* dith: Dithering at present (scene_dith) */
static GLuint direct_final_fbo;
static int fin, sti, fin_fresh;    /* final and start image; fin_fresh: img[fin] is the display target */
static uint32_t fin_fbp, fin_fbw;
static int start_valid;
static uint32_t start_fbp, start_fbw;
static int rtstart_enabled(void)
{
    static int v = -1;
    if (v < 0) v = !SDL_getenv("RECVX_REPLAY_RTSTART") || SDL_atoi(SDL_getenv("RECVX_REPLAY_RTSTART")) != 0;
    return v;
}
/* ---------------- replay targets ----------------
   A replay draws into a second set of targets, swapped in for its duration (shadow[]), so the
   executed frame's targets are never drawn over and need no copy back. What a replay finds in
   a target must still be what the frame found there: the display target's start image (above),
   for every other target the executed frame's result (what replays drawing over the targets
   and undoing it saw), but only where the frame reads it before overwriting it. The executed
   frame notes per target whether its first access was an opaque write over a whole area (the
   clear after the swap, Ps2ShadowStart's) and which area (first[]); only the rest is copied (a
   few rows and columns), otherwise the whole target. Saves the copy back of every target per
   replay and the copy of every target per executed frame. */
typedef struct { GLuint tex, fbo; int pw, ph; } Shadow;
static Shadow shadow[MAX_RT];
static RenderTarget rts_snap[MAX_RT];
static int disp_end = -1;   /* the target presented after the executed frame */

static void blit_area(GLuint src_fbo, GLuint dst_fbo, int x0, int y0, int x1, int y1)
{
    if (x1 <= x0 || y1 <= y0) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

/* executed frame: the first draw into rt; COVER if it overwrites an area whatever was there:
   a sprite first in the batch, no alpha test, no FBMSK, the depth test passes, all channels
   written, and no blending or one whose result is the source (A = B, D = Cs; or the frame copy
   of PS2_swap with frame blend off, (Cs - Cd) * 128/128 + Cd: GL's Cs * 1 + Cd * 0); the area
   shrunk by a pixel against rounding */
static void rt_first_draw(const RenderTarget* rt, const DrawState* st, uint32_t fbw, uint32_t fpsm)
{
    int i = (int)(rt - rts), zte = (st->ctx.test >> 16) & 1, ztst = (st->ctx.test >> 17) & 3;
    uint64_t sc = st->ctx.scissor;
    int x0 = sc & 0x7FF, x1 = (sc >> 16) & 0x7FF, y0 = (sc >> 32) & 0x7FF, y1 = (sc >> 48) & 0x7FF;
    float sx0 = vbuf[0].x, sx1 = vbuf[0].x, sy0 = vbuf[0].y, sy1 = vbuf[0].y, ax, ay, bx, by;
    uint64_t al = st->ctx.alpha;
    int a = al & 3, b = (al >> 2) & 3, c = (al >> 4) & 3, d = (al >> 6) & 3;
    int opaque = !((st->prim >> 6) & 1) || (a == b && d == 0) || (a == 0 && b == 1 && c == 2 && d == 1 && ((al >> 32) & 0xFF) == 128);
    first[i].how = FIRST_READ;
    if (!batch_sprite_first || !opaque || vcount < 6 || (zte && ztst != 1) || fpsm == PSMCT24) return;
    for (int k = 1; k < 6; k++) {
        sx0 = fminf(sx0, vbuf[k].x); sx1 = fmaxf(sx1, vbuf[k].x);
        sy0 = fminf(sy0, vbuf[k].y); sy1 = fmaxf(sy1, vbuf[k].y);
    }
    if (g_margin_x && x0 == 0 && x1 >= (int)fbw * 64 - 1) { x0 = -g_margin_x; x1 += g_margin_x; }   /* as gs_flush */
    ax = fmaxf((sx0 + g_margin_x) * g_scale, (float)(int)((x0 + g_margin_x) * g_scale));
    bx = fminf((sx1 + g_margin_x) * g_scale, (float)((int)((x0 + g_margin_x) * g_scale) + (int)((x1 - x0 + 1) * g_scale)));
    ay = fmaxf(sy0 * g_scale, (float)(int)(y0 * g_scale));
    by = fminf(sy1 * g_scale, (float)((int)(y0 * g_scale) + (int)((y1 - y0 + 1) * g_scale)));
    first[i].x0 = (int)ceilf(ax) + 1; first[i].x1 = (int)floorf(bx) - 1;
    first[i].y0 = (int)ceilf(ay) + 1; first[i].y1 = (int)floorf(by) - 1;
    if (first[i].x0 < 0) first[i].x0 = 0;
    if (first[i].y0 < 0) first[i].y0 = 0;
    if (first[i].x1 > rt->pw) first[i].x1 = rt->pw;
    if (first[i].y1 > rt->ph) first[i].y1 = rt->ph;
    if (first[i].x1 > first[i].x0 && first[i].y1 > first[i].y0) first[i].how = FIRST_COVER;
}
/* a replay target for rts[i], cleared (a blend that ignores the destination still multiplies
   it by 0: no NaN from uninitialized memory) */
static void shadow_ensure(int i)
{
    Shadow* sh = &shadow[i];
    ensure_target(&sh->tex, &sh->fbo, &sh->pw, &sh->ph, rts[i].pw, rts[i].ph);
    glBindFramebuffer(GL_FRAMEBUFFER, sh->fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
}
/* executed frame: rt is read (sampled, reloaded, captured) */
static void rt_touch(const RenderTarget* rt)
{
    if (!gs_replaying && rt && first[rt - rts].how == FIRST_NONE) first[rt - rts].how = FIRST_READ;
}

/* An in-between image captures its own target where the executed frame did (the full-screen
   distortion of the under-water views, effect 110, draws the whole picture back from it), and
   its draws bind that capture in place of the executed frame's: bound to the executed frame's
   capture, every in-between image showed the executed frame (30 FPS motion). Kept textures,
   valid for the current replay only (gs_replay_begin). */
static struct { GLuint exec, tex, fbo; int pw, ph, live; } rcap[2];   /* ponytail: 2 captures per frame; more fall back to the executed frame's */
static GLuint replay_capture_for(GLuint t)
{
    for (int k = 0; k < 2; k++) if (rcap[k].live && rcap[k].exec == t) return rcap[k].tex;
    return t;
}

void gs_replay_begin(void)
{
    rcap[0].live = rcap[1].live = 0;
    RenderTarget* disp = start_valid ? rt_find(start_fbp, start_fbw) : NULL;
    if (disp && (disp->pw != img[sti].pw || disp->ph != img[sti].ph)) disp = NULL;
    for (int i = 0; i < nreloads; i++) reloads[i].applied = 0;
    gp_mark(GP_REPLAY_START);
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* rt = &rts[i];
        Shadow* sh = &shadow[i];
        GLuint tex, fbo, src;
        int how = first[i].how;
        if (!rt->used) continue;
        if (sh->pw != rt->pw || sh->ph != rt->ph || !sh->tex) shadow_ensure(i);
        tex = rt->tex; fbo = rt->fbo;   /* swap: the executed frame's target waits in shadow[] */
        rt->tex = sh->tex; rt->fbo = sh->fbo;
        sh->tex = tex; sh->fbo = fbo;
        src = rt == disp ? img[sti].fbo : fbo;
        if (rt == disp) rt->zrow = rt->vh;   /* (the start image's zero rows are not known; restored after the replay) */
        if (how == FIRST_NONE && (rt == disp || i == disp_end)) how = FIRST_READ;   /* presented */
        if (how == FIRST_READ) copy_target(rt == disp ? img[sti].tex : tex, rt->tex, src, rt->fbo, rt->pw, rt->ph);
        else if (how == FIRST_COVER) {
            int x0 = first[i].x0, y0 = first[i].y0, x1 = first[i].x1, y1 = first[i].y1;
            blit_area(src, rt->fbo, 0, 0, rt->pw, y0);
            blit_area(src, rt->fbo, 0, y1, rt->pw, rt->ph);
            blit_area(src, rt->fbo, 0, y0, x0, y1);
            blit_area(src, rt->fbo, x1, y0, rt->pw, y1);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gt_mark(GT_RB);
}

/* the draw's program (variant v) and the uniforms set before its texture */
static void prog_use(int v, const DrawState* st, int premul, int tme)
{
    uint32_t zpsm = (st->ctx.zbuf >> 24) & 0xF;
    if (!progs[v]) for (int k = 0; k < V_SMOOTH; k++) if (!progs[(v & ~(V_SMOOTH - 1)) | k]) prog_build((v & ~(V_SMOOTH - 1)) | k);   /* (its family at once: one pause) */
    pcur = &pu[v];
    glUseProgram(progs[v]);
    extern float live_yaw, live_pitch,live_lens[8];
    if(live_yaw!=0.f || live_pitch!=0.f) {
        uni4f(pcur->live_lens,live_lens[0],live_lens[1],live_lens[2],live_lens[3]);
        uni4f(pcur->live_pivot,live_lens[4],live_lens[5],live_lens[6],live_lens[7]);
    }
    uni2f(pcur->live_view, batch_tri ? live_yaw : 0.f, batch_tri ? live_pitch : 0.f);
    uni2f(pcur->rt_size, (float)cur_rt->vw, (float)cur_rt->vh);
    uni1f(pcur->rt_margin, (float)g_margin_x);
    {   /* RDA_SEM_MEIO_PIXEL=1: sem o deslocamento de meio pixel (comparação) */
        static int sem = -1; if (sem < 0) sem = SDL_getenv("RDA_SEM_MEIO_PIXEL") != NULL;
        float sc = g_scale > 0 ? g_scale : 1.0f;
        uni1f(pcur->meio, sem ? 0.0f : 0.5f / sc);
        /* port do Dead Aim: o deslocamento da textura é para as cópias de tela (sprites lidos 1:1). Num modelo 3D
           com textura espelhada (as duas metades do personagem usam a mesma textura, uma invertida), o
           deslocamento vai para lados opostos em cada metade e as duas leem além da borda bem na linha do meio:
           o traço escuro na testa e no queixo em resolução maior que a nativa. */
        uni1f(pcur->meio_tex, (sem || batch_tri) ? 0.0f : 0.5f - 0.5f * sc);
        uni1f(pcur->field_last, !batch_tri && batch_field_end > 0.0f ? batch_field_end - 0.5f / sc : 0.0f);
    }
    uni1f(pcur->zscale, 1.0f / (zpsm == 0 ? 4294967296.0f : zpsm == 1 ? 16777216.0f : 65536.0f));
    uni1i(pcur->premul, premul);
    uni1i(pcur->tme, tme);
}

/* A batch that is one opaque black sprite over the whole scissor area (the clear of the draw
   buffer after the swap, Ps2ShadowStart's of the shadow target), depth unwritten or written 0:
   glClear in the scissor, with the colour mask the draw would have. The same values (0 is exact
   in every format; depth 0 is what the sprite's z 0 gives), but the GPU clears the target's
   compression metadata instead of writing every pixel. RECVX_FAST_CLEAR=0: drawn. */
static int fast_clear(const DrawState* st, int tme)
{
    static int on = -1;
    int zte = (st->ctx.test >> 16) & 1, ztst = (st->ctx.test >> 17) & 3, zmsk = (st->ctx.zbuf >> 32) & 1;
    uint64_t sc = st->ctx.scissor;
    int sx0 = sc & 0x7FF, sx1 = (sc >> 16) & 0x7FF, sy0 = (sc >> 32) & 0x7FF, sy1 = (sc >> 48) & 0x7FF;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    uint32_t fpsm = (st->ctx.frame >> 24) & 0x3F;
    int full = 0, keep0 = 0, keep1 = 0;
    static struct { GLuint tex, fbo, depth; int pw, ph; } keep;
    if (on < 0) on = !SDL_getenv("RECVX_FAST_CLEAR") || SDL_atoi(SDL_getenv("RECVX_FAST_CLEAR")) != 0;
    if (!on || ab_off(1) || !batch_full_cover || vcount != 6 || nsruns || tme || ((st->prim >> 5) & 1) || (zte && ztst != 1)) return 0;
    for (int k = 0; k < 6; k++) {
        const GlVertex* v = &vbuf[k];
        if (v->r != 0.0f || v->g != 0.0f || v->b != 0.0f || v->a != 0.0f || v->w != 1.0f || (!zmsk && v->z != 0.0f)) return 0;
        x0 = fminf(x0, v->x); x1 = fmaxf(x1, v->x); y0 = fminf(y0, v->y); y1 = fmaxf(y1, v->y);
    }
    if (g_margin_x && sx0 == 0 && sx1 >= (int)((st->ctx.frame >> 16) & 0x3F) * 64 - 1) { sx0 = -g_margin_x; sx1 += g_margin_x; }   /* as gs_flush */
    {   /* the sprite's pixels (as the vertex shader places them) cover gs_flush's scissor box within the target */
        float px0 = (x0 + g_margin_x) * g_scale, px1 = (x1 + g_margin_x) * g_scale, py0 = y0 * g_scale, py1 = y1 * g_scale;
        int bx0 = (int)((sx0 + g_margin_x) * g_scale), by0 = (int)(sy0 * g_scale);
        int bx1 = bx0 + (int)((sx1 - sx0 + 1) * g_scale), by1 = by0 + (int)((sy1 - sy0 + 1) * g_scale);
        if (bx0 < 0) bx0 = 0;
        if (by0 < 0) by0 = 0;
        if (bx1 > cur_rt->pw) bx1 = cur_rt->pw;
        if (by1 > cur_rt->ph) by1 = cur_rt->ph;
        if (px0 > (float)bx0 || py0 > (float)by0 || px1 < (float)bx1 || py1 < (float)by1) return 0;
        /* The whole target where the rest of it already holds what the clear writes (0 below the
           box, the box the full width from the top): a GPU clears a whole target by resetting its
           compression metadata (fast clear), a part of it by drawing (radeonsi: no faster than the
           sprite). RECVX_AB bit 8: always the box. */
        /* a few rows below the box that hold something (a fade sprite once drew row 480 of FBP 0) are
           copied aside and put back */
        keep0 = by1; keep1 = (int)ceilf(cur_rt->zrow * g_scale);
        if (!zmsk && (int)ceilf(dz[dz_cur].zrow * g_scale) > keep1) keep1 = (int)ceilf(dz[dz_cur].zrow * g_scale);
        if (keep1 > cur_rt->ph) keep1 = cur_rt->ph;
        full = bx0 == 0 && by0 == 0 && bx1 >= cur_rt->pw && keep1 - keep0 <= (int)(32 * g_scale) && !ab_off(8);
    }
    if (full) zrow_verify(!zmsk);
    if (full && keep1 > keep0) {
        int kw = keep.pw, kh = keep.ph;
        ensure_target(&keep.tex, &keep.fbo, &keep.pw, &keep.ph, cur_rt->pw, (int)(32 * g_scale) + 1);
        if (!keep.depth || kw != keep.pw || kh != keep.ph) {   /* (and a depth of the same size: the blit takes both) */
            if (!keep.depth) glGenTextures(1, &keep.depth);
            glBindTexture(GL_TEXTURE_2D, keep.depth);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, keep.pw, keep.ph, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, keep.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, keep.depth, 0);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, cur_rt->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, keep.fbo);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, keep0, cur_rt->pw, keep1, 0, 0, cur_rt->pw, keep1 - keep0, GL_COLOR_BUFFER_BIT | (zmsk ? 0 : GL_DEPTH_BUFFER_BIT), GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, cur_rt->fbo);
    }
    gp_mark(GP_CLEAR);
    glClearColor(0, 0, 0, 0);
    if (!zmsk) glClearDepth(0.0);
    if (full) glDisable(GL_SCISSOR_TEST);
    glClear(GL_COLOR_BUFFER_BIT | (zmsk ? 0 : GL_DEPTH_BUFFER_BIT));
    if (full) {
        if (keep1 > keep0) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, keep.fbo);
            glBlitFramebuffer(0, 0, cur_rt->pw, keep1 - keep0, 0, keep0, cur_rt->pw, keep1, GL_COLOR_BUFFER_BIT | (zmsk ? 0 : GL_DEPTH_BUFFER_BIT), GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, cur_rt->fbo);
        }
        glEnable(GL_SCISSOR_TEST);
        if (fpsm != PSMCT24 && keep1 <= keep0) cur_rt->zrow = 0;   /* (alpha masked: only the rows that were 0 are known) */
        if (!zmsk && keep1 <= keep0) dz[dz_cur].zrow = 0;
        if (zrow_check() == 2 && !gs_replaying) cur_rt->stale = 1;
    }
    gt_cnt[0]++;
    return 1;
}

/* Morpheus uses an opaque skin strip followed by an additive reflection,
   repeated roughly a thousand times per frame. Keep two triangle lists.
   A new opaque strip may pass earlier reflections only if their screen
   coverage is disjoint. Keep the original order inside each list. */
enum { STRIP_VERTICES = 1024, STRIP_BOXES = 32 };
typedef struct { float x0, y0, x1, y1; } StripBounds;
typedef struct {
    DrawState state;
    uint8_t palette[GS_CLUT_STATE_SIZE]; /* gs_clut_state_save: 512 halfwords and CBP0/1 */
    GlVertex vertices[STRIP_VERTICES];
    int count;
} StripList;
static StripList strips[2];
static StripBounds reflections[STRIP_BOXES];
static int reflection_start[STRIP_BOXES];
static int nreflections;
static void draw_pending(void);

/* GS strips use a common 1/16-pixel grid and w=1. Adjacent triangles
   often share a whole edge. The rasterizer assigns that edge to just
   one side. Never move a reflection across an overlapping triangle. */
static int strip_separated(const GlVertex* a, const GlVertex* b)
{
    for (int i = 0; i < 3; ++i) {
        const GlVertex *p = a+i, *q = a+(i+1)%3, *r = a+(i+2)%3;
        float dx = q->x-p->x, dy = q->y-p->y;
        const float side = dx*(r->y-p->y) - dy*(r->x-p->x);
        if (side == 0) continue;
        if (side < 0) { dx = -dx; dy = -dy; }
        int j = 0;
        for (; j < 3; ++j) {
            const float x = b[j].x, y = b[j].y;
            if ((x == p->x && y == p->y) || (x == q->x && y == q->y)) continue;
            if (dx*(y-p->y) - dy*(x-p->x) >= 0) break;
        }
        if (j == 3) return 1;
    }
    return 0;
}

static StripBounds triangle_bounds(const GlVertex* v)
{
    StripBounds b = {v->x, v->y, v->x, v->y};
    for (int k = 1; k < 3; ++k) {
        if (v[k].x < b.x0) b.x0 = v[k].x;
        if (v[k].x > b.x1) b.x1 = v[k].x;
        if (v[k].y < b.y0) b.y0 = v[k].y;
        if (v[k].y > b.y1) b.y1 = v[k].y;
    }
    return b;
}

static int strip_overlap(int i)
{
    const int end = i+1 < nreflections ? reflection_start[i+1] : strips[1].count;
    /* Long strips can have intersecting bounds but few nearby faces.
       Budget expensive tests separately and fail closed on either limit. */
    const int pairs = (end-reflection_start[i])/3 * (vcount/3);
    if (pairs > 2048) return 1;
    int remaining = 200;
    StripBounds boxes[STRIP_VERTICES/3];
    if (pairs > 200)
        for (int j = reflection_start[i]; j < end; j += 3)
            boxes[j/3] = triangle_bounds(strips[1].vertices+j);
    for (int k = 0; k < vcount; k += 3) {
        const GlVertex* a = vbuf+k;
        StripBounds box;
        if (pairs > 200) box = triangle_bounds(a);
        for (int j = reflection_start[i]; j < end; j += 3) {
            if (pairs > 200) {
                const StripBounds r = boxes[j/3];
                if (box.x1 < r.x0 || box.x0 > r.x1 || box.y1 < r.y0 || box.y0 > r.y1) continue;
                if (!remaining--) return 1;
            }
            const GlVertex* b = strips[1].vertices+j;
            if (!strip_separated(a,b) && !strip_separated(b,a)) return 1;
        }
    }
    return 0;
}

/* The following batch may already be in vertex_store. Borrow the draw
   state only while issuing the queued lists, including their original CLUT. */
static void submit_strips(void)
{
    if (!strips[0].count) return;
    const DrawState saved = batch_state;
    const int count = vcount, tri = batch_tri, full = batch_full_cover, sprite = batch_sprite_first;
    const int runs = nsruns, groups = npgrp;
    const GLenum mode = batch_mode;
    uint8_t palette[GS_CLUT_STATE_SIZE];
    gs_clut_state_save(palette);
    batch_mode = GL_TRIANGLES;
    batch_tri = 1;
    batch_full_cover = batch_sprite_first = nsruns = npgrp = 0;
    for (int i = 0; i < 2; i++) {
        StripList* list = &strips[i];
        if (!list->count) continue;
        batch_state = list->state;
        gs_clut_state_restore(list->palette);
        vbuf = list->vertices;
        vcount = list->count;
        list->count = 0;
        draw_pending();
    }
    gs_clut_state_restore(palette);
    vbuf = vertex_store;
    vcount = count; batch_state = saved; batch_mode = mode;
    batch_tri = tri; batch_full_cover = full; batch_sprite_first = sprite;
    nsruns = runs; npgrp = groups; nreflections = 0;
}

void gs_flush(void)
{
    if (gs_flush_blocked) return;
    submit_strips();
    draw_pending();
}

void gs_strip_boundary(void)
{
    if (!vcount || gs_flush_blocked) return;
    const DrawState* s = &batch_state;
    const GsContext* c = &s->ctx;
    const int shine = s->prim == 0x278;
    const unsigned psm = (c->tex0 >> 20) & 63;
    /* Only the two model passes, with paletted textures in the high
       texture pages. Leave replays, sprites and render-target reads alone. */
    if ((s->prim != 0x338 && !shine) || c->alpha != (shine ? 0x58 : 0x44) ||
        c->test != 0x50000 || (c->frame >> 32) || (c->frame & 0x1ff) > 80 ||
        ((c->frame >> 16) & 63) != 10 || (c->tex0 & 0x3fff) < 0x3800 ||
        (psm != PSMT4 && psm != PSMT8) || !batch_tri || batch_mode != GL_TRIANGLES ||
        gs_replaying || gs_tex_epoch || nsruns || npgrp || vcount > STRIP_VERTICES ||
        vcount % 3 || ab_off(32)) { gs_flush(); return; }

    StripBounds b = {1e9f, 1e9f, -1e9f, -1e9f};
    for (int k = 0; k < vcount; k++) {
        const GlVertex* v = &vbuf[k];
        if (v->w != 1.0f) { gs_flush(); return; }
        if (v->x < b.x0) b.x0 = v->x;
        if (v->x > b.x1) b.x1 = v->x;
        if (v->y < b.y0) b.y0 = v->y;
        if (v->y > b.y1) b.y1 = v->y;
    }
    if (!shine) for (int i = 0; i < nreflections; i++) {
        const StripBounds r = reflections[i];
        if (b.x0 <= r.x1 && b.x1 >= r.x0 && b.y0 <= r.y1 && b.y1 >= r.y0 &&
            (ab_off(64) || strip_overlap(i))) {
            submit_strips();
            break;
        }
    }
    StripList* list = &strips[shine];
    uint8_t palette[GS_CLUT_STATE_SIZE];
    gs_clut_state_save(palette);
    if (nreflections == STRIP_BOXES || list->count + vcount > STRIP_VERTICES ||
        (list->count && (memcmp(s, &list->state, sizeof(*s)) ||
                         memcmp(palette, list->palette, sizeof(palette))))) submit_strips();
    if (shine && (!strips[0].count || c->frame != strips[0].state.ctx.frame ||
                  c->zbuf != strips[0].state.ctx.zbuf)) { gs_flush(); return; }
    if (!list->count) {
        list->state = *s;
        memcpy(list->palette, palette, sizeof(palette));
    }
    if (shine) {
        reflection_start[nreflections] = list->count;
        reflections[nreflections++] = b;
    }
    memcpy(list->vertices + list->count, vbuf, vcount * sizeof(*vbuf));
    list->count += vcount;
    vcount = 0;
}

static void draw_pending(void)
{
    const DrawState* st = &batch_state;
    TexMemo *replay_memo = NULL, *record_memo = NULL;
    uint32_t fbp, fbw, fpsm, fbmsk;
    int premul = 0, tme, afail, from_rt = 0, pv, draw_y1;
    GLboolean dmask, cmask[4];
    if (gs_flush_blocked) return;
    uint64_t test;
    if (!batch_valid || vcount == 0) { vcount = 0; nsruns = 0; npgrp = 0; return; }
    stat_flushes++;

    fbp = st->ctx.frame & 0x1FF; fbw = (st->ctx.frame >> 16) & 0x3F; fpsm = (st->ctx.frame >> 24) & 0x3F;
    fbmsk = (uint32_t)(st->ctx.frame >> 32);
    cur_rt = rt_get(fbp, fbw, fpsm);

    if (gs_replaying) {   /* never from GS memory: what the executed frame loaded here */
        cur_rt->pending_reload = 0;
        reload_replay(cur_rt, st->epoch);
    } else if (cur_rt->pending_reload) {
        cur_rt->pending_reload = 0;
        {   static int sl = -1; static long sl_v = -2; if (sl < 0) sl = SDL_getenv("RDA_SONDA_LOTE") != NULL;
            if (sl_v == -2) { const char* e = SDL_getenv("RDA_SONDA_LOTE_V"); sl_v = e ? atol(e) : -1; }   /* only one VSync */
            extern unsigned long g_vsync_count;
            if (sl && (sl_v < 0 || (long)g_vsync_count == sl_v)) { extern int g_rp_quadro; fprintf(stderr, "[recarga] q%d alvo %u cobre_tudo %d linhas %d..%d\n", g_rp_quadro, cur_rt->fbp, batch_full_cover, cur_rt->ld0, cur_rt->ld1); } }
        int pula = 0;
        /* a cor que o lote escreve não depende do que já estava no alvo: sem mistura, ou com uma fórmula do GS,
           (A-B)*C+D, que não usa a cor nem o alfa do destino (seletor 1). Os efeitos de brilho copiam com
           Cs*As (ALPHA=0x88): a recarga inteira era jogada fora logo em seguida. Textura só em lote de sprites
           (cópias de tela, que cobrem a área toda). */
        uint64_t al = st->ctx.alpha;
        int sem_destino = !((st->prim >> 6) & 1) || (((al & 3) != 1) && (((al >> 2) & 3) != 1) && (((al >> 4) & 3) != 1) && (((al >> 6) & 3) != 1));
        const unsigned ztest = (st->ctx.test >> 16) & 7;
        if (!batch_tri && sem_destino && !(st->ctx.test & 0x4001) && (!(ztest & 1) || ztest == 3) &&
            !(st->ctx.frame >> 32) && vcount >= 6 && vcount % 6 == 0) {
            // A bounding box alone cannot establish coverage. Join only adjacent sprite strips
            // of equal height. Then intersect with the enabled scissor before dropping any reload.
            float x0 = fminf(vbuf[0].x, vbuf[2].x), x1 = fmaxf(vbuf[1].x, vbuf[5].x);
            const float y0 = vbuf[0].y, y1 = vbuf[2].y;
            int continuous = 1;
            for (int k = 6; k < vcount; k += 6) {
                const float lo = vbuf[k].x, hi = vbuf[k+1].x;
                if (vbuf[k].y != y0 || vbuf[k+2].y != y1 || lo > x1 || hi < x0) {
                    continuous = 0;
                    break;
                }
                x0 = fminf(x0, lo);
                x1 = fmaxf(x1, hi);
            }
            uint64_t sc = st->ctx.scissor;
            int sx0 = (int)(sc & 0x7FF), sx1 = (int)((sc >> 16) & 0x7FF) + 1, sy0 = (int)((sc >> 32) & 0x7FF), sy1 = (int)((sc >> 48) & 0x7FF) + 1;
            const float left = fmaxf(x0, (float)sx0), right = fminf(x1, (float)sx1);
            const int top = (int)ceilf(fmaxf(y0, (float)sy0)), bottom = (int)floorf(fminf(y1, (float)sy1));
            if (continuous && left <= 0 && right >= (float)(cur_rt->fbw * 64) && bottom > top) {
                if (cur_rt->ld1 > cur_rt->ld0) {
                    if (top <= cur_rt->ld0 && bottom > cur_rt->ld0) cur_rt->ld0 = bottom;
                    if (bottom >= cur_rt->ld1 && top < cur_rt->ld1) cur_rt->ld1 = top;
                    pula = cur_rt->ld1 <= cur_rt->ld0;
                } else {
                    pula = top <= 0 && bottom >= cur_rt->vh;
                }
            }
        }
        {   static int sl0 = -1; if (sl0 < 0) sl0 = SDL_getenv("RDA_SONDA_LOTE") != NULL; extern volatile int g_inventario_aberto; static int so_inv = -1; if (so_inv < 0) so_inv = SDL_getenv("RDA_SONDA_INV") != NULL; const int sl = sl0 && (!so_inv || g_inventario_aberto);
            if (sl) { extern int g_rp_quadro; fprintf(stderr, "[recarga-final] q%d alvo %u %s linhas %d..%d\n", g_rp_quadro, cur_rt->fbp, pula ? "pulada" : "feita", cur_rt->ld0, cur_rt->ld1); } }
        if (!pula) {
            rt_load_from_mem(cur_rt);
            stat_reloads++;
            /* The extra full-size GPU copy is consumed only by reload_replay.
               Native frames already have the right pixels in cur_rt. */
            if (g_config.interpolate) reload_record(cur_rt, st->epoch);
            rt_touch(cur_rt);
        }
        else cur_rt->ld0 = cur_rt->ld1 = 0;
    }
    if (g_config.interpolate && !gs_replaying && first[cur_rt - rts].how == FIRST_NONE) rt_first_draw(cur_rt, st, fbw, fpsm);
    cur_rt->seq = ++g_lote_seq;   /* port do Dead Aim: o mais novo vale quando alvos se sobrepõem */
    glBindFramebuffer(GL_FRAMEBUFFER, cur_rt->fbo);
    depth_for(st->ctx.zbuf & 0x1FF, cur_rt->fbo, cur_rt->pw, cur_rt->ph);
    if(batch_tri && (st->prim&0x110)==0x10) {
        unsigned i=cur_rt->fbp&511;
        world_depth[i].tex=dz[dz_cur].tex;
        world_depth[i].slot=dz_cur;
        world_depth[i].zbp=dz[dz_cur].zbp;
    }
    glViewport(0, 0, cur_rt->pw, cur_rt->ph);
    {   static int sl0 = -1; if (sl0 < 0) sl0 = SDL_getenv("RDA_SONDA_LOTE") != NULL; extern volatile int g_inventario_aberto; static int so_inv = -1; if (so_inv < 0) so_inv = SDL_getenv("RDA_SONDA_INV") != NULL; const int sl = sl0 && (!so_inv || g_inventario_aberto);
        if (sl) { extern int g_rp_quadro; float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            for (int k = 0; k < vcount; k++) { x0 = fminf(x0, vbuf[k].x); x1 = fmaxf(x1, vbuf[k].x); y0 = fminf(y0, vbuf[k].y); y1 = fmaxf(y1, vbuf[k].y); }
            uint64_t sc = st->ctx.scissor;
            fprintf(stderr, "[desenho] q%d alvo %u fbw %u prim %llx tme %d n %d xy %.0f..%.0f %.0f..%.0f tesoura %llu..%llu %llu..%llu fbmsk %08llx test %llx alpha %llx\n", g_rp_quadro, cur_rt->fbp, fbw,
                (unsigned long long)st->prim, (int)((st->prim >> 4) & 1), vcount, x0, x1, y0, y1, (unsigned long long)(sc & 0x7FF), (unsigned long long)((sc >> 16) & 0x7FF), (unsigned long long)((sc >> 32) & 0x7FF), (unsigned long long)((sc >> 48) & 0x7FF),
                (unsigned long long)(st->ctx.frame >> 32), (unsigned long long)st->ctx.test, (unsigned long long)st->ctx.alpha); }
    }
    {
        uint64_t sc = st->ctx.scissor;
        int x0 = sc & 0x7FF, x1 = (sc >> 16) & 0x7FF, y0 = (sc >> 32) & 0x7FF, y1 = (sc >> 48) & 0x7FF;
        if (!cur_rt->has_box || x0 < cur_rt->bx0 || y0 < cur_rt->by0 || x1 > cur_rt->bx1 || y1 > cur_rt->by1) {
            /* the drawn area: the scissor, cut to the vertices of a 2D batch. A copy into a small
               target under a full-screen scissor (PS2_Render_Tex_Sub: 320x240 into FBP 476) must
               not claim the pages below it, where a CLUT upload would mark it stale. Native 3D
               (homogeneous positions) and static runs keep the scissor. */
            int b0 = x0, b1 = x1, c0 = y0, c1 = y1;
            if (!nsruns) {
                float mx0 = 1e9f, mx1 = -1e9f, my0 = 1e9f, my1 = -1e9f;
                int k;
                for (k = 0; k < vcount && vbuf[k].w == 1.0f; k++) {
                    mx0 = fminf(mx0, vbuf[k].x); mx1 = fmaxf(mx1, vbuf[k].x);
                    my0 = fminf(my0, vbuf[k].y); my1 = fmaxf(my1, vbuf[k].y);
                }
                if (k == vcount) {
                    if (mx0 > b0) b0 = (int)floorf(mx0);
                    if (mx1 < b1) b1 = (int)ceilf(mx1);
                    if (my0 > c0) c0 = (int)floorf(my0);
                    if (my1 < c1) c1 = (int)ceilf(my1);
                }
            }
            if (!cur_rt->has_box) { cur_rt->has_box = 1; cur_rt->bx0 = b0; cur_rt->by0 = c0; cur_rt->bx1 = b1; cur_rt->by1 = c1; }
            else {
                if (b0 < cur_rt->bx0) cur_rt->bx0 = b0;
                if (c0 < cur_rt->by0) cur_rt->by0 = c0;
                if (b1 > cur_rt->bx1) cur_rt->bx1 = b1;
                if (c1 > cur_rt->by1) cur_rt->by1 = c1;
            }
        }
        if (g_margin_x && x0 == 0 && x1 >= (int)fbw * 64 - 1) { x0 = -g_margin_x; x1 += g_margin_x; }   /* full width -> widened view */
        glEnable(GL_SCISSOR_TEST);
        draw_y1 = y1 + 1 < cur_rt->vh ? y1 + 1 : cur_rt->vh;
        glScissor((GLint)((x0 + g_margin_x) * g_scale), (GLint)(y0 * g_scale),
                  (GLsizei)((x1 - x0 + 1) * g_scale), (GLsizei)((y1 - y0 + 1) * g_scale));
        sc_box[0] = (int)((x0 + g_margin_x) * g_scale); sc_box[1] = (int)(y0 * g_scale);   /* (port: a cópia do alvo que lê a si mesmo) */
        sc_box[2] = (int)((x1 - x0 + 1) * g_scale); sc_box[3] = (int)((y1 - y0 + 1) * g_scale);
    }
    {   /* the branches the draw takes; the alpha test where it can discard: not off, not ALWAYS */
        static int notex = -1;   /* RECVX_DBG_NOTEX, below */
        int t, cl = (int)(st->ctx.clamp & 15);
        if (notex < 0) notex = SDL_getenv("RECVX_DBG_NOTEX") != NULL;
        t = (st->prim >> 4) & 1 && !notex;
        pv = ((st->ctx.test & 1) && ((st->ctx.test >> 1) & 7) != 1 ? V_ATEST : 0) | (t ? V_TEX : 0) |
             (t && ((cl & 3) >= 2 || (cl >> 2) >= 2) ? V_REGION : 0) | ((st->prim >> 5) & 1 ? V_FOG : 0);
    }
    clip_distances(1);

    /* depth */
    test = st->ctx.test;
    {
        int zte = (test >> 16) & 1, ztst = (test >> 17) & 3, zmsk = (st->ctx.zbuf >> 32) & 1;
        static const GLenum zf[4] = { GL_NEVER, GL_ALWAYS, GL_GEQUAL, GL_GREATER };
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(zte ? zf[ztst] : GL_ALWAYS);
        dmask = zmsk ? GL_FALSE : GL_TRUE;
        glDepthMask(dmask);
    }
    /* color mask from FBMSK (whole channels only) */
    cmask[0] = (fbmsk & 0xFF) != 0xFF; cmask[1] = (fbmsk & 0xFF00) != 0xFF00; cmask[2] = (fbmsk & 0xFF0000) != 0xFF0000;
    cmask[3] = ((fbmsk >> 24) != 0xFF) && fpsm != PSMCT24;
    glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);

    apply_blend(st, &premul);

    /* texture */
    tme = (st->prim >> 4) & 1;
    {
        static int notex = -1;   /* read once: an environment lookup per draw */
        if (notex < 0) notex = SDL_getenv("RECVX_DBG_NOTEX") != NULL;
        if (notex) { tme = 0; glDisable(GL_BLEND); }
    }
    prog_use(pv | (scene_smooth ? V_SMOOTH : 0), st, premul, tme);
    if (tme) {
        uint64_t tex0 = st->ctx.tex0;
        uint32_t tbp = tex0 & 0x3FFF, tpsm = (tex0 >> 20) & 0x3F;
        uint32_t tw = 1u << ((tex0 >> 26) & 0xF), th = 1u << ((tex0 >> 30) & 0xF);
        float ox = 0, oy = 0;
        RenderTarget* srt;
        int is16 = 0;
        {   /* replay resources: the executed frame resolves, its replays reuse */
            TexMemo* m = (g_config.interpolate || gs_replaying)
                ? memo_slot(tex0, st->texa, st->epoch, !gs_replaying) : NULL;
            if (gs_replaying && (!m || (m->rt >= 0 ? !memo_rt_ok(m) : !m->tex))) { vcount = 0; nsruns = 0; npgrp = 0; return; }
                /* the executed frame did not draw this (or what it sampled is gone): neither does its
                   replay (it would resolve against the state the frame left; replays load no CLUT) */
            if (gs_replaying && m) {
                srt = m->rt >= 0 ? &rts[m->rt] : NULL;
                ox = m->ox; oy = m->oy; is16 = m->is16;
                replay_memo = m;
            } else {
                srt = tbp == mv_tbp ? NULL : rt_for_texture_tbw(tbp, (uint32_t)((tex0 >> 14) & 63), tpsm, &ox, &oy, &is16);
                if (m && !gs_replaying) { m->rt = srt && (srt != cur_rt || !fb_antigo_on()) ? (int)(srt - rts) : -1; m->fbp = srt ? srt->fbp : 0; m->fbw = srt ? srt->fbw : 0; m->ox = ox; m->oy = oy; m->is16 = is16; record_memo = m; }
            }
        }
        {   static int sl0 = -1; if (sl0 < 0) sl0 = SDL_getenv("RDA_SONDA_LOTE") != NULL; extern volatile int g_inventario_aberto; static int so_inv = -1; if (so_inv < 0) so_inv = SDL_getenv("RDA_SONDA_INV") != NULL; const int sl = sl0 && (!so_inv || g_inventario_aberto);
            if (sl) { extern int g_rp_quadro; float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, s0 = 1e9f, s1 = -1e9f, t0 = 1e9f, t1 = -1e9f;
                for (int k = 0; k < vcount; k++) { x0 = fminf(x0, vbuf[k].x); x1 = fmaxf(x1, vbuf[k].x); y0 = fminf(y0, vbuf[k].y); y1 = fmaxf(y1, vbuf[k].y);
                    float q = vbuf[k].q ? vbuf[k].q : 1; s0 = fminf(s0, vbuf[k].s / q); s1 = fmaxf(s1, vbuf[k].s / q); t0 = fminf(t0, vbuf[k].t / q); t1 = fmaxf(t1, vbuf[k].t / q); }
                fprintf(stderr, "[lote] q%d alvo %u | tex TBP=%u tbw=%u psm=%u %ux%u %s%u | xy %.0f..%.0f %.0f..%.0f | st %.3f..%.3f %.3f..%.3f | prim %llx n %d\n", g_rp_quadro, cur_rt ? cur_rt->fbp : 9999,
                        tbp, (unsigned)((tex0 >> 14) & 63), tpsm, tw, th, srt ? "RT " : "mem ", srt ? srt->fbp : 0, x0, x1, y0, y1, s0, s1, t0, t1, (unsigned long long)st->prim, vcount); }
        }
        rt_touch(srt);
        from_rt = srt && srt != cur_rt;
        if (from_rt && (scene_smooth || scene_dith)) prog_use(pv | V_RTMIX, st, premul, tme);   /* Dithering's blend of two levels */
        GLint filt = ((st->ctx.tex1 >> 5) & 1) ? GL_LINEAR : GL_NEAREST;
        int replacement_mips = 0;
        int wms = st->ctx.clamp & 3, wmt = (st->ctx.clamp >> 2) & 3;
        // The game's text panels and HUD labels use fixed-UV 4-bit palette sprites with alpha.
        // Render targets, character triangles and 1x output keep the GS sampling path.
        int crisp_ui = 0, ui_panel = 0;
        if (ui_filter_enabled() && !srt && !batch_tri && tpsm == PSMT4 &&
            (st->prim & 0x140) == 0x140 && ((tex0 >> 34) & 1)) {
            crisp_ui = ui_panel = 1;
        }
        /* any paletted fixed-UV 2D image (text, logos, menus, title cards); video frames are direct colour */
        if (ui_filter_enabled() && !srt && !batch_tri && (st->prim & 0x100) &&
            (tpsm == PSMT4 || tpsm == PSMT8 || tpsm == PSMT8H || tpsm == PSMT4HL || tpsm == PSMT4HH)) crisp_ui = 1;
        glActiveTexture(GL_TEXTURE0);
        static int fb_antigo = -1; if (fb_antigo < 0) fb_antigo = SDL_getenv("RDA_FEEDBACK_ANTIGO") != NULL;   /* (lido uma vez) */
        if (srt && srt == cur_rt && !fb_antigo) {   /* (também nos replays: o alvo refeito, copiado antes do lote) */
            /* port do Dead Aim: o alvo lê a si mesmo (efeitos de tela do jogo: borrão, zoom ao abrir a mira).
               O OpenGL não pode ler e escrever a mesma textura, e o caminho antigo lia a memória do GS, que não
               tem o que já foi desenhado na placa (cores erradas). Uma cópia do alvo, feita antes deste lote,
               é o que o GS leria. */
            /* Keep the narrow effect surface separate from the screen. Alternating
               them used to reallocate both textures every frame. */
            static struct Feedback { GLuint tex, fbo; int w, h; } targets[2];
            struct Feedback* fb = &targets[srt->vw <= 128];
            static int sonda_fb = -1; if (sonda_fb < 0) sonda_fb = SDL_getenv("RDA_SONDA_FB") != NULL;
            if (sonda_fb) {   /* diagnóstico: a área que o efeito lê x a área que ele desenha */
                float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f, q;
                for (int k = 0; k < vcount; k++) { q = ((st->prim >> 8) & 1) ? 1.0f : (vbuf[k].q != 0 ? vbuf[k].q : 1.0f);
                    float uu = vbuf[k].s / q, vv = vbuf[k].t / q; if (!((st->prim >> 8) & 1)) { uu *= tw; vv *= th; }
                    if (uu < u0) u0 = uu; if (uu > u1) u1 = uu; if (vv < v0) v0 = vv; if (vv > v1) v1 = vv; }
                extern int g_rp_quadro;
                fprintf(stderr, "[fb] q%d lê x %.0f..%.0f y %.0f..%.0f (+%.0f,%.0f) | desenha x %.0f..%.0f y %.0f..%.0f | fst %d\n", g_rp_quadro,
                        u0 + ox, u1 + ox, v0 + oy, v1 + oy, ox, oy, sc_box[0] / g_scale - g_margin_x, (sc_box[0] + sc_box[2]) / g_scale - g_margin_x, sc_box[1] / g_scale, (sc_box[1] + sc_box[3]) / g_scale, (int)((st->prim >> 8) & 1));
            }
            ensure_target(&fb->tex, &fb->fbo, &fb->w, &fb->h, srt->pw, srt->ph);
            {
                /* Bound the source by the shader's GS CLAMP, never by the draw rectangle.
                   A 64x64 effect samples only the top of its 64x512 target. Include a
                   filtering guard and keep the full allocation for normalized coordinates.
                   Unbounded reads (including character transparency) need the whole axis. */
                int h = srt->ph;
                if (wmt == 1 && oy == 0 && th < srt->vh) {
                    int end = (int)ceilf((float)th * srt->ph / srt->vh) + 2;
                    if (end < h) h = end;
                }
                copy_target(srt->tex, fb->tex, srt->fbo, fb->fbo, srt->pw, h);
                glBindFramebuffer(GL_FRAMEBUFFER, srt->fbo);   /* o lote desenha no alvo de novo */
                glEnable(GL_SCISSOR_TEST);   /* (a tesoura do lote já foi posta acima: gs_flush liga sempre) */
            }
            glBindTexture(GL_TEXTURE_2D, fb->tex);
            uni4f(pcur->texofs, 1.0f / srt->vw, 1.0f / srt->vh, (ox + g_margin_x) / srt->vw, oy / srt->vh);
            uni1f(pcur->tex_alpha_scale, 128.0f);
            uni4f(pcur->rt16, (float)is16, (float)(st->texa & 0xFF), (float)((st->texa >> 32) & 0xFF), (float)((st->texa >> 15) & 1));
        } else if (srt && srt != cur_rt) {
            glBindTexture(GL_TEXTURE_2D, srt->tex);
            /* texel (GS units) -> RT normalized */
            uni4f(pcur->texofs, 1.0f / srt->vw, 1.0f / srt->vh, (ox + g_margin_x) / srt->vw, oy / srt->vh);
            uni1f(pcur->tex_alpha_scale, 128.0f);
            uni4f(pcur->rt16, (float)is16, (float)(st->texa & 0xFF), (float)((st->texa >> 32) & 0xFF), (float)((st->texa >> 15) & 1));
        } else {
            int w, h;
            float ascale;
            if (srt == cur_rt) host_log("gs: feedback texture (RT samples itself) at TBP=%u\n", tbp);
            static int sonda_mem = -1; if (sonda_mem < 0) sonda_mem = SDL_getenv("RDA_SONDA_MEM") != NULL;
            if (sonda_mem) {   /* diagnóstico: textura lida da memória do GS perto de um alvo da placa */
                extern int g_rp_quadro;
                for (int i = 0; i < MAX_RT; i++) { RenderTarget* rt = &rts[i]; if (!rt->used) continue;
                    uint32_t base = rt->fbp * 32, fim = base + rt_page_count(rt) * 32;
                    if (tbp + 64 >= base && tbp < fim + 32 * 64)
                        fprintf(stderr, "[mem] q%d tex TBP=%u psm=%u %ux%u | alvo FBP=%u fbw=%u psm=%u %dx%d páginas %u stale %d desenhado %d dentro %d\n", g_rp_quadro, tbp, tpsm, tw, th,
                                rt->fbp, rt->fbw, rt->psm, rt->vw, rt->vh, rt_page_count(rt), rt->stale, rt_pages_drawn(rt, tbp / 32, tbp / 32), tbp >= base && tbp < fim);
                }
            }
            GLuint t;
            if (replay_memo && replay_memo->rt < 0 && replay_memo->tex) { t = replay_capture_for(replay_memo->tex); w = replay_memo->w; h = replay_memo->h; ascale = replay_memo->ascale; }
            else {
                static int sinc = -1; if (sinc < 0) sinc = SDL_getenv("RDA_SEM_SINC_LEITURA") == NULL;
                if (sinc) rt_sinc_para_leitura(tbp, tw, th, tpsm);
                t = tex_get(tex0, st->texa, &w, &h, &ascale);
                if (record_memo && record_memo->rt < 0) { record_memo->tex = t; record_memo->w = w; record_memo->h = h; record_memo->ascale = ascale; }
            }
            GLuint texture = hdpack_bind(t, &ascale, &replacement_mips);   /* a replacement keeps the texture's UV space */
            glBindTexture(GL_TEXTURE_2D, texture);
            if (crisp_ui) {
                if (ui_panel && !gs_replaying) target_draws[cur_rt->fbp] |= DRAW_UI;
                crisp_ui = texture == t;
                if (crisp_ui) filt = GL_LINEAR;
            }
            uni4f(pcur->texofs, 1.0f / (float)w, 1.0f / (float)h, 0.0f, 0.0f);
            uni1f(pcur->tex_alpha_scale, ascale);
            uni4f(pcur->rt16, 0, 0, 0, 0);
        }
        /* DDS levels are authored for the replacement. Keep the original sampling for HUD sprites,
           fixed-UV triangles and region-clamped atlases. */
        GLint min_filter = replacement_mips && batch_tri && !(st->prim & 0x100) && wms < 2 && wmt < 2 && filt == GL_LINEAR
            ? GL_LINEAR_MIPMAP_LINEAR : filt;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (wms == 0 && !srt) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (wmt == 0 && !srt) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        uni1i(pcur->tex, 0);
        uni2f(pcur->texsize, (float)tw, (float)th);
        uni1f(pcur->rt_texel, srt && (srt != cur_rt || !fb_antigo_on()) ? 0.5f / g_scale : 0.0f);
        uni1i(pcur->tfx, (int)((tex0 >> 35) & 3));
        uni1i(pcur->tcc, (int)((tex0 >> 34) & 1));
        uni1i(pcur->fst, (int)((st->prim >> 8) & 1));
        uni4i(pcur->clamp_mode, wms, wmt, filt == GL_LINEAR, crisp_ui);
        uni4f(pcur->clamp_vals, (float)((st->ctx.clamp >> 4) & 0x3FF), (float)((st->ctx.clamp >> 14) & 0x3FF),
                    (float)((st->ctx.clamp >> 24) & 0x3FF), (float)((st->ctx.clamp >> 34) & 0x3FF));
    }
    uni1i(pcur->fge, (int)((st->prim >> 5) & 1));
    {
        float fr = (float)(st->fogcol & 0xFF), fg = (float)((st->fogcol >> 8) & 0xFF), fb = (float)((st->fogcol >> 16) & 0xFF);
        uni4f(pcur->fogcol, fr, fg, fb, 0.0f);
    }
    uni1i(pcur->ate, (int)(test & 1));
    uni1i(pcur->atst, (int)((test >> 1) & 7));
    uni1f(pcur->aref, (float)((test >> 4) & 0xFF));

    if (fast_clear(st, tme)) { vcount = 0; nsruns = 0; npgrp = 0; return; }   /* (it writes 0: the zero rows stay) */
    if (draw_y1 > cur_rt->zrow) cur_rt->zrow = draw_y1;   /* rows the draw may write are no longer known to be 0 */
    if ((!((st->ctx.zbuf >> 32) & 1) || (two_pass(test) && ((test >> 12) & 3) == 2)) && draw_y1 > dz[dz_cur].zrow)
        dz[dz_cur].zrow = draw_y1;   /* (with ZMSK only an alpha-fail pass ZB_ONLY writes depth) */
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    {
        static int vbo_next;
        if (vbo_next + vcount > VBO_VERTS) {
            glBufferData(GL_ARRAY_BUFFER, VBO_VERTS * sizeof(GlVertex), NULL, GL_STREAM_DRAW);   /* orphan */
            vbo_next = 0;
        }
        vbo_first = vbo_next;
        if (!nsruns) glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)vbo_first * (GLintptr)sizeof(GlVertex), (GLsizeiptr)(vcount * sizeof(GlVertex)), vbuf);
        else for (int r = 0, at = 0; r <= nsruns; r++) {   /* the parts between the static runs */
            int end = r < nsruns ? sruns[r].start : vcount;
            if (end > at)
                glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(vbo_first + at) * (GLintptr)sizeof(GlVertex), (GLsizeiptr)((end - at) * sizeof(GlVertex)), vbuf + at);
            if (r < nsruns) at = sruns[r].start + sruns[r].count;
        }
        vbo_next += vcount;
    }
    afail = (test >> 12) & 3;
    gp_mark(vbuf[0].w != 1.0f || nsruns ? (((st->prim >> 6) & 1) ? GP_3D_BLEND : GP_3D_OPAQUE) :
            from_rt ? GP_GS_RTREAD : tme ? GP_GS_TEX : GP_GS_FLAT);
    if (two_pass(test)) {
        /* alpha-test fail still writes some buffers: second pass for failing pixels, group by group */
        for (int g = 0, v0 = 0, v1; g <= npgrp; g++, v0 = v1) {
            v1 = g < npgrp ? pgrp[g] : vcount;
            if (v1 <= v0) continue;
            if (v0) { glDepthMask(dmask); glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]); }
            draw_batch(0, v0, v1);
            glDepthMask(GL_FALSE);
            if (afail == 2) glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            if (afail == 3) glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
            if (afail == 2) glDepthMask(GL_TRUE);
            draw_batch(1, v0, v1);
        }
    } else {
        draw_batch(0, 0, vcount);
    }
    vcount = 0;
    nsruns = 0;
    npgrp = 0;
}

/* ---------------- primitive intake ---------------- */
/* 0..255 -> 0..1 (the same division as before, looked up) */
static float u8f[256];
static const float* u8_unit(void)
{
    if (u8f[255] == 0.0f) for (int i = 0; i < 256; i++) u8f[i] = i / 255.0f;
    return u8f;
}


static const float box_livre[4] = { -1e9f, 1e9f, -1e9f, 1e9f };
static float g_sprite_box[4] = { -1e9f, 1e9f, -1e9f, 1e9f };   /* the fixed-UV sprite being pushed (GlVertex.box) */
static void push(const GsVertex* v, const GsVertex* attr, float s, float t)
{
    GlVertex* o = &vbuf[vcount++];
    o->x = v->x; o->y = v->y; o->z = attr->z; o->w = 1.0f;
    o->clip[0] = o->clip[1] = 1.0f;
    memcpy(o->box, g_sprite_box, sizeof o->box);
    o->s = s; o->t = t; o->q = attr->q;
    const float* u = u8_unit();
    o->r = u[attr->r]; o->g = u[attr->g]; o->b = u[attr->b]; o->a = u[attr->a];
    o->fog = attr->f;
}

/* A GS sprite covers integer samples in [ceil(lo), ceil(hi)). Replicate
   that coverage at internal resolution while retaining the original UV slope. */
static void sprite_axis(float* a, float* b, float* ua, float* ub)
{
    float lo = ceilf(*a), hi = ceilf(*b);
    if (lo == *a && hi == *b) return;
    float slope = (*a != *b) ? (*ub - *ua) / (*b - *a) : 0.0f;
    *ua += (lo - *a) * slope;
    *ub += (hi - *b) * slope;
    *a = lo;
    *b = hi;
}

/* The game resolves a full-height image to the interlaced display buffer
   in horizontal strips. Each tap shifts its source by one row on the other
   field. Use the same source phase on a progressive monitor. Preserve the
   spacing of the two blend taps and the slope of each individual strip. */
static float field_copy_phase(const GsContext* c, const GsVertex* a, const GsVertex* b, float* trim_out)
{
    *trim_out = -1.0f;
    extern const uint64_t* g_disp_regs;
    if (!g_disp_regs || (g_disp_regs[4] & 3) != 3 || a->y != 0.0f ||
        a->u != a->x + 0.5f || b->u != b->x + 0.5f) return 0.0f;
    int circuit = (g_disp_regs[0] & 2) ? 18 : 14;
    uint64_t fb = g_disp_regs[circuit];
    if ((c->frame & 511) != (fb & 511) || ((c->frame >> 16) & 63) != ((fb >> 9) & 63))
        return 0.0f;
    int height = (((g_disp_regs[circuit + 2] >> 44) & 2047) + 2) / 2;
    float trim = (float)height - b->y;
    if ((trim != 0.0f && trim != 1.0f) || b->v - a->v < 2.0f * b->y)
        return 0.0f;
    if (trim == 1.0f && a->v != 1.5f && a->v != 2.5f) return 0.0f;
    if (trim == 0.0f && a->v != 0.5f && a->v != 1.5f) return 0.0f;
    *trim_out = trim;
    return a->v == 1.5f + trim ? 1.0f : 0.0f;
}

static void push_vertex(const GsVertex* v, int fst)
{
    if (fst) push(v, v, v->u, v->v);
    else push(v, v, v->s, v->t);
}

static void push_sprite(GsVertex q[4], const GsVertex* attrs, float sa, float ta, float sb, float tb)
{
    q[1].y = q[0].y; q[2].y = q[3].y; q[2].x = q[0].x; q[1].x = q[3].x;
    push(&q[0], attrs, sa, ta); push(&q[1], attrs, sb, ta); push(&q[2], attrs, sa, tb);
    push(&q[1], attrs, sb, ta); push(&q[3], attrs, sb, tb); push(&q[2], attrs, sa, tb);
}

/* gl_triangles: the batch is set up for native triangles of these PRIM bits, and no
   register, texture epoch or other batch changed since (a later batch_for would compare equal) */
static struct { int valid; uint32_t serial, epoch; unsigned int prim; } batch_native;

/* the batch for a primitive: flushed and started anew when the state differs */
static void batch_for(int type, const GsVertex* v, int count, const GsContext* c, uint64_t prim)
{
    DrawState st;
    batch_native.valid = 0;
    stat_prims++;
    GLenum mode = (type == 0) ? GL_POINTS : (type == 1) ? GL_LINES : GL_TRIANGLES;
    memset(&st, 0, sizeof(st));
    st.prim = prim & 0x7F8; st.ctx = *c; st.texa = gs.texa; st.fogcol = gs.fogcol; st.pabe = gs.pabe; st.colclamp = gs.colclamp;
    if (!(st.prim & (1 << 4))) { st.ctx.tex0 = 0; st.ctx.tex1 = 0; st.ctx.clamp = 0; }
    st.epoch = gs_tex_epoch;
    if (!batch_valid || memcmp(&st, &batch_state, sizeof(st)) != 0 || mode != batch_mode || vcount + (type == 6 ? 18 : 6) > MAX_VERTS) {
        gs_strip_boundary();
        batch_state = st; batch_valid = 1; batch_mode = mode;
        batch_tri = type != 6;
        batch_sprite_first = type == 6 && !(st.ctx.test & 1) && !(st.ctx.frame >> 32);
        batch_full_cover = type == 6 && !((prim >> 6) & 1) && !(st.ctx.test & 1) && !(st.ctx.frame >> 32) &&
                           fminf(v[0].x, v[1].x) <= 0.0f && fminf(v[0].y, v[1].y) <= 0.0f &&
                           fmaxf(v[0].x, v[1].x) >= (float)(((st.ctx.frame >> 16) & 0x3F) * 64) && fmaxf(v[0].y, v[1].y) >= 448.0f;
    } else {
        batch_full_cover = 0;
        if (type != 6) batch_tri = 1;
    }
}

static void inventory_panel(GsContext* ctx, uint64_t prim, float x, float y, float right, float bottom, uint32_t color)
{
    GsVertex v[2] = {
        {.x=x,.y=y,.q=1,.r=color>>16,.g=color>>8,.b=color,.a=128},
        {.x=right,.y=bottom,.q=1,.r=color>>16,.g=color>>8,.b=color,.a=128}
    };
    gs_draw_primitive(6,v,2,ctx,prim);
}

static uint32_t inventory_mix(uint32_t a, uint32_t b, float t)
{
    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        const float x = ((a >> shift) & 255) + (((b >> shift) & 255) - (float)((a >> shift) & 255)) * t;
        out |= (uint32_t)(x + 0.5f) << shift;
    }
    return out;
}

/* Vertical gradient made of sprite bands, so it gets the same 16:9 sprite correction as the items. */
static void inventory_gradient(GsContext* ctx, uint64_t prim, float x, float y, float right, float bottom,
                               uint32_t top_color, uint32_t bottom_color)
{
    const int bands = bottom - y > 120 ? 24 : 12;
    for (int i = 0; i < bands; ++i) {
        const float y0 = y + (bottom - y) * i / bands, y1 = y + (bottom - y) * (i + 1) / bands;
        inventory_panel(ctx, prim, x, floorf(y0), right, i == bands - 1 ? bottom : floorf(y1),
                        inventory_mix(top_color, bottom_color, (i + 0.5f) / bands));
    }
}

static void inventory_box(GsContext* ctx, uint64_t prim, const float* p, int accent)
{
    inventory_panel(ctx, prim, p[0], p[1], p[2], p[3], 0x3E4C48);                              /* border */
    inventory_gradient(ctx, prim, p[0]+1, p[1]+1, p[2]-1, p[3]-1, 0x182221, 0x080C0C);          /* glass */
    if (accent) inventory_panel(ctx, prim, p[0]+1, p[1]+1, p[0]+(p[2]-p[0])*0.4f, p[1]+2, 0x9A8559);   /* gold edge */
}

static void draw_inventory_native(GsContext* ctx, uint64_t prim)
{   /* the ITEM page drawn by the port (mods.c inv_*, menu_imgui.cpp imgui_inv): graphite panels, no gold; the
       headings, Menu Select, the cursor and the column lines are ImGui's, the icons, counts and text the game's */
    inventory_gradient(ctx, prim, 0, 0, 640, 480, 0x0F1112, 0x060708);
    inventory_panel(ctx, prim, 20, 34, 621, 337, 0x1C1E20);
    inventory_gradient(ctx, prim, 21, 35, 620, 336, 0x101113, 0x0A0B0C);
    const float panels[][4] = {
        {26,74,111,277}, {116,72,246,324}, {251,72,336,324},
        {340,72,425,324}, {432,77,612,171}, {438,191,605,367}
    };
    for (unsigned i = 0; i < sizeof panels / sizeof panels[0]; ++i) {
        const float* q = panels[i];
        inventory_panel(ctx, prim, q[0], q[1], q[2], q[3], 0x23262A);
        inventory_gradient(ctx, prim, q[0] + 1, q[1] + 1, q[2] - 1, q[3] - 1, 0x131518, 0x0B0C0E);
    }
    inventory_gradient(ctx, prim, 29, 376, 613, 460, 0x121315, 0x0B0C0D);
    inventory_panel(ctx, prim, 29, 376, 31, 460, 0xA11C18);   /* information box: the one red edge */
}
static void draw_inventory_view_native(GsContext* ctx, uint64_t prim, int mapa)
{   /* the MAP / FILE pages drawn by the port (mods.c inv_vista_gancho, menu_imgui.cpp imgui_inv): graphite frame, a
       black viewer for the game's floor map / file model, the floor column; headings, arrows and buttons are ImGui's */
    inventory_gradient(ctx, prim, 0, 0, 640, 480, 0x0F1112, 0x060708);
    inventory_panel(ctx, prim, 20, 34, 621, 345, 0x1C1E20);
    inventory_gradient(ctx, prim, 21, 35, 620, 344, 0x101113, 0x0A0B0C);
    inventory_panel(ctx, prim, 26, 74, 111, 277, 0x23262A);
    inventory_gradient(ctx, prim, 27, 75, 110, 276, 0x131518, 0x0B0C0E);
    inventory_panel(ctx, prim, 116, 72, 606, 332, 0x23262A);
    inventory_panel(ctx, prim, 117, 73, 605, 331, 0x050607);
    if (mapa) {
        inventory_panel(ctx, prim, 536, 196, 537, 331, 0x1B1D20);
        inventory_gradient(ctx, prim, 537, 196, 605, 331, 0x0B0C0E, 0x08090A);
    }
    inventory_gradient(ctx, prim, 29, 376, 613, 460, 0x121315, 0x0B0C0D);
    inventory_panel(ctx, prim, 29, 376, 31, 460, 0xA11C18);   /* information box: the one red edge */
}
volatile int g_inv_pisos_n; volatile float g_inv_pisos_y[8];   /* MAP: where the game drew the floor labels (menu_cfg.h) */
static void inventory_floor_label(float y0)
{   /* collected per VSync, published when the next VSync's first label arrives (a whole set at a time) */
    extern unsigned long g_vsync_count;
    static float y[8]; static int n; static unsigned long v;
    if (g_vsync_count != v) {
        if (n > 0) { for (int i = 0; i < n; i++) g_inv_pisos_y[i] = y[i]; __atomic_store_n(&g_inv_pisos_n, n, __ATOMIC_RELEASE); }
        v = g_vsync_count; n = 0;
    }
    if (n >= 8) return;
    int i = n++;
    while (i > 0 && y[i - 1] > y0) { y[i] = y[i - 1]; i--; }   /* top first */
    y[i] = y0;
}
static void draw_map_view_frame(const GsContext* source, uint64_t prim)
{   /* the detailed floor map (mods.c mv_*): the port's graphite frame around the map's window, in place of the game's
       metal frame (drawn over the map, so only the outside is painted); arrows and headings are ImGui's */
    GsContext ctx = *source;
    ctx.test = 0;
    ctx.zbuf |= UINT64_C(1) << 32;
    prim &= ~(UINT64_C(0x150));
    const float x0 = 108, y0 = 40, x1 = 528, y1 = 440;
    inventory_gradient(&ctx, prim, 0, 0, 640, y0, 0x0F1112, 0x0C0D0E);
    inventory_gradient(&ctx, prim, 0, y1, 640, 480, 0x0B0C0D, 0x060708);
    inventory_gradient(&ctx, prim, 0, y0, x0, y1, 0x0C0D0E, 0x0B0C0D);
    inventory_gradient(&ctx, prim, x1, y0, 640, y1, 0x0C0D0E, 0x0B0C0D);
    inventory_panel(&ctx, prim, x0 - 1, y0 - 1, x1 + 1, y0, 0x2B2E30);
    inventory_panel(&ctx, prim, x0 - 1, y1, x1 + 1, y1 + 1, 0x2B2E30);
    inventory_panel(&ctx, prim, x0 - 1, y0, x0, y1, 0x2B2E30);
    inventory_panel(&ctx, prim, x1, y0, x1 + 1, y1, 0x2B2E30);
}
static void draw_inventory_panels(const GsContext* source, uint64_t prim)
{
    GsContext ctx = *source;
    ctx.test = 0;
    ctx.zbuf |= UINT64_C(1) << 32;
    prim &= ~(UINT64_C(0x150));   // Untextured opaque sprites in the same context.
    extern int inv_visivel(void);
    extern volatile int g_inv_pagina;
    if (inv_visivel()) {
        if (g_inv_pagina == 0) draw_inventory_native(&ctx, prim);
        else draw_inventory_view_native(&ctx, prim, g_inv_pagina == 1);
        return;
    }
    inventory_gradient(&ctx,prim,0,0,640,480,0x121B1B,0x030505);
    inventory_panel(&ctx,prim,20,34,621,337,0x26302E);
    inventory_gradient(&ctx,prim,21,35,620,336,0x141C1B,0x090D0D);
    const float menu[4] = {26,74,111,277};
    inventory_box(&ctx,prim,menu,0);
    const float panels[][4] = {
        {30,80,107,243}, {116,72,246,324}, {251,72,336,324},
        {340,72,425,324}, {432,77,612,171}, {438,191,605,367}
    };
    for (unsigned i=0;i<sizeof panels/sizeof panels[0];++i)
        inventory_box(&ctx,prim,panels[i],i>0);
    inventory_panel(&ctx,prim,40,348,420,349,0x8A7A58);
    inventory_gradient(&ctx,prim,29,376,613,460,0x151E1D,0x0A0F0E);
    inventory_panel(&ctx,prim,29,376,31,460,0x9A8559);   /* information box: gold edge on the left */
}

/* GET ITEM (mods.c pega_*): the port's frame in place of the game's wooden art (0x3A80, drawn before the item's model):
   the inventory's graphite, Menu Select's box, a black viewer for the model and the information box with its red
   edge; headings, Menu Select's words and LIMIT are ImGui's (menu_imgui.cpp imgui_pega) */
volatile unsigned long g_pega_limite_v;
static void draw_pega_panels(const GsContext* source, uint64_t prim)
{
    GsContext ctx = *source;
    ctx.test = 0;
    ctx.zbuf |= UINT64_C(1) << 32;
    prim &= ~(UINT64_C(0x150));
    inventory_gradient(&ctx, prim, 0, 0, 640, 480, 0x0F1112, 0x060708);
    inventory_panel(&ctx, prim, 20, 34, 621, 345, 0x1C1E20);
    inventory_gradient(&ctx, prim, 21, 35, 620, 344, 0x101113, 0x0A0B0C);
    inventory_panel(&ctx, prim, 26, 74, 111, 277, 0x23262A);
    inventory_gradient(&ctx, prim, 27, 75, 110, 276, 0x131518, 0x0B0C0E);
    inventory_panel(&ctx, prim, 116, 72, 612, 332, 0x23262A);
    inventory_panel(&ctx, prim, 117, 73, 611, 331, 0x050607);
    inventory_gradient(&ctx, prim, 29, 376, 613, 460, 0x121315, 0x0B0C0D);
    inventory_panel(&ctx, prim, 29, 376, 31, 460, 0xA11C18);   /* information box: the one red edge */
}

/* Load Games (the title's LOAD GAME list): the port's panel under the game's slot rows (mods.c carga_*) */
static void draw_load_panels(const GsContext* source, uint64_t prim)
{
    extern volatile int g_carga_cursor, g_carga_prompt;
    GsContext ctx = *source;
    ctx.test = 0;
    ctx.zbuf |= UINT64_C(1) << 32;
    prim &= ~(UINT64_C(0x150));
    inventory_gradient(&ctx, prim, 0, 0, 640, 480, 0x0F1112, 0x060708);
    inventory_panel(&ctx, prim, 30, 70, 612, 72, 0x2B2E30);                 /* the list: hairlines above and below */
    inventory_panel(&ctx, prim, 30, 288, 612, 290, 0x2B2E30);
    inventory_panel(&ctx, prim, 30, 72, 612, 288, 0x0A0B0C);
    for (int i = 1; i < 7; i++)
        inventory_panel(&ctx, prim, 40, 76 + 30 * i, 602, 77 + 30 * i, 0x15171A);
    const int c = g_carga_cursor;
    if (c >= 0 && c < 7)
    {
        const float y0 = 76 + 30 * c, y1 = y0 + 30;
        inventory_panel(&ctx, prim, 30, y0, 612, y1, g_carga_prompt ? 0x1C1A1A : 0x1A1C1E);
        inventory_panel(&ctx, prim, 30, y0, 33, y1, 0xA11C18);               /* red edge on the chosen slot */
    }
    inventory_panel(&ctx, prim, 30, 330, 612, 331, 0x1E2022);               /* above the message */
}

volatile int g_inventario_aberto;   /* ee_rt.c, every VSync */
/* Text and label sprites of the frame, for mouse selection in the game's own menus (win_main.c).
   A double buffer: the renderer fills one, publishes it at the end of the frame. */
typedef struct { float x0, y0, x1, y1; uint32_t key, cor; } GsMenuItem;   /* cor: the text's colour on screen, 0xAABBGGRR (alpha 128 = opaque) */
enum { GS_MENU_ITEMS = 96 };
GsMenuItem g_gs_menu_itens[2][GS_MENU_ITEMS];
GsMenuItem g_gs_menu_cursor[2];   /* the frame's cursor in the inventory (key 1), published with the items */
volatile int g_gs_menu_n[2], g_gs_menu_pub = -1;
volatile unsigned g_gs_menu_seq;
static int menu_w = 0, menu_cnt = 0;
extern volatile int g_inventario_aberto;
/* the colour a text sprite shows: its palette's most opaque entry (the brightest among equals); the key uses
   it at 4 bits a channel. Every string has a palette of its own, so hashing the whole palette told apart strings of the same
   colour; this keeps "same colour, same key" while YES in green and NO in white differ. */
static uint32_t menu_text_colour(uint64_t tex0)
{
    const uint32_t psm = (tex0 >> 20) & 0x3F; const int n = psm == PSMT8 ? 256 : 16;
    uint32_t pal[256], best = 0; int ba = -1, bl = -1;
    extern void gs_get_palette(uint64_t tex0, uint64_t texa, uint32_t* out, int n);
    gs_get_palette(tex0, gs.texa, pal, n);
    for (int i = 0; i < n; i++) {
        const uint32_t p = pal[i]; const int a = (int)(p >> 24), l = (int)(p & 255) + (int)((p >> 8) & 255) + (int)((p >> 16) & 255);
        if (a > ba || (a == ba && l > bl)) { ba = a; bl = l; best = p; }
    }
    return best;
}
static void menu_item_note(const GsVertex* q0, const GsVertex* q3, const GsVertex* col, const GsContext* c, uint64_t prim)
{
    const unsigned psm = (c->tex0 >> 20) & 63;
    if (!(prim & 0x10) || !(prim & 0x100) || (psm != PSMT4 && psm != PSMT8) || ((c->frame >> 16) & 63) != 10) return;
    const float x0 = fminf(q0->x, q3->x), x1 = fmaxf(q0->x, q3->x), y0 = fminf(q0->y, q3->y), y1 = fmaxf(q0->y, q3->y);
    /* the inventory's gold cursor frame: the 128x128 frame image of the interface atlas (TBP 0x3F60, 4-bit)
       stretched over the chosen cell, and its 128x64 one over the chosen entry of Menu Select */
    if ((c->tex0 & 0x3FFF) == 0x3F60 && psm == PSMT4 && ((c->tex0 >> 26) & 15) == 7 && (((c->tex0 >> 30) & 15) == 7 || ((c->tex0 >> 30) & 15) == 6) && g_inventario_aberto &&
        x1 - x0 >= 24 && y1 - y0 >= 16) {
        GsMenuItem* m = &g_gs_menu_cursor[menu_w];
        m->x0 = x0; m->x1 = x1; m->y0 = y0; m->y1 = y1; m->key = 1;
        return;
    }
    if (y1 - y0 < 6 || y1 - y0 > 40 || x1 - x0 < 10 || x1 - x0 > 460 || menu_cnt >= GS_MENU_ITEMS) return;
    GsMenuItem* m = &g_gs_menu_itens[menu_w][menu_cnt++];
    m->x0 = x0; m->x1 = x1; m->y0 = y0; m->y1 = y1;
    /* what tells the highlighted entry apart: its tint and its palette */
    /* (and the palette's colours: the YES/NO prompts colour YES green by rewriting the palette, with the same
       tint, palette address and offset, so without them YES and NO looked alike and a click on NO confirmed YES) */
    m->key = ((uint32_t)col->r << 24 | (uint32_t)col->g << 16 | (uint32_t)col->b << 8 | col->a) ^ (uint32_t)((c->tex0 >> 37) & 0x3FFF) * 2654435761u
             ^ (menu_text_colour(c->tex0) >> 4 & 0x0F0F0F0F) * 40503u;
    {   /* the colour on screen: the palette's text colour times the vertex tint (128 = 1.0) */
        const uint32_t t = menu_text_colour(c->tex0); uint32_t r = (t & 255) * col->r >> 7, g = (t >> 8 & 255) * col->g >> 7, bl = (t >> 16 & 255) * col->b >> 7;
        if (r > 255) r = 255; if (g > 255) g = 255; if (bl > 255) bl = 255;
        m->cor = r | g << 8 | bl << 16 | (uint32_t)(col->a > 128 ? 128 : col->a) << 24;   /* + the vertex alpha (dimmed entries) */
    }
}
/* the game's own fade: a full-screen untextured black sprite, alpha-blended over everything (0..128). The port's
   overlays (menu_imgui.cpp) fade with it, so they don't stay lit over a black screen */
volatile float g_gs_escuro;
volatile unsigned long g_gs_preto_v;   /* the last VSync whose picture was all black (the fade complete) */
static float escuro_acum;
static void menu_items_publish(void)
{
    extern unsigned long g_vsync_count;
    if (escuro_acum >= 0.98f) __atomic_store_n(&g_gs_preto_v, g_vsync_count, __ATOMIC_RELEASE);
    g_gs_escuro = escuro_acum; escuro_acum = 0;
    g_gs_menu_n[menu_w] = menu_cnt;
    __atomic_store_n(&g_gs_menu_pub, menu_w, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_gs_menu_seq, 1, __ATOMIC_RELEASE);
    menu_w ^= 1; menu_cnt = 0;
    g_gs_menu_cursor[menu_w].key = 0;
}
#define TITULO_FAIXA_Y0 296.0f
#define TITULO_FAIXA_Y1 436.0f
/* the title's menu text (see gs_draw_primitive): textured 4/8-bit sprites below the logo */
static int titulo_esconde(float x0, float y0, float x1, float y1, unsigned psm, uint64_t tex0, uint64_t prim)
{
    (void)x0; (void)x1; (void)tex0;
    if (!(prim & 0x10) || (psm != PSMT4 && psm != PSMT8)) return 0;
    return y0 >= TITULO_FAIXA_Y0 && y1 <= TITULO_FAIXA_Y1 && y1 - y0 <= 48.0f;
}
static uint64_t inventory_window_frame = UINT64_MAX - 8;   /* last frame that drew the MAP/FILE viewer frame */
void gs_draw_primitive(int type, const GsVertex* v, int count, const GsContext* c, uint64_t prim)
{
    memcpy(g_sprite_box, box_livre, sizeof g_sprite_box);   /* (a sprite below sets its own) */
    if (type == 6 && !(prim & 0x10) && (prim & 0x40) && v[1].r == 0 && v[1].g == 0 && v[1].b == 0 &&
        fminf(v[0].x, v[1].x) <= 0.0f && fminf(v[0].y, v[1].y) <= 0.0f && fmaxf(v[0].x, v[1].x) >= 640.0f && fmaxf(v[0].y, v[1].y) >= 448.0f) {
        /* (OPTION's sub-screens opened in play lay an opaque black sheet under their diagram: a backdrop, not a fade) */
        extern int opt_nativa(void); extern volatile int g_opt_tela;
        const int fundo = v[1].a >= 128 && opt_nativa() && (g_opt_tela == 1 || g_opt_tela == 2 || g_opt_tela == 4);
        const float e = v[1].a >= 128 ? 1.0f : v[1].a / 128.0f;
        if (!fundo && e > escuro_acum) escuro_acum = e;
    }
    if (type == 6 && ((c->frame >> 16) & 63) == 10 && (prim & 0x10)) {
        /* GET ITEM (mods.c pega_*): the wooden art becomes the port's frame; the game's heading, Menu Select words,
           INFORMATION label and LIMIT box give way to the port's (menu_imgui.cpp imgui_pega). The model, the message
           and YES / NO stay. */
        extern int pega_visivel(void);
        if (__atomic_load_n(&g_port_hud, __ATOMIC_RELAXED) && pega_visivel()) {
            const float x0 = fminf(v[0].x, v[1].x), x1 = fmaxf(v[0].x, v[1].x), y0 = fminf(v[0].y, v[1].y), y1 = fmaxf(v[0].y, v[1].y);
            const float vh = fabsf(v[1].v - v[0].v);
            if ((c->tex0 & 0x3FFF) == 0x3A80 && x0 <= 0.0f && y0 <= 0.0f && x1 >= 640.0f && y1 >= 448.0f) { draw_pega_panels(c, prim); return; }
            if (x1 <= 120.0f && y0 >= 80.0f && y1 <= 250.0f) return;                                     /* Menu Select words */
            if (vh == 16.0f && y0 >= 40.0f && y0 <= 52.0f && x0 >= 100.0f && x0 <= 250.0f) return;        /* GET ITEM */
            if (vh == 16.0f && y0 >= 345.0f && y0 <= 352.0f && x0 <= 60.0f) return;                       /* INFORMATION */
            if (x0 >= 490.0f && y0 >= 400.0f && y1 <= 445.0f) {                                          /* LIMIT and its digits */
                extern unsigned long g_vsync_count;
                __atomic_store_n(&g_pega_limite_v, g_vsync_count, __ATOMIC_RELEASE);
                return;
            }
        }
    }
    // The MAP and FILE pages draw a wooden viewer frame on the right (its own texture). Their layout differs
    // from the ITEM page, so they keep the game's own background art.
    if (type==6 && (c->tex0 & 0x3fff)==0x3ec0 && ((c->tex0 >> 20)&63)==PSMT4 && v[0].x>=400 && v[1].x>=600)
        inventory_window_frame = frame_no;
    // The inventory's full-screen background sprite, before the game draws its labels and items.
    // The load and save screens draw the same texture with their own layout: they keep the game's art.
    extern int inv_visivel(void), opt_nativa(void), opt_saindo(void), carga_nativa(void), carga_ocupada(void);
    if (__atomic_load_n(&g_port_hud,__ATOMIC_RELAXED) && __atomic_load_n(&g_inventario_aberto,__ATOMIC_RELAXED) &&
        !opt_nativa() && !opt_saindo() &&
        !carga_nativa() && !carga_ocupada() &&   /* (the save list at a save point: the port's own panel, below) */   /* (OPTION opened from the inventory: its own backdrop, below) */
        (frame_no - inventory_window_frame > 2 || inv_visivel()) &&
        type==6 && (prim & 0x356)==0x356 && ((c->frame >> 16)&63)==10 &&
        (c->tex0 & 0x3fff)==0x3d00 && ((c->tex0 >> 20)&63)==PSMT4 &&
        v[0].x==0 && v[0].y==0 && v[1].x==641 && v[1].y==481) {
        draw_inventory_panels(c,prim);
        return;
    }
    // The title's menus (PRESS START, LOAD GAME / NEW GAME / OPTION, the difficulty) are drawn by the port
    // (menu_imgui.cpp, mods.c titulo_*): the game's text sprites in the menu band stay undrawn.
    {   /* diagnóstico: RDA_SPRITES_V=v1,v2,... lista os sprites desenhados nesses VSyncs */
        static int nv = -1; static unsigned long vv[8];
        if (nv < 0) { nv = 0; const char* e = SDL_getenv("RDA_SPRITES_V"); while (e && nv < 8) { vv[nv++] = strtoul(e, (char**)&e, 10); if (*e != ',') break; e++; } }
        extern unsigned long g_vsync_count;
        for (int i = 0; i < nv; i++) if ((type == 6 || SDL_getenv("RDA_SPRITES_TODOS")) && g_vsync_count == vv[i])
            { static FILE* sf; if (!sf) sf = fopen("logs/sprites.txt", "w"); if (sf) fprintf(sf, "[sprite v%lu] t%d n%d (%.1f,%.1f)-(%.1f,%.1f) psm %u tbp %04X cbp %04X frame %u prim %03llX rgba %d,%d,%d,%d uv (%.0f,%.0f)-(%.0f,%.0f)\n", g_vsync_count, type, count,
                     v[0].x, v[0].y, v[1].x, v[1].y, (unsigned)((c->tex0 >> 20) & 63), (unsigned)(c->tex0 & 0x3FFF), (unsigned)((c->tex0 >> 37) & 0x3FFF),
                     (unsigned)((c->frame >> 16) & 63), (unsigned long long)(prim & 0x7FF), v[1].r, v[1].g, v[1].b, v[1].a, v[0].u, v[0].v, v[1].u, v[1].v); if (sf) fflush(sf); }
    }
    if (type == 6 && ((c->frame >> 16) & 63) == 10 && (prim & 0x10)) {
        /* the detailed floor map / the file reader (mods.c mv_* / fv_*): the game's metal frame becomes the port's,
           its side arrows give way to the port's buttons (menu_imgui.cpp imgui_vista) */
        extern int mv_visivel(void), fv_visivel(void);
        const int mv = mv_visivel(), fv = !mv && fv_visivel();
        if (mv || fv) {
            const float x0 = fminf(v[0].x, v[1].x), x1 = fmaxf(v[0].x, v[1].x), y0 = fminf(v[0].y, v[1].y), y1 = fmaxf(v[0].y, v[1].y);
            const float uw = fabsf(v[1].u - v[0].u), vh = fabsf(v[1].v - v[0].v);
            if (mv && (c->tex0 & 0x3FFF) == 0x3A80 && uw == 640.0f && vh == 480.0f) { draw_map_view_frame(c, prim); return; }
            if (fv && uw <= 64.0f && vh <= 32.0f && x0 >= 545.0f && y0 >= 200.0f && y1 <= 280.0f) return;   /* the last page's EXIT label */
            if (uw <= 24.0f && vh <= 24.0f && (x0 >= 540.0f || x1 <= 100.0f || y1 <= 50.0f || y0 >= 430.0f)) return;
        }
    }
    if (type == 6 && ((c->frame >> 16) & 63) == 10 && (prim & 0x10)) {
        /* the inventory's ITEM page (mods.c inv_*): the game's gold cursor, headings, Menu Select words and column
           dividers give way to the port's (menu_imgui.cpp imgui_inv); icons, counts, portrait and text stay */
        extern int inv_visivel(void);
        if (__atomic_load_n(&g_inventario_aberto, __ATOMIC_RELAXED) && inv_visivel()) {
            const float x0 = fminf(v[0].x, v[1].x), x1 = fmaxf(v[0].x, v[1].x), y0 = fminf(v[0].y, v[1].y), y1 = fmaxf(v[0].y, v[1].y);
            const float uw = fabsf(v[1].u - v[0].u), vh = fabsf(v[1].v - v[0].v);
            const unsigned tbp = c->tex0 & 0x3FFF;
            extern volatile int g_inv_pagina;
            const int pagina = g_inv_pagina;
            if (x1 <= 120.0f && y0 >= 80.0f && y1 <= 250.0f) return;                              /* Menu Select words and cursor */
            if (pagina != 0) {
                /* MAP / FILE: the wooden frame, the page heading, INFORMATION and the scroll arrows give way to the
                   port's; the floor map, the file model, the floor labels and the name stay */
                if (tbp == 0x3EC0 && x0 >= 400.0f) return;
                if (vh == 16.0f && y0 >= 40.0f && y0 <= 52.0f && x0 >= 100.0f && x0 <= 250.0f) return;
                if (vh == 16.0f && y0 >= 345.0f && y0 <= 352.0f && x0 <= 60.0f) return;
                if (uw == 24.0f && vh == 16.0f && x0 >= 330.0f && x1 <= 380.0f && (y1 <= 100.0f || y0 >= 290.0f)) return;
                if (pagina == 1 && x0 >= 530.0f && uw == 40.0f && vh == 16.0f && y0 >= 150.0f && y1 <= 345.0f) inventory_floor_label(y0);
                goto inventario_fim;
            }
            if (uw == 24.0f && vh == 16.0f && x0 >= 110.0f && x1 <= 440.0f) return;              /* the column scroll arrows */
            if ((uw == 128.0f || uw == 88.0f) && vh == 80.0f && y0 >= 70.0f && y1 <= 330.0f && x0 >= 100.0f && x1 <= 440.0f) return;   /* the gold cursor */
            if (tbp == 0x3F40 && uw == 24.0f && vh == 256.0f) return;                             /* column dividers */
            if (y0 >= 30.0f && y1 <= 80.0f && x0 >= 100.0f && x1 <= 345.0f) return;              /* the column heading, LIMIT and its digits */
            if (vh == 16.0f && ((y0 >= 40.0f && y0 <= 52.0f && x0 >= 100.0f && x0 <= 250.0f) ||   /* the column heading */
                                (y0 >= 52.0f && y0 <= 60.0f && x0 >= 440.0f) ||                    /* EQUIPMENT */
                                (y0 >= 170.0f && y0 <= 178.0f && x0 >= 470.0f && x1 <= 560.0f) ||  /* STATUS */
                                (y0 >= 345.0f && y0 <= 352.0f && x0 <= 60.0f))) return;            /* INFORMATION */
        }
    }
inventario_fim:
    if (type == 6 && ((c->frame >> 16) & 63) == 10) {
        /* the memory card check at boot (mods.c cartao_*): the port's panel (menu_imgui.cpp imgui_cartao); the game's
           full-screen backdrop becomes the port's graphite one, its message pictures are not drawn */
        extern int cartao_nativo(void);
        if (cartao_nativo()) {
            if (prim & 0x10) return;
            if (v[0].x == 0 && v[0].y == 0 && v[1].x >= 640 && v[1].y >= 448) {
                GsContext ctx = *c; ctx.test = 0; ctx.zbuf |= UINT64_C(1) << 32;
                inventory_gradient(&ctx, prim & ~UINT64_C(0x150), 0, 0, 640, 480, 0x0F1112, 0x060708);
                return;
            }
        }
    }
    if (type == 6 && ((c->frame >> 16) & 63) == 10) {
        /* OPTION's list: drawn whole by the port (menu_imgui.cpp imgui_opt); the game's flat backdrop becomes the
           port's graphite one, its text and lines are not drawn */
        extern int opt_nativa(void), opt_saindo(void);
        extern volatile int g_opt_tela;
        const int saindo = opt_saindo();
        if (saindo || opt_nativa()) {
            const int tela = saindo ? 0 : g_opt_tela;   /* (fading out: nothing of the game's list shows) */
            const unsigned tbp = c->tex0 & 0x3FFF;
            const float y0 = fminf(v[0].y, v[1].y), y1 = fmaxf(v[0].y, v[1].y);
            const int cheia = v[0].x == 0 && v[0].y == 0 && v[1].x >= 640 && v[1].y >= 448;   /* (in play: 448 lines) */
            if (tela <= 0 || tela == 6) {   /* Hide native sprites during the inventory shortcut (-1) too. */
                if (prim & 0x10) return;
                if (cheia) {
                    GsContext ctx = *c; ctx.test = 0; ctx.zbuf |= UINT64_C(1) << 32;
                    inventory_gradient(&ctx, prim & ~UINT64_C(0x150), 0, 0, 640, 480, 0x0F1112, 0x060708);
                    return;
                }
            } else if (tela == 1 || tela == 2) {
                /* GUNCON 2 / CONTROLLER: the game's button diagram (labels 0x3DA0, device art 0x3EC0) over the port's
                   panel; its heading and its A-TYPE selector are drawn by the port */
                if (cheia && (!(prim & 0x10) || tbp == 0x3D00)) {
                    /* (in play the black sheet comes first, then the device art, then the game's veil 0x3D00:
                       one panel per frame, or the second would cover the art) */
                    static uint64_t painel_quadro = UINT64_MAX;
                    if (painel_quadro == frame_no) return;
                    painel_quadro = frame_no;
                    GsContext ctx = *c; ctx.test = 0; ctx.zbuf |= UINT64_C(1) << 32;
                    inventory_gradient(&ctx, prim & ~UINT64_C(0x150), 0, 0, 640, 480, 0x0F1112, 0x060708);
                    inventory_gradient(&ctx, prim & ~UINT64_C(0x150), 24, 76, 616, 388, 0x0A0B0C, 0x0A0B0C);
                    inventory_gradient(&ctx, prim & ~UINT64_C(0x150), 0, 390, 640, 392, 0x2B2E30, 0x2B2E30);
                    return;
                }
                if ((prim & 0x10) && tbp != 0x3DA0 && tbp != 0x3EC0 && (y1 <= 64.0f || y0 >= 376.0f)) return;
            } else if (tela == 4) {
                /* MONITOR TUNING: the colour bars stay; the heading, the instructions and the footer are the port's */
                if ((prim & 0x10) && tbp == 0x3EE0) return;
            }
        }
    }
    if (type == 6 && ((c->frame >> 16) & 63) == 10 && (prim & 0x10) && ((c->tex0 >> 20) & 63) == PSMT4) {
        /* Load Games: the port draws the frame, the heading, the message, YES / NO and the footer; the slot rows
           (number, place, difficulty) stay the game's text, over the port's panel */
        extern int carga_nativa(void), carga_ocupada(void);
        extern volatile int g_carga_viu_lista;
        const int nat = carga_nativa(), ocup = !nat && carga_ocupada();
        if (nat || ocup) {
            /* (busy: before the list, the card check, nothing of the game's shows; after it, loading the save, the
               slot rows stay as they were) */
            const int linhas = nat || g_carga_viu_lista;
            const unsigned tbp = c->tex0 & 0x3FFF;
            const float y0 = fminf(v[0].y, v[1].y), y1 = fmaxf(v[0].y, v[1].y);
            if (tbp == 0x3D00 && v[0].x == 0 && v[0].y == 0 && v[1].x >= 640) {
                if (linhas) draw_load_panels(c, prim);
                else { GsContext ctx = *c; ctx.test = 0; ctx.zbuf |= UINT64_C(1) << 32;
                       inventory_gradient(&ctx, prim & ~UINT64_C(0x150), 0, 0, 640, 480, 0x0F1112, 0x060708); }
                return;
            }
            if (!linhas || y1 <= 72.0f || y0 >= 290.0f) return;
        }
    }
    if (type == 6 && ((c->frame >> 16) & 63) == 10) {
        extern int titulo_nativo(void), titulo_saindo(void);
        if (titulo_nativo() || titulo_saindo()) {
            const float x0 = fminf(v[0].x, v[1].x), x1 = fmaxf(v[0].x, v[1].x), y0 = fminf(v[0].y, v[1].y), y1 = fmaxf(v[0].y, v[1].y);
            const unsigned psm = (c->tex0 >> 20) & 63;
            static int lg = -1; if (lg < 0) lg = SDL_getenv("RDA_TITULO_LOG") != NULL;
            if (lg && frame_no % 120 == 0)
                host_log("[titulo-sprite] (%.0f,%.0f)-(%.0f,%.0f) psm %u tbp %04X prim %03llX rgba %d,%d,%d,%d\n", x0, y0, x1, y1, psm, (unsigned)(c->tex0 & 0x3FFF),
                         (unsigned long long)(prim & 0x7FF), v[1].r, v[1].g, v[1].b, v[1].a);
            if (titulo_esconde(x0, y0, x1, y1, psm, c->tex0, prim)) return;
        }
    }
    int fst = (prim >> 8) & 1;
    gt_cnt[type == 6 ? 1 : 2]++;
    batch_for(type, v, count, c, prim);
    if (type != 6 && !gs_replaying) target_draws[c->frame & 511] |= DRAW_GEOMETRY;
    if (type == 3 && (prim & 0x10) && !fst && !gs_replaying)
        target_draws[c->frame & 511] |= DRAW_WORLD;
    if (type == 6) { /* sprite: two corners, attributes from the 2nd vertex */
        const GsVertex *a = &v[0], *b = &v[1];
        {   /* diagnóstico do port: RDA_SONDA_GL=x,y lista os sprites que cobrem o pixel */
            static int px = -2, py; if (px == -2) { const char* e = SDL_getenv("RDA_SONDA_GL"); px = -1; if (e) sscanf(e, "%d,%d", &px, &py); }
            if (px >= 0 && SDL_getenv("RDA_SONDA_PRIM") && (prim & 0x7FF) == strtoul(SDL_getenv("RDA_SONDA_PRIM"), 0, 16))
                host_log("sonda-prim: sprite (%.3f,%.3f)-(%.3f,%.3f) z %.0f frame %016llX xyoff %016llX scissor %016llX test %016llX\n", a->x, a->y, b->x, b->y, b->z,
                         (unsigned long long)c->frame, (unsigned long long)c->xyoffset, (unsigned long long)c->scissor, (unsigned long long)c->test);
            if (px >= 0 && ((a->x <= px + 1 && b->x >= px) || (b->x <= px + 1 && a->x >= px)) && ((a->y <= py + 1 && b->y >= py) || (b->y <= py + 1 && a->y >= py)))
                host_log("sonda: sprite (%.3f,%.3f)-(%.3f,%.3f) uv (%.3f,%.3f)-(%.3f,%.3f) st (%.4f,%.4f)-(%.4f,%.4f) fst %d tex0 %016llX tex1 %016llX clamp %016llX xyoff %016llX\n",
                         a->x, a->y, b->x, b->y, a->u, a->v, b->u, b->v, a->s, a->t, b->s, b->t, fst, (unsigned long long)c->tex0, (unsigned long long)c->tex1, (unsigned long long)c->clamp, (unsigned long long)c->xyoffset);
        }
        GsVertex q[4] = { *a, *b, *a, *b };
        /* The 16:9 projection compresses X by 3/4 in GS space. Correct HUD
           and menu foreground sprites around their panel centers. Context
           2 with fixed UVs identifies the UI, separate from the field
           resolve and the geometry post-processing. */
        extern int gsgl_layout_wide;
        static uint64_t title_frame = UINT64_MAX;
        int title_backdrop = 0;
        if (gsgl_layout_wide && !g_margin_x && ((c->frame >> 16) & 63) == 10 &&
            (prim & 0x356) == 0x356) {
            const unsigned psm = (c->tex0 >> 20) & 63;
            const unsigned tbp = c->tex0 & 0x3fff;
            const float width = fabsf(b->x - a->x), height = fabsf(b->y - a->y);
            /* SLUS-20669 title image, with the copyright text baked in.
               The logo and its flare share the screen center as their anchor. */
            enum { TITLE_BACKGROUND_TBP = 0x3a80, MENU_STATUS_TBP = 0x3f60 };
            if (psm == PSMT8 && tbp == TITLE_BACKGROUND_TBP &&
                a->x == 0.0f && a->y == 0.0f && b->x == 641.0f && b->y == 481.0f) {
                title_frame = frame_no;
                title_backdrop = 1;
                q[0].x = 116.0f;
                q[3].x = 524.0f;
            } else if (title_frame == frame_no && width < 640.0f) {
                q[0].x = 320.0f + (a->x - 320.0f) * 0.75f;
                q[3].x = 320.0f + (b->x - 320.0f) * 0.75f;
            } else if ((psm == PSMT4 && height <= 64.0f && width < 600.0f) ||
                       (psm == PSMT8 && width < 300.0f && height <= 100.0f &&
                        !(tbp == MENU_STATUS_TBP && a->x == 480.0f && a->y == 271.0f))) {
                // The ECG occupies its whole panel and uses separate line geometry.
                // Port: each element keeps its 4:3 proportions around an anchor. A string drawn as several
                // sprites (the ammo counts "1" "0", one sprite per digit) shares the first one's centre, so
                // its pieces stay together instead of each shrinking around its own centre (gaps between
                // them). A long text line off the screen centre (the INFORMATION text, messages) is
                // left-aligned in the game: it keeps its left edge. Everything else keeps its own centre.
                static uint64_t run_frame = UINT64_MAX;
                static float run_y0, run_y1, run_x0, run_end, run_anchor;
                const float x0 = fminf(a->x, b->x), x1 = fmaxf(a->x, b->x);
                const float y0 = fminf(a->y, b->y), y1 = fmaxf(a->y, b->y);
                float anchor;
                if (run_frame == frame_no && y0 == run_y0 && y1 == run_y1 &&
                    ((x0 > run_x0 && x0 <= run_end + height) ||        // the next piece, right after (or overlapping) the previous one
                     (x1 < run_end && x1 >= run_x0 - height)))         // or right before it (the save slots' numbers go right to left)
                    anchor = run_anchor;
                else if (width >= 160.0f && fabsf((x0 + x1) * 0.5f - 320.0f) > 8.0f)
                    anchor = x0;
                else
                    anchor = (x0 + x1) * 0.5f;
                run_frame = frame_no; run_y0 = y0; run_y1 = y1; run_x0 = x0; run_end = x1; run_anchor = anchor;
                q[0].x = anchor + (a->x - anchor) * 0.75f;
                q[3].x = anchor + (b->x - anchor) * 0.75f;
            }
        }
        if (g_margin_x) {
            /* full-width fills (clear, fade) and full-width copies of a render target (frame
               blend, screen effects) cover the widened view; other 2D stays 4:3 */
            float w = (float)(((c->frame >> 16) & 0x3F) * 64), ox, oy;
            int is16, lo_i = a->x <= b->x ? 0 : 1;
            GsVertex* lo = &q[lo_i];
            GsVertex* hi = &q[1 - lo_i];
            int tex = (prim >> 4) & 1;
            if (lo->x <= 0.0f && hi->x >= w &&
                (!tex || (fst && rt_for_texture_tbw(c->tex0 & 0x3FFF, (uint32_t)((c->tex0 >> 14) & 63), (c->tex0 >> 20) & 0x3F, &ox, &oy, &is16)))) {
                if (tex) {
                    float du = (hi->u - lo->u) / (hi->x - lo->x) * g_margin_x;
                    lo->u -= du; hi->u += du;
                }
                lo->x -= g_margin_x; hi->x += g_margin_x;
                q[2].x = q[0].x; q[3].x = q[1].x; q[2].u = q[0].u; q[3].u = q[1].u;
            }
        }
        if (!gs_replaying) menu_item_note(&q[0], &q[3], b, c, prim);
        float sa = fst ? q[0].u : a->s, ta = fst ? a->v : a->t, sb = fst ? q[1].u : b->s, tb = fst ? b->v : b->t;
        if (g_scale > 1.0f && (prim & 0x356) == 0x356 &&
            (c->tex0 & 0x3fff) == 0x3f20 && ((c->tex0 >> 20) & 63) == PSMT4 &&
            a->x == 163.0f && a->y == 209.0f && b->x == 492.0f && b->y == 274.0f) {
            // The opening logo's extra GS coverage column samples atlas padding when upscaled.
            // Trim the redundant column while keeping the texture slope at the visible mark.
            q[3].x -= 1.0f;
            sb -= (sb - sa) / (b->x - a->x);
        }
        float field_end = 0.0f;
        if (fst && (prim & 16)) {
            float trim;
            float phase = field_copy_phase(c, a, b, &trim);
            ta -= phase;
            tb -= phase;
            // The two field taps share the same source edge. Keep upscaled samples
            // inside the active rows even when the underlying target is taller.
            if (trim >= 0.0f) field_end = tb + trim - 0.5f;
            // In a 2D screen, align the blended field tap to the first tap.
            // Preserve the blend state and leave the normal world composition intact.
            unsigned tbp = c->tex0 & 0x3FFF;
            unsigned source_page = tbp >> 5;
            unsigned content = previous_target_draws[source_page] | target_draws[source_page];
            if (ui_filter_enabled() && trim == 1.0f && !(tbp & 31) && (prim & 0x40) && content == DRAW_UI) {
                ta -= 1.0f;
                tb += 1.0f;
                q[3].y += 1.0f;
            }
        }
        if (fst) {   /* the sprite's texel centres, before it is cut into pieces below (they share it: no seams) */
            g_sprite_box[0] = floorf(fminf(sa, sb)) + 0.5f; g_sprite_box[1] = ceilf(fmaxf(sa, sb)) - 0.5f;
            g_sprite_box[2] = floorf(fminf(ta, tb)) + 0.5f; g_sprite_box[3] = ceilf(fmaxf(ta, tb)) - 0.5f;
            if (g_sprite_box[1] < g_sprite_box[0]) g_sprite_box[1] = g_sprite_box[0];
            if (g_sprite_box[3] < g_sprite_box[2]) g_sprite_box[3] = g_sprite_box[2];
        } else memcpy(g_sprite_box, box_livre, sizeof g_sprite_box);
        if (!vcount) batch_field_end = field_end;
        else if (batch_field_end != field_end) batch_field_end = 0.0f;
        if (title_backdrop) {
            // Reflow the dark outer artwork. The center and baked footer use
            // the original pixel aspect, and all three strips meet at the
            // same source coordinates.
            GsVertex edge[4] = { *a, *b, *a, *b };
            const float step = (sb - sa) / 641.0f;
            const float trim = step * 48.0f;
            sb -= step;  // The display scissor exposes 640 of the source's 641 columns.
            edge[3].x = q[0].x;
            push_sprite(edge, b, sa, ta, sa + trim, tb);
            edge[0].x = q[3].x;
            edge[3].x = 640.0f;
            push_sprite(edge, b, sb - trim, ta, sb, tb);
            sa += trim;
            sb -= trim;
        }
        if (g_scale > 1.0f) {
            sprite_axis(&q[0].x, &q[3].x, &sa, &sb);
            sprite_axis(&q[0].y, &q[3].y, &ta, &tb);
        }
        push_sprite(q, b, sa, ta, sb, tb);
        if (!fst) for (int i = 6; i > 0; i--) vbuf[vcount - i].q = b->q;
        return;
    }
    if (type == 3) {
        int iip = (prim >> 3) & 1;
        /* port do Dead Aim: triângulo de área zero (dois vértices iguais ou os três na mesma reta) não desenha
           nenhum pixel no GS. As tiras do jogo têm muitos (vértices repetidos para emendar tiras, e os que o
           VU1 põe no centro da tela ao recortar). Mandados ao OpenGL junto com os outros na mesma chamada, a
           chamada inteira não desenhava nada (medido com consulta de amostras: 0 amostras; os mesmos triângulos
           sem o degenerado: dezenas de milhares). A parede sumia em retângulos ao abrir a mira e aparecia o céu
           desenhado antes dela: o "bug de cores" da mira. Descartados aqui, como o GS faz.
           RDA_MANTER_DEGENERADOS=1 volta ao comportamento antigo (comparação). */
        {   double ar = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
            static int manter = -1; if (manter < 0) manter = SDL_getenv("RDA_MANTER_DEGENERADOS") != NULL;
            if (ar == 0.0 && !manter) return;
        }
        {   /* diagnóstico do port: RDA_SONDA_GL=x,y também para triângulos (caixa envolvente) */
            static int px = -2, py; if (px == -2) { const char* e = SDL_getenv("RDA_SONDA_GL"); px = -1; if (e) sscanf(e, "%d,%d", &px, &py); }
            float x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
            for (int i = 1; i < 3; i++) { if (v[i].x < x0) x0 = v[i].x; if (v[i].x > x1) x1 = v[i].x; if (v[i].y < y0) y0 = v[i].y; if (v[i].y > y1) y1 = v[i].y; }
            if (px >= 0 && x0 <= px + 1 && x1 >= px && y0 <= py + 1 && y1 >= py && x1 - x0 < 300)
                host_log("sonda: tri (%.1f,%.1f)(%.1f,%.1f)(%.1f,%.1f) z %.0f fst %d prim %llX tex0 %016llX frame %016llX zbuf %016llX test %016llX alpha %016llX\n", v[0].x, v[0].y, v[1].x, v[1].y, v[2].x, v[2].y, v[0].z,
                         fst, (unsigned long long)prim, (unsigned long long)c->tex0, (unsigned long long)c->frame, (unsigned long long)c->zbuf, (unsigned long long)c->test, (unsigned long long)c->alpha);
            if (px >= 0 && x0 <= px + 1 && x1 >= px && y0 <= py + 1 && y1 >= py && x1 - x0 < 300 && SDL_getenv("RDA_SONDA_VERT"))
                for (int i = 0; i < 3; i++) host_log("   v%d xyz (%.2f,%.2f,%.0f) stq (%.4f,%.4f,%.6f) rgba %u,%u,%u,%u fog %u\n", i, v[i].x, v[i].y, v[i].z, v[i].s, v[i].t, v[i].q, v[i].r, v[i].g, v[i].b, v[i].a, v[i].f);
        }
        for (int i = 0; i < 3; i++) {
            push_vertex(&v[i], fst);
            if (!iip) { /* flat: color of the last vertex */
                GlVertex* o = &vbuf[vcount - 1];
                const float* u = u8_unit();
                o->r = u[v[2].r]; o->g = u[v[2].g]; o->b = u[v[2].b]; o->a = u[v[2].a];
            }
        }
        return;
    }
    for (int i = 0; i < (type == 0 ? 1 : 2); i++) push_vertex(&v[i], fst);
}

/* native 3D triangles (gs/native.h) -> GL vertices, with the current GS context of PRIM.CTXT */
static void native_to_gl(unsigned int prim, const NativeVertex* v, int n, GlVertex* o)
{
    const GsContext* c = &gs.ctx[(prim >> 9) & 1];
    const float* u = u8_unit();
    float ofx = (float)(c->xyoffset & 0xFFFF) / 16.0f, ofy = (float)((c->xyoffset >> 32) & 0xFFFF) / 16.0f;
    int flat = !((prim >> 3) & 1);
    for (int i = 0; i < n; i += 3)
        for (int k = 0; k < 3; k++, o++) {
            const NativeVertex* p = &v[i + (flat ? 2 : k)];   /* flat shading: colour of the last vertex */
            const NativeVertex* q = &v[i + k];
            o->x = q->x - ofx * q->w; o->y = q->y - ofy * q->w; o->z = q->z; o->w = q->w;
            o->s = q->s; o->t = q->t; o->q = 1.0f;
            o->r = u[p->r]; o->g = u[p->g]; o->b = u[p->b]; o->a = u[p->a];
            o->fog = (float)((int32_t)q->fog & 0xFF);   /* XYZF2 F: FTOI4, low 8 bits */
            o->clip[0] = q->near_d; o->clip[1] = q->far_d;
            memcpy(o->box, box_livre, sizeof o->box);
        }
}

/* GL triangles into the batch: the state is set up once (as for a GS triangle; a flush when
   the batch is full), then the vertices go straight in */
static void gl_triangles(unsigned int prim, const GlVertex* g, int n, int sfirst)
{
    const GsContext* c = &gs.ctx[(prim >> 9) & 1];
    static const GsVertex none[3];   /* (batch_for reads vertices of sprites only) */
    for (int i = 0; i < n;) {
        int k;
        if (i == 0 && batch_native.valid && batch_native.serial == gs_reg_serial && batch_native.epoch == gs_tex_epoch &&
            batch_native.prim == (prim & 0x7F8) && vcount + 6 <= MAX_VERTS) {
            stat_prims++; batch_full_cover = 0;   /* what batch_for does for a primitive of the same state */
        } else {
            target_draws[c->frame & 511] |= DRAW_GEOMETRY;
            if ((prim & 0x110) == 0x10 && !gs_replaying)
                target_draws[c->frame & 511] |= DRAW_WORLD;
            batch_for(3, none, 3, c, (uint64_t)(prim & 0x7F8) | 3);
            batch_native.valid = 1; batch_native.serial = gs_reg_serial; batch_native.epoch = gs_tex_epoch; batch_native.prim = prim & 0x7F8;
        }
        k = (MAX_VERTS - vcount) / 3 * 3;
        if (k > n - i) k = n - i;
        if (sfirst < 0) memcpy(&vbuf[vcount], &g[i], (size_t)k * sizeof(GlVertex));
        else if (nsruns && sruns[nsruns - 1].start + sruns[nsruns - 1].count == vcount &&
                 sruns[nsruns - 1].first + sruns[nsruns - 1].count == sfirst + i) sruns[nsruns - 1].count += k;   /* continues the run */
        else {
            GROW_TO(sruns, (size_t)nsruns + 1, csruns);
            sruns[nsruns++] = (StaticRun){ vcount, k, sfirst + i };
        }
        vcount += k;
        i += k;
    }
    gt_cnt[3] += (uint32_t)n / 3;
}

/* The GL vertices of each native strip as the executed frame drew them, by event: a replay
   draws a strip it does not blend from here instead of clipping and converting it again. */
static GlVertex* ncache; static size_t nncache, cncache;
static int ncache_on_gpu;   /* uploaded to svbo (gs_native_cache_upload) */
static uint32_t (*ncache_at)[2]; static size_t cncache_at;   /* per event: first vertex, count (UINT32_MAX: none) */
void gs_native_cache_begin(size_t nev)
{
    nncache = 0;
    ncache_on_gpu = 0;
    GROW_TO(ncache_at, nev, cncache_at);
    memset(ncache_at, 0xFF, nev * sizeof(*ncache_at));
}

/* draw n triangle vertices; ev >= 0: the executed frame's strip of that event (kept) */
void gs_draw_native(unsigned int prim, const NativeVertex* v, int n, long ev)
{
    static GlVertex tmp[64 * 9];
    GlVertex* o = tmp;
    if (ev >= 0) {
        GROW_TO(ncache, nncache + (size_t)n, cncache);
        o = ncache + nncache;
        ncache_at[ev][0] = (uint32_t)nncache; ncache_at[ev][1] = (uint32_t)n;
        nncache += (size_t)n;
    }
    native_to_gl(prim, v, n, o);
    gl_triangles(prim, o, n, -1);
}

/* replay: draw the executed frame's strip of event ev again; 0 if it was not kept */
int gs_draw_native_cached(unsigned int prim, size_t ev)
{
    if (ev >= cncache_at || ncache_at[ev][0] == UINT32_MAX) return 0;
    if (ncache_at[ev][1]) gl_triangles(prim, ncache + ncache_at[ev][0], (int)ncache_at[ev][1], ncache_on_gpu ? (int)ncache_at[ev][0] : -1);
    return 1;
}

/* executed frame done, replays follow: its native strips to the GPU once */
static void gs_native_cache_upload(void)
{
    if (!nncache || ncache_on_gpu) return;
    glBindBuffer(GL_ARRAY_BUFFER, svbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nncache * sizeof(GlVertex)), ncache, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    ncache_on_gpu = 1;
}

/* ---------------- presentation ---------------- */

/* where the 640x480 display area goes in a ww x wh window: 4:3 pillarboxed, stretched, or
   the whole widened target (dw = 640 + margins wide) for hor+ */
static void display_rect(int ww, int wh, int* vx, int* vy, int* vw, int* vh, float* dw)
{
    *dw = 640.0f;
    *vw = (int)(wh * 4.0f / 3.0f); *vh = wh;
    if (*vw > ww) { *vw = ww; *vh = (int)(ww * 3.0f / 4.0f); }
    if (g_config.aspect == ASPECT_STRETCH) { *vw = ww; *vh = wh; }
    if (g_margin_x) {   /* hor+: the whole widened render target, same pixel aspect as 4:3 */
        float a = (4.0f / 3.0f) * gs_hor_scale();
        *dw = 640.0f + 2.0f * g_margin_x;
        *vw = (int)(wh * a + 0.5f); *vh = wh;
        if (*vw > ww) { *vw = ww; *vh = (int)(ww / a + 0.5f); }
    }
    *vx = (ww - *vw) / 2; *vy = (wh - *vh) / 2;
}

/* window pixel (from the top left) -> the game's 2D screen space (0..640 x 0..480, hor+
   margins outside 0..640); main thread */
void gs_window_to_screen(float px, float py, float* x, float* y)
{
    int ww, wh, vx, vy, vw, vh;
    float dw;
    SDL_GetWindowSizeInPixels(g_window, &ww, &wh);
    display_rect(ww, wh, &vx, &vy, &vw, &vh, &dw);
    *x = vw > 0 ? (px - vx) * dw / vw - (dw - 640.0f) / 2 : 0;
    *y = vh > 0 ? (py - vy) * 480.0f / vh : 0;
}

/* the 640x480 display area of a render-target texture to the window */
static void draw_display(GLuint tex, int rt_vw, int rt_vh, int dith)
{
    int ww, wh;
    SDL_GetWindowSizeInPixels(g_window, &ww, &wh);
    gp_mark(GP_PRESENT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    clip_distances(0);   /* also for the overlay drawn after it */
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, ww, wh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (tex) {
        float dw, dh = 480.0f;
        int vx, vy, vw, vh;
        display_rect(ww, wh, &vx, &vy, &vw, &vh, &dw);
        glViewport(vx, vy, vw, vh);
        dith = !!dith;
        glUseProgram(present_progs[dith]);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        /* a replay target may have been sampled by a draw with TEX1's NEAREST filter */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glUniform1i(up_tex[dith], 0);
        {
            float b, k, ig;
            int on = picture(&b, &k, &ig);
            glUniform4f(up_pic[dith], b, k, ig, on ? 1.0f : 0.0f);
        }
        {
            float x0 = g_margin_x && dw > 640.0f ? 0.0f : (float)g_margin_x;
            float rx = dw * g_scale / vw, ry = dh * g_scale / vh;   /* texels per window pixel */
            int nx = rx > 1.0f ? (int)ceilf(rx) : 1, ny = ry > 1.0f ? (int)ceilf(ry) : 1;
            nx = nx > 8 ? 8 : nx; ny = ny > 8 ? 8 : ny;
            glUniform4f(up_rect[dith], x0 / rt_vw, 0.0f, (x0 + dw) / rt_vw, dh / rt_vh);
            glUniform4f(up_ss[dith], (float)nx, (float)ny, dw / rt_vw / vw / nx, dh / rt_vh / vh / ny);
        }
        glBindVertexArray(present_vao);
        glDrawArrays(0x0005 /* GL_TRIANGLE_STRIP */, 0, 4);
    }
}

static void save_window(const char* dir, const char* kind)
{
    int ww, wh;
    SDL_Surface* sf;
    char path[1024];
    SDL_GetWindowSizeInPixels(g_window, &ww, &wh);
    sf = SDL_CreateSurface(ww, wh, SDL_PIXELFORMAT_ABGR8888);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, ww, wh, GL_RGBA, GL_UNSIGNED_BYTE, sf->pixels);
    SDL_FlipSurface(sf, SDL_FLIP_VERTICAL);
    SDL_snprintf(path, sizeof(path), "%s/%s_%05llu.bmp", dir, kind, (unsigned long long)frame_no);
    SDL_SaveBMP(sf, path);
    SDL_DestroySurface(sf);
}

static int every = 30, from;   /* RECVX_DUMP_EVERY, RECVX_DUMP_FROM (dump_frame) */
static const char* dump_dir;
/* debugging aid: RECVX_DUMP_FRAMES=<dir> saves every 30th presented frame
   (RECVX_DUMP_EVERY=n: every n-th, the in-between and window images too; render targets and
   statistics stay at every 30th; RECVX_DUMP_FROM=n: none before frame n - each dump stalls the GPU) */
static int dump_on(void)
{
    static int checked;
    if (!checked++) {
        const char* e = SDL_getenv("RECVX_DUMP_EVERY");
        dump_dir = SDL_getenv("RECVX_DUMP_FRAMES");
        if (e && SDL_atoi(e) > 0) every = SDL_atoi(e);
        if (SDL_getenv("RECVX_DUMP_FROM")) from = SDL_atoi(SDL_getenv("RECVX_DUMP_FROM"));
    }
    return dump_dir != NULL;
}
static void dump_frame(int interp)
{
    if (!dump_on() || frame_no < (uint64_t)from) return;
    if (frame_no % every == 0 && interp) {   /* the in-between image of a dumped frame */
        save_window(dump_dir, "interp");
    } else if (frame_no % 30 == 0) {
        static uint64_t last_ns;
        uint64_t now = SDL_GetTicksNS();
        unsigned live = 0;
        for (int i = 0; i < MAX_TEX; i++) live += texcache[i].used != 0;   /* (the decoded textures held: a leak shows as growth) */
        host_log("frame %llu: %u prims, %u flushes, %u rt reloads, %u decodes (%u kpx/30f), %.2f ms/frame avg, %u + %d cached GL textures\n", (unsigned long long)frame_no,
                 stat_prims, stat_flushes, stat_reloads, stat_decodes, stat_decode_px / 1000, last_ns ? (now - last_ns) / 30.0 / 1e6 : 0.0, live, ntex_count());
        last_ns = now; stat_reloads = 0; stat_decodes = 0; stat_decode_px = 0;
        for (int r = 0; r < MAX_RT; r++) if (rts[r].used) {
            SDL_Surface* rs = SDL_CreateSurface(rts[r].pw, rts[r].ph, SDL_PIXELFORMAT_ABGR8888);
            char rp[1024];
            glBindFramebuffer(GL_READ_FRAMEBUFFER, rts[r].fbo);
            glReadPixels(0, 0, rts[r].pw, rts[r].ph, GL_RGBA, GL_UNSIGNED_BYTE, rs->pixels);
            SDL_snprintf(rp, sizeof(rp), "%s/rt%u_%05llu.bmp", dump_dir, rts[r].fbp, (unsigned long long)frame_no);
            SDL_SaveBMP(rs, rp);
            SDL_DestroySurface(rs);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        save_window(dump_dir, "frame");
    } else if (frame_no % every == 0 && !interp) {
        save_window(dump_dir, "frame");
    }
}

/* ---------------- frame interpolation: render-target snapshot ---------------- */

static int final_vw, final_vh, final_world;
/* port do Dead Aim: início da área mostrada no alvo (DISPFB.DBX/DBY, em pixels do GS). O tocador de filmes
   desenha o vídeo em x=40 (centrado em 720) e mostra a partir de x=40, y=16; sem isto o filme saía deslocado
   para a direita e com a borda direita cortada. gs.c põe os valores antes de pedir o quadro. */
uint32_t gsgl_disp_dbx, gsgl_disp_dby, gsgl_disp_fbp; int gsgl_disp_h;
static int final_dbx, final_dby;

static void ensure_target(GLuint* tex, GLuint* fbo, int* cw, int* ch, int w, int h)
{
    if (*tex && *cw == w && *ch == h) return;
    if (!*tex) { glGenTextures(1, tex); glGenFramebuffers(1, fbo); }
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
    *cw = w; *ch = h;
}

/* the targets' state after the executed frame (replays draw into shadow[], gs_replay_begin) */
static int rt_snapshot(void)
{
    gs_flush();
    for (int i = 0; i < MAX_RT; i++) {
        rts_snap[i] = rts[i];
        if (rts[i].used && (shadow[i].pw != rts[i].pw || shadow[i].ph != rts[i].ph || !shadow[i].tex)) shadow_ensure(i);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return 1;
}

/* after a replay: the executed frame's targets back; the replay's become the shadows again */
static void rt_restore(void)
{
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* r = &rts[i];
        const RenderTarget* sn = &rts_snap[i];
        if (!sn->used) {   /* created during the replay: lost (recreated from GS memory when next used) */
            if (r->used) { glDeleteTextures(1, &r->tex); glDeleteFramebuffers(1, &r->fbo); fb_forget(); memset(r, 0, sizeof(*r)); }
            continue;
        }
        /* the slot's textures now (the replay's, or another target's if the replay evicted it) */
        if (r->used && r->pw == sn->pw && r->ph == sn->ph) { shadow[i] = (Shadow){ r->tex, r->fbo, r->pw, r->ph }; }
        else {
            if (r->used) { glDeleteTextures(1, &r->tex); glDeleteFramebuffers(1, &r->fbo); fb_forget(); }
            memset(&shadow[i], 0, sizeof(shadow[i]));
        }
        *r = *sn;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* At odd integer scales the centre of a GS pixel is exactly a physical texel centre.
   Resolve those samples on the GPU so readback transfers only the pixels the GS uses. */
static int readback_native(RenderTarget* rt, int x, int y, int w, int h, float* pixels)
{
    typedef void (GLAPIENTRY *GetInteger)(GLenum, GLint*);
    static GetInteger get_integer;
    static int initialized;
    static GLuint fbo, texture;
    static int width, height;
    if (!initialized) {
        get_integer = (GetInteger)SDL_GL_GetProcAddress("glGetIntegerv");
        initialized = 1;
    }
    if (!get_integer) return 0;
    GLint draw, scissor, binding;
    get_integer(0x8CA6 /* GL_DRAW_FRAMEBUFFER_BINDING */, &draw);
    get_integer(GL_SCISSOR_TEST, &scissor);
    get_integer(0x8069 /* GL_TEXTURE_BINDING_2D */, &binding);
    ensure_target(&texture, &fbo, &width, &height, w > width ? w : width, h > height ? h : height);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    int ok = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
        glBlitFramebuffer(x, y, x + (int)(w * g_scale), y + (int)(h * g_scale),
                          0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, pixels);
        if (scissor) glEnable(GL_SCISSOR_TEST);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)binding);
    return ok;
}

static int rt_readback_to_mem(RenderTarget* rt, uint32_t bp, uint32_t bw, uint32_t psm,
                              uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    int sx = (int)((x + g_margin_x) * g_scale), sy = (int)(y * g_scale);
    int sw = (int)(w * g_scale), sh = (int)(h * g_scale);
    if (sx + sw > rt->pw) sw = rt->pw - sx;
    if (sy + sh > rt->ph) sh = rt->ph - sy;
    if (sw <= 0 || sh <= 0) return 0;
    const int scale = (int)g_scale;
    const int resolve = scale > 1 && (scale & 1) && g_scale == scale && sw == w * scale && sh == h * scale;
    float* px = resolve ? malloc((size_t)w * h * 4 * sizeof(float)) : NULL;
    float sampling = g_scale;
    if (px && readback_native(rt, sx, sy, (int)w, (int)h, px)) {
        sw = (int)w;
        sh = (int)h;
        sampling = 1;
    } else {
        free(px);
        px = malloc((size_t)sw * sh * 4 * sizeof(float));
        if (!px) { host_log("gs: no memory to read back %dx%d pixels (StoreImage)\n", sw, sh); return 0; }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(sx, sy, sw, sh, GL_RGBA, GL_FLOAT, px);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }
    for (uint32_t j = 0; j < h; j++)
        for (uint32_t i = 0; i < w; i++) {
            int qx = (int)((i + 0.5f) * sampling), qy = (int)((j + 0.5f) * sampling);
            const float* c;
            uint32_t r, g, b, a;
            if (qx >= sw || qy >= sh) continue;
            c = &px[((size_t)qy * sw + qx) * 4];
#define CL(v, m) (uint32_t)((v) <= 0 ? 0 : (v) * (m) >= 255.0f ? 255 : (v) * (m) + 0.5f)
            r = CL(c[0], 255.0f); g = CL(c[1], 255.0f); b = CL(c[2], 255.0f); a = CL(c[3], 128.0f);
#undef CL
            if (psm_is16(psm)) gs_write_pixel((int)psm, bp, bw, x + i, y + j, (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | (a >= 128 ? 0x8000 : 0));
            else gs_write_pixel((int)psm, bp, bw, x + i, y + j, r | (g << 8) | (b << 16) | (a << 24));
        }
    free(px);
    memory_changed(rt->fbp, rt_page_count(rt));
    return 1;
}

/* StoreImage: copy the requested native GS pixels from the renderer. */
void gs_rt_to_mem(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (w == 0 || h == 0 || (psm != PSMCT32 && psm != PSMCT24 && !psm_is16(psm))) return;
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* rt = &rts[i];
        if (!rt->used || rt->fbp * 32 != bp || rt->fbw != (bw ? bw : 1)) continue;
        gs_flush();
        rt_touch(rt);
        rt_readback_to_mem(rt, bp, bw, psm, x, y, w, h);
        return;
    }
}

/* port do Dead Aim: um efeito vai ler da memória do GS (formato indexado, outro formato de pixel, ...)
   uma área que só a placa desenhou. A memória do GS não tem esse desenho: ler direto dela dava os
   restos de texturas antigas interpretados como cor (blocos e linhas roxas/verdes na tela quando a câmera
   chega perto do personagem). Antes da leitura, o que a placa desenhou ali volta para a memória do GS,
   como no console, onde o desenho e a leitura usam a mesma memória. Chamado dentro do desenho de um lote
   que lê de outro alvo: não esvazia a fila (os lotes daquele alvo já foram desenhados). */
int rt_sinc_para_leitura(uint32_t tbp, uint32_t tw, uint32_t th, uint32_t tpsm)
{
    int n = 0;
    uint32_t bpp = (tpsm == PSMT8 || tpsm == PSMT8H) ? 8 : (tpsm == PSMT4 || tpsm == PSMT4HL || tpsm == PSMT4HH) ? 4 : psm_is16(tpsm) ? 16 : 32;
    uint32_t bytes = tw * th * bpp / 8, ultima = tbp / 32 + (bytes + 8191) / 8192;
    for (int i = 0; i < MAX_RT; i++) {
        RenderTarget* rt = &rts[i];
        uint32_t base = rt->fbp * 32, fim = base + rt_page_count(rt) * 32;
        if (!rt->used || rt->stale || !rt->has_box || rt == cur_rt) continue;
        if (tbp >= fim || ultima * 32 <= base) continue;
        if (!rt_pages_drawn(rt, tbp / 32 > rt->fbp ? tbp / 32 : rt->fbp, ultima)) continue;
        if (rt->psm != PSMCT32 && rt->psm != PSMCT24 && !psm_is16(rt->psm)) continue;
        {
            int x0 = rt->bx0 < 0 ? 0 : rt->bx0, y0 = rt->by0 < 0 ? 0 : rt->by0, x1 = rt->bx1, y1 = rt->by1;
            if (x1 > rt->vw - 2 * g_margin_x - 1) x1 = rt->vw - 2 * g_margin_x - 1;
            if (y1 > rt->vh - 1) y1 = rt->vh - 1;
            if (x1 < x0 || y1 < y0) continue;
            if (!rt_readback_to_mem(rt, base, rt->fbw, rt->psm, (uint32_t)x0, (uint32_t)y0,
                                    (uint32_t)(x1-x0+1), (uint32_t)(y1-y0+1))) continue;
            rt->has_box = 0;   /* a memória do GS espelha o alvo de novo */
            n++;
            { static int k; if (k++ < 20) host_log("gs: leitura de área desenhada pela placa (TBP=%u psm=%u): alvo FBP=%u copiado para a memória do GS\n", tbp, tpsm, rt->fbp); }
        }
    }
    return n;
}

/* StoreRenderTex on the GPU (RECVX_NATIVE_RTEX): GS pixels (0,0)-(w,h) of a render target
   copied at render resolution (margin and scale as in gs_rt_to_mem) into a new texture, 0 if
   there is no such target (transparent black). wide (hor+): GS x w/2 -+ w/2 * gs_hor_scale(),
   the view the game drew with its widened clip volume, into a texture as many times wider
   (the full-screen render texture, drawn back over the widened view) */
static void capture_rt(GLuint* tex, GLuint* fbo, int* cw, int* ch, uint32_t fbp, uint32_t fbw, uint32_t w, uint32_t h, int wide)
{
    RenderTarget* rt = rt_find(fbp, fbw ? fbw : 1);
    float gw = wide && g_margin_x ? w * gs_hor_scale() : (float)w;   /* GS pixels captured across */
    int pw = (int)(gw * g_scale), ph = (int)(h * g_scale);
    gs_flush();
    rt_touch(rt);
    gp_mark(GP_CAPTURE);
    ensure_target(tex, fbo, cw, ch, pw, ph);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);   /* (ensure_target binds it only when it makes it) */
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    if (rt) {
        int sx = (int)((g_margin_x + (w - gw) / 2) * g_scale), sw = pw < rt->pw - sx ? pw : rt->pw - sx, sh = ph < rt->ph ? ph : rt->ph;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
        glBlitFramebuffer(sx, 0, sx + sw, sh, 0, 0, sw, sh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
/* StoreRenderTex's textures are kept for the next ones (a room with a render texture made and
   deleted one of the target's size every frame: at 4x a 16F texture of up to 56 MB, which the
   driver allocated and cleared each time, and a framebuffer). Free again when deleted
   (gs_tex_delete: at the next frame, gs_frame_begin). RECVX_AB bit 16: made and deleted. */
static struct { GLuint tex, fbo; int w, h, state; uint64_t freed; } cpool[8];   /* state: 0 none, 1 handed out, 2 free (since frame_no freed) */
static int cpool_release(GLuint tex)
{
    for (int i = 0; i < 8; i++) if (cpool[i].state == 1 && cpool[i].tex == tex) { cpool[i].state = 2; cpool[i].freed = frame_no; return 1; }
    return 0;
}
/* free textures not taken again for 120 frames (the room left), or all of them (age 0: a new scale
   or margin, none of their sizes comes again) deleted: no peak VRAM kept for the session */
static void cpool_trim(uint64_t age)
{
    for (int i = 0; i < 8; i++)
        if (cpool[i].state == 2 && frame_no - cpool[i].freed >= age) {
            glDeleteTextures(1, &cpool[i].tex); glDeleteFramebuffers(1, &cpool[i].fbo); fb_forget();
            memset(&cpool[i], 0, sizeof(cpool[i]));
        }
}
unsigned int gs_capture_rt(uint32_t fbp, uint32_t fbw, uint32_t w, uint32_t h, int wide)
{
    GLuint tex = 0, fbo = 0;
    int cw = 0, ch = 0, k = -1;
    float gw = wide && g_margin_x ? w * gs_hor_scale() : (float)w;
    int pw = (int)(gw * g_scale), ph = (int)(h * g_scale);   /* (as capture_rt) */
    if (!ab_off(16))
        for (int i = 0; i < 8; i++)   /* a free one of this size, else any free or unused slot */
            if (cpool[i].state != 1 && (k < 0 || (cpool[i].state == 2 && cpool[i].w == pw && cpool[i].h == ph))) k = i;
    if (k >= 0) { tex = cpool[k].tex; fbo = cpool[k].fbo; cw = cpool[k].w; ch = cpool[k].h; }
    capture_rt(&tex, &fbo, &cw, &ch, fbp, fbw, w, h, wide);
    if (k >= 0) { cpool[k] = (typeof(cpool[k])){ tex, fbo, cw, ch, 1, 0 }; return tex; }
    glDeleteFramebuffers(1, &fbo); fb_forget();
    return tex;
}

/* an in-between image's StoreRenderTex (rcap) */
void gs_replay_capture(unsigned int exec_tex, uint32_t fbp, uint32_t fbw, uint32_t w, uint32_t h, int wide)
{
    int k = 0;
    while (k < 2 && rcap[k].live && rcap[k].exec != exec_tex) k++;
    if (!exec_tex || k == 2) return;
    capture_rt(&rcap[k].tex, &rcap[k].fbo, &rcap[k].pw, &rcap[k].ph, fbp, fbw, w, h, wide);
    rcap[k].exec = exec_tex; rcap[k].live = 1;
}

/* Dithering (g_config.dithering), at the start of an executed frame or in-between image: a frame
   with a 3D scene (aa_split found one) draws it without the GS's truncation to whole 8-bit levels
   (V_SMOOTH: rgb only; alpha, which tests compare, stays whole) until gs_scene_aa, and the present
   pass dithers that image (DITH). */
void gs_scene_begin(int scene)
{
    gs_flush();
    memset(world_depth,0,sizeof world_depth);
    scene_smooth = scene && g_config.dithering;
    scene_dith = 0;
}

/* Anti-aliasing (aa.c), where the stream says the frame's 3D is complete (stream.c aa_split):
   the target FBP/FBW filtered into a spare texture, which then becomes the target (the two swap,
   as the replay targets do), so nothing is copied. Executed frames and their replays alike. Then
   Dithering's Deband (aa.c deband_fs) the same way. */
void gs_scene_aa(uint32_t fbp, uint32_t fbw)
{
    static GLuint tex, fbo;
    static int pw, ph;
    extern void aa_apply(int mode, unsigned int src, unsigned int dst_fbo, int w, int h, float scale);
    RenderTarget* rt;
    gs_flush();
    scene_dith = scene_smooth;   /* the 2D on top: whole 8-bit levels again, as the GS writes them */
    scene_smooth = 0;
    if (!(rt = rt_find(fbp, fbw))) return;
    for (int pass = 0; pass < 2; pass++) {
        int mode = pass ? (scene_dith && g_config.dithering == 2 ? 3 : 0) : g_config.anti_aliasing;
        GLuint t, f;
        if (!mode) continue;
        ensure_target(&tex, &fbo, &pw, &ph, rt->pw, rt->ph);
        gp_mark(GP_AA);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        clip_distances(0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, rt->tex);   /* (a draw may have sampled it with TEX1's NEAREST) */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        aa_apply(mode, rt->tex, fbo, rt->pw, rt->ph, g_scale);
        rt->zrow = rt->zrow + 16 < rt->vh ? rt->zrow + 16 : rt->vh;   /* (the filters reach a few rows into the zeros, Deband 12) */
        t = rt->tex; f = rt->fbo;
        rt->tex = tex; rt->fbo = fbo;
        tex = t; fbo = f;
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);   /* the spare keeps no depth (one of another size would cut the filter's output) */
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        fb_forget();
        glBindVertexArray(vao);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
}

/* ---------------- movies (pc/src/movie) ---------------- */

static const char* movie_vs =
    "#version 330 core\n"
    "void main(){\n"
    "  vec2 c = vec2((gl_VertexID & 1) != 0 ? 1.0 : 0.0, (gl_VertexID & 2) != 0 ? 1.0 : 0.0);\n"
    "  gl_Position = vec4(c * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
/* YCbCr (ITU-R BT.601, video range) -> RGB, one fragment per image pixel (row 0 = the top
   row, as uploaded). 4:2:0 chroma as MPEG-2 places it: on the even luma columns, between
   two luma rows; interpolated. Alpha 0x80, as the IPU's output. */
static const char* movie_fs =
    "#version 330 core\n"
    "uniform sampler2D u_y, u_cb, u_cr; out vec4 o;\n"
    "void main(){\n"
    "  vec2 p = gl_FragCoord.xy;\n"
    "  vec2 c = vec2(p.x * 0.5 + 0.25, p.y * 0.5) / vec2(textureSize(u_cb, 0));\n"
    "  float y = (texelFetch(u_y, ivec2(p), 0).r - 16.0 / 255.0) * (255.0 / 219.0);\n"
    "  float cb = (texture(u_cb, c).r - 128.0 / 255.0) * (255.0 / 224.0), cr = (texture(u_cr, c).r - 128.0 / 255.0) * (255.0 / 224.0);\n"
    "  o = vec4(clamp(vec3(y + 1.402 * cr, y - 0.344136 * cb - 0.714136 * cr, y + 1.772 * cb), 0.0, 1.0), 128.0 / 255.0);\n"
    "}\n";

/* Textures at TBP tbp are movie frame index from now until the next executed frame: the
   frame's planes are uploaded once and converted into mv_rgb (512 x 512, the TEX0 size the
   game's sprite uses, image at the top left). Replays bind the same frame again. */
void gs_movie_bind(uint32_t tbp, int index)
{
    static GLuint prog_yuv, planes[3], fbo;
    static int pw, ph;
    static uint32_t shown;
    uint32_t serial;
    int w, h, stride;
    const uint8_t* yuv;
    gs_flush();   /* draws before this sample what was bound before */
    mv_tbp = tbp;
    if (!prog_yuv) {
        prog_yuv = compile(movie_vs, movie_fs);
        glUseProgram(prog_yuv);
        glUniform1i(glGetUniformLocation(prog_yuv, "u_y"), 1);
        glUniform1i(glGetUniformLocation(prog_yuv, "u_cb"), 2);
        glUniform1i(glGetUniformLocation(prog_yuv, "u_cr"), 3);
        glGenTextures(3, planes);
        glGenTextures(1, &mv_rgb);
        glBindTexture(GL_TEXTURE_2D, mv_rgb);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mv_rgb, 0);
    }
    yuv = movie_lock_frame(index, &serial, &w, &h, &stride);
    if (yuv && serial == shown) { movie_unlock_frame(); return; }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    fb_forget();
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    clip_distances(0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (!yuv || w > 512 || h > 512) {   /* nothing decoded: black */
        if (yuv) movie_unlock_frame();
        glClearColor(0, 0, 0, 128.0f / 255.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        shown = 0;
        return;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int i = 0; i < 3; i++) {
        int cw = i ? w / 2 : w, ch = i ? h / 2 : h;
        const uint8_t* src = yuv + (i ? (size_t)stride * h + (size_t)(i - 1) * (stride / 2) * (h / 2) : 0);
        glActiveTexture(GL_TEXTURE0 + 1 + i);
        glBindTexture(GL_TEXTURE_2D, planes[i]);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, i ? stride / 2 : stride);
        if (w != pw || h != ph) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, cw, ch, 0, GL_RED, GL_UNSIGNED_BYTE, src);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cw, ch, GL_RED, GL_UNSIGNED_BYTE, src);
        }
    }
    movie_unlock_frame();
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    pw = w; ph = h; shown = serial;
    glViewport(0, 0, w, h);
    glUseProgram(prog_yuv);
    glBindVertexArray(present_vao);
    glDrawArrays(0x0005 /* GL_TRIANGLE_STRIP */, 0, 4);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(vao);
}


/* ---------------- RDA_GPU_QUADROS=1 (port test aid, 2026-12-06) ----------------
   One line per executed frame in logs/gpu_quadros.csv: QueryPerformanceCounter at the frame's start (the
   same clock as frames.csv), VSync, CPU ms of the render thread for the frame, GPU ms of its commands, how
   long its first command waited in the GPU queue (GPU start - CPU start) and how long after the CPU end the
   GPU finished. Timestamp queries in a ring of 32, read back once available (no stall). */
__declspec(dllimport) int __stdcall QueryPerformanceCounter(long long*);
typedef void (GLAPIENTRY *PFN_GetInteger64v)(GLenum, int64_t*);
static struct { int on; FILE* f; GLuint q[32][2]; long long qpc0[32], qpc1[32], oc0[32], oc1[32], ac0[32][5], ac1[32][5]; int nc0[32][5], nc1[32][5]; int64_t gl0[32]; unsigned long vs[32]; int used[32], slot;
                PFN_QueryCounter counter; PFN_GetQueryObjectui64v get64; PFN_GetQueryObjectiv geti; PFN_GetInteger64v get_i64; } gq;
static void gq_collect(int s, int wait)
{
    GLint avail = 1; uint64_t t0, t1; extern long long g_qpc_freq_gq;
    if (!gq.used[s]) return;
    if (!wait) gq.geti(gq.q[s][1], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (!avail) return;
    gq.get64(gq.q[s][0], GL_QUERY_RESULT, &t0); gq.get64(gq.q[s][1], GL_QUERY_RESULT, &t1);
    {
        const double cpu = (gq.qpc1[s] - gq.qpc0[s]) * 1000.0 / (double)g_qpc_freq_gq;
        fprintf(gq.f, "%lld,%lu,%.3f,%.3f,%.3f,%.3f,%.3f", gq.qpc0[s], gq.vs[s], cpu, (t1 - t0) / 1e6, ((int64_t)t0 - gq.gl0[s]) / 1e6, ((int64_t)t1 - gq.gl0[s]) / 1e6 - cpu,
                (gq.oc1[s] - gq.oc0[s]) * 1000.0 / (double)g_qpc_freq_gq);
        for (int k = 0; k < 5; k++) fprintf(gq.f, ",%.3f,%d", (gq.ac1[s][k] - gq.ac0[s][k]) * 1000.0 / (double)g_qpc_freq_gq, gq.nc1[s][k] - gq.nc0[s][k]);
        fputc('\n', gq.f);
    }
    gq.used[s] = 0;
}
long long g_qpc_freq_gq = 1;
static long long gq_ac[5]; static int gq_nc[5];
static int gq_ligado(void) { return gq.on; }
long long gq_t0(void) { long long t = 0; if (gq.on) QueryPerformanceCounter(&t); return t; }
void gq_acc(int k, long long t0) { long long t; if (!t0) return; QueryPerformanceCounter(&t); gq_ac[k] += t - t0; gq_nc[k]++; }
long long g_gs_ocioso;   /* QPC ticks the render thread spent waiting for the game (gs_thread.c) */
static void gq_begin(void)
{
    static int init;
    if (!init++) {
        __declspec(dllimport) int __stdcall QueryPerformanceFrequency(long long*);
        if (!SDL_getenv("RDA_GPU_QUADROS")) return;
        gq.counter = (PFN_QueryCounter)SDL_GL_GetProcAddress("glQueryCounter");
        gq.get64 = (PFN_GetQueryObjectui64v)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
        gq.geti = (PFN_GetQueryObjectiv)SDL_GL_GetProcAddress("glGetQueryObjectiv");
        gq.get_i64 = (PFN_GetInteger64v)SDL_GL_GetProcAddress("glGetInteger64v");
        PFN_GenQueries gen = (PFN_GenQueries)SDL_GL_GetProcAddress("glGenQueries");
        gq.f = fopen("logs/gpu_quadros.csv", "w");
        if (!gq.counter || !gq.get64 || !gq.geti || !gq.get_i64 || !gen || !gq.f) return;
        for (int i = 0; i < 32; i++) gen(2, gq.q[i]);
        QueryPerformanceFrequency(&g_qpc_freq_gq);
        fprintf(gq.f, "frequency,%lld\nqpc,vsync,cpu_ms,gpu_ms,fila_ms,fim_apos_cpu_ms,ocioso_ms,rt_load_ms,n,texcache_ms,n,ntex_decode_ms,n,hdpack_ms,n,upload_ms,n\n", g_qpc_freq_gq);
        gq.on = 1;
    }
    if (!gq.on) return;
    gq_collect(gq.slot, 1);   /* 32 frames ago: long done */
    gq.get_i64(GL_TIMESTAMP, &gq.gl0[gq.slot]);
    gq.counter(gq.q[gq.slot][0], GL_TIMESTAMP);
    QueryPerformanceCounter(&gq.qpc0[gq.slot]);
    { extern long long g_gs_ocioso; gq.oc0[gq.slot] = g_gs_ocioso; }
    memcpy(gq.ac0[gq.slot], gq_ac, sizeof gq_ac); memcpy(gq.nc0[gq.slot], gq_nc, sizeof gq_nc);
    { extern unsigned long g_vsync_count; gq.vs[gq.slot] = g_vsync_count; }
}
static void gq_end(void)
{
    if (!gq.on) return;
    gq.counter(gq.q[gq.slot][1], GL_TIMESTAMP);
    QueryPerformanceCounter(&gq.qpc1[gq.slot]);
    { extern long long g_gs_ocioso; gq.oc1[gq.slot] = g_gs_ocioso; }
    memcpy(gq.ac1[gq.slot], gq_ac, sizeof gq_ac); memcpy(gq.nc1[gq.slot], gq_nc, sizeof gq_nc);
    gq.used[gq.slot] = 1;
    gq.slot = (gq.slot + 1) & 31;
    for (int i = 1; i < 16; i++) gq_collect((gq.slot + i) & 31, 0);
    if ((gq.slot & 15) == 0) fflush(gq.f);
}

/* ---------------- presentation (render thread) ---------------- */

static int snapshot_valid, final_dumped, interp_dumped;

static void port_drs_inicio(void);   /* port's dynamic resolution, below gpu_fence_set */
/* frame boundary: resolution / widescreen changes are applied between frames */
void gs_frame_begin(void)
{
    gq_begin();
    port_drs_inicio();
    gt_exec_begin();
    menu_items_publish();
    memcpy(previous_target_draws, target_draws, sizeof target_draws);
    memset(target_draws, 0, sizeof target_draws);
    if (++memo_gen == 0) memo_gen = 1;   /* resources of the frame about to execute */
    if (ndoomed) {
        size_t n = 0;
        for (size_t i = 0; i < ndoomed; i++) { hdpack_forget(doomed[i]); if (!cpool_release(doomed[i])) doomed[n++] = doomed[i]; }
        if (n) glDeleteTextures((GLsizei)n, doomed);
        ndoomed = 0;
    }
    for (size_t i = 0; i < nd8; i++) { hdpack_forget(d8[i].tex); p8_put(d8[i].tex, d8[i].w, d8[i].h); }
    nd8 = 0;
    cpool_trim(120);
    nreloads = 0;
    mv_tbp = UINT32_MAX;   /* a movie frame binds it again (EV_MOVIE) */
    snapshot_valid = 0;   /* no replays of the previous frame while this one is half executed (download) */
    memset(first, 0, sizeof(first));
    gs_set_scale(gs_wanted_scale());
    gs_update_widescreen();
    /* ponytail: only the display target gets a start copy. Every other target is cleared or
       fully redrawn each frame before it is read (FBP 0 and depth by the libgraph clear after
       the swap, 380 by Ps2ShadowStart, 476 by PS2_Render_Tex_Sub). A target that kept pixels
       across frames would need its own start copy (or a full rt_snapshot here). */
    start_valid = 0;
    if (g_config.interpolate && rtstart_enabled()) {
        RenderTarget* rt = rt_find(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10);
        if (rt && fin_fresh && fin_fbp == rt->fbp && fin_fbw == rt->fbw && img[fin].pw == rt->pw && img[fin].ph == rt->ph) sti = fin;
        else if (rt) {
            sti = fin ^ 1;   /* img[fin] may still be presented (a partial frame) */
            ensure_target(&img[sti].tex, &img[sti].fbo, &img[sti].pw, &img[sti].ph, rt->pw, rt->ph);
            gp_mark(GP_REPLAY_START);
            copy_target(rt->tex, img[sti].tex, rt->fbo, img[sti].fbo, rt->pw, rt->ph);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        if (rt) { start_fbp = rt->fbp; start_fbw = rt->fbw; start_valid = 1; }
    }
    fin_fresh = 0;
}

/* fences after the GPU work last handed over (executed frames, presented images), newest last */
static GLsync gpu_fence[2];
/* RECVX_TEST_GPU="exec_ms:replay_ms" (test aid): a model of a slow GPU for the pacing; each executed frame and each
   in-between image takes that long on a virtual GPU that works through them in order, and gs_gpu_ready asks it
   instead of the real fences (which are kept as they are) */
static double vgpu_exec = -1, vgpu_replay;
static uint64_t vgpu_done[2], vgpu_tail;
static void vgpu_push(double ms)
{
    uint64_t now = SDL_GetTicksNS();
    vgpu_tail = (vgpu_tail > now ? vgpu_tail : now) + (uint64_t)(ms * 1e6);
    vgpu_done[0] = vgpu_done[1];
    vgpu_done[1] = vgpu_tail;
}
static void gpu_fence_set_kind(int kind)   /* 0 executed frame, 1 in-between image, 2 executed image presented */
{
    if (vgpu_exec < 0) {
        const char* e = SDL_getenv("RECVX_TEST_GPU");
        vgpu_exec = 0;
        if (e) { vgpu_exec = SDL_atof(e); vgpu_replay = SDL_strchr(e, ':') ? SDL_atof(SDL_strchr(e, ':') + 1) : vgpu_exec; }
    }
    if (vgpu_exec > 0) vgpu_push(kind == 0 ? vgpu_exec : kind == 1 ? vgpu_replay : 0.3);
    if (gpu_fence[0]) glDeleteSync(gpu_fence[0]);
    gpu_fence[0] = gpu_fence[1];
    gpu_fence[1] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}
#define gpu_fence_set() gpu_fence_set_kind(0)

/* ---------------- port: dynamic resolution (2026-12-10, public issue #17: RX 550) ----------------
   When the GPU cannot keep up, the render thread blocks in the driver, the game thread waits for it and the
   game's own frames take 2 VSyncs (slow motion and stutter, not just a lower frame rate). Measure how long after
   the CPU started a frame the GPU started on it: a GPU timestamp at the frame's start against the GPU clock read
   at that moment (glGetInteger64v(GL_TIMESTAMP)), the work of earlier frames still queued. With room to spare
   that is 0-2 ms; a GPU that is behind shows 10-20 ms (its queue is full). Down one step of internal resolution after 2 seconds in which most frames
   were late, or sooner for bursts with repeated losses and a backed-up queue. Back up after a quiet stretch,
   which doubles (15 s .. 4 min) each time the higher scale proves too
   heavy within 10 s. The configured scale is the ceiling. rda.ini resolucao_dinamica=0 turns it off (ini,
   gsgl_cfg_drs). RDA_GPU_LENTA=N (test aid): N extra copies of the displayed image each frame, a weak GPU whose
   cost grows with the internal resolution like the real one. */
volatile int gsgl_cfg_drs = 1;
volatile unsigned long g_logica_lenta;   /* ee_rt.c: logic frames that took 2+ VSyncs (the game lost a frame) */
extern unsigned long g_gs_frames_skipped;   /* gs_thread.c: frames not drawn (the render thread was behind) */
typedef void (GLAPIENTRY *PFN_GetInteger64v_drs)(GLenum, int64_t*);
static struct {
    int init, ok; PFN_QueryCounter counter; PFN_GetQueryObjectui64v get64; PFN_GetQueryObjectiv geti; PFN_GetInteger64v_drs now;
    GLuint q[16]; int64_t cpu[16]; int used[16], slot;
    int n, late, late_run, severe_run, over, quiet, wait_s, lenta; uint64_t t0, last_up; double sum, worst; unsigned long lentas0, pulos0;
} pd;
static void port_drs_colhe(int s)
{
    GLint avail = 1; uint64_t t;
    if (!pd.used[s]) return;
    pd.geti(pd.q[s], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (!avail) return;
    pd.get64(pd.q[s], GL_QUERY_RESULT, &t);
    pd.used[s] = 0;
    {
        const double ms = ((int64_t)t - pd.cpu[s]) / 1e6;
        pd.n++; pd.sum += ms; if (ms > pd.worst) pd.worst = ms;
        if (ms > 8.0) { pd.late++; pd.late_run++; } else pd.late_run = 0;
        if (ms > 24.0) pd.severe_run++; else pd.severe_run = 0;
    }
}
static void port_drs_lenta(void)
{   /* RDA_GPU_LENTA: extra GPU work proportional to the pixel count */
    static GLuint tex, fbo; static int tw, th;
    RenderTarget* rt;
    if (pd.lenta <= 0 || !(rt = rt_find(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10))) return;
    ensure_target(&tex, &fbo, &tw, &th, rt->pw, rt->ph);
    for (int i = 0; i < pd.lenta; i++) copy_target(rt->tex, tex, rt->fbo, fbo, rt->pw, rt->ph);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
static void port_drs_fim(void);
static void port_drs_inicio(void)
{   /* gs_frame_begin: the queue the frame starts behind */
    if (!pd.ok || !gsgl_cfg_drs) return;
    /* Consume oldest first. Never wait for telemetry or reuse a busy query. */
    for (int i = 0; i < 16; i++) {
        int slot = (pd.slot + i) & 15;
        port_drs_colhe(slot);
        if (pd.used[slot]) break;
    }
    if (pd.used[pd.slot]) return;
    pd.now(GL_TIMESTAMP, &pd.cpu[pd.slot]);
    pd.counter(pd.q[pd.slot], GL_TIMESTAMP);
    glFlush();   /* else the timestamp waits in the driver's command buffer until it fills (a movie frame: 14 ms "late") */
    pd.used[pd.slot] = 1; pd.slot = (pd.slot + 1) & 15;
}
static void port_drs_fim(void)
{
    uint64_t now;
    if (!pd.init) {
        const char* e = SDL_getenv("RDA_GPU_LENTA");
        pd.init = 1; pd.lenta = e ? SDL_atoi(e) : 0; pd.wait_s = 15;
        pd.counter = (PFN_QueryCounter)SDL_GL_GetProcAddress("glQueryCounter");
        pd.get64 = (PFN_GetQueryObjectui64v)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
        pd.geti = (PFN_GetQueryObjectiv)SDL_GL_GetProcAddress("glGetQueryObjectiv");
        pd.now = (PFN_GetInteger64v_drs)SDL_GL_GetProcAddress("glGetInteger64v");
        {
            PFN_GenQueries gen = (PFN_GenQueries)SDL_GL_GetProcAddress("glGenQueries");
            pd.ok = pd.counter && pd.get64 && pd.geti && pd.now && gen;
            if (pd.ok) gen(16, pd.q);
        }
        if (pd.lenta > 0) host_log("gs: RDA_GPU_LENTA=%d (GPU lenta simulada)\n", pd.lenta);
    }
    port_drs_lenta();
    if (!pd.ok || !gsgl_cfg_drs) { port_drs_teto = 8; pd.t0 = 0; pd.over = pd.quiet = 0; return; }
    now = SDL_GetTicksNS();
    if (!pd.t0) {
        pd.lentas0 = __atomic_load_n(&g_logica_lenta, __ATOMIC_RELAXED); pd.pulos0 = g_gs_frames_skipped;
        pd.t0 = now; pd.n = pd.late = pd.late_run = pd.severe_run = 0; pd.sum = pd.worst = 0; return;
    }
    if (now - pd.t0 < 180000000ull) return;
    {
        const int cur = (int)g_scale, top = g_config.scale > 0 ? g_config.scale : cur;
        /* late: most frames started behind a full GPU queue AND the game lost frames because of it (slow logic frames
           or frames not drawn). The queue alone is not enough: at the logos and in movies it also reads high with an
           idle, down-clocked GPU, and there nothing is lost. */
        const unsigned long lentas = __atomic_load_n(&g_logica_lenta, __ATOMIC_RELAXED), pulos = g_gs_frames_skipped;
        const unsigned long perdas = (lentas - pd.lentas0) + (pulos - pd.pulos0);
        /* Keep the full second for ordinary load and recovery. A single hitch or
           a busy queue without missed frames must never trigger the fast path. */
        /* A room change may fall in the middle of a quiet sampling window. */
        const int burst = cur > 1 && pd.n >= 6 && perdas >= 3 &&
                          (pd.late_run >= 6 || pd.late * 4 >= pd.n * 3);
        if (!burst && now - pd.t0 < 1000000000ull) return;
        const int late = pd.n >= 12 && pd.late * 2 > pd.n && perdas >= 3;
        pd.lentas0 = lentas; pd.pulos0 = pulos;
        const int quiet = !perdas && pd.n >= 20 && pd.late * 20 <= pd.n && pd.sum / pd.n < 2.0;
        if (SDL_getenv("RDA_DRS_LOG")) host_log("gs: drs %dx: fila %d de %d atrasados, média %.1f, pior %.1f, perdas %lu\n", cur, pd.late, pd.n, pd.n ? pd.sum / pd.n : 0.0, pd.worst, perdas);
        if (late) { pd.quiet = 0; pd.over++; } else { pd.over = 0; pd.quiet = quiet ? pd.quiet + 1 : 0; }
        if ((burst || pd.over >= 2) && cur > 1) {
            if (pd.last_up && now - pd.last_up < 10000000000ull) { pd.wait_s = pd.wait_s * 2 > 240 ? 240 : pd.wait_s * 2; }
            /* Avoid resampling every render target twice in a burst. Keep 2x
               as the floor for a double step and require consecutive GPU stalls. */
            const int next = cur >= 4 && burst && pd.severe_run >= 5 ? cur - 2 : cur - 1;
            port_drs_teto = next; pd.over = 0; pd.quiet = 0;
            host_log("gs: resolução dinâmica %dx -> %dx (GPU atrasada: %d de %d quadros, fila média %.1f ms, pior %.1f ms; %lu quadros perdidos)\n",
                     cur, next, pd.late, pd.n, pd.sum / pd.n, pd.worst, perdas);
        } else if (cur < top && pd.quiet >= pd.wait_s) {
            port_drs_teto = cur + 1; pd.quiet = 0; pd.last_up = now;
            host_log("gs: resolução dinâmica %dx -> %dx (GPU folgada há %d s)\n", cur, cur + 1, pd.wait_s);
        }
        if (port_drs_teto >= top) port_drs_teto = 8;   /* at the ceiling: the configured scale applies as is */
    }
    pd.t0 = now; pd.n = pd.late = pd.late_run = pd.severe_run = 0; pd.sum = pd.worst = 0;
}

/* the GPU has at most the last executed frame or image left to do (waiting up to wait_ns): one
   more in-between image keeps it busy without queueing replays behind each other */
int gs_gpu_ready(uint64_t wait_ns)
{
    if (vgpu_exec > 0) {   /* RECVX_TEST_GPU */
        uint64_t now = SDL_GetTicksNS();
        if (vgpu_done[0] > now + wait_ns) { SDL_DelayPrecise(wait_ns); return 0; }
        if (vgpu_done[0] > now) SDL_DelayPrecise(vgpu_done[0] - now);
        vgpu_done[0] = 0;
        return 1;
    }
    if (gpu_fence[0] && glClientWaitSync(gpu_fence[0], GL_SYNC_FLUSH_COMMANDS_BIT, wait_ns) == GL_TIMEOUT_EXPIRED) return 0;
    if (gpu_fence[0]) glDeleteSync(gpu_fence[0]);
    gpu_fence[0] = NULL;
    return 1;
}

/* a game frame was executed: keep its image; with interpolation, snapshot the render
   targets so in-between replays can be undone */
void gs_frame_executed(int interpolate, int direct_present)
{
    RenderTarget* rt;
    gs_flush();
    static int check_errors = -1;
    if (check_errors < 0) check_errors = SDL_getenv("RDA_GL_CHECK") != NULL;
    if (check_errors && !(frame_no & 63)) {   /* every 64th frame: glGetError waits for the driver thread (Mesa glthread),
                                 which cost ~0.2 ms per flush (250 ms a frame at 1,200 flushes); errors stay set until read */
        GLenum e = glGetError();
        static int nerr;
        if (e && nerr++ < 10) host_log("gl error 0x%x in frames %llu..%llu\n", e, (unsigned long long)(frame_no > 63 ? frame_no - 63 : 1), (unsigned long long)frame_no + 1);
    }
    frame_no++;
    if (frame_no > 150 && frame_no <= 240) warm_room_textures();
    if (frame_no == 150) pools_aquece();   /* port do Dead Aim: nos logos, com resolução e margens já definidas */
    rt = rt_find(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10);
    final_world = rt && (target_draws[rt->fbp] & DRAW_WORLD);
    disp_end = rt ? (int)(rt - rts) : -1;
    snapshot_valid = 0;
    direct_final_fbo = 0;
    final_dumped = interp_dumped = 0;
    if (rt && direct_present && !interpolate && !g_config.interpolate && !dump_on()) {
        // The bridge blits before starting the next frame. No intermediate full-size snapshot is needed.
        direct_final_fbo = rt->fbo;
        final_vw = rt->vw; final_vh = rt->vh;
        final_dbx = (int)gsgl_disp_dbx; final_dby = (int)gsgl_disp_dby;
    } else if (rt) {
        if (start_valid && sti == fin) fin ^= 1;   /* the start image stays for the replays */
        ensure_target(&img[fin].tex, &img[fin].fbo, &img[fin].pw, &img[fin].ph, rt->pw, rt->ph);
        gp_mark(GP_FINAL_COPY);
        copy_target(rt->tex, img[fin].tex, rt->fbo, img[fin].fbo, rt->pw, rt->ph);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        fin_fresh = 1; fin_fbp = rt->fbp; fin_fbw = rt->fbw;
        final_vw = rt->vw; final_vh = rt->vh;
        final_dbx = (int)gsgl_disp_dbx; final_dby = (int)gsgl_disp_dby;
        img[fin].dith = scene_dith;
        if (dump_on()) { draw_display(img[fin].tex, final_vw, final_vh, img[fin].dith); dump_frame(0); }   /* RECVX_DUMP_FRAMES: the real image */
        final_dumped = 1;
        if (interpolate) { gp_mark(GP_OTHER); snapshot_valid = rt_snapshot(); gs_native_cache_upload(); }
    } else {
        final_vw = 0;
    }
    {   /* diagnóstico: só quadros de jogo de verdade (cena cheia) contam; no 120º grava os quadros seguintes */
        static int n;
        if (g_conflito_quadro && stat_prims > 2000 && (++n == 1 || n == 120)) {
            host_log("gs: leitura de alvo FBP=%u sobrescrito em parte sem fonte compatível (quadro %d)\n", g_conflito_fbp, n);
            if (n == 120 && gsgl_ao_ler_misturado) gsgl_ao_ler_misturado();
        }
        g_conflito_quadro = 0;
    }
    stat_prims_tot += stat_prims; stat_flushes_tot += stat_flushes;
    stat_prims = stat_flushes = 0;
    port_drs_fim();
    aq_flush();
    gpu_fence_set();
    gq_end();
    gt_exec_end();
}

/* debugging aid: RECVX_DUMP_FRAMES with RECVX_DUMP_OVERLAY=1 also saves every 30th (RECVX_DUMP_EVERY) presented
   frame as shown, with the overlay (name tags, windows): win_<frame>.bmp */
static void dump_window(void)
{
    static const char* dir; static int checked; static uint64_t last;
    if (!checked++) dir = SDL_getenv("RECVX_DUMP_OVERLAY") ? SDL_getenv("RECVX_DUMP_FRAMES") : NULL;
    if (!dir || frame_no % every || frame_no < (uint64_t)from || frame_no == last) return;
    last = frame_no;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    save_window(dir, "win");
}

/* RECVX_REPLAY_CHECK=1: replay the executed frame at t = 1, which must reproduce it, and
   compare (replay_check.c); everything is restored, the shown image is unaffected */
void gs_replay_check(const struct Frame* cur)
{
    extern void replay_check_compare(uint64_t frame, uint8_t* exec, uint8_t* replay, int w, int h);
    RenderTarget* rt;
    uint8_t *a, *b;
    int w = img[fin].pw, h = final_vh ? img[fin].ph * 480 / final_vh : 0;   /* the displayed 480 lines */
    if (!snapshot_valid || !final_vw) return;
    a = malloc((size_t)w * h * 4); b = calloc((size_t)w * h, 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, img[fin].fbo);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, a);
    stream_replay(cur, 1.0f);
    rt = rt_find(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10);
    if (rt) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
        glReadPixels(0, 0, rt->pw < w ? rt->pw : w, rt->ph < h ? rt->ph : h, GL_RGBA, GL_UNSIGNED_BYTE, b);   /* ponytail: assumes same size (scale fixed within a frame) */
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    rt_restore();
    replay_check_compare(frame_no, a, b, w, h);
    free(a); free(b);
}

/* show the frame at position t between the previous and the executed frame (t >= 1 or no
   replay: the frame itself); returns how long the buffer swap blocked (ns) */
uint64_t gs_present(const struct Frame* cur, float t)
{
    uint64_t swap;
    int inbetween = cur && snapshot_valid && t < 1.0f;
    prof_push(PROF_PRESENT);
    gt_present_begin();
    gp.phase = inbetween ? 1 : 2;
    if (inbetween) {
        RenderTarget* rt;
        stream_replay(cur, t);
        gt_mark(GT_RD);
        rt = rt_find(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10);
        draw_display(rt ? rt->tex : 0, rt ? rt->vw : 640, rt ? rt->vh : 512, scene_dith);
        gp_mark(GP_OVERLAY);
        overlay_render();
        if (!interp_dumped) { dump_frame(1); interp_dumped = 1; }
        gt_mark(GT_DD);
        rt_restore();
    } else {
        draw_display(final_vw ? img[fin].tex : 0, final_vw ? final_vw : 640, final_vw ? final_vh : 512, final_vw && img[fin].dith);
        gp_mark(GP_OVERLAY);
        overlay_render();
        if (!final_dumped) { dump_frame(0); final_dumped = 1; }
        dump_window();
    }
    gt_present_end(inbetween);
    gpu_fence_set_kind(inbetween ? 1 : 2);   /* before the swap: the image's own work, not the presentation queue */
    swap = SDL_GetTicksNS();
    SDL_GL_SwapWindow(g_window);
    swap = SDL_GetTicksNS() - swap;
    prof_pop();
    return swap;
}

/* The world stops near GS x=4 and x=636, leaving the backdrop exposed in TV overscan.
   Expand only the outer 60 GS columns in forward order. The central 520
   columns stay pixel aligned. Menus and movies use the full source. */
static int scanout_edge(int w, int scale)
{
    return final_world && !g_margin_x && w == 640 ? 5 * scale : 0;
}

/* the display offset in target pixels, kept inside the target (W x H GS pixels shown from it) */
static void disp_ofs(int W, int H, int s, int* x0, int* y0)
{
    int dx = final_dbx, dy = final_dby;
    if (dx + W > final_vw - 2 * g_margin_x) dx = final_vw - 2 * g_margin_x - W;
    if (dy + H > final_vh) dy = final_vh - H;
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    *x0 += dx * s; *y0 = dy * s;
}

static void blit_scanout(GLuint source, GLuint dest, int x0, int y0, int w, int h, int edge)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dest);
    glDisable(GL_SCISSOR_TEST);
    const int band = edge * 12;
    glBlitFramebuffer(x0 + band, y0, x0 + w - band, y0 + h, band, 0, w - band, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (edge) {
        glBlitFramebuffer(x0 + edge, y0, x0 + band, y0 + h, 0, 0, band, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBlitFramebuffer(x0 + w - band, y0, x0 + w - edge, y0 + h, w - band, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
}

/* port do Dead Aim: a imagem final do quadro executado (área W x H da tela, em pixels do GS, vezes a
   resolução interna) lida da placa, linha de cima primeiro, 8 bits por canal (R no byte baixo).
   Devolve a escala usada (0: não havia imagem). */
int gsgl_live_ready(void) { return snapshot_valid && final_world; }
int gsgl_blit_depth(unsigned dst, int W, int H)
{
    RenderTarget* rt=rt_find(gs.disp_fbp,gs.disp_fbw ? gs.disp_fbw : 10);
    if (!rt || !final_vw) return 0;
    int s=(int)(g_scale+0.5f), x=(int)(g_margin_x*g_scale), y=0;
    disp_ofs(W,H,s,&x,&y);
    static GLuint reader;
    unsigned i=rt->fbp&511,slot=world_depth[i].slot;
    GLuint ztex=world_depth[i].tex;
    if(!ztex || dz[slot].tex!=ztex || dz[slot].zbp!=world_depth[i].zbp ||
       x<0 || y<0 || x+W*s>dz[slot].pw || y+H*s>dz[slot].ph) return 0;
    if(!reader) glGenFramebuffers(1,&reader);
    glBindFramebuffer(GL_FRAMEBUFFER,reader);
    extern void GLAPIENTRY glDrawBuffer(GLenum mode);
    extern void GLAPIENTRY glReadBuffer(GLenum mode);
    glDrawBuffer(0); glReadBuffer(0); // GL_NONE on a depth-only FBO
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,ztex,0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,dst);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(x,y,x+W*s,y+H*s,0,0,W*s,H*s,GL_DEPTH_BUFFER_BIT,GL_NEAREST);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,0,0);
    glBindFramebuffer(GL_FRAMEBUFFER,0);
    return 1;
}

int gsgl_blit_final(unsigned int dst_fbo, int W, int H);
int gsgl_le_final(uint32_t* out, int W, int H, int bgra)
{
    int s, x0, y0;
    if (!final_vw || !img[fin].fbo) return 0;
    s = (int)(g_scale + 0.5f); if (s < 1) s = 1;
    x0 = (int)(g_margin_x * g_scale);
    disp_ofs(W, H, s, &x0, &y0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, img[fin].fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(x0, y0, W * s, H * s, bgra ? 0x80E1 /* GL_BGRA */ : GL_RGBA, GL_UNSIGNED_BYTE, out);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    const int edge = scanout_edge(W, s), width = W * s;
    /* Readback uses the same linear sampling at pixel centres as the blit.
       Walk inward so neither side overwrites a source pixel still needed. */
    for (int y = 0; y < H * s; ++y) {
        uint32_t* row = out + (size_t)y * width;
        for (int x = 0; x < edge * 12; ++x) {
            const int u = edge * 24 + x * 22 - 1, i = u / 24, f = u % 24;
            for (int side = 0; side < 2; ++side) {
                const int j = side ? width-1-i : i;
                const uint32_t a = row[j], b = row[j + (side ? -1 : 1)];
                uint32_t color = 0xff000000u;
                for (int k = 0; k < 24; k += 8)
                    color |= ((((a>>k)&255)*(24-f) + ((b>>k)&255)*f + 12)/24) << k;
                row[side ? width-1-x : x] = color;
            }
        }
        for (int x = edge*12; x < width-edge*12; ++x) row[x] |= 0xff000000u;
    }
    return s;
}

/* port do Dead Aim: a imagem final copiada (na placa, sem passar pela memória do PC) para o framebuffer
   dst_fbo, que a janela mostra direto (contextos OpenGL compartilhados). Devolve a escala (0: sem imagem). */
int gsgl_blit_final(unsigned int dst_fbo, int W, int H)
{
    int s, x0, y0;
    GLuint source = direct_final_fbo ? direct_final_fbo : img[fin].fbo;
    if (!final_vw || !source) return 0;
    s = (int)(g_scale + 0.5f); if (s < 1) s = 1;
    x0 = (int)(g_margin_x * g_scale);
    disp_ofs(W, H, s, &x0, &y0);
    blit_scanout(source, dst_fbo, x0, y0, W * s, H * s, scanout_edge(W, s));
    return s;
}

/* port do Dead Aim (quadros intermediários): ao fim de um replay, a área de tela do alvo exibido vai para
   dst_fbo e os alvos do quadro executado voltam. Devolve a escala (0: sem imagem). */
int gsgl_replay_fim(unsigned int dst_fbo, int W, int H)
{
    RenderTarget* rt;
    int s = (int)(g_scale + 0.5f), x0 = (int)(g_margin_x * g_scale), y0 = 0, ok = 0;
    if (s < 1) s = 1;
    gs_flush();
    rt = rt_find(gs.disp_fbp, gs.disp_fbw ? gs.disp_fbw : 10);
    if (rt) {
        disp_ofs(W, H, s, &x0, &y0);
        blit_scanout(rt->fbo, dst_fbo, x0, y0, W * s, H * s, scanout_edge(W, s));
        extern volatile int g_interp_cfg;
        if(g_interp_cfg==3) {
            extern int live_depth_requested,live_depth_valid;
            live_depth_valid=live_depth_requested && gsgl_blit_depth(dst_fbo,W,H);
        }
        ok = s;
    }
    rt_restore();
    return ok;
}

/* port do Dead Aim (diagnóstico): tudo o que está nos alvos de desenho da placa volta para a memória do GS */
void gsgl_rts_para_mem(void)
{
    for (int i = 0; i < MAX_RT; i++)
        if (rts[i].used) gs_rt_to_mem(rts[i].fbp * 32, rts[i].fbw, rts[i].psm, 0, 0, (uint32_t)rts[i].vw, (uint32_t)rts[i].vh);
}

/* port do Dead Aim: contadores do desenho desde a última chamada (o log de desempenho da ponte) */
void gsgl_contadores(uint32_t* prims, uint32_t* flushes, uint32_t* reloads, uint32_t* reuse, uint32_t* decodes, uint32_t* decode_kpx)
{
    static uint32_t p0, f0;
    uint32_t tp = stat_prims_tot + stat_prims, tf = stat_flushes_tot + stat_flushes;
    *prims = tp - p0; *flushes = tf - f0; p0 = tp; f0 = tf;
    *reloads = stat_reloads; *decodes = stat_decodes; *decode_kpx = stat_decode_px / 1000;
    *reuse = stat_reload_hits;
    stat_reloads = stat_reload_hits = stat_decodes = stat_decode_px = 0;
}
