// dma.c — controlador de DMA do EE: percorre as cadeias de pacotes que o jogo monta
// (VIF1 = 3D pelo VU1, GIF = desenho direto) e entrega cada pedaço ao tradutor gráfico.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include "subtitles.inc"
#endif
#define LOG(...) fprintf(stderr, __VA_ARGS__)

void gfx_gif_data(const uint8_t* qw, uint32_t count);    // pacotes GIF (PATH3)
void gfx_vif1_data(const uint8_t* qw, uint32_t count);   // pacotes VIF1 (VU1 + PATH2)
void dmac_raise(int channel);

unsigned long g_dma_qw[10], g_dma_spr[10];
// o fluxo do VIF1 é juntado num buffer contínuo e processado no fim da transferência
static uint8_t* vbuf; static size_t vlen, vcap;
static void vappend(const uint8_t* p, size_t n)
{
    if (vlen + n > vcap) { vcap = (vlen + n) * 2 + 65536; vbuf = realloc(vbuf, vcap); }
    memcpy(vbuf + vlen, p, n); vlen += n;
}

static void feed(int ch, uint32_t addr, uint32_t qwc)
{
    if (!qwc) return;
    static int semspr = -1; if (semspr < 0) semspr = getenv("RDA_DMA_SEMSPR") != 0;
    { extern unsigned long g_dma_spr[10]; if (addr & 0x80000000u) g_dma_spr[ch]++; }
    const uint8_t* p = (!semspr && (addr & 0x80000000u)) ? host_ptr(0x70000000u | (addr & 0x3FF0u)) : host_ptr(semspr ? (addr & ~15u) : (addr & 0x01FFFFF0u));   // bit 31: scratchpad
    if (!p) return;
    if (ch == 2 && (addr & 0x80000000u) && RDA_ENV("RDA_GIFLOG"))
    {
        static int k; if (k++ < 12)
        {
            const uint8_t* r = host_ptr(addr & 0x01FFFFF0u);
            uint64_t a0, a1, b0, b1; memcpy(&a0, p, 8); memcpy(&a1, p + 8, 8); memcpy(&b0, r, 8); memcpy(&b1, r + 8, 8);
            extern unsigned long g_vsync_count;
            LOG("[dmaspr] v%lu canal 2 addr %08X qwc %u | como SPR: %016llX %016llX | como RAM: %016llX %016llX\n", g_vsync_count, addr, qwc, (unsigned long long)a0, (unsigned long long)a1, (unsigned long long)b0, (unsigned long long)b1);
        }
    }
    g_dma_qw[ch] += qwc;
    { extern uint32_t g_dma_cur_addr; extern int g_dma_cur_ch; g_dma_cur_addr = addr; g_dma_cur_ch = ch; }
    {   // RDA_ACHAR_Y=valor: mostra de onde vem um qword com esse Y (diagnóstico de vértices)
        static long ty = -2; if (ty == -2) { const char* e = getenv("RDA_ACHAR_Y"); ty = e ? strtol(e, 0, 0) : -1; }
        static int shown;
        if (ty >= 0 && shown < 6 && (ch == 1 || ch == 2))
            for (uint32_t i = 0; i < qwc; i++) { uint32_t w1; memcpy(&w1, p + i * 16 + 4, 4); uint32_t w0; memcpy(&w0, p + i * 16, 4); uint32_t w2; memcpy(&w2, p + i * 16 + 8, 4);
                int hit = ty > 0 ? ((w1 & 0xFFFF) == (uint32_t)ty && (w0 & 0xFFFF) > 1700 * 16 && (w0 & 0xFFFF) < 2500 * 16) : ((w2 >> 20) == 0xFF && (w0 & 0xFFFF) > 1700 * 16 && (w0 & 0xFFFF) < 2500 * 16);
                if (hit) { LOG("[achar] canal %d qword em %08X: %08X %08X %08X %08X\n", ch, addr + i * 16, w0, w1, *(uint32_t*)(p + i * 16 + 8), *(uint32_t*)(p + i * 16 + 12)); shown++;
                    { extern uint32_t g_trace_ring[256]; extern unsigned g_trace_pos; LOG("[achar] funções recentes:"); for (int k = 64; k > 0; k--) LOG(" %X", g_trace_ring[(g_trace_pos - k) & 255]); LOG("\n"); }
                    break; } }
    }
#ifdef _WIN32
    if ((ch == 1 || ch == 2) && qwc == 1 + SUB_BYTES / 16)
        p = subtitle_packet(p);
#endif
    if (ch == 2) gfx_gif_data(p, qwc);
    else if (ch == 1 || ch == 0) vappend(p, (size_t)qwc * 16);
}

// executa uma transferência do canal 'ch' a partir dos registradores (base 0x10008000 + ch*0x1000)
static void dma_kick_inner(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);
void dma_kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    vlen = 0;
    dma_kick_inner(ch, chcr, madr, qwc, tadr);
    if (ch == 1 && vlen) { extern void gs_push_vif1(const uint8_t*, uint32_t); gs_push_vif1(vbuf, (uint32_t)(vlen / 16)); }   // VU1 roda na thread do GS
    if (ch == 0 && vlen) { extern void gfx_vif0_data(const uint8_t*, uint32_t); gfx_vif0_data(vbuf, (uint32_t)(vlen / 16)); }
}
static void dma_kick_inner(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    int mode = (chcr >> 2) & 3;
    if (mode == 0) { feed(ch, madr, qwc); return; }       // normal
    if (mode != 1) { static int w; if (w++ < 4) LOG("[dma] canal %d modo %d não tratado\n", ch, mode); return; }
    feed(ch, madr, qwc);                                   // cadeia: primeiro o que já estava em MADR/QWC
    uint32_t stack[2] = { 0, 0 }; int sp = 0;
    int tte = (chcr >> 6) & 1;
    { static int f = -1; if (f < 0) f = getenv("RDA_VIF_TTE") != 0; if (f) tte = 1; }
    { static unsigned long n[2]; n[tte]++; if (ch == 1 && (n[0] + n[1]) % 5000 == 1) LOG("[dma] VIF1 em cadeia: TTE=0 %lu, TTE=1 %lu\n", n[0], n[1]); }
    static int glog = -1; if (glog < 0) glog = getenv("RDA_GIFLOG") != 0;
    extern unsigned long g_vsync_count;
    int logar = 0;
    static uint64_t hist[64][2]; int nh = 0; uint32_t tadr0 = tadr;
    for (int guard = 0; guard < 200000; guard++)
    {
        uint64_t tag = rd64(tadr);
        if (glog && ch == 2)
        {
            hist[nh & 63][0] = tadr; hist[nh & 63][1] = tag; nh++;
            if (((tag >> 63) & 1) || (tag & 0xFFFF) > 20000)
            {
                static int k; if (k++ < 3) { LOG("[dmac2] v%lu tag estranho! kick chcr=%08X madr=%08X qwc=%u tadr inicial=%08X; tags:\n", g_vsync_count, chcr, madr, qwc, tadr0);
                for (int q = nh > 40 ? nh - 40 : 0; q < nh; q++) LOG("[dmac2]   em %08X: %016llX\n", (uint32_t)hist[q & 63][0], (unsigned long long)hist[q & 63][1]); }
            }
        }
        uint32_t n = tag & 0xFFFF, id = (tag >> 28) & 7, addr = (uint32_t)(tag >> 32) & ~15u;
        int irq = (tag >> 31) & 1;
        static int semspr2 = -1; if (semspr2 < 0) semspr2 = getenv("RDA_DMA_SEMSPR") != 0;
        const uint8_t* tp = (!semspr2 && (tadr & 0x80000000u)) ? host_ptr(0x70000000u | (tadr & 0x3FF0u)) : host_ptr(semspr2 ? tadr : (tadr & 0x01FFFFF0u));
        if ((ch == 1 || ch == 0) && tp && tte)
        {
            // TTE: os 64 bits altos do tag são dois VIFcodes que fazem parte do fluxo
            // (o buffer é de qwords: completamos com dois NOPs antes deles)
            uint8_t q[16]; memset(q, 0, 16); memcpy(q + 8, tp + 8, 8);
            vappend(q, 16);
        }
        switch (id)
        {
        case 0: feed(ch, addr, n); return;                                    // refe
        case 1: feed(ch, tadr + 16, n); tadr = tadr + 16 + n * 16; break;     // cnt
        case 2: feed(ch, tadr + 16, n); tadr = addr; break;                    // next
        case 3: case 4: feed(ch, addr, n); tadr += 16; break;                  // ref / refs
        case 5: feed(ch, tadr + 16, n); if (sp < 2) stack[sp++] = tadr + 16 + n * 16; tadr = addr; break;   // call
        case 6: feed(ch, tadr + 16, n); if (sp) tadr = stack[--sp]; else return; break;                     // ret
        case 7: feed(ch, tadr + 16, n); return;                                // end
        }
        if (irq && (chcr & 0x80)) return;   // pausa pedida pelo tag (TIE)
    }
    LOG("[dma] cadeia do canal %d longa demais\n", ch);
}


// ------------------------------------------------------------------ DMA do scratchpad (canais 8 e 9)
// O jogo monta pacotes de desenho no scratchpad (16 KB rápidos) e os copia para a RAM com o canal 8
// (fromSPR); o canal 9 (toSPR) faz o contrário. Sem isso as listas de DMA do GIF/VIF liam lixo da RAM
// (polígonos coloridos, texturas sumindo, registradores do GS recebendo dados aleatórios).
// regs: registradores do canal (CHCR +0, MADR +0x10, QWC +0x20, TADR +0x30, SADR +0x80)
static inline uint8_t* spr_base(void) { return host_ptr(0x70000000u); }
static inline uint8_t* ram_qw(uint32_t a)
{   // RAM, ou memória do VU0/VU1 (0x11000000..): o jogo copia resultados do VU0 para o scratchpad assim
    if ((a & 0x7F000000u) == 0x11000000u) return host_ptr(a & 0x7FFFFFF0u);
    return host_ptr(a & 0x01FFFFF0u);
}
static void spr_copy(int to_spr, uint32_t ram, uint32_t* sadr, uint32_t qwc)
{
    uint8_t* spr = spr_base();
    for (uint32_t i = 0; i < qwc; i++)
    {
        uint8_t* r = ram_qw(ram + i * 16);
        uint8_t* q = spr + (*sadr & 0x3FF0u);
        if (r) { if (to_spr) memcpy(q, r, 16); else memcpy(r, q, 16); }
        *sadr = (*sadr + 16) & 0x3FF0u;
    }
}
void dma_spr(int ch, uint32_t chcr, uint32_t* regs, uint32_t sqwc_reg)
{
    int to_spr = ch == 9;
    int mode = (chcr >> 2) & 3;
    uint32_t madr = regs[0x10 / 4], qwc = regs[0x20 / 4] & 0xFFFF, tadr = regs[0x30 / 4], sadr = regs[0x80 / 4] & 0x3FF0u;
    static unsigned long nlog; if (getenv("RDA_SPRLOG") && nlog++ < 40) LOG("[spr] canal %d modo %d madr=%08X qwc=%u tadr=%08X sadr=%04X\n", ch, mode, madr, qwc, tadr, sadr);
    if (mode == 2)
    {   // intercalado: TQWC qwords, pula SQWC (do lado da RAM)
        uint32_t sq = sqwc_reg & 0xFF, tq = (sqwc_reg >> 16) & 0xFF;
        if (!tq) tq = qwc;
        while (qwc)
        {
            uint32_t n = tq < qwc ? tq : qwc;
            spr_copy(to_spr, madr, &sadr, n);
            madr += n * 16; qwc -= n;
            if (qwc) madr += sq * 16;
        }
    }
    else if (mode == 0 || (mode == 1 && qwc))
    {
        spr_copy(to_spr, madr, &sadr, qwc);
        madr += qwc * 16; qwc = 0;
    }
    if (mode == 1)
    {
        if (!to_spr)
        {   // fromSPR em cadeia "de destino": as tags vêm do scratchpad e dizem para onde vai cada bloco
            uint8_t* spr = spr_base();
            for (int guard = 0; guard < 100000; guard++)
            {
                uint64_t tag; memcpy(&tag, spr + (sadr & 0x3FF0u), 8);
                sadr = (sadr + 16) & 0x3FF0u;
                uint32_t n = tag & 0xFFFF, id = (tag >> 28) & 7, addr = (uint32_t)(tag >> 32) & ~15u;
                int irq = (tag >> 31) & 1;
                spr_copy(0, addr, &sadr, n);
                madr = addr + n * 16;
                if (id == 7) break;
                if (irq && (chcr & 0x80)) break;
            }
        }
        else
        {   // toSPR em cadeia de origem: tags na RAM, dados para o scratchpad em sequência
            uint32_t stack[2] = { 0, 0 }; int sp = 0, tte = (chcr >> 6) & 1;
            for (int guard = 0; guard < 100000; guard++)
            {
                uint8_t* tp = ram_qw(tadr); if (!tp) break;
                uint64_t tag; memcpy(&tag, tp, 8);
                uint32_t n = tag & 0xFFFF, id = (tag >> 28) & 7, addr = (uint32_t)(tag >> 32) & ~15u;
                int irq = (tag >> 31) & 1, fim = 0;
                if (tte) spr_copy(1, tadr, &sadr, 1);
                switch (id)
                {
                case 0: spr_copy(1, addr, &sadr, n); fim = 1; break;                                  // refe
                case 1: spr_copy(1, tadr + 16, &sadr, n); tadr = tadr + 16 + n * 16; break;           // cnt
                case 2: spr_copy(1, tadr + 16, &sadr, n); tadr = addr; break;                          // next
                case 3: case 4: spr_copy(1, addr, &sadr, n); tadr += 16; break;                        // ref / refs
                case 5: spr_copy(1, tadr + 16, &sadr, n); if (sp < 2) stack[sp++] = tadr + 16 + n * 16; tadr = addr; break;   // call
                case 6: spr_copy(1, tadr + 16, &sadr, n); if (sp) tadr = stack[--sp]; else fim = 1; break;                     // ret
                case 7: spr_copy(1, tadr + 16, &sadr, n); fim = 1; break;                              // end
                }
                if (fim || (irq && (chcr & 0x80))) break;
            }
        }
    }
    regs[0x10 / 4] = madr; regs[0x20 / 4] = 0; regs[0x30 / 4] = tadr; regs[0x80 / 4] = sadr;
}
