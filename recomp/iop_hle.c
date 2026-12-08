// iop_hle.c — o processador de entrada e saída (IOP) do PS2, em HLE: em vez de emular o IOP,
// respondemos direto aos pedidos que o jogo faz (RPC da SIF) com código nosso para PC.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>

void ee_call(Ctx* c, uint32_t addr);
#define LOG(...) fprintf(stderr, __VA_ARGS__)

// ------------------------------------------------------------------ registradores e DMA da SIF
static uint32_t g_sif_reg[32];
void iop_sif_set_reg(uint32_t reg, uint32_t v) { g_sif_reg[reg & 31] = v; }
uint32_t iop_sif_get_reg(uint32_t reg)
{
    if (reg == 4) return 0x00070000;          // SMFLAG: IOP iniciado (SIFINIT | CMDINIT | BOOTEND)
    if (reg & 0x80000000u) return g_sif_reg[reg & 31];
    return g_sif_reg[reg & 31];
}
int iop_sif_set_dma(uint32_t dmat, uint32_t count)
{
    static int n;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t src = rd32(dmat + i * 16), dst = rd32(dmat + i * 16 + 4), size = rd32(dmat + i * 16 + 8);
        uint32_t cid = size >= 16 ? rd32(src + 8) : 0;
        if (n++ < 8) LOG("[sif] DMA EE %08X -> IOP %08X (%u bytes) cid=%08X\n", src, dst, size, cid);
        { static int ez = -1, k; if (ez < 0) ez = getenv("RDA_EZLOG") != 0; extern unsigned long g_vsync_count;
          if (ez && size >= 0x400 && k++ < 2000) LOG("[sifdma] v%lu EE %08X -> IOP %08X (%X bytes)\n", g_vsync_count, src, dst, size); }
        // cópia para a memória do IOP (o som lê dela: áudio dos filmes, amostras do SPU2)
        { extern void iop_ram_write(uint32_t, const uint8_t*, uint32_t); const uint8_t* p = host_ptr(src & 0x01FFFFFFu); if (p && size && size < (2u << 20)) iop_ram_write(dst, p, size); }
        // INIT_CMD: o IOP responderia com SET_SREG(0) = 1 ("RPC pronto"). Tabela de sregs do EE em 0x4C67C0.
        if (cid == 0x80000002) wr32(0x004C67C0, 1);
    }
    return 1;
}

// ------------------------------------------------------------------ RPC: servidores do IOP implementados no PC
typedef struct { uint32_t cd, sid; } Bound;
static Bound g_bound[64]; static int g_nbound;

static uint32_t sid_of(uint32_t cd) { for (int i = 0; i < g_nbound; i++) if (g_bound[i].cd == cd) return g_bound[i].sid; return 0; }

void hle_sif_bind_rpc(Ctx* c)
{
    uint32_t cd = c->r[4].uw, sid = c->r[5].uw;
    if (!sid_of(cd) && g_nbound < 64) { g_bound[g_nbound].cd = cd; g_bound[g_nbound].sid = sid; g_nbound++; }
    else for (int i = 0; i < g_nbound; i++) if (g_bound[i].cd == cd) g_bound[i].sid = sid;
    wr32(cd + 0x24, 0x00001000 + (sid & 0xFFF));   // cd->server != 0: ligado
    wr32(cd + 0x04, sid);
    LOG("[rpc] bind servidor 0x%08X (cliente %08X)\n", sid, cd);
    c->r[2].d = 0;
}

int iop_rpc(uint32_t sid, uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize);

void hle_sif_call_rpc(Ctx* c)
{
    uint32_t cd = c->r[4].uw, fno = c->r[5].uw, mode = c->r[6].uw, send = c->r[7].uw;
    uint32_t ssize = c->r[8].uw, recv = c->r[9].uw, rsize = c->r[10].uw, endf = c->r[11].uw;
    uint32_t endp = rd32(c->r[29].uw);
    uint32_t sid = sid_of(cd);
    (void)mode;
    iop_rpc(sid, fno, send, ssize, recv, rsize);
    if (endf)
    {
        Ctx save = *c;
        c->r[4].d = (int32_t)endp;
        ee_call(c, endf);
        *c = save;
    }
    c->r[2].d = 0;
}

void hle_sif_check_stat_rpc(Ctx* c) { c->r[2].d = 0; }   // nunca ocupado: respondemos na hora
void hle_sif_get_other_data(Ctx* c) { c->r[2].d = 0; }

// ------------------------------------------------------------------ servidores
// ------------------------------------------------------------------ controle (padman): escreve o estado no buffer do libpad a cada quadro
volatile uint32_t g_host_pad;                       // botões no formato do PS2 (1 = apertado), preenchido pela janela
volatile int g_host_lx = 128, g_host_ly = 128, g_host_rx = 128, g_host_ry = 128;
static uint32_t g_pad_buf[2];
static uint32_t g_pad_frame;
static void pad_open(uint32_t port, uint32_t slot, uint32_t buf)
{
    if (port < 2 && slot == 0) g_pad_buf[port] = buf;
    LOG("[pad] porta %u aberta, buffer %08X\n", port, buf);
}
static void pad_write_frame(uint32_t f, int connected)
{
    for (int i = 0; i < 0x80; i += 4) wr32(f + i, 0);
    if (connected)
    {
        uint16_t b = (uint16_t)~g_host_pad;            // no PS2, 0 = apertado
        wr8(f + 0, 0x00); wr8(f + 1, 0x73);             // modo analógico (DualShock)
        wr8(f + 2, b & 0xFF); wr8(f + 3, b >> 8);
        extern int mod_stick_da_mira(void);
        const int rc = mod_stick_da_mira();             // aiming with the classic camera: the right stick moves the crosshair (mods.c)
        wr8(f + 4, rc ? 128 : (uint8_t)g_host_rx); wr8(f + 5, rc ? 128 : (uint8_t)g_host_ry); wr8(f + 6, (uint8_t)g_host_lx); wr8(f + 7, (uint8_t)g_host_ly);
        wr32(f + 0x60, 8);                              // tamanho dos dados
        wr16(f + 0x50, 0x41); wr16(f + 0x52, 0x73);     // modos: digital, analógico
        wr8(f + 0x64, 1); wr8(f + 0x65, 0x73); wr8(f + 0x68, 2); wr8(f + 0x69, 1);
        wr8(f + 0x70, 6); wr8(f + 0x71, 0); wr8(f + 0x72, 1);   // estado: estável, pedido concluído
    }
    else wr8(f + 0x70, 0);                              // desconectado
}
void pad_update(void)
{
    g_pad_frame++;
    for (int p = 0; p < 2; p++)
    {
        uint32_t buf = g_pad_buf[p];
        if (!buf) continue;
        int connected = p == 0;
        // dois quadros: o libpad lê o que tiver o contador (+0x58) maior
        uint32_t cur = (g_pad_frame & 1) ? buf : buf + 0x80, old = (g_pad_frame & 1) ? buf + 0x80 : buf;
        pad_write_frame(cur, connected);
        wr32(cur + 0x58, g_pad_frame); wr32(old + 0x58, g_pad_frame - 1);
    }
}

int cdvd_rpc(uint32_t sid, uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize, int* handled);
static struct { uint32_t sid, fno; unsigned long n; } g_rpcstat[64]; static int g_nrpcstat;
void iop_report(void)
{
    for (int i = 0; i < g_nrpcstat; i++) fprintf(stderr, "[rpc] total: servidor %08X função %u x%lu\n", g_rpcstat[i].sid, g_rpcstat[i].fno, g_rpcstat[i].n);
}
int iop_rpc(uint32_t sid, uint32_t fno, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize)
{
    int h = 0;
    if (RDA_ENV("RDA_RPCLOG") && sid != 0x80000100 && sid != 0x80000101 && sid != 0x80000400) { static int k; extern unsigned long g_vsync_count; static uint32_t last[8][6]; int slot = (sid ^ (sid >> 8)) & 7; uint32_t cur[6] = { sid, fno, send ? rd32(send) : 0, send ? rd32(send + 4) : 0, send ? rd32(send + 8) : 0, send ? rd32(send + 12) : 0 }; int same = !memcmp(last[slot], cur, sizeof cur); memcpy(last[slot], cur, sizeof cur); if (!same && k++ < 3000) fprintf(stderr, "[rpclog] v%lu sid=%08X fn=%u envia=%u recebe=%u | %08X %08X %08X %08X\n", g_vsync_count, sid, fno, ssize, rsize, send ? rd32(send) : 0, send ? rd32(send + 4) : 0, send ? rd32(send + 8) : 0, send ? rd32(send + 12) : 0); }
    if (RDA_ENV("RDA_RPCLOG") && sid == 0x80000701) { static int k; if (k++ < 400) { fprintf(stderr, "[sdr] fn=%04X:", fno); for (uint32_t i = 0; i < ssize && i < 64; i += 4) fprintf(stderr, " %08X", rd32(send + i)); fprintf(stderr, "\n"); } }
    { int i; for (i = 0; i < g_nrpcstat; i++) if (g_rpcstat[i].sid == sid && g_rpcstat[i].fno == fno) break;
      if (i == g_nrpcstat && i < 64) { g_rpcstat[i].sid = sid; g_rpcstat[i].fno = fno; g_nrpcstat++; } if (i < 64) g_rpcstat[i].n++; }
    if (sid == 0x80000100 || sid == 0x80000101)   // padman: controle
    {
        // o envio e a resposta usam o mesmo buffer: lê os argumentos antes de escrever
        uint32_t cmd = rd32(send), a1 = rd32(send + 4), a2 = rd32(send + 8), a4 = rd32(send + 16);
        if (recv && rsize) for (uint32_t i = 0; i < rsize; i += 4) wr32(recv + i, 0);
        if (cmd == 0x12) { if (recv) wr32(recv + 0xC, 0x400); }               // versão do padman (libpad 4.0)
        else if (cmd == 0x01) { pad_open(a1, a2, a4); if (recv) wr32(recv + 0xC, 1); }   // PortOpen
        else if (recv && rsize >= 16) wr32(recv + 0xC, 1);
        return 0;
    }
    // sceSdRemote (libsd do IOP chamado pelo EE): o tocador de vídeo toca o áudio do filme com
    // BlockTrans (PCM direto para o SPU2) e sincroniza a imagem pela posição da transferência
    // (BlockTransStatus). Aqui a posição anda no ritmo real do áudio: 48 kHz, 16 bits, estéreo.
    if (sid == 0x80000701)
    {
        extern unsigned long g_vsync_count;
        static uint32_t bt_addr, bt_size; static unsigned long bt_v0; static int bt_on;
        uint32_t w1 = rd32(send + 4), w2 = rd32(send + 8), w3 = rd32(send + 12), w4 = rd32(send + 16);
        uint32_t ret = 0;
        (void)w1;
        extern void audio_bt_start(uint32_t, uint32_t); extern void audio_bt_stop(void); extern uint32_t audio_bt_status(void);
        (void)bt_addr; (void)bt_size; (void)bt_v0; (void)bt_on;
        if (fno == 0x80E0)   // BlockTrans(canal, modo, endereço, tamanho[, início])
        {
            if ((w2 & 3) == 2) audio_bt_stop();   // parar
            else audio_bt_start(w3, w4);
        }
        else if (fno == 0x8100) ret = audio_bt_status();   // (metade << 24) | endereço atual
        if (recv && rsize) { for (uint32_t i = 0; i < rsize; i += 4) wr32(recv + i, 0); wr32(recv, ret); }
        return 0;
    }
    // driver de som do jogo (EZSOUND): confirma os comandos ecoando o número de sequência.
    // (os comandos em si — tocar, parar, volume — serão executados pelo mixer de áudio nativo)
    if (sid == 0x04649765 && RDA_ENV("RDA_EZLOG"))
    {   // diagnóstico: mostra os comandos do driver de som (palavras não nulas do pacote)
        static uint32_t lastsum; uint32_t sum = 0; for (uint32_t i = 8; i < ssize && i < 8192; i += 4) sum = sum * 31 + rd32(send + i);
        if (sum != lastsum) { lastsum = sum; extern unsigned long g_vsync_count; fprintf(stderr, "[ez] v%lu fn%u:", g_vsync_count, fno); int shown = 0; for (uint32_t i = 0; i < ssize && i < 8192 && shown < 48; i += 4) { uint32_t w = rd32(send + i); if (w) { fprintf(stderr, " [%X]=%08X", i, w); shown++; } } fprintf(stderr, "\n"); }
    }
    if (sid == 0x76510600 && RDA_ENV("RDA_EZLOG")) { extern unsigned long g_vsync_count; static uint32_t l0, l1; uint32_t a = rd32(send), b = rd32(send + 4); if (a != l0 || b != l1 || fno != 2) { l0 = a; l1 = b; fprintf(stderr, "[s76] v%lu fn%u: %08X %08X %08X %08X %08X %08X %08X %08X\n", g_vsync_count, fno, rd32(send), rd32(send+4), rd32(send+8), rd32(send+12), rd32(send+16), rd32(send+20), rd32(send+24), rd32(send+28)); } }
    if (sid == 0x76510600 && fno == 5 && ssize >= 6)
    {   // the game's 6 configuration bytes for the gun: to a real GunCon 2 when one is open (guncon_usb.c)
        extern void guncon_usb_config(const uint8_t c[6]); uint8_t c[6];
        for (int i = 0; i < 6; i++) c[i] = rd8(send + i);
        guncon_usb_config(c);
    }
    if (sid == 0x76510600 && fno == 2 && recv && rsize >= 8)
    {   // USBGUN.IRX (GunCon2): with the light-gun mode on, the PC pointer answers the poll (mods.c)
        extern int lightgun_report(uint8_t out[8]); extern int guncon_usb_relato(uint8_t out[8]);
        uint8_t r[8];
        if (!guncon_usb_relato(r) && !lightgun_report(r)) memset(r, 0, sizeof r);   // a real GunCon 2 first (guncon_usb.c)
        for (uint32_t i = 0; i < sizeof r; ++i) wr8(recv + i, r[i]);
        for (uint32_t i = sizeof r; i < rsize; ++i) wr8(recv + i, 0);
        return 0;
    }
    if (sid == 0x04649765)
    {
        if (fno == 0) { extern void spu_ez_packet(uint32_t, uint32_t); spu_ez_packet(send, ssize); }
        if (recv && rsize) for (uint32_t i = 0; i < rsize; i += 4) wr32(recv + i, 0);
        if (fno == 0 && recv && ssize >= 8) wr32(recv, rd32(send + 4));
        // + 8: nível do envelope de cada voz, com que o jogo sabe quais vozes estão livres (spu.c)
        if (fno == 0 && recv) { extern void spu_resposta(uint32_t, uint32_t); spu_resposta(recv, rsize); }
        // fila de transferências de dados de som (0x32A9C0): o IOP confirma o último pedido em 0x32E9C0
        if (fno == 0) wr32(0x0032E9C0, rd32(0x0032A9C4));
        { static int k; if (fno == 0 && k++ < 3) LOG("[som] cmd fn%u envia %08X (seq %u) recebe %08X | 32A9C4=%u 32E9C0=%u\n", fno, send, rd32(send + 4), recv, rd32(0x32A9C4), rd32(0x32E9C0)); }
        return 0;
    }
    if (sid == 0x80000400) { extern int mc_rpc(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t); if (mc_rpc(fno, send, ssize, recv, rsize)) return 0; }   // memory card (mc_hle.c)

    if ((sid & 0xFFFFFF00u) == 0x80000500u) { cdvd_rpc(sid, fno, send, ssize, recv, rsize, &h); if (h == 1) return 0; }
    static int shown[64]; static uint32_t seen[64][2]; static int ns;
    int known = 0;
    for (int i = 0; i < ns; i++) if (seen[i][0] == sid && seen[i][1] == fno) { known = 1; if (shown[i]++ > 2) goto done; }
    if (!known && ns < 64) { seen[ns][0] = sid; seen[ns][1] = fno; ns++; }
    LOG("[rpc] servidor 0x%08X função %u (envia %u bytes, recebe %u bytes)", sid, fno, ssize, rsize);
    if (ssize >= 4) LOG(" dados: %08X %08X %08X %08X", rd32(send), rd32(send + 4), rd32(send + 8), rd32(send + 12));
    LOG("\n");
done:
    if (!h && recv && rsize) for (uint32_t i = 0; i < rsize; i += 4) wr32(recv + i, 0);
    return 0;
}

// ------------------------------------------------------------------ módulos do IOP (.IRX)
// No PC os módulos não são carregados: os serviços deles são implementados aqui no runtime.
void hle_sif_load_module(Ctx* c)
{
    char path[160]; uint32_t p = c->r[4].uw; int i;
    for (i = 0; i < 159; i++) { path[i] = (char)rd8(p + i); if (!path[i]) break; }
    path[i] = 0;
    static int next_id = 0x20;
    int id = next_id++;
    LOG("[iop] módulo pedido: %s -> id %d (serviço implementado no PC)\n", path, id);
    if (c->r[7].uw) wr32(c->r[7].uw, 0);   // resultado do start do módulo
    c->r[2].d = id;
}

// saída de texto de depuração do jogo (printf dos desenvolvedores): vai para o nosso log
void hle_tty_write(Ctx* c)
{
    uint32_t p = c->r[4].uw; int n = c->r[5].w;
    char buf[1024]; int k = 0;
    for (int i = 0; i < n && k < 1023; i++) buf[k++] = (char)rd8(p + i);
    buf[k] = 0;
    static int lines; if (lines < 400) { fprintf(stderr, "[jogo] %s", buf); if (k && buf[k - 1] != '\n') fprintf(stderr, "\n"); lines++; }
    c->r[2].d = n;
}

// operações de cache do PS2: no PC não há nada a fazer
void hle_nada(Ctx* c) { (void)c; }

// PROVISÓRIO: o vídeo de abertura é pulado até o decodificador MPEG-2 (IPU) ficar pronto.
void hle_video_provisorio(Ctx* c)
{
    static int k; if (k++ < 3) fprintf(stderr, "[video] vídeo pulado (decodificador MPEG ainda em construção)\n");
    (void)c;
}

// projeção da câmera (0x00232C30): grava os parâmetros da tela. Com RDA_WIDESCREEN=1 usa largura de
// projeção 480 em vez de 640 (campo de visão 16:9; implementação do port, inspirada no patch widescreen da comunidade).
// A opção pode mudar com o jogo rodando (menu F1): antes ela só era lida do rda.ini na partida, e trocar a
// proporção pelo menu esticava a imagem sem mudar a projeção (3D "gordo" em 16:9, espremido ao voltar a 4:3).
// Agora as estruturas de tela já gravadas são corrigidas quando a opção muda (proj_tela_aplica).
volatile int g_ws_proj = -1;          // proporção que a projeção usa (1 = 16:9)
static uint32_t g_proj_end[16]; static int g_nproj;   // estruturas de tela que o jogo já preencheu
void proj_tela_aplica(int ws)
{   // (thread do jogo) troca a largura de projeção das estruturas já gravadas
    if (g_ws_proj == ws) return;
    union { float f; uint32_t u; } velha = { g_ws_proj == 1 ? 480.0f : 640.0f }, nova = { ws ? 480.0f : 640.0f };
    for (int i = 0; i < g_nproj; i++) if (rd32(g_proj_end[i] + 0x0C) == velha.u) wr32(g_proj_end[i] + 0x0C, nova.u);
    g_ws_proj = ws;
}
void hle_proj_tela(Ctx* c)
{
    if (g_ws_proj < 0) { const char* e = getenv("RDA_WIDESCREEN"); g_ws_proj = e && *e == '1'; }
    int ws = g_ws_proj;
    uint32_t a0 = c->r[4].uw;
    { int i; for (i = 0; i < g_nproj; i++) if (g_proj_end[i] == a0) break; if (i == g_nproj && g_nproj < 16) g_proj_end[g_nproj++] = a0; }
    union { float f; uint32_t u; } f0 = { 1.0f }, f1 = { 2048.0f }, f2 = { 640.0f }, f3, larg = { ws ? 480.0f : 640.0f };
    f3.u = rd32((uint32_t)(c->r[28].uw - 0x6A28));
    wr32(a0 + 0x04, f1.u); wr32(a0 + 0x20, f3.u); wr32(a0 + 0x10, f2.u); wr32(a0 + 0x1C, f0.u);
    wr32(a0 + 0x00, f1.u); wr32(a0 + 0x08, f0.u); wr32(a0 + 0x0C, larg.u); wr32(a0 + 0x14, f0.u); wr32(a0 + 0x18, f3.u);
    c->f[0] = f0.f; c->f[1] = f1.f; c->f[2] = f2.f; c->f[3] = f3.f; c->r[1].d = 0x44200000;
}
