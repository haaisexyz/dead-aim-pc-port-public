// tarefas.cpp — gerenciador de tarefas do jogo (CTaskManager), unidade de compilação 111 do original
// (0x00185D34..0x0018646B). Primeiro sistema reescrito em C++ nativo (fase 2).
//
// Tudo no jogo roda como tarefa (CTask): menus, fases, som, vídeo, o próprio jogo. O gerenciador guarda
// 64 listas duplamente ligadas, uma por prioridade. A cada quadro main() chama ExecuteAll(), DrawAll() e
// Update(); Resume/Suspend/Kill só registram um pedido, que Update() aplica no fim do quadro.
//
// O CU 111 inteiro é nativo: Init, ExecuteAll, DrawAll, Update, Entry, Find, Resume/Suspend/Kill (por id
// e por tarefa), Resume com parâmetro e SuspendGroup; mais CTask::SetName/SetComment (CU 93).
// Os métodos virtuais das tarefas (Execute, Draw, OnEntry...) são código do jogo ainda traduzido e são
// chamados por rda::chama_virtual, que o teste diferencial confere e reproduz.
#include "arena.h"

using rda::Ptr;
using rda::Global;

// O contexto da CPU da thread do jogo: as chamadas para código traduzido passam por ele
thread_local Ctx* t_ctx;

namespace {

constexpr int kPrioridades = 64;

enum Pedido : int32_t
{
    PEDIDO_NENHUM = 0,
    PEDIDO_ACORDAR = 1,   // Update() chama OnActivate()
    PEDIDO_DORMIR = 2,    // Update() chama OnDisActivate()
    PEDIDO_DESTRUIR = 3,  // Update() tira da lista e chama OnDestroy()
};

// Layout confirmado pelo código do CU 111 (include/task.h tem a versão para o compilador do PS2)
struct CTask
{
    int32_t dormindo;          // 0x00  != 0: não executa nem desenha
    int32_t parametro;         // 0x04  entregue ao acordar
    int32_t parametroPadrao;   // 0x08  usado por Resume(task)
    int32_t id;                // 0x0C  identificador de Find(); o byte 0x0D marca o grupo de SuspendGroup()
    Ptr<CTask> anterior;       // 0x10
    Ptr<CTask> proxima;        // 0x14
    int32_t pedido;            // 0x18  Pedido
    int32_t parametroAcordar;  // 0x1C
    char nome[0x80];           // 0x20
    char comentario[0x80];     // 0xA0
    uint32_t vtable;           // 0x120 (o GCC 2.9x põe a vtable depois dos dados)

    uint8_t grupoSuspensao() const { return reinterpret_cast<const uint8_t*>(&id)[1]; }
};

// Métodos virtuais de CTask (índice na vtable do GCC 2.9x; o ponteiro dela fica em 0x120)
enum VirtualCTask
{
    V_EXECUTE = 1,        // int Execute(int quadros)
    V_DRAW = 2,           // void Draw()
    V_ON_ENTRY = 3,       // void OnEntry()
    V_ON_ACTIVATE = 4,    // void OnActivate()
    V_ON_DISACTIVATE = 5, // void OnDisActivate()
    V_ON_DESTROY = 6,     // void OnDestroy()
};
constexpr uint32_t kVptr = 0x120;
constexpr int32_t kNaoRegistrada = 2;   // valor de "dormindo" de uma tarefa fora do gerenciador

int32_t Virtual(Ptr<CTask> t, VirtualCTask v, std::initializer_list<uint32_t> extras = {})
{
    return (int32_t)rda::chama_virtual(t_ctx, t.endereco, kVptr, v, extras);
}
static_assert(offsetof(CTask, id) == 0x0C, "layout de CTask");
static_assert(offsetof(CTask, pedido) == 0x18, "layout de CTask");
static_assert(offsetof(CTask, vtable) == 0x120, "layout de CTask");

struct CTaskManager
{
    int32_t quadros;                    // 0x000  entregue a Execute()
    Ptr<CTask> primeira[kPrioridades];  // 0x004
    Ptr<CTask> ultima[kPrioridades];    // 0x104
};
static_assert(offsetof(CTaskManager, ultima) == 0x104, "layout de CTaskManager");

// Globais do original
const Global<CTaskManager> g_taskManager{0x00294350};
const Global<int32_t> s_gerenciadorPronto{0x0031AB38};   // $gp - 0x61B8

// ---------------------------------------------------------------- lógica

// strcpy dentro da arena (o original chama o strcpy da biblioteca da Sony, que copia de 16 em 16 bytes;
// o resultado na memória é o mesmo: os bytes até o terminador, inclusive)
void CopiaTexto(uint32_t destino, uint32_t origem)
{
    for (;; destino++, origem++)
    {
        const char ch = *reinterpret_cast<const char*>(host_ptr(origem));
        *reinterpret_cast<char*>(host_ptr(destino)) = ch;
        if (!ch)
            return;
    }
}

// CTask::SetName / SetComment: texto nulo deixa o campo vazio
void SetName(Ptr<CTask> t, uint32_t texto)
{
    if (texto)
        CopiaTexto(t.endereco + offsetof(CTask, nome), texto);
    else
        t->nome[0] = 0;
}

void SetComment(Ptr<CTask> t, uint32_t texto)
{
    if (texto)
        CopiaTexto(t.endereco + offsetof(CTask, comentario), texto);
    else
        t->comentario[0] = 0;
}

void Init(Ptr<CTaskManager> self)
{
    if (*s_gerenciadorPronto)
        return;
    for (int i = 0; i < kPrioridades; i++)
    {
        self->primeira[i] = nullptr;
        self->ultima[i] = nullptr;
    }
    self->quadros = 1;
    *s_gerenciadorPronto = 1;
}

// Executa as tarefas acordadas; a que devolve 0 pede para ser destruída. Devolve quantas continuam.
int32_t ExecuteAll(Ptr<CTaskManager> self)
{
    int32_t ativas = 0;
    for (int i = 0; i < kPrioridades; i++)
        for (Ptr<CTask> t = self->primeira[i]; t; t = t->proxima)
        {
            if (t->dormindo)
                continue;
            if (Virtual(t, V_EXECUTE, {(uint32_t)self->quadros}))
                ativas++;
            else
                t->pedido = PEDIDO_DESTRUIR;
        }
    return ativas;
}

void DrawAll(Ptr<CTaskManager> self)
{
    for (int i = 0; i < kPrioridades; i++)
        for (Ptr<CTask> t = self->primeira[i]; t; t = t->proxima)
            if (!t->dormindo)
                Virtual(t, V_DRAW);
}

// Tira a tarefa da lista da prioridade i
void Desliga(Ptr<CTaskManager> self, int i, Ptr<CTask> t)
{
    const Ptr<CTask> proxima = t->proxima;
    if (!t->anterior)
    {
        if (!proxima)
        {
            self->ultima[i] = nullptr;
            self->primeira[i] = nullptr;
        }
        else
        {
            self->primeira[i] = proxima;
            t->proxima->anterior = nullptr;
        }
    }
    else
    {
        t->anterior->proxima = proxima;
        if (!t->proxima)
            self->ultima[i] = t->anterior;
        else
            t->proxima->anterior = t->anterior;
    }
}

// Fim do quadro: aplica os pedidos de acordar, dormir e destruir feitos durante o quadro
void Update(Ptr<CTaskManager> self)
{
    for (int i = 0; i < kPrioridades; i++)
    {
        Ptr<CTask> t = self->primeira[i];
        while (t)
        {
            const Ptr<CTask> proxima = t->proxima;   // lida antes dos métodos virtuais
            switch (t->pedido)
            {
            case PEDIDO_ACORDAR:
                if (t->dormindo)
                {
                    t->parametro = t->parametroAcordar;
                    t->dormindo = 0;
                    Virtual(t, V_ON_ACTIVATE);
                }
                break;
            case PEDIDO_DORMIR:
                if (t->dormindo != 1)
                {
                    t->dormindo = 1;
                    Virtual(t, V_ON_DISACTIVATE);
                }
                break;
            case PEDIDO_DESTRUIR:
                t->dormindo = kNaoRegistrada;
                Desliga(self, i, t);
                Virtual(t, V_ON_DESTROY);
                break;
            default:
                break;
            }
            t->pedido = PEDIDO_NENHUM;
            t = proxima;
        }
    }
}

void SetName(Ptr<CTask> t, uint32_t texto);
void SetComment(Ptr<CTask> t, uint32_t texto);

// Registra a tarefa no fim da lista da prioridade. Recusa prioridade inválida e tarefa já registrada.
bool Entry(Ptr<CTaskManager> self, Ptr<CTask> t, int32_t ativa, uint32_t prioridade, int32_t id, uint32_t nome, uint32_t comentario)
{
    Init(self);
    if (prioridade >= (uint32_t)kPrioridades || t->anterior || t->proxima)
        return false;
    if (self->ultima[prioridade])
    {
        t->anterior = self->ultima[prioridade];
        self->ultima[prioridade]->proxima = t;
    }
    else
    {
        self->primeira[prioridade] = t;
        t->anterior = nullptr;
    }
    self->ultima[prioridade] = t;
    t->dormindo = ativa ? 0 : 1;
    t->id = id;
    t->proxima = nullptr;
    t->pedido = PEDIDO_NENHUM;
    SetName(t, nome);
    SetComment(t, comentario);
    Virtual(t, V_ON_ENTRY);
    if (ativa)
        Virtual(t, V_ON_ACTIVATE);
    return true;
}

Ptr<CTask> Find(Ptr<CTaskManager> self, int32_t id)
{
    for (int i = 0; i < kPrioridades; i++)
        for (Ptr<CTask> t = self->primeira[i]; t; t = t->proxima)
            if (t->id == id)
                return t;
    return nullptr;
}

// Um pedido de destruir não pode ser trocado por acordar ou dormir
bool PodeMudarPedido(Ptr<CTask> t) { return t->pedido < PEDIDO_DESTRUIR; }

bool Resume(Ptr<CTask> t)
{
    if (!t || !PodeMudarPedido(t))
        return false;
    t->pedido = PEDIDO_ACORDAR;
    t->parametroAcordar = t->parametroPadrao;
    return true;
}

bool Resume(Ptr<CTask> t, int32_t parametro)
{
    if (!t || !PodeMudarPedido(t))
        return false;
    t->pedido = PEDIDO_ACORDAR;
    t->parametroAcordar = parametro;
    return true;
}

bool Suspend(Ptr<CTask> t)
{
    if (!t || !PodeMudarPedido(t))
        return false;
    t->pedido = PEDIDO_DORMIR;
    return true;
}

bool Kill(Ptr<CTask> t)
{
    if (!t)
        return false;
    t->pedido = PEDIDO_DESTRUIR;
    return true;
}

// Põe para dormir todas as tarefas marcadas com o byte de grupo. O original percorre o gerenciador
// global, e não "this", mesmo sendo um método.
void SuspendGroup()
{
    for (int i = 0; i < kPrioridades; i++)
        for (Ptr<CTask> t = g_taskManager->primeira[i]; t; t = t->proxima)
            if (t->grupoSuspensao())
                Suspend(t);
}

// ---------------------------------------------------------------- pontes (convenção do PS2)

using rda::arg_int;
using rda::arg_ptr;
using rda::ret_int;
using rda::ret_ptr;

void ponte_Init(Ctx* c) { Init(arg_ptr<CTaskManager>(c, 0)); }
void ponte_ExecuteAll(Ctx* c) { t_ctx = c; ret_int(c, ExecuteAll(arg_ptr<CTaskManager>(c, 0))); }
void ponte_DrawAll(Ctx* c) { t_ctx = c; DrawAll(arg_ptr<CTaskManager>(c, 0)); }
void ponte_Update(Ctx* c) { t_ctx = c; Update(arg_ptr<CTaskManager>(c, 0)); }
void ponte_Entry(Ctx* c)
{
    t_ctx = c;
    const Ptr<CTaskManager> self = arg_ptr<CTaskManager>(c, 0);
    const Ptr<CTask> t = arg_ptr<CTask>(c, 1);
    const int32_t ativa = arg_int(c, 2), id = arg_int(c, 4);
    const uint32_t prioridade = rda::arg_uint(c, 3), nome = rda::arg_uint(c, 5), comentario = rda::arg_uint(c, 6);
    ret_int(c, Entry(self, t, ativa, prioridade, id, nome, comentario));
}
void ponte_Find(Ctx* c) { ret_ptr(c, Find(arg_ptr<CTaskManager>(c, 0), arg_int(c, 1))); }
void ponte_ResumeId(Ctx* c) { ret_int(c, Resume(Find(arg_ptr<CTaskManager>(c, 0), arg_int(c, 1)))); }
void ponte_SuspendId(Ctx* c) { ret_int(c, Suspend(Find(arg_ptr<CTaskManager>(c, 0), arg_int(c, 1)))); }
void ponte_KillId(Ctx* c) { ret_int(c, Kill(Find(arg_ptr<CTaskManager>(c, 0), arg_int(c, 1)))); }
void ponte_ResumeTask(Ctx* c) { ret_int(c, Resume(arg_ptr<CTask>(c, 1))); }
void ponte_SuspendTask(Ctx* c) { ret_int(c, Suspend(arg_ptr<CTask>(c, 1))); }
void ponte_KillTask(Ctx* c) { ret_int(c, Kill(arg_ptr<CTask>(c, 1))); }
void ponte_ResumeIdParam(Ctx* c) { ret_int(c, Resume(Find(arg_ptr<CTaskManager>(c, 0), arg_int(c, 1)), arg_int(c, 2))); }
void ponte_ResumeTaskParam(Ctx* c) { ret_int(c, Resume(arg_ptr<CTask>(c, 1), arg_int(c, 2))); }
void ponte_SuspendGroup(Ctx*) { SuspendGroup(); }
void ponte_SetName(Ctx* c) { SetName(arg_ptr<CTask>(c, 0), rda::arg_uint(c, 1)); }
void ponte_SetComment(Ctx* c) { SetComment(arg_ptr<CTask>(c, 0), rda::arg_uint(c, 1)); }

}  // namespace

RDA_NATIVO(0x00185D48, "CTaskManager::Init()", NAT_VOID, ponte_Init);
RDA_NATIVO(0x00185D90, "CTaskManager::ExecuteAll()", NAT_INT, ponte_ExecuteAll);
RDA_NATIVO(0x00185E40, "CTaskManager::DrawAll()", NAT_VOID, ponte_DrawAll);
RDA_NATIVO(0x00185EFC, "CTaskManager::Update()", NAT_VOID, ponte_Update);
RDA_NATIVO(0x0018607C, "CTaskManager::Entry(CTask*, int, int, int, const char*, const char*)", NAT_INT, ponte_Entry);
RDA_NATIVO(0x001861BC, "CTaskManager::Find(int)", NAT_INT, ponte_Find);
RDA_NATIVO(0x00186218, "CTaskManager::Resume(int)", NAT_INT, ponte_ResumeId);
RDA_NATIVO(0x00186244, "CTaskManager::Suspend(int)", NAT_INT, ponte_SuspendId);
RDA_NATIVO(0x00186270, "CTaskManager::Kill(int)", NAT_INT, ponte_KillId);
RDA_NATIVO(0x0018629C, "CTaskManager::Resume(CTask*)", NAT_INT, ponte_ResumeTask);
RDA_NATIVO(0x001862D8, "CTaskManager::Suspend(CTask*)", NAT_INT, ponte_SuspendTask);
RDA_NATIVO(0x0018630C, "CTaskManager::Kill(CTask*)", NAT_INT, ponte_KillTask);
RDA_NATIVO(0x00186328, "CTaskManager::Resume(int, int)", NAT_INT, ponte_ResumeIdParam);
RDA_NATIVO(0x00186364, "CTaskManager::Resume(CTask*, int)", NAT_INT, ponte_ResumeTaskParam);
RDA_NATIVO(0x0016AE44, "CTask::SetName(const char*)", NAT_VOID, ponte_SetName);
RDA_NATIVO(0x0016AE6C, "CTask::SetComment(const char*)", NAT_VOID, ponte_SetComment);
RDA_NATIVO(0x0018639C, "CTaskManager::SuspendGroup()", NAT_VOID, ponte_SuspendGroup);
