// spu.c — vozes do SPU2 (efeitos sonoros e música do jogo) em C nativo.
// O jogo não toca som direto: a cada quadro ele monta um pacote de 8 KB para o driver de som do IOP
// (EZSOUND, servidor RPC 0x04649765) com:
//   [0x00] quantidade de entradas da lista em 0xA0
//   [0x04] número do pedido de transferência (muda quando há amostras novas para o SPU2)
//   [0x0C] destino na memória do SPU2 (bytes)   [0x10] tamanho (bytes); os dados chegaram antes por DMA da SIF
//   [0x48] por núcleo (2 x 0x18 bytes): KON, KOFF, VMIXL, VMIXR, VMIXEL, VMIXER (máscaras de 24 vozes)
//   [0xA0] lista de chamadas da libsd: meia-palavra 0 = tipo (1 = sceSdSetParam, 3 = sceSdSetAddr),
//          meia-palavra 1 = registrador da libsd (núcleo | voz << 1 | parâmetro << 8), palavra 1 = valor
// Aqui esses comandos tocam as amostras ADPCM com envelope ADSR, afinação e volume, como o SPU2.
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)

#define SPU_RAM (2u << 20)
static uint8_t g_spu_ram[SPU_RAM];
extern uint8_t g_iop_ram[];

enum { F_OFF, F_ATTACK, F_DECAY, F_SUSTAIN, F_RELEASE };
typedef struct
{
    uint32_t ssa, lsa, nax;     // endereços em bytes (blocos de 16 bytes)
    int lsa_set;                // LSAX gravado pelo jogo (o marcador de início de loop não sobrescreve)
    uint16_t pitch, adsr1, adsr2;
    int fase, nivel, ciclos;    // envelope
    uint32_t cont;              // contador de afinação (12 bits de fração)
    int16_t buf[28]; int pos;   // bloco ADPCM decodificado
    int32_t s1, s2;             // histórico do filtro ADPCM
    float h[4];                 // últimas 4 amostras (interpolação cúbica)
    int ativo, fim_bloco, fim_cauda;
    uint16_t vreg[2];           // registradores de volume (esq/dir) como o jogo gravou
    int sw_niv[2], sw_cic[2];   // varredura de volume (fade feito pelo próprio SPU2)
    float gl, gr;               // volume aplicado agora (anda suave até o alvo: sem "zíper"/estalo)
    float ult_l, ult_r;         // última saída da voz
    float cl, cr;               // cauda: o que a voz tocava quando foi cortada, descendo até zero
} Voz;
static Voz V[2][24];
static uint32_t g_vmixl[2] = { 0xFFFFFF, 0xFFFFFF }, g_vmixr[2] = { 0xFFFFFF, 0xFFFFFF };
static uint32_t g_ultimo_pedido = 0xFFFFFFFFu;
static int g_log = -1;

// ------------------------------------------------------------------ ADPCM
static void decodifica_bloco(Voz* v)
{
    static const int f0[5] = { 0, 60, 115, 98, 122 }, f1[5] = { 0, 0, -52, -55, -60 };
    const uint8_t* b = g_spu_ram + (v->nax & (SPU_RAM - 16));
    int shift = b[0] & 15, filtro = (b[0] >> 4) & 7, flags = b[1];
    if (shift > 12) shift = 9;
    if (filtro > 4) filtro = 4;
    if (flags & 4) { if (!v->lsa_set) v->lsa = v->nax; }   // início de loop
    for (int i = 0; i < 28; i++)
    {
        int nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        int32_t s = (int16_t)(nib << 12) >> shift;
        s += (v->s1 * f0[filtro] + v->s2 * f1[filtro] + 32) / 64;
        if (s > 32767) s = 32767; if (s < -32768) s = -32768;
        v->s2 = v->s1; v->s1 = s;
        v->buf[i] = (int16_t)s;
    }
    v->fim_bloco = flags & 3;   // bit 0 = fim do loop, bit 1 = repetir
    v->pos = 0;
}

static int16_t proxima_amostra(Voz* v)
{
    if (v->pos >= 28)
    {
        if (v->fim_bloco & 1)
        {
            if (v->fim_bloco & 2) v->nax = v->lsa;
            else
            {
                // Drain the two pending interpolation samples before stopping.
                // A release envelope does not turn a one-shot into a loop.
                if (v->fim_cauda++ == 2)
                {
                    v->fase = F_OFF;
                    v->nivel = 0;
                    v->ativo = 0;
                }
                return 0;
            }
        }
        else v->nax += 16;
        decodifica_bloco(v);
    }
    return v->buf[v->pos++];
}

// ------------------------------------------------------------------ envelope ADSR (como no SPU do PS1/PS2)
static int queda_exponencial(int delta, int nivel)
{
    // Signed fixed-point scaling rounds down. Truncating toward zero
    // would stall a quiet voice or a volume sweep above silence.
    return (delta * nivel - 0x7FFF) / 0x8000;
}

static void passo_envelope(Voz* v)
{
    int expo, desce, shift, passo;
    switch (v->fase)
    {
    case F_ATTACK:  expo = v->adsr1 >> 15; desce = 0; shift = (v->adsr1 >> 10) & 31; passo = 7 - ((v->adsr1 >> 8) & 3); break;
    case F_DECAY:   expo = 1; desce = 1; shift = (v->adsr1 >> 4) & 15; passo = -8; break;
    case F_SUSTAIN: expo = v->adsr2 >> 15; desce = (v->adsr2 >> 14) & 1; shift = (v->adsr2 >> 8) & 31;
                    passo = desce ? -8 + ((v->adsr2 >> 6) & 3) : 7 - ((v->adsr2 >> 6) & 3); break;
    case F_RELEASE: expo = (v->adsr2 >> 5) & 1; desce = 1; shift = v->adsr2 & 31; passo = -8; break;
    default: return;
    }
    int ciclos = 1 << (shift > 11 ? shift - 11 : 0);
    int delta = passo * (1 << (shift < 11 ? 11 - shift : 0));
    if (expo && !desce && v->nivel > 0x6000) ciclos *= 4;
    if (expo && desce) delta = queda_exponencial(delta, v->nivel);
    if (++v->ciclos < ciclos) return;
    v->ciclos = 0;
    v->nivel += delta;
    if (v->nivel > 0x7FFF) v->nivel = 0x7FFF;
    if (v->nivel < 0) v->nivel = 0;
    switch (v->fase)
    {
    case F_ATTACK: if (v->nivel >= 0x7FFF) v->fase = F_DECAY; break;
    case F_DECAY: if (v->nivel <= ((v->adsr1 & 15) + 1) * 0x800) v->fase = F_SUSTAIN; break;
    case F_SUSTAIN:
    case F_RELEASE: if (desce && v->nivel == 0) { v->fase = F_OFF; v->ativo = 0; } break;
    }
}

static float alvo_vol(Voz* v, int lado, int passo);
static void key_on(int c, int n, int novo_lsa)
{
    Voz* v = &V[c][n];
    if (g_log > 0)
    {   // diagnóstico: som novo por cima de uma voz que ainda tocava audível (= som cortado)
        static unsigned total, cortes; total++;
        if (v->ativo && v->fase != F_RELEASE && v->nivel > 0x800) { cortes++; LOG("[spu] corte núcleo %d voz %2d (nível %d, ssa %06X)\n", c, n, v->nivel, v->ssa); }
        if ((total & 31) == 0) LOG("[spu] key-ons %u, cortes %u\n", total, cortes);
    }
    if (v->ativo) { v->cl += v->ult_l; v->cr += v->ult_r; }   // a nota anterior sai suave, sem degrau
    else { v->gl = alvo_vol(v, 0, 0); v->gr = alvo_vol(v, 1, 0); }
    v->ult_l = v->ult_r = 0;
    v->fim_cauda = 0;
    // A key-on starts a new sample. An explicit loop address from this
    // packet still applies, but a previous sample's override must expire.
    v->lsa_set = novo_lsa;
    v->nax = v->ssa; if (!v->lsa_set) v->lsa = v->ssa;
    v->s1 = v->s2 = 0; v->h[0] = v->h[1] = v->h[2] = v->h[3] = 0; v->cont = 0;
    v->fase = F_ATTACK; v->nivel = 0; v->ciclos = 0; v->ativo = 1;
    decodifica_bloco(v);
    if (g_log > 0) LOG("[spu] KON núcleo %d voz %2d ssa %06X afinação %04X adsr %04X/%04X vol %d/%d\n", c, n, v->ssa, v->pitch, v->adsr1, v->adsr2, (int)v->gl, (int)v->gr);
}
static void key_off(int c, int n)
{
    Voz* v = &V[c][n];
    // Repeated key-off commands must preserve the release timer.
    if (!v->ativo || v->fase == F_OFF || v->fase == F_RELEASE) return;
    if (g_log > 0) LOG("[spu] KOFF núcleo %d voz %2d nível %d ssa %06X nax %06X\n", c, n, v->nivel, v->ssa, v->nax);
    v->fase = F_RELEASE;
    v->ciclos = 0;
}

// volume de uma voz: modo fixo (15 bits com sinal) ou varredura (o SPU2 sobe/desce o volume sozinho,
// usado para fade de música). bit 15 = varredura, 14 = exponencial, 13 = descendo, 12 = fase invertida,
// bits 0..6 = velocidade (como no envelope ADSR). Antes a varredura pulava direto para o fim = estalo.
static void grava_vol(Voz* v, int lado, uint32_t val)
{
    uint16_t novo = (uint16_t)val;
    if ((novo & 0x8000) && !(v->vreg[lado] & 0x8000))
    {   // começou uma varredura: parte do volume atual
        float g = lado ? v->gr : v->gl; int m = (int)(g < 0 ? -g : g);
        v->sw_niv[lado] = m > 0x7FFF ? 0x7FFF : m; v->sw_cic[lado] = 0;
    }
    v->vreg[lado] = novo;
}
static float alvo_vol(Voz* v, int lado, int passo_agora)
{
    uint32_t r = v->vreg[lado];
    if (!(r & 0x8000)) return (float)(int16_t)((r & 0x7FFF) << 1);
    int* niv = &v->sw_niv[lado];
    if (passo_agora)
    {
        int expo = (r >> 14) & 1, desce = (r >> 13) & 1, shift = (r >> 2) & 31;
        int passo = desce ? -8 + (int)(r & 3) : 7 - (int)(r & 3);
        int ciclos = 1 << (shift > 11 ? shift - 11 : 0);
        int delta = passo * (1 << (shift < 11 ? 11 - shift : 0));
        if (expo && !desce && *niv > 0x6000) ciclos *= 4;
        if (expo && desce) delta = queda_exponencial(delta, *niv);
        if (++v->sw_cic[lado] >= ciclos)
        {
            v->sw_cic[lado] = 0; *niv += delta;
            if (*niv > 0x7FFF) *niv = 0x7FFF; if (*niv < 0) *niv = 0;
        }
    }
    return (float)((r & 0x1000) ? -*niv : *niv);
}

// ------------------------------------------------------------------ pacote do driver de som
void audio_trava(void); void audio_destrava(void);
static void ez_packet(uint32_t send, uint32_t ssize);
static void vs_comando(uint32_t send, uint32_t ssize); static void vs_resposta(uint32_t recv, uint32_t rsize);
void spu_ez_packet(uint32_t send, uint32_t ssize) { audio_trava(); ez_packet(send, ssize); audio_destrava(); }
static void ez_packet(uint32_t send, uint32_t ssize)
{
    if (g_log < 0) g_log = getenv("RDA_SPULOG") != 0;
    if (ssize < 0xA0) return;
    uint32_t pedido = rd32(send + 4), dest = rd32(send + 0x0C), tam = rd32(send + 0x10);
    if (g_log > 0)
    {   // diagnóstico: campos de controle (fora da lista de registradores) quando mudam
        static uint32_t ult[40]; int mudou = 0; uint32_t cur[40];
        for (int i = 0; i < 40; i++) { cur[i] = rd32(send + i * 4); if (i >= 18 && i < 30) cur[i] = 0; if (i != 0 && cur[i] != ult[i]) mudou = 1; }
        if (mudou) { extern unsigned long g_vsync_count; LOG("[ezc] v%lu", g_vsync_count); for (int i = 1; i < 40; i++) if (cur[i]) LOG(" [%X]=%X", i * 4, cur[i]); LOG("\n"); memcpy(ult, cur, sizeof ult); }
    }
    if (pedido != g_ultimo_pedido)
    {   // transferência de amostras: os dados chegaram por DMA da SIF no buffer do IOP (endereço 0)
        g_ultimo_pedido = pedido;
        if (tam >= 16 && dest < SPU_RAM && tam <= SPU_RAM - dest && tam <= (2u << 20))
        {
            memcpy(g_spu_ram + dest, g_iop_ram, tam);
            if (g_log > 0) LOG("[spu] amostras: %X bytes -> SPU2 %06X\n", tam, dest);
        }
    }
    vs_comando(send, ssize);   // a música (stream VAG): fila, começar/parar, modo e volume dos canais
    uint32_t n = rd32(send);
    uint32_t novos_lsa[2] = {0, 0};
    if (n > (ssize - 0xA0) / 8) n = (ssize - 0xA0) / 8;
    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t w = rd32(send + 0xA0 + i * 8), val = rd32(send + 0xA4 + i * 8);
        uint32_t tipo = w & 0xFFFF, reg = w >> 16;
        int c = reg & 1, nv = (reg >> 1) & 31, par = (reg >> 8) & 0xFF;
        if (nv >= 24) continue;
        Voz* v = &V[c][nv];
        if (tipo == 1)
            switch (par)
            {
            case 0x00: grava_vol(v, 0, val); break;
            case 0x01: grava_vol(v, 1, val); break;
            case 0x02: v->pitch = val & 0x3FFF; break;
            case 0x03: v->adsr1 = (uint16_t)val; break;
            case 0x04: v->adsr2 = (uint16_t)val; break;
            }
        else if (tipo == 3)
            switch (par)
            {
            case 0x20: v->ssa = val & (SPU_RAM - 16); break;
            case 0x21:
                v->lsa = val & (SPU_RAM - 16);
                v->lsa_set = 1;
                novos_lsa[c] |= 1u << nv;
                break;
            case 0x22: v->nax = val & (SPU_RAM - 16); break;
            }
    }
    for (int c = 0; c < 2; c++)
    {
        uint32_t b = send + 0x48 + c * 0x18;
        uint32_t kon = rd32(b), koff = rd32(b + 4);
        g_vmixl[c] = rd32(b + 8); g_vmixr[c] = rd32(b + 12);
        for (int k = 0; k < 24; k++) if (koff & (1u << k)) key_off(c, k);
        for (int k = 0; k < 24; k++) if (kon & (1u << k)) key_on(c, k, (novos_lsa[c] >> k) & 1);
    }
}

// Resposta do driver de som ao pacote (iop_hle.c): o jogo copia os 256 bytes para 0x32E9C0 e lê em +8 o
// nível do envelope de cada voz (ENVX, meia-palavra por voz, núcleo * 24 + voz; func_0016D6B8). É com ele
// que o jogo sabe que uma voz terminou: nível 0 por 4 quadros = voz livre para o próximo som. Antes o port
// respondia 0 para todas, então toda voz ficava "livre" logo depois de começar e o som seguinte (gemido de
// zumbi, passo, tiro) entrava nela e cortava o que ainda tocava.
// Uma voz ainda tocando nunca responde 0 (no começo do ataque o nível ainda não subiu, e a mixagem anda em
// blocos na outra thread).
void spu_resposta(uint32_t recv, uint32_t rsize)
{
    if (rsize < 8 + 48 * 2) return;
    audio_trava();
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 24; k++)
        {
            const Voz* v = &V[c][k];
            const int nivel = v->ativo && v->fase != F_OFF ? (v->nivel > 0 ? v->nivel : 1) : 0;
            wr16(recv + 8 + (c * 24 + k) * 2, (uint16_t)nivel);
        }
    vs_resposta(recv, rsize);
    audio_destrava();
}

// ------------------------------------------------------------------ mixagem (48 kHz)
// interpolação cúbica (4 amostras, como o filtro de 4 pontos do SPU2) em vez de linear: som mais limpo,
// sem o chiado metálico dos agudos
static inline float cubica(const float* h, float t)
{
    float p0 = h[0], p1 = h[1], p2 = h[2], p3 = h[3];
    return p1 + 0.5f * t * (p2 - p0 + t * (2.f * p0 - 5.f * p1 + 4.f * p2 - p3 + t * (3.f * (p1 - p2) + p3 - p0)));
}
// ------------------------------------------------------------------ música: stream VAG do EZSOUND (2026-12-06)
// A música do Dead Aim não passa pelas vozes do pacote: o EZSOUND.IRX ("cavia EzSound driver 1.1") tem um tocador
// de stream (VagStream*) que o port não tinha, então o jogo pedia a música e nunca recebia onde pôr os dados. O
// protocolo, lido do IRX (dispatch, tVagStreamPlay, iVagStreamNextTrans) e do lado do jogo (0x16EE08, 0x16F458):
//  - 4 buffers de 0x40800 bytes na memória do IOP. A resposta lista os livres em +0x68 (quantidade) e +0x6C
//    (endereços; cada um sai da lista uma vez). O jogo lê do disco um pedaço do bgm.bin (SNDIMAGE.BIN), manda por
//    DMA da SIF para o buffer e o põe na fila de um dos 2 canais do stream: comando +0x24 (quantidade) e +0x28
//    (pares canal, endereço).
//  - Cada pedaço: cabeçalho "FILp" (+0x08 início dos dados, +0x1C canais de áudio = 2, +0x20 distância entre eles,
//    +0x24 bytes por canal) e um "VAGp" em +0x100 com a taxa em +0x110 (32000). Esquerdo e direito em ADPCM do SPU2.
//  - Comando +0x18: 1 = começar (só no estado 1), 2 = parar (só no estado 6). +0x1C[canal] modo (1 toca, 2 descarta o
//    pedaço atual, 0 segura em silêncio), +0x20[canal] volume (0..0x3FFF; o esquerdo só na saída esquerda e o
//    direito só na direita, como o IRX com stereo = 0).
//  - O IRX consome os dados em meios-buffers de 0x200 bytes por canal de áudio; quando o pedaço acaba ele volta para
//    a lista de livres e o próximo da fila entra. Resposta +0x90 + canal*8: tocando, tamanho da fila, bytes restantes
//    (o jogo vê o canal livre quando os três são 0). +0x7C estado, +0x80 taxa, +0x84 afinação.
// RDA_MUSICA_ANTIGA=1: sem o stream (como antes: sem música). RDA_MUSICALOG=1: diagnóstico.
#define VS_BUF0 0x000F0000u
#define VS_TAM 0x40800u
typedef struct
{
    uint32_t buf; int32_t resta; uint32_t ptr[2]; int naud;
    uint16_t modo, tocando, vol;
    uint32_t fila[4]; int fl, fe, fn;
    uint32_t seg[2]; int seg_resta;                 // meio-buffer tocando agora (endereço no IOP, 0 = silêncio)
    int32_t s1[2], s2[2]; int16_t amo[2][28]; int pos; float h[2][4]; uint32_t cont;
    float gl, gr;
    int ambiente;                                   // pedaço "AmbSt..." (som do lugar) e não música "bg.."
} VsCanal;
// Volumes do menu (Audio): música = os pedaços "bg" do stream; efeitos = as vozes do SPU2 e o ambiente
// ("AmbSt") do stream. Os filmes e o volume geral ficam no audio.c. Mudam com audio_trava (audio.c).
static float sp_vol_mus = 1.f, sp_vol_efe = 1.f, sp_efe_atual = 1.f;
void spu_volumes(float musica, float efeitos)
{   // RDA_VOL_GRUPOS_ANTIGO=1: só o volume geral, como antes
    if (getenv("RDA_VOL_GRUPOS_ANTIGO")) return;
    sp_vol_mus = musica < 0 ? 0 : musica > 1 ? 1 : musica; sp_vol_efe = efeitos < 0 ? 0 : efeitos > 1 ? 1 : efeitos;
}
static VsCanal VS[2];
static uint32_t vs_livres[4]; static int vs_nlivres;
static int vs_estado, vs_ligado = -1, vs_log = -1;
static int vs_pico[2];
static uint32_t vs_taxa = 32000, vs_pitch = 0xAAA, vs_int_spu, vs_int_trans;

static void vs_inicia(void)
{
    if (vs_ligado >= 0) return;
    vs_ligado = getenv("RDA_MUSICA_ANTIGA") == NULL; vs_log = getenv("RDA_MUSICALOG") != NULL;
    memset(VS, 0, sizeof VS);
    for (int i = 0; i < 4; i++) vs_livres[i] = VS_BUF0 + i * VS_TAM;
    vs_nlivres = 4; vs_estado = 1;
}
static void vs_livre(uint32_t b) { if (b && vs_nlivres < 4) vs_livres[vs_nlivres++] = b; }
static uint32_t vs_r32(uint32_t a) { uint32_t v; memcpy(&v, g_iop_ram + (a & 0x1FFFFC), 4); return v; }
static void vs_dados(VsCanal* c)
{   // VagStreamSetDataSelf
    const uint32_t b = c->buf, ini = vs_r32(b + 8), passo = vs_r32(b + 0x20);
    c->resta = (int32_t)vs_r32(b + 0x24);
    c->naud = (int)vs_r32(b + 0x1C); if (c->naud > 2) c->naud = 2; if (c->naud < 0) c->naud = 0;
    { const uint8_t* nome = g_iop_ram + ((b + 0x120) & 0x1FFFFF); c->ambiente = (nome[0] | 0x20) == 'a' && (nome[1] | 0x20) == 'm' && (nome[2] | 0x20) == 'b'; }
    for (int i = 0; i < c->naud; i++) c->ptr[i] = b + ini + i * passo;
}
static void vs_proximo(VsCanal* c, int n)
{   // iVagStreamNextTrans: o próximo meio-buffer de cada canal de áudio
    c->seg[0] = c->seg[1] = 0; c->seg_resta = n;
    if (c->buf && c->resta <= 0) { vs_livre(c->buf); c->buf = 0; }
    if (!c->buf)
    {
        if (!c->fn) { c->tocando = 0; c->resta = 0; return; }
        c->buf = c->fila[c->fl]; c->fl = (c->fl + 1) & 3; c->fn--;
        vs_dados(c);
        if (vs_log > 0) { extern unsigned long g_vsync_count; char nome[17]; memcpy(nome, g_iop_ram + ((c->buf + 0x120) & 0x1FFFFF), 16); nome[16] = 0;
            LOG("[musica] v%lu canal %d: pedaço %06X \"%s\" %d bytes por canal, modo %u vol %X (pico do anterior %d)\n", g_vsync_count, (int)(c - VS), c->buf, nome, c->resta, c->modo, c->vol, vs_pico[c - VS]); vs_pico[c - VS] = 0; }
    }
    if (c->modo == 1)
    {
        for (int i = 0; i < c->naud; i++) { c->seg[i] = c->ptr[i]; c->ptr[i] += n; }
        c->resta -= n; c->tocando = 2;
    }
    else if (c->modo == 2) { c->resta = 0; c->tocando = 1; }
}
static void vs_para_tudo(void)
{   // estado 8 do tVagStreamPlay: tudo de volta para a lista de livres
    for (int k = 0; k < 2; k++)
    {
        VsCanal* c = &VS[k];
        if (c->buf) vs_livre(c->buf);
        while (c->fn) { vs_livre(c->fila[c->fl]); c->fl = (c->fl + 1) & 3; c->fn--; }
        c->buf = 0; c->resta = 0; c->tocando = 0; c->seg[0] = c->seg[1] = 0; c->seg_resta = 0;
    }
    vs_estado = 1;
}
static void vs_comando(uint32_t send, uint32_t ssize)
{
    vs_inicia();
    if (!vs_ligado || ssize < 0x48) return;
    uint32_t n = rd32(send + 0x24); if (n > 4) n = 4;
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t k = rd32(send + 0x28 + i * 8) & 1, b = rd32(send + 0x2C + i * 8);
        VsCanal* c = &VS[k];
        if (c->fn < 4) { c->fila[c->fe] = b; c->fe = (c->fe + 1) & 3; c->fn++; }
    }
    const uint32_t cmd = rd32(send + 0x18);
    if (cmd == 1 && vs_estado == 1) vs_estado = 2;
    else if (cmd == 2 && vs_estado == 6) vs_para_tudo();
    for (int k = 0; k < 2; k++) { VS[k].modo = rd16(send + 0x1C + k * 2); VS[k].vol = rd16(send + 0x20 + k * 2); }
    if (vs_log > 0 && (cmd || n)) { extern unsigned long g_vsync_count; LOG("[musica] v%lu comando %u, %u na fila, estado %d, modo %u/%u vol %X/%X\n", g_vsync_count, cmd, n, vs_estado, VS[0].modo, VS[1].modo, VS[0].vol, VS[1].vol); }
}
static void vs_resposta(uint32_t recv, uint32_t rsize)
{
    vs_inicia();
    if (!vs_ligado || rsize < 0xA0) return;
    wr32(recv + 0x68, (uint32_t)vs_nlivres);
    for (int i = 0; i < 4; i++) wr32(recv + 0x6C + i * 4, i < vs_nlivres ? vs_livres[i] : 0);
    vs_nlivres = 0;
    wr32(recv + 0x7C, (uint32_t)vs_estado); wr32(recv + 0x80, vs_taxa); wr32(recv + 0x84, vs_pitch);
    wr32(recv + 0x88, vs_int_spu); wr32(recv + 0x8C, vs_int_trans);
    for (int k = 0; k < 2; k++)
    {
        wr16(recv + 0x90 + k * 8, VS[k].tocando); wr16(recv + 0x92 + k * 8, (uint16_t)VS[k].fn);
        wr32(recv + 0x94 + k * 8, (uint32_t)VS[k].resta);
    }
}
static void vs_bloco(VsCanal* c, int i)
{   // um bloco ADPCM de 16 bytes do meio-buffer (os marcadores de loop do bloco são do SPU2: ignorados)
    static const int f0[5] = { 0, 60, 115, 98, 122 }, f1[5] = { 0, 0, -52, -55, -60 };
    uint8_t z[16] = { 0 };
    const uint8_t* b = c->seg[i] ? g_iop_ram + (c->seg[i] & 0x1FFFF0) : z;
    int shift = b[0] & 15, filtro = (b[0] >> 4) & 7;
    if (shift > 12) shift = 9;
    if (filtro > 4) filtro = 4;
    for (int j = 0; j < 28; j++)
    {
        int nib = (b[2 + j / 2] >> ((j & 1) * 4)) & 15;
        int32_t s = (int16_t)(nib << 12) >> shift;
        s += (c->s1[i] * f0[filtro] + c->s2[i] * f1[filtro] + 32) / 64;
        if (s > 32767) s = 32767; if (s < -32768) s = -32768;
        c->s2[i] = c->s1[i]; c->s1[i] = s; c->amo[i][j] = (int16_t)s;
    }
    if (c->seg[i]) c->seg[i] += 16;
}
static void vs_mix(int32_t* lr, int frames)
{
    if (vs_ligado <= 0) return;
    if (vs_estado == 2)
    {   // começo: os dois meios-buffers de cada canal, a taxa dos pedaços (VagStreamAnalizeData) e as vozes ligadas
        for (int k = 0; k < 2; k++) { VsCanal* c = &VS[k]; c->pos = 28; c->cont = 0; memset(c->h, 0, sizeof c->h); c->s1[0] = c->s1[1] = c->s2[0] = c->s2[1] = 0; vs_proximo(c, 0x400); }
        vs_taxa = 32000;
        for (int k = 0; k < 2; k++) if (VS[k].buf) { const uint32_t t = vs_r32(VS[k].buf + 0x110); if (t && t < vs_taxa) vs_taxa = t; }
        vs_pitch = (uint32_t)(((uint64_t)vs_taxa << 12) / 48000);
        vs_estado = 6;
        if (vs_log > 0) LOG("[musica] tocando: %u Hz (afinação %X)\n", vs_taxa, vs_pitch);
    }
    if (vs_estado != 6) return;
    static FILE* wav; static int wav_ini;
    if (!wav_ini) { wav_ini = 1; const char* w = getenv("RDA_MUSICA_WAV"); if (w) wav = fopen(w, "wb"); }   // só a música, PCM cru 48 kHz estéreo
    int32_t* base = lr; int32_t tmp[2 * 800]; if (wav && frames <= 800) { memset(tmp, 0, sizeof(int32_t) * 2 * frames); lr = tmp; }
    for (int k = 0; k < 2; k++)
    {
        VsCanal* c = &VS[k];
        const float al = c->vol * 2.f / 32768.f * (c->ambiente ? sp_vol_efe : sp_vol_mus), ar = al;   // (registrador fixo: valor << 1, como alvo_vol)
        for (int f = 0; f < frames; f++)
        {
            c->gl += (al - c->gl) * 0.002f; c->gr += (ar - c->gr) * 0.002f;
            const float t = (c->cont & 0xFFF) * (1.f / 4096);
            const float sl = cubica(c->h[0], t), sr = cubica(c->h[1], t);
            lr[f * 2] += (int32_t)(sl * c->gl); lr[f * 2 + 1] += (int32_t)(sr * c->gr);
            if (vs_log > 0) { int m = (int)(sl * c->gl), m2 = (int)(sr * c->gr); m = m < 0 ? -m : m; m2 = m2 < 0 ? -m2 : m2; if (m2 > m) m = m2; if (m > vs_pico[k]) vs_pico[k] = m; }
            c->cont += vs_pitch;
            while (c->cont >= 0x1000)
            {
                c->cont -= 0x1000;
                if (c->pos >= 28)
                {
                    if (c->seg_resta <= 0) { vs_proximo(c, 0x200); vs_int_spu++; vs_int_trans++; }
                    vs_bloco(c, 0); vs_bloco(c, 1); c->seg_resta -= 16; c->pos = 0;
                }
                for (int i = 0; i < 2; i++) { c->h[i][0] = c->h[i][1]; c->h[i][1] = c->h[i][2]; c->h[i][2] = c->h[i][3]; c->h[i][3] = c->amo[i][c->pos]; }
                c->pos++;
            }
        }
    }
    if (lr != base)
    {
        int16_t o[2 * 800];
        for (int i = 0; i < frames * 2; i++) { base[i] += lr[i]; o[i] = (int16_t)(lr[i] > 32767 ? 32767 : lr[i] < -32768 ? -32768 : lr[i]); }
        fwrite(o, 4, (size_t)frames, wav);
    }
}

void spu_mix(int32_t* lr, int frames)
{
    vs_mix(lr, frames);   // a música (stream VAG), antes das vozes
    // as vozes (efeitos, vozes, sons do lugar) vão para um buffer à parte e entram com o volume de efeitos;
    // RDA_VOL_GRUPOS_ANTIGO=1: direto, como antes (o volume de efeitos não vale)
    static int antigo = -1; if (antigo < 0) antigo = getenv("RDA_VOL_GRUPOS_ANTIGO") != NULL;
    int32_t tmp[2 * 800]; int32_t* const saida = lr;
    const int separado = !antigo && frames <= 800 && (sp_vol_efe != 1.f || sp_efe_atual != 1.f);
    if (separado) { memset(tmp, 0, sizeof(int32_t) * 2 * frames); lr = tmp; }
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 24; k++)
        {
            Voz* v = &V[c][k];
            if (!v->ativo && v->cl > -1.f && v->cl < 1.f && v->cr > -1.f && v->cr < 1.f) { v->cl = v->cr = 0; continue; }
            int ml = (g_vmixl[c] >> k) & 1, mr = (g_vmixr[c] >> k) & 1;
            uint32_t p = v->pitch ? v->pitch : 0x1000;
            for (int i = 0; i < frames; i++)
            {
                float ol = 0, or_ = 0;
                if (v->ativo)
                {
                    float s = cubica(v->h, (v->cont & 0xFFF) * (1.f / 4096));
                    s = s * v->nivel * (1.f / 32768);
                    v->gl += (alvo_vol(v, 0, 1) - v->gl) * 0.02f;   // ~1 ms até o volume novo
                    v->gr += (alvo_vol(v, 1, 1) - v->gr) * 0.02f;
                    ol = ml ? s * v->gl * (1.f / 32768) : 0; or_ = mr ? s * v->gr * (1.f / 32768) : 0;
                    v->ult_l = ol; v->ult_r = or_;
                    v->cont += p;
                    while (v->cont >= 0x1000 && v->ativo)
                    {
                        v->cont -= 0x1000;
                        v->h[0] = v->h[1]; v->h[1] = v->h[2]; v->h[2] = v->h[3];
                        v->h[3] = proxima_amostra(v);
                    }
                    if (v->ativo) passo_envelope(v);
                    if (!v->ativo) { v->cl += v->ult_l; v->cr += v->ult_r; v->ult_l = v->ult_r = 0; }   // a amostra acabou seca: cauda
                }
                if (v->cl != 0 || v->cr != 0)
                {   // cauda de ~3 ms de uma nota cortada
                    ol += v->cl; or_ += v->cr; v->cl *= 0.985f; v->cr *= 0.985f;
                    if (v->cl > -0.5f && v->cl < 0.5f && v->cr > -0.5f && v->cr < 0.5f) v->cl = v->cr = 0;
                }
                lr[i * 2] += (int32_t)ol; lr[i * 2 + 1] += (int32_t)or_;
                if (!v->ativo && v->cl == 0 && v->cr == 0) break;
            }
        }
    if (separado)
        for (int i = 0; i < frames; i++)
        {   // ~10 ms até o volume novo: sem estalo ao arrastar o controle
            sp_efe_atual += (sp_vol_efe - sp_efe_atual) * 0.002f;
            if (sp_efe_atual > sp_vol_efe - 0.0005f && sp_efe_atual < sp_vol_efe + 0.0005f) sp_efe_atual = sp_vol_efe;
            saida[i * 2] += (int32_t)(tmp[i * 2] * sp_efe_atual); saida[i * 2 + 1] += (int32_t)(tmp[i * 2 + 1] * sp_efe_atual);
        }
}
