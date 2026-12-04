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
void spu_mix(int32_t* lr, int frames)
{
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
}
