// gs_hle.c — tradutor gráfico: recebe os pacotes que o jogo manda ao chip gráfico (GIF) e ao
// VU1 (VIF1). Nesta etapa ele decodifica e conta tudo; o desenho vai para o renderer nativo.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)

unsigned long g_gif_tags, g_gif_prims, g_gif_regs, g_gif_image_qw, g_vif_codes, g_vif_mscal, g_vif_unpack_qw, g_vif_direct_qw;

// ------------------------------------------------------------------ GIF (PATH3 e DIRECT do VIF)
static struct { uint32_t left, nreg, flg, nloop, eop; uint64_t regs; uint32_t reg_i; } gif;

void gfx_gif_data(const uint8_t* qw, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++, qw += 16)
    {
        uint64_t lo, hi; memcpy(&lo, qw, 8); memcpy(&hi, qw + 8, 8);
        if (gif.left == 0)
        {
            // novo GIFtag
            gif.nloop = lo & 0x7FFF; gif.eop = (lo >> 15) & 1; gif.flg = (lo >> 58) & 3; gif.nreg = (lo >> 60) & 15;
            if (!gif.nreg) gif.nreg = 16;
            gif.regs = hi; g_gif_tags++;
            if ((lo >> 46) & 1) g_gif_prims++;   // PRE: primitiva definida no tag
            if (gif.flg == 0) gif.left = gif.nloop * gif.nreg;                         // PACKED: 1 qword por registrador
            else if (gif.flg == 1) gif.left = (gif.nloop * gif.nreg + 1) / 2;          // REGLIST: 2 registradores por qword
            else gif.left = gif.nloop;                                                  // IMAGE
            continue;
        }
        if (gif.flg == 2) g_gif_image_qw++;
        else g_gif_regs++;
        gif.left--;
    }
}

// ------------------------------------------------------------------ VIF1 (VU1 + DIRECT)
static uint32_t vif_skip, vif_direct;
void gfx_vif1_data(const uint8_t* qw, uint32_t count)
{
    const uint32_t* w = (const uint32_t*)qw;
    uint32_t n = count * 4;
    for (uint32_t i = 0; i < n; i++)
    {
        if (vif_direct) { uint32_t take = (n - i) / 4 < vif_direct ? (n - i) / 4 : vif_direct; if (take) { gfx_gif_data((const uint8_t*)(w + i), take); g_vif_direct_qw += take; vif_direct -= take; i += take * 4 - 1; continue; } }
        if (vif_skip) { vif_skip--; continue; }
        uint32_t code = w[i], cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
        g_vif_codes++;
        if (cmd >= 0x60)   // UNPACK
        {
            int vn = (cmd >> 2) & 3, vl = cmd & 3;
            uint32_t bits = (32 >> vl) * (vn + 1);
            uint32_t words = (num ? num : 256) * bits / 32;
            if ((num * bits) % 32) words++;
            vif_skip = words; g_vif_unpack_qw += num ? num : 256;
            continue;
        }
        switch (cmd)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13: break;
        case 0x14: case 0x15: case 0x17: g_vif_mscal++; break;     // MSCAL / MSCALF / MSCNT: roda microprograma do VU1
        case 0x20: vif_skip = 1; break;                            // STMASK
        case 0x30: case 0x31: vif_skip = 4; break;                 // STROW / STCOL
        case 0x4A: vif_skip = (num ? num : 256) * 2; break;        // MPG: microprograma do VU1
        case 0x50: case 0x51:                                      // DIRECT / DIRECTHL: pacote GIF
            while (i % 4 != 3) i++;   // dados começam no próximo qword
            vif_direct = imm ? imm : 65536; break;
        default: break;
        }
    }
}

void gfx_report(void)
{
    LOG("[gs] GIFtags %lu, registradores %lu, imagem %lu qw | VIF: códigos %lu, microprogramas chamados %lu, unpack %lu qw, direct %lu qw\n",
        g_gif_tags, g_gif_regs, g_gif_image_qw, g_vif_codes, g_vif_mscal, g_vif_unpack_qw, g_vif_direct_qw);
}
