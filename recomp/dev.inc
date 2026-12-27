// dev.inc — developer mode (config/rda.ini dev_cheats=1): everything the F1 "Dev" tab can do.
// Included by mods.c (it uses guest_call, g_cmd_ctx, g_jogador and the hooks there).
//
// Rule of the file: the menu (window thread) never writes game memory. It queues a command (dev_pede) and the
// game thread runs it in mod_antes_comandos (func_001D7904, the frame's command hand-off) only while Bruce is
// controllable: not in a cutscene, door, menu, item box or loading. That is the same moment the port's own
// reload already calls game functions from (guest_call), so every call below runs on the game's own stack.
//
// Game functions used (SLUS-20669, found 2026-12-06; see memory note modo-dev):
//   0x237BA0 add_item(char, id, count, loaded)   ids 0x65-0x67 herbs/spray (char+0x18.., cap 99), 0x68-0x6F weapons
//            (owned mask char+0x10, loaded[w] = item data +0x10 = full magazine), 0xA0-0xA5 ammo (6 pairs at
//            char+0x24, count 0 = one box of 0x236FD0's size). The floor pickup calls it (0x21F668) and the
//            stage script's GIVE command too (0x229568, then 0x2275D0 on the shot state).
//   0x237B10 equip(char, id)  sets char+0x14, the weapon data 0x2DE170 and the ammo data 0x2DE174.
//   0x1D6CD8 (player 0x4AF980) puts the equipped weapon's mesh (table 0x2AD078) in Bruce's hand: the script's
//            EQUIP command (0x2295AC) calls exactly 237B10 + 1D6CD8, so the model changes like in the story.
//   0x2275D0 (0x2D05D0) refreshes the shot state after a change of weapon or rounds (script GIVE does it).
//   0x224118 (game 0x43A240, stage, room, entry) + 0x224338: what CTrapDoor::execute (0x22D014) does to go
//            through a door: the next room goes to 0x2D0578 {stage, room, entry}, the game starts state 30.
//   Flags: three banks of 1024 bits at 0x2D0150, 0x2D01D0 (0x21ABBC sets: "item already picked up") and
//            0x2D0250; all three are saved with the game (0x21A9A0).
#include "dev_api.h"
__declspec(dllimport) void __stdcall Sleep(unsigned long);
static void dev_dorme_ms(int ms) { Sleep((unsigned long)ms); }

int g_dev_cheats;                           // rda.ini dev_cheats=1 (or env RDA_DEV=1)
static volatile unsigned g_dev_op;          // DEV_OP_* (menu toggles)
static volatile int g_dev_usou;             // a dev command changed the game since boot (the save warning)

#define DEV_FILA 64
static uint32_t g_dev_fila[DEV_FILA][3];
static volatile unsigned g_dev_cab, g_dev_cau;   // write (menu) / read (game) positions
static volatile int g_dev_ultimo_res;       // result of the last command (for the menu)
static char g_dev_msg[128];                 // its text
static volatile unsigned long g_dev_msg_v;

static void dev_msg(const char* t)
{
    snprintf(g_dev_msg, sizeof g_dev_msg, "%s", t);
    __atomic_store_n(&g_dev_msg_v, g_vsync_count, __ATOMIC_RELEASE);
    fprintf(stderr, "[dev] %s\n", t);
}

int dev_ativo(void) { return g_dev_cheats; }
unsigned dev_opcoes(void) { return __atomic_load_n(&g_dev_op, __ATOMIC_RELAXED); }
void dev_set_opcoes(unsigned op) { if (g_dev_cheats) __atomic_store_n(&g_dev_op, op, __ATOMIC_RELAXED); }
int dev_usou(void) { return g_dev_usou; }
const char* dev_mensagem(unsigned long* v) { if (v) *v = __atomic_load_n(&g_dev_msg_v, __ATOMIC_ACQUIRE); return g_dev_msg; }

void dev_pede(int cmd, int a, int b)
{
    if (!g_dev_cheats) return;
    const unsigned cab = g_dev_cab;
    if (cab - __atomic_load_n(&g_dev_cau, __ATOMIC_ACQUIRE) >= DEV_FILA) return;   // full: dropped
    g_dev_fila[cab % DEV_FILA][0] = (uint32_t)cmd; g_dev_fila[cab % DEV_FILA][1] = (uint32_t)a; g_dev_fila[cab % DEV_FILA][2] = (uint32_t)b;
    __atomic_store_n(&g_dev_cab, cab + 1, __ATOMIC_RELEASE);
}

// ---- the game's state for the menu and the overlay (written by the game thread each VSync) ----
static DevEstado g_dev_est;
static volatile unsigned g_dev_est_seq;
void dev_estado(DevEstado* e)
{
    for (int i = 0; i < 4; i++) {
        const unsigned s0 = __atomic_load_n(&g_dev_est_seq, __ATOMIC_ACQUIRE);
        if (s0 & 1) continue;
        memcpy(e, &g_dev_est, sizeof *e);
        if (__atomic_load_n(&g_dev_est_seq, __ATOMIC_ACQUIRE) == s0) return;
    }
}

// ---- snapshot for "undo everything": the two characters, the game-state block and the flag banks ----
#define DEV_CHARS 0x2DE048u                 // Bruce, Fong at +0x74
#define DEV_ESTADO_JOGO 0x2DE130u           // +0x3C active character, +0x40 weapon data, +0x44 ammo data
#define DEV_FLAGS 0x2D0150u                 // three banks of 0x80 bytes
static uint8_t g_dev_snap_chars[0xE8], g_dev_snap_flags[0x180];
static uint32_t g_dev_snap_est[0x48 / 4];
static int g_dev_snap_ok;
static void dev_snapshot(void)
{
    if (g_dev_snap_ok) return;
    for (unsigned i = 0; i < sizeof g_dev_snap_chars; i++) g_dev_snap_chars[i] = rd8(DEV_CHARS + i);
    for (unsigned i = 0; i < sizeof g_dev_snap_flags; i++) g_dev_snap_flags[i] = rd8(DEV_FLAGS + i);
    for (unsigned i = 0; i < 0x48 / 4; i++) g_dev_snap_est[i] = rd32(DEV_ESTADO_JOGO + 4 * i);
    g_dev_snap_ok = 1;
}

void f_00237BA0(Ctx* c); void f_00237B10(Ctx* c); void f_001D6CD8(Ctx* c); void f_002275D0(Ctx* c);
void f_00219C84(Ctx* c); void f_0020FEFC(Ctx* c); void f_00236FD0(Ctx* c); void f_00224118(Ctx* c); void f_00224338(Ctx* c);
static uint32_t guest_call4(void (*fn)(Ctx*), uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    Ctx q = *g_cmd_ctx;
    q.r[29].d = (int64_t)(int32_t)((g_cmd_ctx->r[29].uw - 512u) & ~15u);
    q.r[4].d = (int64_t)(int32_t)a0; q.r[5].d = (int64_t)(int32_t)a1; q.r[6].d = (int64_t)(int32_t)a2; q.r[7].d = (int64_t)(int32_t)a3;
    q.r[31].d = 0;
    fn(&q);
    return q.r[2].uw;
}
static uint32_t dev_char(void) { const uint32_t c = rd32(DEV_ESTADO_JOGO + 0x3C); return (c == DEV_CHARS || c == DEV_CHARS + 0x74) ? c : 0; }
static uint32_t dev_item_dados(int id) { return guest_call(f_00219C84, (uint32_t)id, 0); }
static int dev_capacidade(int arma)
{
    const uint32_t d = dev_item_dados(0x68 + arma);
    const int n = ok_end(d) ? (int)rd32(d + 0x10) : 0;
    return n > 0 && n < 1000 ? n : 0;
}
// reserve: six pairs (id, count) at char + 0x24, one box each in the inventory's ammo column (a new game starts
// with all six holding handgun rounds). Every type is merged into one pair, so the six ammo types always fit;
// the types in "cheio" (bit = id - 0xA0) are set to DEV_RESERVA_MAX.
#define DEV_RESERVA_MAX 999
static void dev_reserva(uint32_t ch, unsigned cheio)
{
    int total[6] = { 0 };
    for (int k = 0; k < 6; k++) {
        const uint32_t id = rd32(ch + 0x24 + 8 * k); const int n = (int)rd32(ch + 0x28 + 8 * k);
        if (id >= 0xA0 && id <= 0xA5 && n > 0) total[id - 0xA0] += n;
    }
    for (int t = 0; t < 6; t++) if (cheio & (1u << t)) total[t] = DEV_RESERVA_MAX;
    int k = 0;
    for (int t = 0; t < 6; t++) if (total[t] > 0) { wr32(ch + 0x24 + 8 * k, 0xA0 + t); wr32(ch + 0x28 + 8 * k, (uint32_t)(total[t] > 9999 ? 9999 : total[t])); k++; }
    for (; k < 6; k++) { wr32(ch + 0x24 + 8 * k, 0); wr32(ch + 0x28 + 8 * k, 0); }
}
static unsigned dev_tipo_bit(int w) { const uint32_t t = rd32(0x2DDFC0 + 4 * w); return t >= 0xA0 && t <= 0xA5 ? 1u << (t - 0xA0) : 0; }
static void dev_enche_arma(uint32_t ch, int w)
{
    const int cap = dev_capacidade(w);
    if (cap) wr32(ch + 0x54 + 4 * w, (uint32_t)cap);
    dev_reserva(ch, dev_tipo_bit(w));
}
static void dev_da_arma(uint32_t ch, int w)
{
    if (!(rd32(ch + 0x10) & (1u << w))) guest_call4(f_00237BA0, ch, 0x68 + w, 0, 0);
    dev_enche_arma(ch, w);
}
static void dev_equipa(uint32_t ch, int w)
{
    guest_call4(f_00237B10, ch, 0x68 + w, 0, 0);
    if (ok_end(g_jogador)) guest_call(f_001D6CD8, g_jogador, 0);   // (reads the active character's slot itself)
    guest_call(f_002275D0, 0x2D05D0, 0);
}

static const char* const g_dev_arma_nome[8] = { "Handgun", "Shotgun", "Semi-auto handgun", "Silencer handgun",
                                                "Magnum", "Grenade launcher", "Assault rifle", "Particle rifle" };   // (slot 4 = Magnum)
const char* dev_nome_arma(int w) { return w >= 0 && w < 8 ? g_dev_arma_nome[w] : "?"; }

// ---- enemies: every enemy runs CActorEnemy::onMove (0x210008, vtable slot 2 of all 14 enemy classes) each
// frame; the hook there keeps a list of the ones alive this room (and can freeze them, see mod_pula) ----
#define DEV_INIMIGOS 48
// CActorEnemy life: float at +0x2300 (+0x15E0 = 1 once dead, +0x1C0 vtable, +0x34 its "killed" flag in bank A). The shared damage code (0x1E4174, called from onMove 0x210140) subtracts the
// hit and clamps at 0; vfunc 55 (0x2191D8 in the base class) runs the death (0x211568) once it is <= 0.
#define DEV_INIM_VIDA 0x2300
static uint32_t g_dev_inim[DEV_INIMIGOS]; static unsigned long g_dev_inim_v[DEV_INIMIGOS];
// Entry of the player's hit handling (0x1DAA14, a0 = CActorPlayer, from 0x1D71A0 every frame): +0x1440 is the
// damage of the hit received this frame (float; 0 = none). Non-zero, the function applies it to the character with
// 0x2383C0 (char+0xC) and plays the hit reaction 0x1DB02C. "Untouchable" clears it here, so the hit, the damage and
// the stagger never happen. Test: RDA_DEV_GOLPE="vsync:damage" puts a hit there at that VSync.
static void dev_golpe_jogador(uint32_t p)
{
    if (!g_dev_cheats || !ok_end(p + 0x1450)) return;
    static long gv = -2; static float gd; if (gv == -2) { const char* e = getenv("RDA_DEV_GOLPE"); gv = -1; if (e) sscanf(e, "%ld:%f", &gv, &gd); }
    if (gv >= 0 && g_vsync_count >= (unsigned long)gv) { uint32_t u; memcpy(&u, &gd, 4); wr32(p + 0x1440, u); fprintf(stderr, "[dev] teste golpe de %.0f no jogador v%lu\n", gd, (unsigned long)g_vsync_count); gv = -1; }
    if ((dev_opcoes() & DEV_OP_INVISIVEL) && rd32(p + 0x1440)) {
        fprintf(stderr, "[dev] golpe de %.0f ignorado (intocavel) v%lu\n", guest_float(p + 0x1440), (unsigned long)g_vsync_count);
        wr32(p + 0x1440, 0);
    }
}
static void dev_inimigo_visto(uint32_t e)
{
    if (!ok_end(e)) return;
    int livre = -1;
    for (int i = 0; i < DEV_INIMIGOS; i++) {
        if (g_dev_inim[i] == e) { g_dev_inim_v[i] = g_vsync_count; return; }
        if (livre < 0 && (!g_dev_inim[i] || g_vsync_count - g_dev_inim_v[i] > 30)) livre = i;
    }
    if (livre >= 0) { g_dev_inim[livre] = e; g_dev_inim_v[livre] = g_vsync_count; }
}
static int dev_inimigos_vivos(void)
{
    int n = 0;
    for (int i = 0; i < DEV_INIMIGOS; i++) if (g_dev_inim[i] && g_vsync_count - g_dev_inim_v[i] <= 2) n++;
    return n;
}

// ---- rooms (stage table 0x2D02D0: {first file, rooms * 2}; stage 0 has none) ----
int dev_salas_no_estagio(int st)
{
    if (st < 1 || st > 4) return 0;
    const int n = (int)rd32(0x2D02D0 + 8 * st + 4) / 2;
    return n > 0 && n < 64 ? n : 0;
}

static void dev_executa(uint32_t cmd, uint32_t a, uint32_t b)
{
    const uint32_t ch = dev_char();
    char t[120];
    if (!ch && cmd != DEV_CMD_FLAG) { dev_msg("No active character: nothing done."); return; }
    dev_snapshot();
    g_dev_usou = 1;
    switch (cmd)
    {
    case DEV_CMD_ARMAS_TODAS:
        for (int w = 0; w < 8; w++) dev_da_arma(ch, w);
        guest_call(f_002275D0, 0x2D05D0, 0);
        snprintf(t, sizeof t, "All 8 weapons given, magazines full, %d rounds in reserve each.", DEV_RESERVA_MAX); dev_msg(t);
        break;
    case DEV_CMD_ARMA:
        if (a < 8) {
            dev_da_arma(ch, (int)a);
            if (b) dev_equipa(ch, (int)a); else guest_call(f_002275D0, 0x2D05D0, 0);
            snprintf(t, sizeof t, "%s given%s (magazine %d).", g_dev_arma_nome[a], b ? " and equipped" : "", (int)rd32(ch + 0x54 + 4 * a)); dev_msg(t);
        }
        break;
    case DEV_CMD_MUNICAO:
        for (int w = 0; w < 8; w++) if (rd32(ch + 0x10) & (1u << w)) dev_enche_arma(ch, w);
        guest_call(f_002275D0, 0x2D05D0, 0);
        dev_msg("Every owned weapon: magazine and reserve full.");
        break;
    case DEV_CMD_ITEM:
        if (a >= 0x65 && a <= 0x67) {
            guest_call4(f_00237BA0, ch, a, b ? b : 1, 0);
            snprintf(t, sizeof t, "Item 0x%02X: now %d.", a, (int)rd32(ch + 0x18 + 4 * (a - 0x65))); dev_msg(t);
        }
        break;
    case DEV_CMD_INVENTARIO_CHEIO:
        for (int w = 0; w < 8; w++) dev_da_arma(ch, w);
        for (int i = 0; i < 3; i++) wr32(ch + 0x18 + 4 * i, 99);
        guest_call(f_002275D0, 0x2D05D0, 0);
        dev_msg("Inventory full: 8 weapons, all ammo, 99 of each recovery item.");
        break;
    case DEV_CMD_CURAR:
        wr32(ch + 0xC, 0);
        dev_msg("Health restored.");
        break;
    case DEV_CMD_MATAR: {
        int n = 0;
        for (int i = 0; i < DEV_INIMIGOS; i++) {
            const uint32_t e = g_dev_inim[i];
            if (!e || g_vsync_count - g_dev_inim_v[i] > 2) continue;
            fprintf(stderr, "[dev-inim] %08X vida %g pos %g %g %g | 1760 %08X 1770 %08X 1708 %08X 12A0 %g 1240 %08X 4 %08X 8 %08X 10 %08X 14 %08X%c",
                    e, guest_float(e + 0x2300), guest_float(e + 0x50), guest_float(e + 0x54), guest_float(e + 0x58), rd32(e + 0x1760), rd32(e + 0x1770),
                    rd32(e + 0x1708), guest_float(e + 0x12A0), rd32(e + 0x1240), rd32(e + 4), rd32(e + 8), rd32(e + 0x10), rd32(e + 0x14), 10);
#ifdef DEV_INIM_VIDA
            if (getenv("RDA_DEV_SO_LOG")) continue;
            if (rd32(e + 0x15E0)) continue;   // already dead
            wr32(e + DEV_INIM_VIDA, 0);
            guest_call(f_0020FEFC, e, 0);       // the enemy's own death (sound, "killed" flag +0x34 in bank A, removal)
            n++;
#else
            (void)e;
#endif
        }
        snprintf(t, sizeof t, "%d enemies set to 0 life.", n); dev_msg(t);
        break; }
    case DEV_CMD_TELEPORTE: {
        const int st = (int)(a >> 8), sala = (int)(a & 0xFF);
        if (sala >= dev_salas_no_estagio(st)) { dev_msg("That room does not exist."); break; }
        // as CTrapDoor::execute: transition kind (door +0x40, 0 = plain cut), "door used" flags, next room
        const uint32_t G = 0x43A240;
        wr32(G + 0x80000 - 0x3878, 0); wr32(G + 0x80000 - 0x386C, 1); wr32(G + 0x80000 - 0x3870, 1);
        if (guest_call4(f_00224118, G, (uint32_t)st, (uint32_t)sala, b)) guest_call(f_00224338, G, 0);
        snprintf(t, sizeof t, "Going to stage %d room %d (entry %u).", st, sala, b); dev_msg(t);
        break; }
    case DEV_CMD_FLAG:
        if (a < 3 && (b & 0x3FF)) {
            const uint32_t w = DEV_FLAGS + 0x80 * a + 4 * ((b & 0x3FF) >> 5), bit = 1u << (b & 31);
            if (b & 0x10000) wr32(w, rd32(w) | bit); else wr32(w, rd32(w) & ~bit);
        }
        break;
    case DEV_CMD_PENTE: {
        const int w = (int)rd32(ch + 0x14);
        if (w >= 0 && w < 8 && (rd32(ch + 0x10) & (1u << w))) {
            wr32(ch + 0x54 + 4 * w, a);
            guest_call(f_002275D0, 0x2D05D0, 0);
            snprintf(t, sizeof t, "%s magazine set to %d.", dev_nome_arma(w), (int)a); dev_msg(t);
            fprintf(stderr, "[dev] pente arma %d flags %08X\n", w, ok_end(rd32(0x2DE170)) ? rd32(rd32(0x2DE170) + 8) : 0);
        }
        break; }
    case DEV_CMD_DESFAZER:
        if (g_dev_snap_ok) {
            for (unsigned i = 0; i < sizeof g_dev_snap_chars; i++) wr8(DEV_CHARS + i, g_dev_snap_chars[i]);
            for (unsigned i = 0; i < sizeof g_dev_snap_flags; i++) wr8(DEV_FLAGS + i, g_dev_snap_flags[i]);
            guest_call4(f_00237B10, ch, 0x68 + rd32(ch + 0x14), 0, 0);
            if (ok_end(g_jogador)) guest_call(f_001D6CD8, g_jogador, 0);
            guest_call(f_002275D0, 0x2D05D0, 0);
            g_dev_snap_ok = 0;
            dev_msg("Inventory, health and flags restored to the moment of the first dev change.");
        }
        break;
    }
}

// mod_antes_comandos, Bruce controllable: run the queue and the continuous options
void dev_comandos(void)
{
    if (!g_dev_cheats || !g_cmd_ctx) return;
    while (__atomic_load_n(&g_dev_cau, __ATOMIC_RELAXED) != __atomic_load_n(&g_dev_cab, __ATOMIC_ACQUIRE)) {
        const unsigned i = g_dev_cau % DEV_FILA;
        dev_executa(g_dev_fila[i][0], g_dev_fila[i][1], g_dev_fila[i][2]);
        __atomic_store_n(&g_dev_cau, g_dev_cau + 1, __ATOMIC_RELEASE);
    }
    const unsigned op = dev_opcoes();
    const uint32_t ch = dev_char();
    /* Count spent rounds before the optional magazine refill. */
    static int trace_rifle = -1;
    if (trace_rifle < 0) trace_rifle = getenv("RDA_RIFLE_LOG") != NULL;
    if (trace_rifle) {
        static uint32_t owner, previous;
        const int rifle = ch && rd32(ch + 0x14) == 6;
        const uint32_t rounds = rifle ? rd32(ch + 0x54 + 4 * 6) : 0;
        if (rifle && owner == ch && previous > rounds)
            fprintf(stderr, "[rifle] v%lu player=%s room=%u/%u spent=%u remaining=%u\n",
                (unsigned long)g_vsync_count, ch == DEV_CHARS ? "Bruce" : "Fongling",
                rd32(0x2D0568), rd32(0x2D056C), previous - rounds, rounds);
        owner = rifle ? ch : 0;
        previous = rifle && (op & DEV_OP_SEM_RECARGA) ? dev_capacidade(6) : rounds;
    }
    if ((op & DEV_OP_SEM_RECARGA) && ch) {
        const uint32_t w = rd32(ch + 0x14);
        if (w < 8) { const int cap = dev_capacidade((int)w); if (cap && (int)rd32(ch + 0x54 + 4 * w) < cap) wr32(ch + 0x54 + 4 * w, (uint32_t)cap); }
    }
}

// mod_tick (every VSync): the state for the menu and the overlay, and the flag-change list
static uint8_t g_dev_flags_ant[0x180]; static int g_dev_flags_ok;
static void dev_tick(void);
static void dev_pausa(void);
// Tests (no menu needed): RDA_DEV_TESTE="vsync:cmd:a:b;..." queues commands at those VSyncs,
// RDA_DEV_OP="vsync:options;..." sets the DEV_OP_* options then (numbers in decimal or 0x hex).
static void dev_teste(void)
{
    static const char* e = (const char*)1; static const char* o = (const char*)1;
    if (e == (const char*)1) { e = getenv("RDA_DEV_TESTE"); o = getenv("RDA_DEV_OP"); }
    for (const char* p = e; p && *p; ) {
        unsigned long v = strtoul(p, (char**)&p, 0); long cmd = 0, a = 0, b = 0;
        if (*p == ':') cmd = strtol(p + 1, (char**)&p, 0);
        if (*p == ':') a = strtol(p + 1, (char**)&p, 0);
        if (*p == ':') b = strtol(p + 1, (char**)&p, 0);
        if (v == g_vsync_count) { dev_pede((int)cmd, (int)a, (int)b); fprintf(stderr, "[dev] teste v%lu comando %ld %ld %ld\n", v, cmd, a, b); }
        while (*p && *p != ';') p++; if (*p == ';') p++;
    }
    {   // RDA_DEV_POKE="vsync:addr:value;...": a 32-bit write at that VSync (tests: e.g. the active character)
        static const char* k = (const char*)1; if (k == (const char*)1) k = getenv("RDA_DEV_POKE");
        for (const char* p = k; p && *p; ) {
            unsigned long v = strtoul(p, (char**)&p, 0), a = 0, x = 0;
            if (*p == ':') a = strtoul(p + 1, (char**)&p, 0);
            if (*p == ':') x = strtoul(p + 1, (char**)&p, 0);
            if (v == g_vsync_count && ok_end((uint32_t)a)) { wr32((uint32_t)a, (uint32_t)x); fprintf(stderr, "[dev] poke v%lu %08lx = %08lx\n", v, a, x); }
            while (*p && *p != ';') p++; if (*p == ';') p++;
        }
    }
    for (const char* p = o; p && *p; ) {
        unsigned long v = strtoul(p, (char**)&p, 0); unsigned long op = 0;
        if (*p == ':') op = strtoul(p + 1, (char**)&p, 0);
        if (v == g_vsync_count) { dev_set_opcoes((unsigned)op); fprintf(stderr, "[dev] teste v%lu opcoes %lu\n", v, op); }
        while (*p && *p != ';') p++; if (*p == ';') p++;
    }
}
void dev_vsync(void) { if (g_dev_cheats) { dev_teste(); dev_tick(); dev_pausa(); } }
static void dev_tick(void)
{
    DevEstado e; memset(&e, 0, sizeof e);
    e.estagio = (int)rd32(0x2D0568); e.sala = (int)rd32(0x2D056C);
    e.salas[1] = dev_salas_no_estagio(1); e.salas[2] = dev_salas_no_estagio(2); e.salas[3] = dev_salas_no_estagio(3); e.salas[4] = dev_salas_no_estagio(4);
    e.controlavel = g_vsync_count - g_pc_em_jogo_vs <= 2;
    const uint32_t ch = dev_char();
    if (ch) {
        e.personagem = ch == DEV_CHARS ? 0 : 1;
        e.arma = (int)rd32(ch + 0x14); e.armas = (int)rd32(ch + 0x10);
        e.vida_max = guest_float(ch + 8); e.dano = guest_float(ch + 0xC);
        for (int i = 0; i < 3; i++) e.itens[i] = (int)rd32(ch + 0x18 + 4 * i);
        for (int k = 0; k < 6; k++) { e.mun_id[k] = (int)rd32(ch + 0x24 + 8 * k); e.mun_n[k] = (int)rd32(ch + 0x28 + 8 * k); }
        for (int w = 0; w < 8; w++) e.carregada[w] = (int)rd32(ch + 0x54 + 4 * w);
    }
    if (ok_end(g_jogador)) { e.x = guest_float(g_jogador + 80); e.y = guest_float(g_jogador + 84); e.z = guest_float(g_jogador + 88); }
    e.inimigos = dev_inimigos_vivos();
    {   // test (RDA_DEV_INIM_POS=1): the first live enemies' positions every 30 frames (freeze check)
        static int lp = -1; if (lp < 0) { const char* q = getenv("RDA_DEV_INIM_POS"); lp = q ? (atoi(q) > 0 ? atoi(q) : 30) : 0; }
        if (lp && g_vsync_count % (unsigned)lp == 0) {
            int n = 0; char b[400]; int o = snprintf(b, sizeof b, "[dev-pos] v%lu dano %.0f jogador %.2f %.2f", (unsigned long)g_vsync_count, e.dano, e.x, e.z);
            for (int k = 0; k < DEV_INIMIGOS && n < 3; k++) { const uint32_t en = g_dev_inim[k];
                if (!ok_end(en + 0x2400) || rd32(en + 0x15E0)) continue; n++;
                uint32_t h = 2166136261u; for (uint32_t q = 0; q < 0x2400; q += 4) h = (h ^ rd32(en + q)) * 16777619u;
                o += snprintf(b + o, sizeof b - o, " | %08X %.1f %.1f %.1f #%08X", en, guest_float(en + 80), guest_float(en + 84), guest_float(en + 88), h); }
            fprintf(stderr, "%s\n", b);
        }
    }
    {   // probe (RDA_DEV_INIM_LOG=1): fields of the tracked enemies that go DOWN between frames (finding the life)
        static int lg = -1; if (lg < 0) lg = getenv("RDA_DEV_INIM_LOG") != NULL;
        static uint32_t quem[4]; static uint32_t ant[4][0x2400 / 4];
        if (lg) for (int k = 0, n = 0; k < DEV_INIMIGOS && n < 4; k++) {
            const uint32_t en = g_dev_inim[k];
            if (!en || g_vsync_count - g_dev_inim_v[k] > 2) continue;
            if (quem[n] != en) { quem[n] = en; for (int i = 0; i < 0x2400 / 4; i++) ant[n][i] = rd32(en + 4 * i); fprintf(stderr, "[dev-inim] v%lu inimigo %d = %08X vtable %08X\n", g_vsync_count, n, en, rd32(en)); n++; continue; }
            for (int i = 1; i < 0x2400 / 4; i++) {
                const uint32_t v = rd32(en + 4 * i);
                if (v == ant[n][i]) continue;
                float fa, fb; memcpy(&fa, &ant[n][i], 4); memcpy(&fb, &v, 4);
                const int ia = (int)ant[n][i], ib = (int)v;
                if ((fa > 0.5f && fa < 100000.f && fb < fa && fb > -1000.f && fa - fb >= 0.5f) || (ia > 0 && ia < 100000 && ib < ia && ib >= -100 && ia - ib < 5000))
                    if (g_vsync_count % 1 == 0 && (fa - fb > 2.f || (ia - ib) > 2))
                        fprintf(stderr, "[dev-inim] v%lu %d +%04X %08X -> %08X (f %g -> %g)\n", g_vsync_count, n, 4 * i, ant[n][i], v, fa, fb);
                ant[n][i] = v;
            }
            n++;
        }
    }
    e.usou = g_dev_usou;
    // flags that changed (any source): the newest DEV_MUDAS
    static DevMuda mudas[DEV_MUDAS]; static int n_mudas;
    if (!g_dev_flags_ok) { for (unsigned i = 0; i < sizeof g_dev_flags_ant; i++) g_dev_flags_ant[i] = rd8(DEV_FLAGS + i); g_dev_flags_ok = 1; }
    for (unsigned i = 0; i < sizeof g_dev_flags_ant; i++) {
        const uint8_t v = rd8(DEV_FLAGS + i), x = v ^ g_dev_flags_ant[i];
        if (!x) continue;
        for (int bit = 0; bit < 8; bit++) if (x & (1 << bit)) {
            memmove(&mudas[1], &mudas[0], sizeof mudas[0] * (DEV_MUDAS - 1));
            mudas[0].banco = (int)(i / 0x80); mudas[0].indice = (int)((i % 0x80) * 8 + bit); mudas[0].valor = (v >> bit) & 1; mudas[0].vsync = g_vsync_count;
            if (n_mudas < DEV_MUDAS) n_mudas++;
        }
        g_dev_flags_ant[i] = v;
    }
    memcpy(e.mudas, mudas, sizeof mudas); e.n_mudas = n_mudas;
    for (unsigned i = 0; i < 3 * 32; i++) e.flags[i] = rd32(DEV_FLAGS + 4 * i);
    __atomic_add_fetch(&g_dev_est_seq, 1, __ATOMIC_ACQ_REL);
    memcpy(&g_dev_est, &e, sizeof e);
    __atomic_add_fetch(&g_dev_est_seq, 1, __ATOMIC_ACQ_REL);
}

// pause / frame step: the game thread waits here at the VSync (the window and the F1 menu keep running, they
// repaint on input). dev_passo lets exactly one logic frame through (VSyncs flow until CTaskVSync ran once).
static volatile int g_dev_passos;
void dev_passo(void) { __atomic_add_fetch(&g_dev_passos, 1, __ATOMIC_ACQ_REL); }
static void dev_pausa(void)
{
    static int teste_passos = -1; if (teste_passos == -1) { const char* t = getenv("RDA_DEV_PAUSA_TESTE"); teste_passos = t ? atoi(t) + 1 : 0; }
    int espera = 0;
    extern unsigned long g_exec_n;   // logic frames (CTaskVSync::Execute): a step lets VSyncs through until one more ran
    static int passo_ativo; static unsigned long passo_ini;
    if (passo_ativo) { if (g_exec_n == passo_ini) return; passo_ativo = 0; }
    if ((dev_opcoes() & DEV_OP_PAUSA) && teste_passos) fprintf(stderr, "[dev] pausa em v%lu, jogador %.2f %.2f %.2f\n",
        (unsigned long)g_vsync_count, ok_end(g_jogador) ? guest_float(g_jogador + 80) : 0.f, ok_end(g_jogador) ? guest_float(g_jogador + 84) : 0.f, ok_end(g_jogador) ? guest_float(g_jogador + 88) : 0.f);
    while ((dev_opcoes() & DEV_OP_PAUSA) && g_dev_cheats) {
        if (teste_passos && ++espera == 100) {   // test (RDA_DEV_PAUSA_TESTE=n): 200 ms paused, then n single steps, then resume
            if (--teste_passos > 0) dev_passo(); else { dev_set_opcoes(dev_opcoes() & ~DEV_OP_PAUSA); teste_passos = 0; }
        }
        if (__atomic_load_n(&g_dev_passos, __ATOMIC_ACQUIRE) > 0) { __atomic_sub_fetch(&g_dev_passos, 1, __ATOMIC_ACQ_REL); passo_ativo = 1; passo_ini = g_exec_n; return; }
        dev_dorme_ms(2);
    }
    __atomic_store_n(&g_dev_passos, 0, __ATOMIC_RELEASE);
}

// recomp.py puts this at the entry of CActorEnemy::onMove (0x210008), after the hook above saw the enemy: with
// "freeze enemies" on and Bruce controllable, the enemy's whole frame (AI, movement, animation, attacks) is
// skipped. Cutscenes and doors keep running them, so scripted enemies are never stuck mid-script.
int mod_pula(Ctx* c, uint32_t a)
{
    (void)c;
    return a == 0x00210008 && g_dev_cheats && (dev_opcoes() & DEV_OP_CONGELAR) && g_vsync_count - g_pc_em_jogo_vs <= 2;
}
