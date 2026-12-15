// mc_hle.c — memory card do PS2 (slot 1) emulado numa pasta do PC. Port nativo do Dead Aim por haaisexyz.
//
// O jogo usa a biblioteca libmc da Sony, que conversa com o módulo MCSERV do IOP por RPC (servidor
// 0x80000400). Aqui o servidor é implementado direto sobre arquivos: o cartão do slot 1 é a pasta
// saves\cartao_slot1 (cada diretório do cartão é uma subpasta, cada arquivo é um arquivo). O slot 2
// fica vazio (o jogo só usa o slot 1).
//
// Formato dos pacotes (lido do cliente libmc do jogo, 0x113170..0x114A9C):
//   pacote pequeno (48 bytes, 0x4C4240): +0 descritor/porta, +4 porta/slot, +8 slot, +12 tamanho/pedido,
//     +16 posição, +20 origem/tamanho do começo, +24 endereço, +28 área de retorno do IOP
//   pacote de nome (1044 bytes, 0x4C4270): +0 porta, +4 slot, +8 modo/flags, +12 máximo de entradas,
//     +16 endereço (tabela/retorno), +20 nome (até 1023 caracteres)
//   resultado: 4 bytes no buffer de recepção (0x4C5780), lido pelo mcSync
// Comandos: 1 GetInfo, 2 Open, 3 Close, 4 Seek, 5 Read, 6 Write, 10 Flush, 12 ChDir, 13 GetDir,
//   14 SetFileInfo (e Rename), 15 Delete, 16 Format, 17 Unformat, 18 GetEntSpace, 20 prioridade da
//   thread, 21 número de slots da porta, 53 consulta síncrona, 254 versão.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include "card_backup.h"
#include "campaign_io.inc"
#define mc_mkdir(p) _mkdir(p)
#else
#include <dirent.h>
#include <unistd.h>
#define mc_mkdir(p) mkdir(p, 0755)
#endif

char g_mc_dir[512];            // pasta do cartão do slot 1 (win_main.c: <jogo>\saves\cartao_slot1)
static char mc_cwd[1024] = "/"; // diretório atual dentro do cartão
static FILE* mc_fd[32];

enum { MC_NOENTRY = -4, MC_DENIED = -5, MC_NOTEMPTY = -6, MC_UPLIMIT = -7, MC_FULL = -3 };

static void mc_garante_pasta(void)
{
    if (!g_mc_dir[0])
    {
        const char* e = getenv("RDA_CARTAO");
        snprintf(g_mc_dir, sizeof g_mc_dir, "%s", e && *e ? e : "saves/cartao_slot1");
    }
    char tmp[512]; snprintf(tmp, sizeof tmp, "%s", g_mc_dir);
    for (char* p = tmp + 1; *p; p++) if (*p == '/' || *p == '\\') { char c = *p; *p = 0; mc_mkdir(tmp); *p = c; }
    mc_mkdir(tmp);
}

// caminho do cartão (absoluto ou relativo ao diretório atual) -> caminho normalizado "/A/B"
static void mc_normaliza(const char* nome, char* out, size_t n)
{
    char buf[2048];
    if (nome[0] == '/') snprintf(buf, sizeof buf, "%s", nome);
    else snprintf(buf, sizeof buf, "%s/%s", mc_cwd, nome);
    char* partes[64]; int np = 0;
    for (char* t = strtok(buf, "/"); t; t = strtok(NULL, "/"))
    {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (np) np--; continue; }
        if (np < 64) partes[np++] = t;
    }
    size_t k = 0; out[0] = 0;
    for (int i = 0; i < np && k + 2 < n; i++) k += snprintf(out + k, n - k, "/%s", partes[i]);
    if (!np) snprintf(out, n, "/");
}
static void mc_host(const char* norm, char* out, size_t n) { snprintf(out, n, "%s%s", g_mc_dir, strcmp(norm, "/") ? norm : ""); }

static int mc_e_pasta(const char* host) { struct stat s; return !stat(host, &s) && (s.st_mode & S_IFDIR); }
static int mc_existe(const char* host) { struct stat s; return !stat(host, &s); }

static void le_nome(uint32_t a, char* out, int n) { int i; for (i = 0; i < n - 1; i++) { out[i] = (char)rd8(a + i); if (!out[i]) break; } out[i] = 0; }

// curinga do PS2: * e ?
static int casa(const char* p, const char* s)
{
    if (!*p) return !*s;
    if (*p == '*') { for (;; s++) { if (casa(p + 1, s)) return 1; if (!*s) return 0; } }
    if (!*s) return 0;
    if (*p == '?' || *p == *s) return casa(p + 1, s + 1);
    return 0;
}

static void mc_data(uint32_t a, time_t t)
{
    struct tm tm; time_t tt = t;
#ifdef _WIN32
    { struct tm* p = localtime(&tt); if (p) tm = *p; else memset(&tm, 0, sizeof tm); }
#else
    localtime_r(&tt, &tm);
#endif
    wr8(a + 0, 0); wr8(a + 1, (uint8_t)tm.tm_sec); wr8(a + 2, (uint8_t)tm.tm_min); wr8(a + 3, (uint8_t)tm.tm_hour);
    wr8(a + 4, (uint8_t)tm.tm_mday); wr8(a + 5, (uint8_t)(tm.tm_mon + 1)); wr8(a + 6, (uint8_t)((tm.tm_year + 1900) & 255)); wr8(a + 7, (uint8_t)((tm.tm_year + 1900) >> 8));
}
// uma entrada sceMcTblGetDir (64 bytes)
static void mc_entrada(uint32_t a, const char* nome, int pasta, uint32_t tam, time_t t)
{
    for (int i = 0; i < 64; i += 4) wr32(a + i, 0);
    mc_data(a, t); mc_data(a + 8, t);
    wr32(a + 16, tam);
    wr16(a + 20, (uint16_t)(pasta ? 0x8427 : 0x8497));
    for (int i = 0; i < 31 && nome[i]; i++) wr8(a + 32 + i, (uint8_t)nome[i]);
}

// lista uma pasta do PC: cb(nome, é pasta, tamanho, data)
typedef void (*mc_cb)(void* u, const char* nome, int pasta, uint32_t tam, time_t t);
static void mc_lista(const char* host, mc_cb cb, void* u)
{
#ifdef _WIN32
    char pat[600]; snprintf(pat, sizeof pat, "%s\\*", host);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char p[900]; snprintf(p, sizeof p, "%s/%s", host, fd.cFileName); struct stat s; stat(p, &s);
        cb(u, fd.cFileName, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, fd.nFileSizeLow, s.st_mtime);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(host); if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[900]; snprintf(p, sizeof p, "%s/%s", host, e->d_name); struct stat s; if (stat(p, &s)) continue;
        cb(u, e->d_name, (s.st_mode & S_IFDIR) != 0, (uint32_t)s.st_size, s.st_mtime);
    }
    closedir(d);
#endif
}

static void soma_cb(void* u, const char* nome, int pasta, uint32_t tam, time_t t)
{
    (void)t; long* kb = (long*)((void**)u)[0]; const char* base = (const char*)((void**)u)[1];
    *kb += 1;   // a entrada de diretório
    if (pasta) { char p[900]; snprintf(p, sizeof p, "%s/%s", base, nome); void* uu[2] = { kb, p }; mc_lista(p, soma_cb, uu); *kb += 2; }
    else *kb += (tam + 1023) / 1024;
}
static int mc_livre_kb(void)
{
    long kb = 0; void* u[2] = { &kb, g_mc_dir }; mc_lista(g_mc_dir, soma_cb, u);
    long livre = 8000 - kb; return livre < 0 ? 0 : (int)livre;
}

// GetDir: coleta as entradas que casam com o padrão
typedef struct { uint32_t tab; int max, n, pular; const char* padrao; } DirCol;
static void dir_cb(void* u, const char* nome, int pasta, uint32_t tam, time_t t)
{
    DirCol* d = (DirCol*)u;
    if (!casa(d->padrao, nome)) return;
    if (d->pular > 0) { d->pular--; return; }
    if (d->n >= d->max) return;
    mc_entrada(d->tab + 64 * d->n, nome, pasta, tam, t); d->n++;
}
static int mc_getdir(const char* nome, int modo, int max, uint32_t tab)
{
    static int lidos;   // continuação (modo != 0): entradas já entregues
    char norm[1024]; mc_normaliza(nome, norm, sizeof norm);
    char pasta[1024], padrao[256]; char* barra = strrchr(norm, '/');
    snprintf(padrao, sizeof padrao, "%s", barra + 1);
    if (barra == norm) snprintf(pasta, sizeof pasta, "/"); else { *barra = 0; snprintf(pasta, sizeof pasta, "%s", norm); }
    if (!padrao[0]) snprintf(padrao, sizeof padrao, "*");
    char host[1100]; mc_host(pasta, host, sizeof host);
    if (!mc_e_pasta(host)) return MC_NOENTRY;
    if (!modo) lidos = 0;
    DirCol d = { tab, max, 0, lidos, padrao };
    if (strcmp(pasta, "/") && !modo)
    {   // subpastas do cartão têm "." e ".."
        struct stat s; stat(host, &s);
        if (casa(padrao, ".") && d.n < max) { mc_entrada(tab + 64 * d.n, ".", 1, 0, s.st_mtime); d.n++; }
        if (casa(padrao, "..") && d.n < max) { mc_entrada(tab + 64 * d.n, "..", 1, 0, s.st_mtime); d.n++; }
    }
    if (max <= 0) { d.max = 1 << 30; d.tab = 0; }
    if (d.tab) mc_lista(host, dir_cb, &d);
    lidos += d.n;
    return d.n;
}

static int mc_abre(const char* nome, uint32_t modo)
{
    char norm[1024], host[1100]; mc_normaliza(nome, norm, sizeof norm); mc_host(norm, host, sizeof host);
    if (modo & 0x40)
    {   // mkdir
        if (mc_existe(host)) return MC_NOENTRY;
        return mc_mkdir(host) == 0 ? 0 : MC_DENIED;
    }
    int fd = -1; for (int i = 0; i < 32; i++) if (!mc_fd[i]) { fd = i; break; }
    if (fd < 0) return MC_UPLIMIT;
    if (mc_e_pasta(host)) return MC_DENIED;
    int existe = mc_existe(host), escrever = (modo & 3) != 1, criar = (modo & 0x200) != 0;
    if (!existe && !criar) return MC_NOENTRY;
    {   // a pasta onde fica o arquivo precisa existir
        char pai[1100]; snprintf(pai, sizeof pai, "%s", host); char* b = strrchr(pai, '/');
        if (b && b > pai + strlen(g_mc_dir) && !mc_e_pasta((*b = 0, pai))) return MC_NOENTRY;
    }
#ifdef _WIN32
    if(existe && escrever && !mc_backup_before_change(g_mc_dir,norm,host))
        LOG("[card] pre-write backup failed, continuing original save (error %lu)\n",GetLastError());
#endif
    FILE* f = NULL;
    if (!existe) f = fopen(host, "w+b");
    else if (escrever) { f = fopen(host, (modo & 0x400) ? "w+b" : "r+b"); }
    else f = fopen(host, "rb");
    if (!f) return MC_DENIED;
    mc_fd[fd] = f;
    return fd;
}

// apaga arquivo ou pasta vazia
static int mc_apaga(const char* nome)
{
    char norm[1024], host[1100]; mc_normaliza(nome, norm, sizeof norm); mc_host(norm, host, sizeof host);
    if (!mc_existe(host)) return MC_NOENTRY;
    if (mc_e_pasta(host))
    {
#ifdef _WIN32
        return _rmdir(host) == 0 ? 0 : MC_NOTEMPTY;
#else
        return rmdir(host) == 0 ? 0 : MC_NOTEMPTY;
#endif
    }
#ifdef _WIN32
    if(!mc_backup_before_change(g_mc_dir,norm,host))
        LOG("[card] pre-delete backup failed (error %lu)\n",GetLastError());
#endif
    return remove(host) == 0 ? 0 : MC_DENIED;
}

// devolve 1 se tratou o pedido
int mc_rpc(uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize)
{
    (void)ssize;
    mc_garante_pasta();
    int32_t r = 0;
    char nome[1100];
    switch (fno)
    {
    case 1:
    {   // GetInfo(porta, slot): tipo, livre (em KB) e formatado vão para a área de retorno (+28)
        uint32_t porta = rd32(send + 4), ret = rd32(send + 28);
        if (porta != 0)
        {   // slot 2: vazio
            if (ret) { wr32(ret, 0); wr32(ret + 4, 0); wr32(ret + 144, 0); }
            r = -10; break;
        }
        if (ret) { if (rd32(send + 20)) wr32(ret, 2); if (rd32(send + 16)) wr32(ret + 4, (uint32_t)mc_livre_kb()); if (rd32(send + 12)) wr32(ret + 144, 1); }
        r = 0;   // o mesmo cartão de sempre (-1, "cartão trocado", fazia o jogo cair no caminho de cartão novo e dizer que não achou o cartão)
        break;
    }
    case 2: le_nome(send + 20, nome, 1024); r = rd32(send) != 0 ? MC_NOENTRY : mc_abre(nome, rd32(send + 8)); break;
    case 3: { uint32_t fd = rd32(send); if (fd < 32 && mc_fd[fd]) { fclose(mc_fd[fd]); mc_fd[fd] = NULL; r = 0; } else r = MC_NOENTRY; break; }
    case 4:
    {   uint32_t fd = rd32(send); int32_t pos = (int32_t)rd32(send + 16), org = (int32_t)rd32(send + 20);
        if (fd >= 32 || !mc_fd[fd]) { r = MC_NOENTRY; break; }
        fseek(mc_fd[fd], pos, org == 1 ? SEEK_CUR : org == 2 ? SEEK_END : SEEK_SET); r = (int32_t)ftell(mc_fd[fd]); break;
    }
    case 5:
    {   // Read: os dados vão direto para a memória do jogo; nada a copiar pelo retorno (+28)
        uint32_t fd = rd32(send), tam = rd32(send + 12), dst = rd32(send + 24), ret = rd32(send + 28);
        if (ret) { wr32(ret, 0); wr32(ret + 4, 0); }
        if (fd >= 32 || !mc_fd[fd]) { r = MC_NOENTRY; break; }
        uint8_t* b = (uint8_t*)malloc(tam ? tam : 1); size_t n = fread(b, 1, tam, mc_fd[fd]);
        for (size_t i = 0; i < n; i++) wr8(dst + (uint32_t)i, b[i]);
        free(b); r = (int32_t)n; break;
    }
    case 6:
    {   // Write: começo desalinhado no pacote (+32, +20 bytes) e o resto na memória do jogo (+24, +12 bytes)
        uint32_t fd = rd32(send), ini = rd32(send + 20), resto = rd32(send + 12), src = rd32(send + 24);
        if (fd >= 32 || !mc_fd[fd]) { r = MC_NOENTRY; break; }
        uint32_t tot = ini + resto; uint8_t* b = (uint8_t*)malloc(tot ? tot : 1);
        for (uint32_t i = 0; i < ini && i < 16; i++) b[i] = rd8(send + 32 + i);
        for (uint32_t i = 0; i < resto; i++) b[ini + i] = rd8(src + i);
        r = (int32_t)fwrite(b, 1, tot, mc_fd[fd]); free(b); break;
    }
    case 10: { uint32_t fd = rd32(send); if (fd < 32 && mc_fd[fd]) fflush(mc_fd[fd]); r = 0; break; }
    case 12:
    {   // ChDir: o diretório anterior volta pelo endereço +16
        le_nome(send + 20, nome, 1024);
        uint32_t ret = rd32(send + 16);
        if (ret) { int i; for (i = 0; mc_cwd[i] && i < 1023; i++) wr8(ret + i, (uint8_t)mc_cwd[i]); wr8(ret + i, 0); }
        char norm[1024], host[1100]; mc_normaliza(nome, norm, sizeof norm); mc_host(norm, host, sizeof host);
        if (!mc_e_pasta(host)) { r = MC_NOENTRY; break; }
        snprintf(mc_cwd, sizeof mc_cwd, "%s", norm); r = 0; break;
    }
    case 13: le_nome(send + 20, nome, 1024); r = mc_getdir(nome, (int)rd32(send + 8), (int)rd32(send + 12), rd32(send + 16)); break;
    case 14:
    {   // SetFileInfo: o jogo só usa para renomear (flag 0x10, nome novo na tabela +32)
        le_nome(send + 20, nome, 1024);
        uint32_t flags = rd32(send + 8), tab = rd32(send + 16);
        char norm[1024], host[1100]; mc_normaliza(nome, norm, sizeof norm); mc_host(norm, host, sizeof host);
        if (!mc_existe(host)) { r = MC_NOENTRY; break; }
        if ((flags & 0x10) && tab)
        {
            char novo[40]; le_nome(tab + 32, novo, 32);
            char dst[1100]; snprintf(dst, sizeof dst, "%s", host); char* b = strrchr(dst, '/'); if (b) snprintf(b + 1, sizeof dst - (b + 1 - dst), "%s", novo);
            r = rename(host, dst) == 0 ? 0 : MC_DENIED;
        }
        else r = 0;
        break;
    }
    case 15: le_nome(send + 20, nome, 1024); r = mc_apaga(nome); break;
    case 16: case 17: r = 0; break;                          // formatar/desformatar: a pasta já é "formatada"
    case 18:
    {   le_nome(send + 20, nome, 1024); char norm[1024], host[1100]; mc_normaliza(nome, norm, sizeof norm); mc_host(norm, host, sizeof host);
        r = mc_e_pasta(host) ? 0xFE : MC_NOENTRY;   // entradas livres na pasta (a pasta não existe: sem entrada)
        break;
    }                                // GetEntSpace: espaço de sobra para entradas
    case 20: r = 0; break;                                   // prioridade da thread do MCSERV
    case 21: r = 1; break;                                   // número de slots da porta
    case 53: r = 0; break;
    case 0xFE: if (rsize >= 12) { wr32(recv, 0); wr32(recv + 4, 0x20F); wr32(recv + 8, 0x20F); } return 1;   // versão do mcserv/mcman
    default:
        { static int k; if (k++ < 20) LOG("[cartão] comando %u ainda não tratado\n", fno); }
        r = 0; break;
    }
    if (recv && rsize >= 4) wr32(recv, (uint32_t)r);
    {   // registro do cartão (sempre ligado): todos os comandos, menos a consulta repetida a cada quadro
        static int k, ult1 = 99;
        int repetida = (fno == 21) || (fno == 1 && r == ult1);
        if (fno == 1) ult1 = r;
        if (!repetida && k < 3000) { k++;
            char nm[64] = ""; if (fno == 2 || fno == 12 || fno == 13 || fno == 14 || fno == 15 || fno == 18) le_nome(send + 20, nm, 60);
            LOG("[cartão] cmd %u (%08X %08X %08X %08X %08X %08X) '%s' -> %d\n", fno, rd32(send), rd32(send + 4), rd32(send + 8), rd32(send + 12), rd32(send + 16), rd32(send + 20), nm, r); } }
    return 1;
}
