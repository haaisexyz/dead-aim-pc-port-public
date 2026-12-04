// saves_port.h — sistema de saves próprio do port (aba "Saves" do menu F1).
// Port nativo do Dead Aim por haaisexyz.
//
// O jogo continua salvando na máquina de escrever, no memory card virtual (saves\cartao_slot1). Cada vez
// que ele termina de gravar, o port guarda o conteúdo do cartão no slot ativo, um arquivo do port em
// saves\port\slot_NN.rdasav (com nome, data, quantas vezes foi salvo e uma miniatura da tela). Trocar de
// slot põe no cartão o save daquele slot, e o "Load Game" do jogo passa a ver esse save.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

#define SP_SLOTS 10

typedef struct
{
    int existe;               // o arquivo do slot existe
    char nome[64];            // nome dado pelo jogador (UTF-8)
    char titulo[72];          // título do save no cartão (icon.sys), se houver
    long long criado, salvo;  // datas (time_t)
    unsigned vezes;           // quantas vezes o jogo salvou neste slot
    unsigned bytes;           // tamanho dos dados do jogo
    int tw, th;               // miniatura (RGBA)
    unsigned tex;             // textura OpenGL da miniatura (0 se não tem)
} SpSlot;

// janela (win_main.c)
void sp_inicia(const char* raiz);                       // depois de g_mc_dir estar pronto
void sp_quadro(int W, int H, int ox, int oy, int dw, int dh);   // a cada quadro apresentado, com o contexto OpenGL da janela
// menu (menu_imgui.cpp), na thread da janela
int  sp_ativo(void);
const SpSlot* sp_slot(int i);
int  sp_usar(int i);                 // salva o cartão no slot ativo, muda para i e põe o save de i no cartão
int  sp_salvar_agora(void);          // guarda o cartão no slot ativo agora
int  sp_apagar(int i);
int  sp_copiar(int de, int para);
int  sp_renomear(int i, const char* nome);
int  sp_cartao_ocupado(void);        // o jogo está com arquivos do cartão abertos
const char* sp_mensagem(void);       // última mensagem (resultado da última ação)
const char* sp_pasta(void);          // saves\port
// memory card (mc_hle.c), na thread do jogo
void sp_cartao_mudou(void);
void sp_cartao_trava(int trava);     // 1: entra, 0: sai (o cartão não muda no meio de um comando do jogo)

#ifdef __cplusplus
}
#endif
