// nativo.h — registro das funções do jogo reescritas em C++ legível (fase 2 do remaster).
//
// Cada função nativa substitui uma função traduzida pelo recomp.py (mesmo endereço do PS2).
// O despachante (nativo.c) decide, por função, entre três modos:
//   traduzida  a versão gerada pelo recomp.py (a referência)
//   nativa     a versão C++
//   diferencial as duas a partir do mesmo estado: compara registradores de saída e RAM, registra as
//              diferenças e deixa valendo o resultado da traduzida
//
// Variáveis de ambiente:
//   RDA_NATIVO=on|off|diff      modo de todas as funções registradas (padrão: on)
//   RDA_NATIVO_OFF=0x...,0x...  essas funções voltam para a traduzida (bisseção de bugs)
//   RDA_NATIVO_AMOSTRAS=N       no modo diff, compara as N primeiras chamadas de cada função (padrão 64)
//                               e depois roda só a nativa
// O resultado vai para o log (logs/rda_jogo.log) a cada 10 s de jogo: uma linha "[nativo] resumo" e
// uma linha "[nativo] funcao <endereço> chamadas N iguais N diferentes N impuras N <nome>" por função.
// Cada diferença (até 5 por função) gera uma linha "[nativo] DIFERENTE" com os registradores e a RAM.
#pragma once
#include "ee.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NAT_VOID = 0,   // não compara v0
    NAT_INT = 1,    // v0 (64 bits, como o MIPS deixa um valor de 32 bits estendido)
    NAT_FLOAT = 2,  // f0
} NativoRetorno;

typedef void (*NativoFn)(Ctx* c);

// Chamado pelos construtores estáticos de src/nativo/*.cpp (macro RDA_NATIVO em arena.h)
void nativo_registra(uint32_t endereco, const char* nome, NativoRetorno ret, NativoFn fn);
void nativo_inicia(void);      // lê o ambiente e liga os modos (chamado na carga do jogo)
void nativo_relatorio(void);   // resumo completo no log
void nativo_tick(void);        // chamado a cada VSync: resumo a cada 10 s de jogo
// Chamada de uma função nativa para código do jogo (endereço do PS2), com os argumentos já em a0..t3.
// No teste diferencial a chamada é conferida e reproduzida (veja nativo.c); fora dele é ee_call().
void nativo_chama(Ctx* c, uint32_t endereco, int nargs);

#ifdef __cplusplus
}
#endif
