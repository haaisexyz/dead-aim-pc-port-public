// nativo.c — despachante e teste diferencial das funções do jogo reescritas em C++ (fase 2).
// Veja nativo.h para os modos e as variáveis de ambiente.
//
// Teste diferencial de uma chamada (sempre na thread do jogo):
//   1. guarda o estado de entrada: contexto da CPU, RAM de 32 MB, scratchpad e memória do VU0;
//   2. roda a função traduzida (a referência). Se ela fez algo fora da RAM (syscall, registrador de
//      hardware), a chamada não pode ser repetida: conta como "impura" e o resultado dela fica valendo;
//   3. guarda o estado de saída da traduzida, volta ao estado de entrada e roda a nativa;
//   4. compara: v0 ou f0 conforme o tipo de retorno, os registradores que o chamador preserva
//      (s0-s7, gp, sp, fp, ra) e toda a RAM, menos a pilha abaixo de sp (quadro da função, já morto);
//   5. volta ao estado de saída da traduzida, então o jogo segue exatamente como seguiria sem o teste.
// Dentro da execução de referência, toda função registrada roda a versão traduzida; dentro da nativa,
// as nativas chamam nativas sem teste aninhado.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ee.h"
#include "nativo.h"

uint8_t g_nat_modo[1 << 20];          // 0 = traduzida, 1 = nativa, 2 = diferencial
uint32_t g_nat_bypass;                // a próxima entrada nesta função roda a traduzida (uma vez)
volatile unsigned long g_nat_efeitos; // contado em ee_syscall e nos acessos a hardware (ee_rt.c)
int g_nat_irq;                         // > 0 enquanto um tratador de interrupção roda (call_handlers em ee_rt.c)

enum { MODO_TRADUZIDA = 0, MODO_NATIVA = 1, MODO_DIFF = 2 };
#define MAX_NATIVAS 4096
#define PILHA_IGNORADA 0x10000        // bytes abaixo de sp que não entram na comparação

typedef struct {
    uint32_t endereco;
    const char* nome;
    NativoRetorno ret;
    NativoFn nativa;
    FuncPtr traduzida;
    unsigned long chamadas, iguais, diferentes, impuras;
} Nativa;

static Nativa g_nat[MAX_NATIVAS];
static int g_n;
static uint16_t* g_idx;               // (endereço >> 2) & 0xFFFFF -> índice + 1
static int g_amostras = 64;
static uint8_t *g_ram_entrada, *g_ram_saida;
static uint8_t g_spr_entrada[16384], g_spr_saida[16384], g_vu0_entrada[4096], g_vu0_saida[4096];
static unsigned long g_ultimo_resumo;
static char g_cham_erro[256];        // primeira chamada que não bateu (teste diferencial)

extern const FuncEntry g_funcs[];
extern const int g_func_count;
extern unsigned long g_vsync_count;

void nativo_registra(uint32_t endereco, const char* nome, NativoRetorno ret, NativoFn fn)
{
    if (g_n >= MAX_NATIVAS) { fprintf(stderr, "[nativo] tabela cheia: %s ignorada\n", nome); return; }
    Nativa* n = &g_nat[g_n++];
    memset(n, 0, sizeof *n);
    n->endereco = endereco; n->nome = nome; n->ret = ret; n->nativa = fn;
}

static FuncPtr acha_traduzida(uint32_t a)
{
    int lo = 0, hi = g_func_count - 1;
    while (lo <= hi)
    {
        int m = (lo + hi) / 2;
        if (g_funcs[m].addr == a) return g_funcs[m].fn;
        if (g_funcs[m].addr < a) lo = m + 1; else hi = m - 1;
    }
    return 0;
}

static int na_lista(const char* lista, uint32_t a)
{
    for (const char* p = lista; p && *p; )
    {
        char* fim; unsigned long v = strtoul(p, &fim, 16);
        if (fim == p) break;
        if ((uint32_t)v == a) return 1;
        p = *fim == ',' ? fim + 1 : fim;
    }
    return 0;
}

void nativo_inicia(void)
{
    const char* m = getenv("RDA_NATIVO");
    int modo = MODO_NATIVA;
    if (m && !strcmp(m, "off")) modo = MODO_TRADUZIDA;
    if (m && !strcmp(m, "diff")) modo = MODO_DIFF;
    const char* off = getenv("RDA_NATIVO_OFF");
    if (getenv("RDA_NATIVO_AMOSTRAS")) g_amostras = atoi(getenv("RDA_NATIVO_AMOSTRAS"));
    g_idx = (uint16_t*)calloc(1 << 20, sizeof *g_idx);
    int ligadas = 0;
    for (int i = 0; i < g_n; i++)
    {
        Nativa* n = &g_nat[i];
        n->traduzida = acha_traduzida(n->endereco);
        if (!n->traduzida) { fprintf(stderr, "[nativo] %08X %s: não há função traduzida nesse endereço; ignorada\n", n->endereco, n->nome); continue; }
        uint32_t k = (n->endereco >> 2) & 0xFFFFF;
        if (g_idx[k]) { fprintf(stderr, "[nativo] %08X %s: endereço registrado duas vezes; ignorada\n", n->endereco, n->nome); continue; }
        g_idx[k] = (uint16_t)(i + 1);
        int mi = na_lista(off, n->endereco) ? MODO_TRADUZIDA : modo;
        g_nat_modo[k] = (uint8_t)mi;
        ligadas += mi != MODO_TRADUZIDA;
    }
    if (modo == MODO_DIFF)
    {
        g_ram_entrada = (uint8_t*)malloc(RAM_SIZE);
        g_ram_saida = (uint8_t*)malloc(RAM_SIZE);
        if (!g_ram_entrada || !g_ram_saida) { fprintf(stderr, "[nativo] sem memória para o modo diff; usando as nativas\n"); for (int i = 0; i < (1 << 20); i++) if (g_nat_modo[i] == MODO_DIFF) g_nat_modo[i] = MODO_NATIVA; }
    }
    fprintf(stderr, "[nativo] %d funções nativas registradas, %d ligadas, modo %s, %d amostras\n", g_n, ligadas,
            modo == MODO_DIFF ? "diff" : modo == MODO_NATIVA ? "nativa" : "traduzida", g_amostras);
}

static void define_retorno(Ctx* c, const Nativa* n, const Ctx* ref, int* igual)
{
    if (n->ret == NAT_INT && c->r[2].d != ref->r[2].d) *igual = 0;
    if (n->ret == NAT_FLOAT && c->fu[0] != ref->fu[0]) *igual = 0;
}

static const int k_preservados[] = { 16, 17, 18, 19, 20, 21, 22, 23, 28, 29, 30, 31 };

static void compara(const Nativa* n, Ctx* c, const Ctx* ref, uint32_t sp)
{
    int igual = 1;
    char det[512]; int nd = 0; det[0] = 0;
    if (g_cham_erro[0]) { igual = 0; nd += snprintf(det + nd, sizeof det - nd, "%s", g_cham_erro); }
    define_retorno(c, n, ref, &igual);
    if (!igual) nd += snprintf(det + nd, sizeof det - nd, " v0 %llX (traduzida %llX)", (unsigned long long)c->r[2].d, (unsigned long long)ref->r[2].d);
    for (unsigned i = 0; i < sizeof k_preservados / sizeof *k_preservados; i++)
    {
        int r = k_preservados[i];
        if (c->r[r].ud[0] != ref->r[r].ud[0] || c->r[r].ud[1] != ref->r[r].ud[1])
        {
            igual = 0;
            if (nd < 400) nd += snprintf(det + nd, sizeof det - nd, " r%d %llX (traduzida %llX)", r, (unsigned long long)c->r[r].ud[0], (unsigned long long)ref->r[r].ud[0]);
        }
    }
    // RAM: blocos de 8 bytes, pulando a pilha morta logo abaixo de sp
    uint32_t pilha_hi = sp & (RAM_SIZE - 1), pilha_lo = pilha_hi > PILHA_IGNORADA ? pilha_hi - PILHA_IGNORADA : 0;
    int mostradas = 0; unsigned long difs = 0;
    for (uint32_t o = 0; o < RAM_SIZE; o += 4096)
    {
        if (!memcmp(ram + o, g_ram_saida + o, 4096)) continue;
        for (uint32_t b = o; b < o + 4096; b += 8)
        {
            if (b >= pilha_lo && b < pilha_hi) continue;
            uint64_t x, y; memcpy(&x, ram + b, 8); memcpy(&y, g_ram_saida + b, 8);
            if (x == y) continue;
            igual = 0; difs++;
            if (mostradas++ < 6 && nd < 440) nd += snprintf(det + nd, sizeof det - nd, " [%07X] %016llX (traduzida %016llX)", b, (unsigned long long)x, (unsigned long long)y);
        }
    }
    if (memcmp(spr, g_spr_saida, sizeof g_spr_saida)) { igual = 0; if (nd < 480) nd += snprintf(det + nd, sizeof det - nd, " scratchpad"); }
    if (memcmp(g_vu0_mem, g_vu0_saida, sizeof g_vu0_saida)) { igual = 0; if (nd < 480) nd += snprintf(det + nd, sizeof det - nd, " vu0"); }
    Nativa* nn = (Nativa*)n;
    if (igual) nn->iguais++;
    else
    {
        nn->diferentes++;
        if (nn->diferentes <= 5)
            fprintf(stderr, "[nativo] DIFERENTE %08X %s (chamada %lu, VSync %lu, %lu blocos de RAM):%s\n", n->endereco, n->nome, n->chamadas, g_vsync_count, difs, det);
    }
}

// Resumo no log a cada 10 s de jogo (o jogo fecha com ExitProcess, que não passa por atexit):
// uma linha geral e uma por função cujos contadores mudaram desde o último resumo.
static unsigned long g_impresso[MAX_NATIVAS][4];
static void resumo(int forcar)
{
    if (!forcar && g_vsync_count - g_ultimo_resumo < 600) return;
    g_ultimo_resumo = g_vsync_count;
    unsigned long ch = 0, ig = 0, di = 0, im = 0; int usadas = 0;
    for (int i = 0; i < g_n; i++) { ch += g_nat[i].chamadas; ig += g_nat[i].iguais; di += g_nat[i].diferentes; im += g_nat[i].impuras; usadas += g_nat[i].chamadas > 0; }
    fprintf(stderr, "[nativo] resumo VSync %lu: %d de %d funções chamadas, %lu chamadas, %lu iguais, %lu diferentes, %lu impuras\n",
            g_vsync_count, usadas, g_n, ch, ig, di, im);
    for (int i = 0; i < g_n; i++)
    {
        const Nativa* n = &g_nat[i];
        unsigned long* p = g_impresso[i];
        if (!forcar && p[0] == n->chamadas && p[1] == n->iguais && p[2] == n->diferentes && p[3] == n->impuras) continue;
        p[0] = n->chamadas; p[1] = n->iguais; p[2] = n->diferentes; p[3] = n->impuras;
        fprintf(stderr, "[nativo] funcao %08X chamadas %lu iguais %lu diferentes %lu impuras %lu %s\n",
                n->endereco, n->chamadas, n->iguais, n->diferentes, n->impuras, n->nome);
    }
}

void nativo_relatorio(void) { resumo(1); }
void nativo_tick(void) { if (g_n) resumo(0); }   // a cada VSync (ee_rt.c)

// ---------------------------------------------------------------- gravação e reprodução de chamadas
// Na execução de referência, toda chamada direta da função testada é executada uma vez de verdade e
// gravada: endereço, argumentos (a0-t3), retorno (v0, v1, f0) e as mudanças que fez na RAM, no
// scratchpad e na memória do VU0. Na execução nativa, rda::chama() confere cada chamada contra a
// gravação e reproduz o efeito em vez de executar de novo. Assim uma função que chama código com efeitos
// fora da RAM (desenho, som, hardware) pode ser testada: os efeitos acontecem uma vez só, na referência.
// Chamadas a outras funções registradas como nativas não são gravadas: rodam inteiras na referência,
// e a versão C++ chama a outra nativa direto. Os efeitos delas entram na comparação da RAM.
#define MAX_CHAMADAS 512
#define PAGINA 4096
#define MAX_PAGINAS 8192
enum { MODO_INTERCEPTA = 3 };
typedef struct {
    uint32_t endereco, args[8];
    uint64_t v0[2], v1[2]; uint32_t f0;
    uint32_t pag_ini, pag_n;     // páginas alteradas em g_pag_*
    uint32_t spr_ini;            // índice em g_cham_spr (cópia do scratchpad e do VU0 depois da chamada)
} Chamada;
static Chamada g_cham[MAX_CHAMADAS];
static int g_ncham, g_pos_rep, g_prof, g_reproduz, g_gravacao_cheia;
static uint8_t* g_ram_pre_cham;      // RAM antes da chamada gravada
static uint32_t* g_pag_off; static uint8_t* g_pag_antes; static uint8_t* g_pag_depois; static uint32_t g_npag;
static uint8_t* g_cham_spr;          // MAX_CHAMADAS x (16 KB + 4 KB)
static unsigned long g_efeitos_chamadas;
static uint8_t* g_modo_salvo;

static int grava_chamada(Ctx* c, uint32_t a)
{
    const int k = g_idx[(a >> 2) & 0xFFFFF];
    if (k)
    {   // outra nativa registrada: a versão C++ da função testada a chama direto, sem rda::chama. Na
        // referência ela roda inteira (traduzida) sem gravar o que chama por dentro; o efeito dela entra
        // na comparação da RAM, e efeitos fora da RAM tornam a função testada impura.
        g_prof = 2; g_nat_bypass = a; g_nat[k - 1].traduzida(c); g_prof = 1;
        return 1;
    }
    FuncPtr fn = acha_traduzida(a);
    if (!fn) return 0;
    if (g_ncham >= MAX_CHAMADAS) { g_gravacao_cheia = 1; g_prof = 2; g_nat_bypass = a; fn(c); g_prof = 1; return 1; }
    Chamada* r = &g_cham[g_ncham];
    r->endereco = a;
    for (int i = 0; i < 8; i++) r->args[i] = c->r[4 + i].uw;
    memcpy(g_ram_pre_cham, ram, RAM_SIZE);
    uint8_t* sp_ = g_cham_spr + (size_t)g_ncham * (16384 + 4096);
    const unsigned long ef = g_nat_efeitos;
    g_prof = 2; g_nat_bypass = a;
    fn(c);
    g_prof = 1;
    g_efeitos_chamadas += g_nat_efeitos - ef;
    r->v0[0] = c->r[2].ud[0]; r->v0[1] = c->r[2].ud[1];
    r->v1[0] = c->r[3].ud[0]; r->v1[1] = c->r[3].ud[1];
    r->f0 = c->fu[0];
    r->pag_ini = g_npag; r->pag_n = 0;
    for (uint32_t o = 0; o < RAM_SIZE; o += PAGINA)
    {
        if (!memcmp(ram + o, g_ram_pre_cham + o, PAGINA)) continue;
        if (g_npag >= MAX_PAGINAS) { g_gravacao_cheia = 1; break; }
        g_pag_off[g_npag] = o;
        memcpy(g_pag_antes + (size_t)g_npag * PAGINA, g_ram_pre_cham + o, PAGINA);
        memcpy(g_pag_depois + (size_t)g_npag * PAGINA, ram + o, PAGINA);
        g_npag++; r->pag_n++;
    }
    memcpy(sp_, spr, 16384); memcpy(sp_ + 16384, g_vu0_mem, 4096);
    g_ncham++;
    return 1;
}

// Chamada feita por uma função nativa (rda::chama). Fora do teste é uma chamada comum.
void nativo_chama(Ctx* c, uint32_t a, int nargs)
{
    if (!g_reproduz) { ee_call(c, a); return; }
    if (g_cham_erro[0]) return;
    {   // outra nativa registrada: transparente também aqui (na referência ela rodou por dentro)
        const int k = g_idx[(a >> 2) & 0xFFFFF];
        if (k) { g_nat[k - 1].nativa(c); return; }
    }
    if (g_pos_rep >= g_ncham)
    {
        snprintf(g_cham_erro, sizeof g_cham_erro, " chamada extra %d: %08X (a traduzida fez %d)", g_pos_rep + 1, a, g_ncham);
        return;
    }
    const Chamada* r = &g_cham[g_pos_rep++];
    int ok = r->endereco == a;
    for (int i = 0; ok && i < nargs && i < 8; i++) ok = r->args[i] == c->r[4 + i].uw;
    if (!ok)
    {
        int n = snprintf(g_cham_erro, sizeof g_cham_erro, " chamada %d: %08X(", g_pos_rep, a);
        for (int i = 0; i < nargs && i < 4 && n < 200; i++) n += snprintf(g_cham_erro + n, sizeof g_cham_erro - n, "%s%X", i ? "," : "", c->r[4 + i].uw);
        n += snprintf(g_cham_erro + n, sizeof g_cham_erro - n, "), a traduzida chamou %08X(", r->endereco);
        for (int i = 0; i < nargs && i < 4 && n < 240; i++) n += snprintf(g_cham_erro + n, sizeof g_cham_erro - n, "%s%X", i ? "," : "", r->args[i]);
        if (n < 250) snprintf(g_cham_erro + n, sizeof g_cham_erro - n, ")");
        return;
    }
    // reproduz o efeito: só as palavras que a chamada mudou
    for (uint32_t p = r->pag_ini; p < r->pag_ini + r->pag_n; p++)
    {
        const uint8_t* antes = g_pag_antes + (size_t)p * PAGINA; const uint8_t* depois = g_pag_depois + (size_t)p * PAGINA;
        uint8_t* dst = ram + g_pag_off[p];
        for (int w = 0; w < PAGINA; w += 8)
            if (memcmp(antes + w, depois + w, 8)) memcpy(dst + w, depois + w, 8);
    }
    const uint8_t* sp_ = g_cham_spr + (size_t)(r - g_cham) * (16384 + 4096);
    memcpy(spr, sp_, 16384); memcpy(g_vu0_mem, sp_ + 16384, 4096);
    c->r[2].ud[0] = r->v0[0]; c->r[2].ud[1] = r->v0[1];
    c->r[3].ud[0] = r->v1[0]; c->r[3].ud[1] = r->v1[1];
    c->fu[0] = r->f0;
}

static int prepara_gravacao(void)
{
    if (g_ram_pre_cham) return 1;
    g_ram_pre_cham = (uint8_t*)malloc(RAM_SIZE);
    g_pag_off = (uint32_t*)malloc(MAX_PAGINAS * sizeof *g_pag_off);
    g_pag_antes = (uint8_t*)malloc((size_t)MAX_PAGINAS * PAGINA);
    g_pag_depois = (uint8_t*)malloc((size_t)MAX_PAGINAS * PAGINA);
    g_cham_spr = (uint8_t*)malloc((size_t)MAX_CHAMADAS * (16384 + 4096));
    g_modo_salvo = (uint8_t*)malloc(1 << 20);
    return g_ram_pre_cham && g_pag_off && g_pag_antes && g_pag_depois && g_cham_spr && g_modo_salvo;
}

int nativo_despacha(Ctx* c, uint32_t a)
{
    // Tratador de interrupção (o ee_call entrega interrupções pendentes a cada 1024 chamadas, inclusive
    // dentro da função testada): roda traduzido e fora do teste. call_handlers conta como efeito, o que
    // torna impura a chamada testada em que ele caiu.
    if (g_nat_irq) return 0;
    if (g_prof >= 2) return 0;                         // dentro de uma chamada gravada: tudo traduzido
    if (g_prof == 1) return grava_chamada(c, a);       // chamada direta da função testada
    uint16_t k = g_idx ? g_idx[(a >> 2) & 0xFFFFF] : 0;
    if (!k) return 0;
    Nativa* n = &g_nat[k - 1];
    n->chamadas++;
    int modo = g_nat_modo[(a >> 2) & 0xFFFFF];
    if (modo != MODO_DIFF || g_reproduz || n->iguais + n->diferentes + n->impuras >= (unsigned long)g_amostras || !prepara_gravacao())
    {
        n->nativa(c);
        resumo(0);
        return 1;
    }
    // ---- teste diferencial
    const Ctx entrada = *c;
    memcpy(g_ram_entrada, ram, RAM_SIZE);
    memcpy(g_spr_entrada, spr, sizeof g_spr_entrada);
    memcpy(g_vu0_entrada, g_vu0_mem, sizeof g_vu0_entrada);
    // referência: a traduzida, com toda função interceptada para gravar as chamadas diretas
    const unsigned long efeitos = g_nat_efeitos;
    g_ncham = 0; g_npag = 0; g_gravacao_cheia = 0; g_efeitos_chamadas = 0;
    memcpy(g_modo_salvo, g_nat_modo, 1 << 20);
    memset(g_nat_modo, MODO_INTERCEPTA, 1 << 20);
    g_prof = 1;
    g_nat_bypass = a;
    n->traduzida(c);
    g_prof = 0;
    memcpy(g_nat_modo, g_modo_salvo, 1 << 20);
    if (g_nat_efeitos - efeitos != g_efeitos_chamadas || g_gravacao_cheia)
    {   // a própria função tocou hardware (ou a gravação não coube): fica o resultado da traduzida
        n->impuras++; resumo(0); return 1;
    }
    const Ctx saida = *c;
    memcpy(g_ram_saida, ram, RAM_SIZE);
    memcpy(g_spr_saida, spr, sizeof g_spr_saida);
    memcpy(g_vu0_saida, g_vu0_mem, sizeof g_vu0_saida);
    *c = entrada;
    memcpy(ram, g_ram_entrada, RAM_SIZE);
    memcpy(spr, g_spr_entrada, sizeof g_spr_entrada);
    memcpy(g_vu0_mem, g_vu0_entrada, sizeof g_vu0_entrada);
    // nativa, com as chamadas reproduzidas
    g_cham_erro[0] = 0; g_pos_rep = 0; g_reproduz = 1;
    n->nativa(c);
    g_reproduz = 0;
    if (!g_cham_erro[0] && g_pos_rep != g_ncham)
        snprintf(g_cham_erro, sizeof g_cham_erro, " faltaram chamadas: a nativa fez %d de %d (próxima %08X)", g_pos_rep, g_ncham, g_cham[g_pos_rep].endereco);
    compara(n, c, &saida, entrada.r[29].uw);
    // o jogo segue com o resultado da traduzida
    *c = saida;
    memcpy(ram, g_ram_saida, RAM_SIZE);
    memcpy(spr, g_spr_saida, sizeof g_spr_saida);
    memcpy(g_vu0_mem, g_vu0_saida, sizeof g_vu0_saida);
    resumo(0);
    return 1;
}
