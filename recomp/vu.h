// vu.h — estrutura de uma unidade de vetores (VU0/VU1). O interpretador (vu_core.inc) é compilado duas
// vezes (vu_core0.c e vu_core1.c), uma cópia para cada unidade: o VU1 roda na thread do GS e o VU0 na
// do jogo, ao mesmo tempo, sem dividir variáveis. Port nativo do Dead Aim por haaisexyz.
#pragma once
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
typedef struct
{
    float vf[32][4];
    float acc[4];
    int32_t vi[16];
    float q, p, i;
    uint32_t r;
    uint32_t mac, status, clip;         // flags visíveis (com o atraso de 4 ciclos do pipeline)
    uint32_t mac_i, status_i, clip_i;   // flags internas (resultado mais recente)
    // tempo: o hardware tem latência (FMAC 4 ciclos, FDIV 7/13, EFU 11..54); programas otimizados contam
    // com isso (ex.: usar o Q antigo enquanto a divisão seguinte ainda está em andamento)
    uint64_t cyc, rdy[32][4], acc_rdy[4];
    struct { uint64_t pronto; int tipo; uint32_t mac, status, clip; } fl[32]; unsigned flh, flt;   // fila circular (ordem de saída)
    uint64_t prox;                      // próximo ciclo em que algo sai do pipeline
    float q_pend, p_pend; uint64_t q_rdy, p_rdy; int q_on, p_on;
    uint8_t* mem; uint32_t memmask;   // memória de dados e máscara (em qwords)
    uint8_t* code; uint32_t codemask; // memória de programa e máscara (em pares de instruções)
    int unit;
} VU;

extern unsigned long g_vu1_mpg, g_vu1_runs, g_vu1_instr, g_vu1_kicks, g_vu1_unknown, g_vu0_runs;
void vu_run0(VU* u, int pc);
void vu_run1(VU* u, int pc);
typedef void (*VuNativeRun)(VU*, int);
typedef VuNativeRun (*VuNativeLookup)(int unit, const uint8_t* code, int pc);
/* Set before starting either VU thread. Lookup must not wait for compilation. */
void vu_set_native_lookup(VuNativeLookup lookup);
uint32_t vif1_top(int itop);
extern void (*g_vu_gif_path)(int path, const uint8_t* qw, uint32_t count);   // saída do XGKICK (1/0x11) e DIRECT (2)
