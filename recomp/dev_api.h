// dev_api.h — developer mode (rda.ini dev_cheats=1): the bridge between the game thread (mods.c / dev.inc)
// and the F1 menu's Dev tab and overlay (menu_imgui.cpp). The menu never writes game memory: it queues commands.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

enum {
    DEV_CMD_ARMAS_TODAS = 1,   // every weapon, full magazine and reserve
    DEV_CMD_ARMA,              // a = weapon slot 0..7, b = 1 to equip it
    DEV_CMD_MUNICAO,           // refill every owned weapon
    DEV_CMD_ITEM,              // a = item id 0x65..0x67, b = count
    DEV_CMD_INVENTARIO_CHEIO,  // every weapon, all ammo, 99 of each recovery item
    DEV_CMD_CURAR,             // damage back to 0
    DEV_CMD_MATAR,             // every enemy updated this frame: life 0
    DEV_CMD_TELEPORTE,         // a = stage << 8 | room, b = entry point
    DEV_CMD_FLAG,              // a = bank 0..2, b = index | 0x10000 to set (0 clears)
    DEV_CMD_DESFAZER,          // back to the snapshot taken before the first dev command
    DEV_CMD_PENTE,             // a = rounds left in the equipped weapon's magazine (test a reload)
};
enum {   // continuous options (dev_set_opcoes)
    DEV_OP_SEM_RECARGA = 1,    // the equipped weapon's magazine stays full (no reload needed)
    DEV_OP_INVISIVEL = 2,      // untouchable: the player's received hits are cleared (dev_golpe_jogador)
    DEV_OP_CONGELAR = 4,       // enemies stop (their onMove is skipped)
    DEV_OP_OVERLAY = 8,        // debug overlay on screen
    DEV_OP_PAUSA = 16,         // game logic paused (frame step with dev_passo)
};
#define DEV_MUDAS 12
typedef struct { int banco, indice, valor; unsigned long vsync; } DevMuda;
typedef struct {
    int estagio, sala, controlavel, personagem, arma, armas, inimigos, usou;
    int salas[5];
    float vida_max, dano, x, y, z;
    int itens[3], mun_id[6], mun_n[6], carregada[8];
    DevMuda mudas[DEV_MUDAS]; int n_mudas;
    unsigned flags[3 * 32];
} DevEstado;

int dev_ativo(void);
unsigned dev_opcoes(void);
void dev_set_opcoes(unsigned op);
void dev_pede(int cmd, int a, int b);
void dev_estado(DevEstado* e);
int dev_usou(void);
const char* dev_mensagem(unsigned long* vsync);
const char* dev_nome_arma(int slot);
void dev_passo(void);              // with DEV_OP_PAUSA: let one frame run
#ifdef __cplusplus
}
#endif
