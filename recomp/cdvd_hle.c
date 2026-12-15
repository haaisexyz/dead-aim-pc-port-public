// cdvd_hle.c — servidores de CD/DVD do IOP reimplementados: o jogo pede setores e arquivos
// e nós lemos direto da ISO do jogador. Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "subtitle_timings.inc"
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#ifdef _WIN32
#define FSEEK64(f, o) _fseeki64(f, (long long)(o), SEEK_SET)
#else
#define FSEEK64(f, o) fseeko(f, (off_t)(o), SEEK_SET)
#endif

// ------------------------------------------------------------------ acesso ao disco
// Duas formas: a ISO inteira (RDA_ISO) ou uma pasta extraída com _lista.txt (RDA_DISCO, para testes).
static FILE* g_iso;
static uint8_t iso_buffer[256 * 1024];
static uint64_t iso_next_sector;
unsigned long g_cd_setores;   // sectors read from the disc image (log)
typedef struct { char name[64]; uint32_t lba, size; char path[512]; FILE* f; } VFile;
static VFile g_vf[64]; static int g_nvf;

static void disc_open(void)
{
    static int done; if (done) return; done = 1;
    const char* iso = getenv("RDA_ISO");
    if (iso && (g_iso = fopen(iso, "rb"))) {
        setvbuf(g_iso, (char*)iso_buffer, _IOFBF, sizeof iso_buffer);
        LOG("[cd] ISO: %s\n", iso);
        return;
    }
    const char* dir = getenv("RDA_DISCO");
    if (!dir) { LOG("[cd] nenhum disco: defina RDA_ISO ou RDA_DISCO\n"); return; }
    char p[600]; snprintf(p, sizeof p, "%s/_lista.txt", dir);
    FILE* l = fopen(p, "r"); char line[512];
    while (l && fgets(line, sizeof line, l))
    {
        char name[256]; unsigned lba, size;
        if (sscanf(line, "FILE %255s lba=%u size=%u", name, &lba, &size) == 3 && g_nvf < 64)
        {
            VFile* v = &g_vf[g_nvf++];
            snprintf(v->name, sizeof v->name, "%s", name); v->lba = lba; v->size = size;
            for (char* q = name; *q; q++) if (*q == '\\') *q = '/';
            snprintf(v->path, sizeof v->path, "%s/%s", dir, name);
            v->f = fopen(v->path, "rb");
            if (!v->f) { char h[640]; snprintf(h, sizeof h, "%s.head", v->path); v->f = fopen(h, "rb"); }   // só o começo do arquivo
        }
    }
    if (l) fclose(l);
    LOG("[cd] disco virtual: %d arquivos de %s\n", g_nvf, dir);
}

static int disc_read(uint32_t lba, uint32_t count, uint8_t* out)
{
    // teste no ambiente sem o disco inteiro: o MOVIE1 é lido do começo do MOVIE0
    if (RDA_ENV("RDA_TESTE_FILME") && lba >= 715452 && lba < 715452 + 2048) lba = lba - 715452 + 158884;
    disc_open();
    if (g_iso) {
        g_cd_setores += count;
        if (iso_next_sector != lba && FSEEK64(g_iso, (long long)lba * 2048)) {
            iso_next_sector = UINT64_MAX;
            return -1;
        }
        if (fread(out, 2048, count, g_iso) != count) {
            iso_next_sector = UINT64_MAX;
            return -1;
        }
        iso_next_sector = (uint64_t)lba + count;
        subtitle_timings(lba, count, out);
        return 0;
    }
    memset(out, 0, (size_t)count * 2048);
    for (int i = 0; i < g_nvf; i++)
    {
        VFile* v = &g_vf[i];
        uint32_t secs = (v->size + 2047) / 2048;
        if (lba + count <= v->lba || lba >= v->lba + secs || !v->f) continue;
        uint32_t from = lba > v->lba ? lba - v->lba : 0, skip = v->lba > lba ? v->lba - lba : 0;
        FSEEK64(v->f, (long long)from * 2048);
        size_t n = fread(out + (size_t)skip * 2048, 1, (size_t)(count - skip) * 2048, v->f); (void)n;
    }
    subtitle_timings(lba, count, out);
    return 0;
}

// DMA into ordinary EE RAM uses a bulk copy. Keep the legacy write
// path for wrapped or mapped destinations and the ABI write watch.
static int disc_read_ee(uint32_t lba, uint32_t count, uint32_t addr, int words)
{
    static uint8_t* buffer;
    static size_t capacity;
    if (count > RAM_SIZE / 2048) return 0;
    if (!count) return 1;
    size_t bytes = (size_t)count * 2048;
    if (bytes > capacity)
    {
        uint8_t* next = realloc(buffer, bytes);
        if (!next) return 0;
        buffer = next;
        capacity = bytes;
    }
    if (disc_read(lba, count, buffer)) return 0;
#ifndef RDA_ABI_CHECK
    if (bytes <= RAM_SIZE - (addr & (RAM_SIZE - 1)) &&
        (addr < 0x10000000u || (addr >= 0x20000000u && addr < 0x40000000u) ||
         (addr >= 0x80000000u && addr < 0xC0000000u)))
    {
        memcpy(ram + (addr & (RAM_SIZE - 1)), buffer, bytes);
        return 1;
    }
#endif
    if (words)
        for (uint32_t i = 0; i < bytes; i += 4) { uint32_t v; memcpy(&v, buffer + i, 4); wr32(addr + i, v); }
    else
        for (uint32_t i = 0; i < bytes; i++) wr8(addr + i, buffer[i]);
    return 1;
}

// procura um arquivo pelo nome ISO9660 ("\\IMAGE.BIN;1")
static int disc_find(const char* name, uint32_t* lba, uint32_t* size)
{
    disc_open();
    char want[128]; int k = 0;
    for (const char* p = name; *p && k < 127; p++) { if (*p == ';') break; want[k++] = (char)toupper((unsigned char)(*p == '/' ? '\\' : *p)); }
    want[k] = 0;
    const char* w = want[0] == '\\' ? want + 1 : want;
    if (g_iso)
    {
        // varre diretórios da ISO
        uint8_t pvd[2048]; if (disc_read(16, 1, pvd)) return 0;
        uint32_t dl, ds; memcpy(&dl, pvd + 158, 4); memcpy(&ds, pvd + 166, 4);
        char part[64]; const char* s = w;
        for (;;)
        {
            const char* e = strchr(s, '\\'); size_t n = e ? (size_t)(e - s) : strlen(s);
            memcpy(part, s, n); part[n] = 0;
            uint32_t secs = (ds + 2047) / 2048; uint8_t* dir = malloc(secs * 2048);
            disc_read(dl, secs, dir);
            int found = 0;
            for (uint32_t p = 0; p < secs * 2048;)
            {
                uint8_t len = dir[p]; if (!len) { p = (p / 2048 + 1) * 2048; continue; }
                char nm[64]; int nl = dir[p + 32] < 63 ? dir[p + 32] : 63; memcpy(nm, dir + p + 33, nl); nm[nl] = 0;
                char* semi = strchr(nm, ';'); if (semi) *semi = 0;
                if (!strcmp(nm, part)) { memcpy(&dl, dir + p + 2, 4); memcpy(&ds, dir + p + 10, 4); found = 1; break; }
                p += len;
            }
            free(dir);
            if (!found) return 0;
            if (!e) { *lba = dl; *size = ds; return 1; }
            s = e + 1;
        }
    }
    for (int i = 0; i < g_nvf; i++) if (!strcmp(g_vf[i].name, w)) { *lba = g_vf[i].lba; *size = g_vf[i].size; return 1; }
    return 0;
}

// ------------------------------------------------------------------ servidores RPC do CD/DVD
static uint32_t g_last_read_lba;
int cdvd_rpc(uint32_t sid, uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize, int* handled)
{
    *handled = 1;
    switch (sid)
    {
    case 0x80000592:   // sceCdInit
        if (recv && rsize >= 4) wr32(recv, 1);
        return 0;
    case 0x80000593:   // comandos S (estado, bandeja, relógio...)
        switch (fno)
        {
        case 0x22: if (recv) wr32(recv, 2); return 0;           // DiskReady: pronto
        case 0x03: if (recv) wr32(recv, 0x14); return 0;        // GetDiskType: DVD de PS2
        case 0x04: if (recv) wr32(recv, 0); return 0;           // GetError: nenhum
        case 0x0C: if (recv) wr32(recv, 0x0A); return 0;        // Status: girando, pausado
        case 0x01: if (recv) { wr32(recv, 1); for (int i = 4; i < (int)rsize; i++) wr8(recv + i, 0); } return 0;   // ReadClock
        default: if (recv) wr32(recv, 1); *handled = 2; return 0;
        }
    case 0x80000595:   // comandos N (leitura de setores)
        if (fno == 1 && ssize >= 16)   // sceCdRead(lbn, setores, buffer, modo)
        {
            uint32_t lbn = rd32(send), n = rd32(send + 4), buf = rd32(send + 8);
            { static int k; if (k++ < 4) { LOG("[cd] pedido de leitura (%u bytes):", ssize); for (uint32_t q = 0; q < ssize && q < 48; q += 4) LOG(" %08X", rd32(send + q)); LOG("\n"); } }
            if (!disc_read_ee(lbn, n, buf, 0)) { if (recv) wr32(recv, 0); return 0; }
            g_last_read_lba = lbn;
            static int shown; if (shown++ < 12) LOG("[cd] leitura: setor %u, %u setores -> EE %08X\n", lbn, n, buf);
            if (recv) wr32(recv, 1);
            return 0;
        }
        if (fno == 0x0E) { if (recv) wr32(recv, 2); return 0; }   // DiskReady (NCMD): pronto
        if (fno == 0x09 && ssize >= 16)   // fluxo contínuo (sceCdSt*): {setor, setores, buffer, comando, modo}
        {
            static uint32_t st_pos, st_max = 0x50, st_on;
            uint32_t lbn = rd32(send), n = rd32(send + 4), buf = rd32(send + 8), cmd = rd32(send + 12);
            uint32_t r = 1;
            { static int k; extern unsigned long g_vsync_count; if (k++ < 40 || RDA_ENV("RDA_CDST_LOG")) LOG("[cdst] cmd %u setor=%u n=%u buf=%08X modo=%08X (envia %u, recebe %u) pos %u vsync %lu\n", cmd, lbn, n, buf, rd32(send + 16), ssize, rsize, st_pos, g_vsync_count); }
            switch (cmd)
            {
            case 5: st_max = lbn ? lbn : 0x50; break;                               // StInit(setores do buffer, bancos)
            case 1: st_pos = lbn; st_on = 1; if (RDA_ENV("RDA_TESTE_FILME") && (lbn < 158884 || lbn >= 158884 + 2048)) st_pos = 158884 + 3;   /* teste: primeiro filme do começo do MOVIE0 */    /* teste: o disco de teste só tem o começo do MOVIE0 */ LOG("[cdst] início no setor %u\n", lbn); { extern void filme_hd_inicio(unsigned); filme_hd_inicio(lbn); } break;   // StStart
            case 2:                                                                  // StRead: entrega n setores ao EE
            {
                if (!st_on || !buf || !n) { r = 0; break; }
                if (RDA_ENV("RDA_TESTE_FILME") && st_pos + n > 158884 + 2048) st_pos = 158884 + 3;   // teste: repete o trecho disponível
                if (!disc_read_ee(st_pos, n, buf, 1)) { r = 0; break; }
                st_pos += n; r = n;
                break;
            }
            case 3: st_on = 0; break;                                                // StStop
            case 4: case 9: st_pos = lbn; break;                                     // StSeek
            case 6: r = st_on ? st_max : 0; break;                                   // StStat: setores prontos
            case 7: case 8: break;                                                   // StPause / StResume
            }
            if (recv) wr32(recv, r);
            return 0;
        }
        if (fno == 0x03 && ssize >= 16)   // DvdRead: mesmo que Read
        {
            uint32_t lbn = rd32(send), n = rd32(send + 4), buf = rd32(send + 8);
            int ok = disc_read_ee(lbn, n, buf, 0);
            if (recv) wr32(recv, ok);
            return 0;
        }
        { static int k; if (k++ < 10) LOG("[cd] NCMD %u (envia %u)\n", fno, ssize); }
        if (recv) wr32(recv, 1);
        return 0;
    case 0x80000597:   // sceCdSearchFile(arquivo, nome)
    {
        // send: sceCdlFILE (32 bytes) + nome (256 bytes); o resultado volta no sceCdlFILE do EE
        char name[256]; for (int i = 0; i < 255; i++) { name[i] = (char)rd8(send + 0x24 + i); if (!name[i]) break; } name[255] = 0;
        uint32_t lba = 0, size = 0;
        int ok = disc_find(name, &lba, &size);
        uint32_t dst = rd32(send + 0x124);  // endereço do sceCdlFILE no EE, logo depois do nome
        { static int k; if (k++ < 2) LOG("[cd] procura: tamanho %u, +0x20=%08X +0x120=%08X +0x124=%08X +0x128=%08X\n", ssize, rd32(send + 0x20), rd32(send + 0x120), rd32(send + 0x124), rd32(send + 0x128)); }
        LOG("[cd] procura '%s': %s (setor %u, %u bytes)\n", name, ok ? "achado" : "NÃO achado", lba, size);
        if (recv && rsize >= 4) wr32(recv, ok);
        if (ok && dst)   // sceCdlFILE { u32 lsn; u32 size; char name[16]; u8 date[8]; }
        {
            wr32(dst, lba); wr32(dst + 4, size);
            const char* b = strrchr(name, '\\'); b = b ? b + 1 : name;
            for (int i = 0; i < 16; i++) wr8(dst + 8 + i, i < (int)strlen(b) ? (uint8_t)b[i] : 0);
            for (int i = 0; i < 8; i++) wr8(dst + 24 + i, 0);
        }
        return 0;
    }
    case 0x8000059A:   // espera/sincronização
        if (recv) wr32(recv, 0);
        return 0;
    }
    *handled = 0;
    return 0;
}

// lê um arquivo inteiro do disco (usado para carregar o executável do jogo direto da ISO)
int disc_load_file(const char* name, uint8_t** data, uint32_t* size)
{
    uint32_t lba, sz;
    if (!disc_find(name, &lba, &sz)) return 0;
    uint32_t secs = (sz + 2047) / 2048;
    uint8_t* buf = malloc((size_t)secs * 2048);
    if (disc_read(lba, secs, buf)) { free(buf); return 0; }
    *data = buf; *size = sz;
    return 1;
}

#include "filme_hd.inc"   /* pacote HD dos filmes (mods/movies) */
