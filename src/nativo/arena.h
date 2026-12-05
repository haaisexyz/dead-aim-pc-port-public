// arena.h — acesso tipado à memória do PS2 para o código nativo (C++ legível).
//
// Enquanto existir código traduzido, as estruturas do jogo continuam na RAM de 32 MB do PS2 com o layout
// original de 32 bits (decisão D3 em docs/DECISOES.md). O código nativo não lê endereços soltos
// (rd32(0x...)): declara a estrutura com os campos nomeados e usa Ptr<T>, um ponteiro de 32 bits do PS2
// que se comporta como ponteiro C++.
//
//   struct CTask { int32_t sleep; ...; Ptr<CTask> next; };
//   for (Ptr<CTask> t = mgr->head[i]; t; t = t->next) ...
//
// Funções nativas recebem e devolvem valores pelo contexto da CPU (Ctx), na convenção do jogo (EABI do
// PS2: argumentos em a0-a3 e t0-t3, retorno em v0). RDA_NATIVO faz a ponte e registra a função.
#pragma once
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include "ee.h"
#include "nativo.h"

namespace rda {

// Ponteiro do PS2 (32 bits) para um T guardado na arena
template <class T>
struct Ptr
{
    uint32_t endereco;

    Ptr() = default;
    constexpr Ptr(std::nullptr_t) : endereco(0) {}
    static constexpr Ptr de(uint32_t a) { Ptr p; p.endereco = a; return p; }

    T* get() const { return reinterpret_cast<T*>(host_ptr(endereco)); }
    T* operator->() const { return get(); }
    T& operator*() const { return *get(); }
    explicit operator bool() const { return endereco != 0; }
    bool operator==(Ptr o) const { return endereco == o.endereco; }
    bool operator!=(Ptr o) const { return endereco != o.endereco; }
};
static_assert(sizeof(Ptr<int>) == 4, "Ptr precisa ter o tamanho de um ponteiro do PS2");

// Variável global do jogo num endereço fixo da arena
template <class T>
struct Global
{
    uint32_t endereco;
    T& operator*() const { return *reinterpret_cast<T*>(host_ptr(endereco)); }
    T* operator->() const { return reinterpret_cast<T*>(host_ptr(endereco)); }
    Ptr<T> ptr() const { return Ptr<T>::de(endereco); }
};

// ---- ponte com o contexto da CPU
// Argumento inteiro n (0..7: a0-a3, t0-t3)
inline int32_t arg_int(const Ctx* c, int n) { return c->r[4 + n].w; }
inline uint32_t arg_uint(const Ctx* c, int n) { return c->r[4 + n].uw; }
template <class T> inline Ptr<T> arg_ptr(const Ctx* c, int n) { return Ptr<T>::de(c->r[4 + n].uw); }

// Retorno em v0: o MIPS deixa um valor de 32 bits estendido com sinal para 64 bits
inline void ret_int(Ctx* c, int32_t v) { c->r[2].d = (int64_t)v; }
template <class T> inline void ret_ptr(Ctx* c, Ptr<T> p) { c->r[2].d = (int64_t)(int32_t)p.endereco; }

// ---- chamadas para código do jogo (ainda traduzido ou nativo), na convenção do PS2
// Põe os argumentos em a0.. (até 8) e chama pelo despachante; devolve v0. Outras funções nativas são
// chamadas direto em C++, não por aqui.
inline int64_t chama(Ctx* c, uint32_t endereco, std::initializer_list<uint32_t> args)
{
    int n = 0;
    for (uint32_t v : args)
        if (n < 8) c->r[4 + n++].d = (int64_t)(int32_t)v;
    nativo_chama(c, endereco, n);
    return c->r[2].d;
}

// Método virtual de um objeto compilado pelo GCC 2.9x: a vtable fica no deslocamento vptr do objeto, e
// cada entrada tem 8 bytes (int16 ajuste do this em +0, endereço da função em +4).
inline int64_t chama_virtual(Ctx* c, uint32_t objeto, uint32_t vptr, int indice, std::initializer_list<uint32_t> extras = {})
{
    const uint32_t vt = *reinterpret_cast<const uint32_t*>(host_ptr(objeto + vptr));
    const int16_t ajuste = *reinterpret_cast<const int16_t*>(host_ptr(vt + 8 * indice));
    const uint32_t fn = *reinterpret_cast<const uint32_t*>(host_ptr(vt + 8 * indice + 4));
    int n = 0;
    c->r[4 + n++].d = (int64_t)(int32_t)(objeto + ajuste);
    for (uint32_t v : extras)
        if (n < 8) c->r[4 + n++].d = (int64_t)(int32_t)v;
    nativo_chama(c, fn, n);
    return c->r[2].d;
}

struct Registro
{
    Registro(uint32_t endereco, const char* nome, NativoRetorno ret, NativoFn fn) { nativo_registra(endereco, nome, ret, fn); }
};

}  // namespace rda

// Registra uma função nativa: endereço da função original, nome legível, tipo de retorno e a ponte.
#define RDA_NATIVO_CAT2(a, b) a##b
#define RDA_NATIVO_CAT(a, b) RDA_NATIVO_CAT2(a, b)
#define RDA_NATIVO(endereco, nome, ret, ponte) \
    static rda::Registro RDA_NATIVO_CAT(rda_registro_, __LINE__)(endereco, nome, ret, ponte)
