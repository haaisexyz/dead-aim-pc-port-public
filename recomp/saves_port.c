// saves_port.c — sistema de saves próprio do port (aba "Saves" do menu F1). Ver saves_port.h.
// Port nativo do Dead Aim por haaisexyz.
//
// Arquivo do slot (saves\port\slot_NN.rdasav), tudo little-endian:
//   "RDASAVE1"  u32 versão (1)
//   char nome[64]  i64 criado  i64 salvo  u32 vezes  char titulo[72]
//   u32 largura  u32 altura  miniatura RGBA (largura*altura*4)
//   u32 entradas, cada uma: u16 tamanho do caminho, caminho (relativo ao cartão, com '/'), u8 tipo (0 arquivo,
//       1 pasta), u32 tamanho, dados
//   u32 CRC-32 de tudo o que vem antes
// Gravação atômica (arquivo .tmp + troca); a versão anterior do slot fica em slot_NN.rdasav.bak.
#include "saves_port.h"
#include <windows.h>
#include <GL/gl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern char g_mc_dir[512];        // mc_hle.c: pasta do memory card do slot 1
int  mc_arquivos_abertos(void);   // mc_hle.c
void mc_cartao_trocado(void);     // mc_hle.c: o conteúdo do cartão foi trocado por fora (volta à raiz)

#define LOG(...) fprintf(stderr, __VA_ARGS__)

static char g_dir[600];           // saves\port
static int g_ativo;               // slot ativo (0..SP_SLOTS-1)
static SpSlot g_slot[SP_SLOTS];
static unsigned char* g_thumb[SP_SLOTS];   // miniaturas lidas (RGBA), até virarem textura
static volatile int g_reler = 1;  // reler as informações dos slots (thread da janela)
static char g_msg[256];
static SRWLOCK g_trava = SRWLOCK_INIT;

// ------------------------------------------------------------------ utilidades
static unsigned crc_tab[256];
static unsigned crc32_(const unsigned char* p, size_t n)
{
    if (!crc_tab[1]) for (unsigned i = 0; i < 256; i++) { unsigned c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_tab[i] = c; }
    unsigned c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = crc_tab[(c ^ p[i]) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

typedef struct { unsigned char* p; size_t n, cap; } Buf;
static void b_put(Buf* b, const void* d, size_t n)
{
    if (b->n + n > b->cap) { size_t c = b->cap ? b->cap * 2 : 65536; while (c < b->n + n) c *= 2; b->p = (unsigned char*)realloc(b->p, c); b->cap = c; }
    memcpy(b->p + b->n, d, n); b->n += n;
}
static void b_u32(Buf* b, unsigned v) { b_put(b, &v, 4); }
static void b_i64(Buf* b, long long v) { b_put(b, &v, 8); }

static void msg(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); vsnprintf(g_msg, sizeof g_msg, fmt, a); va_end(a);
    LOG("[saves] %s\n", g_msg);
}

static void caminho_slot(int i, char* out, size_t n) { snprintf(out, n, "%s\\slot_%02d.rdasav", g_dir, i + 1); }

static int le_arquivo(const char* p, unsigned char** dados, size_t* n)
{
    FILE* f = fopen(p, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); long t = ftell(f); fseek(f, 0, SEEK_SET);
    if (t <= 0 || t > (64 << 20)) { fclose(f); return 0; }
    *dados = (unsigned char*)malloc((size_t)t); *n = fread(*dados, 1, (size_t)t, f); fclose(f);
    if (*n != (size_t)t) { free(*dados); *dados = 0; return 0; }
    return 1;
}
static int grava_atomico(const char* p, const void* d, size_t n)
{
    char tmp[700], bak[700]; snprintf(tmp, sizeof tmp, "%s.tmp", p); snprintf(bak, sizeof bak, "%s.bak", p);
    FILE* f = fopen(tmp, "wb"); if (!f) return 0;
    int ok = fwrite(d, 1, n, f) == n; ok = fflush(f) == 0 && ok; fclose(f);
    if (!ok) { DeleteFileA(tmp); return 0; }
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) CopyFileA(p, bak, FALSE);   // versão anterior, por segurança
    return MoveFileExA(tmp, p, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

// caminho relativo seguro (vindo de um arquivo de slot): sem "..", sem unidade, sem começar por barra
static int rel_ok(const char* r)
{
    if (!r[0] || r[0] == '/' || r[0] == '\\' || strchr(r, ':')) return 0;
    for (const char* p = r; *p; p++) if (p[0] == '.' && p[1] == '.' && (p == r || p[-1] == '/' || p[-1] == '\\')) return 0;
    return 1;
}

// ------------------------------------------------------------------ cartão <-> buffer
typedef struct { Buf* b; unsigned n, bytes; char titulo[72]; } Coleta;

// icon.sys do PS2: título em Shift-JIS em +0xC0; letras de largura cheia viram ASCII
static void titulo_icon(const unsigned char* d, unsigned n, char* out, size_t on)
{
    size_t k = 0; out[0] = 0;
    if (n < 0xC0 + 68 || memcmp(d, "PS2D", 4)) return;
    const unsigned char* s = d + 0xC0;
    for (int i = 0; i < 68 && s[i] && k + 2 < on; )
    {
        unsigned c = s[i];
        if (c < 0x80) { out[k++] = (char)c; i++; continue; }
        unsigned w = (c << 8) | s[i + 1]; i += 2;
        char a = 0;
        if (w == 0x8140) a = ' ';
        else if (w >= 0x824F && w <= 0x8258) a = (char)('0' + w - 0x824F);
        else if (w >= 0x8260 && w <= 0x8279) a = (char)('A' + w - 0x8260);
        else if (w >= 0x8281 && w <= 0x829A) a = (char)('a' + w - 0x8281);
        else if (w == 0x8144) a = '.'; else if (w == 0x8146) a = ':'; else if (w == 0x815E) a = '/'; else if (w == 0x817C) a = '-';
        else if (w == 0x8169) a = '('; else if (w == 0x816A) a = ')'; else if (w == 0x8195) a = '&'; else if (w == 0x8149) a = '!';
        if (a) out[k++] = a;
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
}

static void coleta(const char* base, const char* rel, Coleta* c)
{
    char pat[900]; snprintf(pat, sizeof pat, "%s%s%s\\*", base, rel[0] ? "\\" : "", rel);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char r[600]; snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", fd.cFileName);
        unsigned short l = (unsigned short)strlen(r);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            unsigned char t = 1; b_put(c->b, &l, 2); b_put(c->b, r, l); b_put(c->b, &t, 1); b_u32(c->b, 0); c->n++;
            coleta(base, r, c);
        }
        else
        {
            char p[1200]; snprintf(p, sizeof p, "%s\\%s", base, r);
            unsigned char* d = 0; size_t n = 0;
            if (!le_arquivo(p, &d, &n)) { d = 0; n = 0; }
            unsigned char t = 0; b_put(c->b, &l, 2); b_put(c->b, r, l); b_put(c->b, &t, 1); b_u32(c->b, (unsigned)n);
            if (n) b_put(c->b, d, n);
            if (!_stricmp(fd.cFileName, "icon.sys") && d && !c->titulo[0]) titulo_icon(d, (unsigned)n, c->titulo, sizeof c->titulo);
            free(d); c->n++; c->bytes += (unsigned)n;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static int cartao_vazio(void)
{
    char pat[600]; snprintf(pat, sizeof pat, "%s\\*", g_mc_dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd); int vazio = 1;
    if (h == INVALID_HANDLE_VALUE) return 1;
    do { if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) { vazio = 0; break; } } while (FindNextFileA(h, &fd));
    FindClose(h); return vazio;
}

static void apaga_arvore(const char* dir, int apaga_raiz)
{
    char pat[900]; snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char p[1200]; snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) apaga_arvore(p, 1);
            else { SetFileAttributesA(p, FILE_ATTRIBUTE_NORMAL); DeleteFileA(p); }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (apaga_raiz) RemoveDirectoryA(dir);
}

// ------------------------------------------------------------------ miniaturas (anel de imagens recentes do jogo)
// A cada 2 s uma cópia pequena da imagem do jogo vai para uma textura (só na placa, sem esperar por ela).
// Ao salvar, a miniatura é a de uns 12 s antes da gravação: a tela do jogo, não a tela de salvar.
#define ANEL 20
#define TW 192
#define TH 108
typedef void (APIENTRY* PFgen)(GLsizei, GLuint*);
typedef void (APIENTRY* PFbind)(GLenum, GLuint);
typedef void (APIENTRY* PFtex2d)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void (APIENTRY* PFblit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static PFgen pGenFB; static PFbind pBindFB; static PFtex2d pFBTex; static PFblit pBlit; static int g_gl = -1;
static struct { GLuint tex, fbo; DWORD quando; int ok; } anel[ANEL];
static int anel_pos;
static DWORD anel_ult;
#define GL_READ_FRAMEBUFFER_ 0x8CA8
#define GL_DRAW_FRAMEBUFFER_ 0x8CA9
#define GL_FRAMEBUFFER_ 0x8D40
#define GL_COLOR_ATTACHMENT0_ 0x8CE0
#define GL_TEXTURE_BINDING_2D_ 0x8069

static int gl_ok(void)
{
    if (g_gl < 0)
    {
        pGenFB = (PFgen)wglGetProcAddress("glGenFramebuffers"); pBindFB = (PFbind)wglGetProcAddress("glBindFramebuffer");
        pFBTex = (PFtex2d)wglGetProcAddress("glFramebufferTexture2D"); pBlit = (PFblit)wglGetProcAddress("glBlitFramebuffer");
        g_gl = pGenFB && pBindFB && pFBTex && pBlit;
        if (!g_gl) LOG("[saves] placa sem cópia de framebuffer: saves sem miniatura\n");
    }
    return g_gl;
}

static void anel_captura(int H, int ox, int oy, int dw, int dh)
{
    if (!gl_ok() || dw <= 0 || dh <= 0) return;
    GLint tex_ant = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D_, &tex_ant);
    GLboolean sc = glIsEnabled(GL_SCISSOR_TEST);
    int k = anel_pos;
    if (!anel[k].tex)
    {
        glGenTextures(1, &anel[k].tex); glBindTexture(GL_TEXTURE_2D, anel[k].tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, TW, TH, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        pGenFB(1, &anel[k].fbo); pBindFB(GL_FRAMEBUFFER_, anel[k].fbo);
        pFBTex(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D, anel[k].tex, 0);
    }
    // a imagem do jogo em 16:9 (cortada no meio se a tela for 4:3)
    int sw = dw, sh = dw * 9 / 16; if (sh > dh) { sh = dh; sw = dh * 16 / 9; }
    int sx = ox + (dw - sw) / 2, sy = (H - oy - dh) + (dh - sh) / 2;
    if (sc) glDisable(GL_SCISSOR_TEST);
    pBindFB(GL_READ_FRAMEBUFFER_, 0); pBindFB(GL_DRAW_FRAMEBUFFER_, anel[k].fbo);
    pBlit(sx, sy, sx + sw, sy + sh, 0, 0, TW, TH, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    pBindFB(GL_FRAMEBUFFER_, 0);
    if (sc) glEnable(GL_SCISSOR_TEST);
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex_ant);
    anel[k].quando = GetTickCount(); anel[k].ok = 1;
    anel_pos = (anel_pos + 1) % ANEL;
}

// miniatura de antes do momento t (RGBA, de cima para baixo); 0 se não há
static unsigned char* anel_le(DWORD t)
{
    int melhor = -1;
    for (int i = 0; i < ANEL; i++)
    {
        if (!anel[i].ok) continue;
        if ((int)(t - anel[i].quando) >= 12000 && (melhor < 0 || (int)(anel[i].quando - anel[melhor].quando) > 0)) melhor = i;   // a mais nova com 12 s ou mais
    }
    if (melhor < 0)   // jogo aberto há pouco: a mais antiga
        for (int i = 0; i < ANEL; i++) if (anel[i].ok && (melhor < 0 || (int)(anel[i].quando - anel[melhor].quando) < 0)) melhor = i;
    if (melhor < 0 || !gl_ok()) return 0;
    unsigned char* px = (unsigned char*)malloc(TW * TH * 4), *out = (unsigned char*)malloc(TW * TH * 4);
    pBindFB(GL_READ_FRAMEBUFFER_, anel[melhor].fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, TW, TH, GL_RGBA, GL_UNSIGNED_BYTE, px);
    pBindFB(GL_READ_FRAMEBUFFER_, 0);
    for (int y = 0; y < TH; y++) memcpy(out + (size_t)y * TW * 4, px + (size_t)(TH - 1 - y) * TW * 4, TW * 4);
    for (int i = 0; i < TW * TH; i++) out[i * 4 + 3] = 255;
    free(px); return out;
}

// ------------------------------------------------------------------ slots
typedef struct { char nome[64], titulo[72]; long long criado, salvo; unsigned vezes, tw, th; const unsigned char* thumb; const unsigned char* ent; size_t ent_n; unsigned nent; } Lido;

static int slot_parse(const unsigned char* d, size_t n, Lido* o)
{
    size_t p = 0;
    memset(o, 0, sizeof *o);
    if (n < 8 + 4 + 64 + 8 + 8 + 4 + 72 + 8 + 4 + 4 || memcmp(d, "RDASAVE1", 8)) return 0;
    if (crc32_(d, n - 4) != *(const unsigned*)(d + n - 4)) return 0;
    p = 8; if (*(const unsigned*)(d + p) != 1) return 0; p += 4;
    memcpy(o->nome, d + p, 64); o->nome[63] = 0; p += 64;
    memcpy(&o->criado, d + p, 8); p += 8; memcpy(&o->salvo, d + p, 8); p += 8;
    memcpy(&o->vezes, d + p, 4); p += 4;
    memcpy(o->titulo, d + p, 72); o->titulo[71] = 0; p += 72;
    memcpy(&o->tw, d + p, 4); memcpy(&o->th, d + p + 4, 4); p += 8;
    if (o->tw > 1024 || o->th > 1024 || p + (size_t)o->tw * o->th * 4 + 4 > n - 4) return 0;
    o->thumb = o->tw ? d + p : 0; p += (size_t)o->tw * o->th * 4;
    memcpy(&o->nent, d + p, 4); p += 4;
    o->ent = d + p; o->ent_n = n - 4 - p;
    return 1;
}

static void slot_le_info(int i)
{
    char p[700]; caminho_slot(i, p, sizeof p);
    SpSlot* s = &g_slot[i];
    unsigned tex = s->tex;
    memset(s, 0, sizeof *s); s->tex = tex;
    free(g_thumb[i]); g_thumb[i] = 0;
    unsigned char* d = 0; size_t n = 0;
    if (!le_arquivo(p, &d, &n)) return;
    Lido l;
    if (!slot_parse(d, n, &l)) { snprintf(s->nome, sizeof s->nome, "(arquivo danificado)"); s->existe = 1; free(d); return; }
    s->existe = 1; memcpy(s->nome, l.nome, 64); memcpy(s->titulo, l.titulo, 72); s->criado = l.criado; s->salvo = l.salvo; s->vezes = l.vezes;
    {   // tamanho dos dados
        size_t q = 0; unsigned tot = 0;
        for (unsigned e = 0; e < l.nent && q + 7 <= l.ent_n; e++)
        {
            unsigned short ln; memcpy(&ln, l.ent + q, 2); q += 2 + ln + 1; unsigned t; memcpy(&t, l.ent + q, 4); q += 4 + t; tot += t;
        }
        s->bytes = tot;
    }
    if (l.thumb) { s->tw = (int)l.tw; s->th = (int)l.th; g_thumb[i] = (unsigned char*)malloc((size_t)l.tw * l.th * 4); memcpy(g_thumb[i], l.thumb, (size_t)l.tw * l.th * 4); }
    free(d);
}

// cartão -> slot i (chamar com a trava)
static int empacota(int i, const unsigned char* thumb, int conta_vez)
{
    Lido ant; memset(&ant, 0, sizeof ant);
    char p[700]; caminho_slot(i, p, sizeof p);
    unsigned char* velho = 0; size_t nv = 0; int tem_ant = le_arquivo(p, &velho, &nv) && slot_parse(velho, nv, &ant);
    Buf corpo = { 0 }; Coleta c; memset(&c, 0, sizeof c); c.b = &corpo;
    coleta(g_mc_dir, "", &c);
    Buf b = { 0 };
    b_put(&b, "RDASAVE1", 8); b_u32(&b, 1);
    char nome[64] = { 0 };
    if (tem_ant && ant.nome[0]) memcpy(nome, ant.nome, 64); else snprintf(nome, sizeof nome, "Slot %d", i + 1);
    b_put(&b, nome, 64);
    long long agora = (long long)time(0);
    b_i64(&b, tem_ant && ant.criado ? ant.criado : agora); b_i64(&b, agora);
    b_u32(&b, (tem_ant ? ant.vezes : 0) + (conta_vez ? 1 : 0));
    char tit[72] = { 0 }; memcpy(tit, c.titulo[0] ? c.titulo : (tem_ant ? ant.titulo : ""), 71); b_put(&b, tit, 72);
    if (thumb) { b_u32(&b, TW); b_u32(&b, TH); b_put(&b, thumb, TW * TH * 4); }
    else if (tem_ant && ant.thumb) { b_u32(&b, ant.tw); b_u32(&b, ant.th); b_put(&b, ant.thumb, (size_t)ant.tw * ant.th * 4); }
    else { b_u32(&b, 0); b_u32(&b, 0); }
    b_u32(&b, c.n);
    if (corpo.n) b_put(&b, corpo.p, corpo.n);
    b_u32(&b, crc32_(b.p, b.n));
    int ok = grava_atomico(p, b.p, b.n);
    free(b.p); free(corpo.p); free(velho);
    g_reler = 1;
    return ok;
}

// slot i -> cartão (chamar com a trava). Slot que não existe: cartão vazio.
static int desempacota(int i)
{
    char p[700]; caminho_slot(i, p, sizeof p);
    unsigned char* d = 0; size_t n = 0; Lido l;
    int existe = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
    if (existe && (!le_arquivo(p, &d, &n) || !slot_parse(d, n, &l))) { free(d); return -1; }
    apaga_arvore(g_mc_dir, 0);
    CreateDirectoryA(g_mc_dir, 0);
    int ok = 1;
    if (existe)
    {
        size_t q = 0;
        for (unsigned e = 0; e < l.nent; e++)
        {
            if (q + 2 > l.ent_n) { ok = 0; break; }
            unsigned short ln; memcpy(&ln, l.ent + q, 2); q += 2;
            if (q + ln + 5 > l.ent_n || ln >= 600) { ok = 0; break; }
            char r[600]; memcpy(r, l.ent + q, ln); r[ln] = 0; q += ln;
            unsigned char t = l.ent[q++]; unsigned tam; memcpy(&tam, l.ent + q, 4); q += 4;
            if (q + tam > l.ent_n) { ok = 0; break; }
            if (!rel_ok(r)) { q += tam; continue; }
            char h[1200]; snprintf(h, sizeof h, "%s\\%s", g_mc_dir, r);
            for (char* x = h + strlen(g_mc_dir); *x; x++) if (*x == '/') *x = '\\';
            if (t == 1) CreateDirectoryA(h, 0);
            else { FILE* f = fopen(h, "wb"); if (f) { if (tam) fwrite(l.ent + q, 1, tam, f); fclose(f); } else ok = 0; }
            q += tam;
        }
    }
    free(d);
    mc_cartao_trocado();
    return ok;
}

static void grava_ativo(void)
{
    char p[700]; snprintf(p, sizeof p, "%s\\slot_ativo.txt", g_dir);
    FILE* f = fopen(p, "w"); if (f) { fprintf(f, "%d\n", g_ativo + 1); fclose(f); }
}

// ------------------------------------------------------------------ interface
void sp_cartao_trava(int t) { if (t) AcquireSRWLockExclusive(&g_trava); else ReleaseSRWLockExclusive(&g_trava); }

static volatile LONG g_mudou;        // o jogo mexeu no cartão
static DWORD g_mudou_primeiro, g_mudou_ultimo;
void sp_cartao_mudou(void)
{
    DWORD t = GetTickCount();
    if (!InterlockedExchange(&g_mudou, 1)) g_mudou_primeiro = t;
    g_mudou_ultimo = t;
}

void sp_inicia(const char* raiz)
{
    char s[600]; snprintf(s, sizeof s, "%s\\saves", raiz); CreateDirectoryA(s, 0);
    snprintf(g_dir, sizeof g_dir, "%s\\saves\\port", raiz); CreateDirectoryA(g_dir, 0);
    CreateDirectoryA(g_mc_dir, 0);
    char p[700]; snprintf(p, sizeof p, "%s\\slot_ativo.txt", g_dir);
    FILE* f = fopen(p, "r"); int a = 1;
    if (f) { if (fscanf(f, "%d", &a) != 1) a = 1; fclose(f); }
    g_ativo = a >= 1 && a <= SP_SLOTS ? a - 1 : 0;
    {   // primeira vez: um save que já está no cartão vira o slot 1
        char s1[700]; caminho_slot(g_ativo, s1, sizeof s1);
        if (GetFileAttributesA(s1) == INVALID_FILE_ATTRIBUTES && !cartao_vazio())
        {
            sp_cartao_trava(1); empacota(g_ativo, 0, 0); sp_cartao_trava(0);
            LOG("[saves] o save que já estava no cartão foi guardado no slot %d\n", g_ativo + 1);
        }
    }
    grava_ativo();
    g_reler = 1;
    LOG("[saves] saves do port em %s (slot ativo %d)\n", g_dir, g_ativo + 1);
}

void sp_quadro(int W, int H, int ox, int oy, int dw, int dh)
{
    (void)W;
    DWORD t = GetTickCount();
    if (t - anel_ult >= 2000) { anel_ult = t; anel_captura(H, ox, oy, dw, dh); }
    // o jogo terminou de salvar (1,5 s sem mexer no cartão e nada aberto): guarda no slot ativo
    if (g_mudou && t - g_mudou_ultimo > 1500 && !mc_arquivos_abertos())
    {
        unsigned char* th = anel_le(g_mudou_primeiro);
        sp_cartao_trava(1);
        InterlockedExchange(&g_mudou, 0);
        int vazio = cartao_vazio();
        int ok = vazio ? 1 : empacota(g_ativo, th, 1);
        sp_cartao_trava(0);
        free(th);
        if (!vazio) { if (ok) msg("Jogo salvo no slot %d.", g_ativo + 1); else msg("Falha ao gravar o slot %d (veja logs\\rda_jogo.log).", g_ativo + 1); }
    }
    if (g_reler)
    {
        g_reler = 0;
        for (int i = 0; i < SP_SLOTS; i++) slot_le_info(i);
    }
    for (int i = 0; i < SP_SLOTS; i++)
    {   // miniaturas novas viram texturas (precisa do contexto OpenGL)
        if (!g_thumb[i]) continue;
        GLint ant = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D_, &ant);
        if (!g_slot[i].tex) glGenTextures(1, &g_slot[i].tex);
        glBindTexture(GL_TEXTURE_2D, g_slot[i].tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_slot[i].tw, g_slot[i].th, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_thumb[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, (GLuint)ant);
        free(g_thumb[i]); g_thumb[i] = 0;
    }
    for (int i = 0; i < SP_SLOTS; i++)
        if (!g_slot[i].tw && g_slot[i].tex) { glDeleteTextures(1, &g_slot[i].tex); g_slot[i].tex = 0; }
}

int sp_ativo(void) { return g_ativo; }
const SpSlot* sp_slot(int i) { return i >= 0 && i < SP_SLOTS ? &g_slot[i] : 0; }
const char* sp_mensagem(void) { return g_msg; }
const char* sp_pasta(void) { return g_dir; }
int sp_cartao_ocupado(void) { return mc_arquivos_abertos() > 0 || g_mudou; }

int sp_usar(int i)
{
    if (i < 0 || i >= SP_SLOTS) return 0;
    if (sp_cartao_ocupado()) { msg("O jogo está usando o memory card agora. Tente de novo em alguns segundos."); return 0; }
    sp_cartao_trava(1);
    int ok = 1;
    if (!cartao_vazio()) ok = empacota(g_ativo, 0, 0);   // o que está no cartão fica guardado no slot de antes
    if (!ok) { sp_cartao_trava(0); msg("Não deu para guardar o slot %d; nada foi trocado.", g_ativo + 1); return 0; }
    int r = desempacota(i);
    if (r < 0) { desempacota(g_ativo); sp_cartao_trava(0); msg("O slot %d está danificado; o cartão continua com o slot %d.", i + 1, g_ativo + 1); return 0; }
    g_ativo = i; grava_ativo();
    sp_cartao_trava(0);
    g_reler = 1;
    if (g_slot[i].existe) msg("Slot %d no memory card. Use \"Load Game\" no jogo para continuar dele.", i + 1);
    else msg("Slot %d vazio escolhido: o próximo save do jogo vai para ele.", i + 1);
    return r > 0;
}

int sp_salvar_agora(void)
{
    if (sp_cartao_ocupado()) { msg("O jogo está usando o memory card agora. Tente de novo em alguns segundos."); return 0; }
    sp_cartao_trava(1);
    if (cartao_vazio()) { sp_cartao_trava(0); msg("O memory card está vazio: salve na máquina de escrever primeiro."); return 0; }
    unsigned char* th = anel_le(GetTickCount() + 12000);   // a imagem mais recente
    int ok = empacota(g_ativo, th, 0);
    sp_cartao_trava(0); free(th);
    msg(ok ? "Memory card guardado no slot %d." : "Falha ao gravar o slot %d.", g_ativo + 1);
    return ok;
}

int sp_apagar(int i)
{
    if (i < 0 || i >= SP_SLOTS) return 0;
    char p[700]; caminho_slot(i, p, sizeof p);
    if (i == g_ativo)
    {
        if (sp_cartao_ocupado()) { msg("O jogo está usando o memory card agora. Tente de novo em alguns segundos."); return 0; }
        sp_cartao_trava(1);
    }
    char lixo[720]; snprintf(lixo, sizeof lixo, "%s.apagado", p);   // fica recuperável até o próximo apagar
    DeleteFileA(lixo);
    int ok = MoveFileExA(p, lixo, MOVEFILE_REPLACE_EXISTING) != 0;
    if (i == g_ativo) { if (ok) desempacota(i); sp_cartao_trava(0); }
    g_reler = 1;
    if (ok) msg("Slot %d apagado (há uma cópia em saves\\port\\slot_%02d.rdasav.apagado).", i + 1, i + 1);
    else msg("Não deu para apagar o slot %d.", i + 1);
    return ok;
}

int sp_copiar(int de, int para)
{
    if (de < 0 || de >= SP_SLOTS || para < 0 || para >= SP_SLOTS || de == para) return 0;
    if (para == g_ativo) { msg("Escolha outro slot como destino (o slot ativo é o que está no cartão)."); return 0; }
    char a[700], b[700]; caminho_slot(de, a, sizeof a); caminho_slot(para, b, sizeof b);
    unsigned char* d = 0; size_t n = 0; Lido l;
    if (!le_arquivo(a, &d, &n) || !slot_parse(d, n, &l)) { free(d); msg("O slot %d está vazio ou danificado.", de + 1); return 0; }
    // o nome ganha "(cópia)"
    char nome[64]; snprintf(nome, sizeof nome, "%.50s (cópia)", l.nome);
    memset(d + 12, 0, 64); memcpy(d + 12, nome, strlen(nome));
    *(unsigned*)(d + n - 4) = crc32_(d, n - 4);
    int ok = grava_atomico(b, d, n); free(d);
    g_reler = 1;
    msg(ok ? "Slot %d copiado para o slot %d." : "Falha ao copiar o slot %d para o %d.", de + 1, para + 1);
    return ok;
}

int sp_renomear(int i, const char* nome)
{
    if (i < 0 || i >= SP_SLOTS) return 0;
    char p[700]; caminho_slot(i, p, sizeof p);
    unsigned char* d = 0; size_t n = 0; Lido l;
    if (!le_arquivo(p, &d, &n) || !slot_parse(d, n, &l)) { free(d); return 0; }
    memset(d + 12, 0, 64); snprintf((char*)d + 12, 64, "%s", nome);
    *(unsigned*)(d + n - 4) = crc32_(d, n - 4);
    int ok = grava_atomico(p, d, n); free(d);
    g_reler = 1;
    if (ok) msg("Slot %d renomeado.", i + 1);
    return ok;
}
