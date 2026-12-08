// menu_dev.inc — the F1 "Dev" tab and the debug overlay (included by menu_imgui.cpp).
// Shown only with dev_cheats=1 in config/rda.ini. Every action is a command queued to the game thread
// (dev_api.h / dev.inc), which runs it at a safe moment (Bruce controllable). Nothing here writes game memory.

static bool l_botao(const char* rotulo, const char* ajuda, const char* texto)
{
    if (!linha(rotulo, ajuda)) return false;
    const bool r = ImGui::Button(texto, ImVec2(-12 * g_s, 0));
    if (r) ui_som(1);
    fim_linha();
    return r;
}
static bool l_dois_botoes(const char* rotulo, const char* ajuda, const char* t1, const char* t2, int* qual)
{
    if (!linha(rotulo, ajuda)) return false;
    const float w = (ImGui::GetContentRegionAvail().x - 12 * g_s - 6 * g_s) * 0.5f;
    bool r = false;
    if (ImGui::Button(t1, ImVec2(w, 0))) { *qual = 0; r = true; }
    ImGui::SameLine(0, 6 * g_s);
    if (ImGui::Button(t2, ImVec2(w, 0))) { *qual = 1; r = true; }
    if (r) ui_som(1);
    fim_linha();
    return r;
}
static const char* dev_nome_item(int id)
{   // 0x65..0x67: the inventory's recovery column (0x67 is the one the result screen counts: 0x237CC4)
    switch (id) { case 0x65: return "Green herb"; case 0x66: return "Recovery item 0x66"; case 0x67: return "First aid spray"; }
    return "?";
}
static const char* dev_nome_municao(int id)
{
    switch (id) { case 0xA0: return "Handgun rounds"; case 0xA1: return "Shotgun shells"; case 0xA2: return "Grenades";
                  case 0xA3: return "Magnum rounds"; case 0xA4: return "Rifle rounds"; case 0xA5: return "Particle cells"; }
    return "-";
}
static const char* const g_dev_estagio_nome[5] = { "-", "Stage 1", "Stage 2", "Stage 3", "Stage 4" };

static void categoria_dev(MenuCfg* c)
{
    DevEstado e; memset(&e, 0, sizeof e); dev_estado(&e);
    unsigned op = dev_opcoes();
    char buf[160];
    {   // warning and the last result
        nota("Developer mode. Commands run when Bruce is controllable (not during cutscenes, doors or menus). "
             "Saving with dev changes active stores them in the save, and the result screen still counts what you did. "
             "Use \"Undo dev changes\" before saving to keep a clean save.");
        unsigned long v = 0; const char* m = dev_mensagem(&v);
        if (m && m[0]) { snprintf(buf, sizeof buf, "Last: %s", m); nota(buf); }
        if (!e.controlavel) nota("Waiting: Bruce is not controllable right now. Queued commands run as soon as he is.");
    }

    grupo("WEAPONS");
    if (tabela("##dev_armas"))
    {
        if (l_botao("Unlock every weapon", "All eight weapons, each with a full magazine and 999 rounds in reserve. Uses the game's own add-item function, like a pickup.", "Unlock all"))
            dev_pede(DEV_CMD_ARMAS_TODAS, 0, 0);
        if (l_botao("Refill ammunition", "Every weapon you own: full magazine and 999 rounds in reserve.", "Refill"))
            dev_pede(DEV_CMD_MUNICAO, 0, 0);
        if (l_botao("Empty the magazine", "The equipped weapon keeps one round, to test its reload. The assault rifle, like in the original, only reloads once its magazine is empty.", "Leave 1"))
            dev_pede(DEV_CMD_PENTE, 1, 0);
        for (int w = 0; w < 8; w++)
        {
            const bool tem = (e.armas >> w) & 1;
            char rot[64]; snprintf(rot, sizeof rot, "%s%s", dev_nome_arma(w), e.arma == w && tem ? "  (equipped)" : "");
            char aj[160]; snprintf(aj, sizeof aj, "%s. Give adds it like a pickup; Give + equip also puts its model in Bruce's hand (the story's equip command).",
                                   tem ? "In the inventory" : "Not owned");
            int q = 0;
            if (l_dois_botoes(rot, aj, "Give", "Give + equip", &q)) dev_pede(DEV_CMD_ARMA, w, q);
        }
        ImGui::EndTable();
    }

    grupo("ITEMS");
    if (tabela("##dev_itens"))
    {
        for (int id = 0x65; id <= 0x67; id++)
        {
            char rot[64]; snprintf(rot, sizeof rot, "%s  (%d)", dev_nome_item(id), e.itens[id - 0x65]);
            int q = 0;
            if (l_dois_botoes(rot, "Adds through the game's add-item function (the inventory holds at most 99).", "+1", "+10", &q)) dev_pede(DEV_CMD_ITEM, id, q ? 10 : 1);
        }
        if (l_botao("Fill the inventory", "Every weapon and ammunition type, 99 of each recovery item.", "Fill"))
            dev_pede(DEV_CMD_INVENTARIO_CHEIO, 0, 0);
        ImGui::EndTable();
    }
    nota("Dead Aim's inventory holds only weapons, ammunition and the three recovery items: keys, story items and files "
         "are story flags (see Story flags below), not inventory entries.");

    grupo("PLAYER");
    if (tabela("##dev_jogador"))
    {
        const unsigned flags = c->cheats();
        int vida = (flags & CHEAT_HEALTH) != 0;
        if (l_chave("Infinite health", "Damage taken is set to zero (the game's damage function, 0x2383C0).", &vida))
            c->set_cheats((flags & ~CHEAT_HEALTH) | (vida ? CHEAT_HEALTH : 0u));
        int sem = (op & DEV_OP_SEM_RECARGA) != 0;
        if (l_chave("Infinite ammo, no reload", "The equipped weapon's magazine is kept full every frame.", &sem))
            dev_set_opcoes(op = (op & ~DEV_OP_SEM_RECARGA) | (sem ? DEV_OP_SEM_RECARGA : 0u));
        int inv = (op & DEV_OP_INVISIVEL) != 0;
        if (l_chave("Untouchable", "Enemy hits are ignored: no damage and no stagger. Enemies still see and chase you.", &inv))
            dev_set_opcoes(op = (op & ~DEV_OP_INVISIVEL) | (inv ? DEV_OP_INVISIVEL : 0u));
        int cong = (op & DEV_OP_CONGELAR) != 0;
        if (l_chave("Freeze enemies", "Enemies stop completely while you have control (their whole frame is skipped). Cutscenes still run them.", &cong))
            dev_set_opcoes(op = (op & ~DEV_OP_CONGELAR) | (cong ? DEV_OP_CONGELAR : 0u));
        static const char* const vel[] = { "Normal", "125%", "150%", "175%", "200%", "300%" };
        static const int pct[] = { 100, 125, 150, 175, 200, 300 };
        int vi = 0; for (int i = 0; i < 6; i++) if (c->move_speed() == pct[i]) vi = i;
        if (l_escolha("Movement speed", "Walking and running speed. Above Normal the feet slide.", &vi, vel, 6)) c->set_move_speed(pct[vi]);
        if (l_botao("Restore health", "Damage back to zero now.", "Heal")) dev_pede(DEV_CMD_CURAR, 0, 0);
        snprintf(buf, sizeof buf, "Enemies active this frame: %d. Kills them through their life value.", e.inimigos);
        if (l_botao("Kill every enemy in the room", buf, "Kill all")) dev_pede(DEV_CMD_MATAR, 0, 0);
        ImGui::EndTable();
    }
    nota("True invisibility (enemies not noticing you) is not available: the enemies' player-search code is not mapped. Untouchable or Freeze enemies are the alternatives.");

    grupo("CHARACTER");
    if (tabela("##dev_pers"))
    {
        l_info("Active character", "%s", e.personagem ? "Fongling" : "Bruce");
        ImGui::EndTable();
    }
    nota("Switching between Bruce and Fongling at any time is not offered: the game keeps two inventories (0x2DE048, +0x74) "
         "but each stage's script loads only one character's actor and story, so swapping the inventory pointer would leave "
         "Bruce's body with Fongling's items and break the script's own switch points.");

    grupo("ROOMS");
    if (tabela("##dev_salas"))
    {
        snprintf(buf, sizeof buf, "%s, room %d", e.estagio >= 1 && e.estagio <= 4 ? g_dev_estagio_nome[e.estagio] : "-", e.sala);
        l_info("Current room", "%s", buf);
        static int st = 1, sala = 0, entrada = 0;
        static const char* const sts[] = { "Stage 1", "Stage 2", "Stage 3", "Stage 4" };
        int si = st - 1;
        if (l_escolha("Stage", "The game's four stages (stage table 0x2D02D0).", &si, sts, 4)) { st = si + 1; sala = 0; }
        const int n = e.salas[st] > 0 ? e.salas[st] : 1;
        if (sala >= n) sala = n - 1;
        l_int("Room", "Room number inside the stage.", &sala, 0, n - 1);
        l_int("Entry point", "Which door of that room Bruce comes in through (0 is the first).", &entrada, 0, 7);
        snprintf(buf, sizeof buf, "Go to stage %d, room %d", st, sala);
        if (l_botao("Teleport", "Uses the same room change as the doors (CTrapDoor::execute), so the room loads normally.", buf))
            dev_pede(DEV_CMD_TELEPORTE, (st << 8) | sala, entrada);
        ImGui::EndTable();
    }

    grupo("STORY FLAGS");
    {
        static int banco = 0; static char busca[16];
        if (tabela("##dev_flags"))
        {
            static const char* const bancos[] = { "Bank A (0x2D0150)", "Bank B: picked items (0x2D01D0)", "Bank C (0x2D0250)" };
            l_escolha("Bank", "Three banks of 1024 flags, all saved with the game. Bank B marks items already picked up.", &banco, bancos, 3);
            if (linha("Find flag", "Type a flag number (0-1023). Empty lists the flags that are set.")) {
                ImGui::InputText("##busca", busca, sizeof busca, ImGuiInputTextFlags_CharsDecimal);
                fim_linha();
            }
            ImGui::EndTable();
        }
        if (!g_buscando)
        {
            const int alvo = busca[0] ? atoi(busca) : -1;
            int mostrados = 0;
            ImGui::Indent(16 * g_s);
            for (int i = 1; i < 1024 && mostrados < 64; i++)
            {
                const int v = (e.flags[banco * 32 + (i >> 5)] >> (i & 31)) & 1;
                if (alvo >= 0 ? i != alvo : !v) continue;
                ImGui::PushID(banco * 1024 + i);
                bool b = v != 0; char t[24]; snprintf(t, sizeof t, "%c%04d", 'A' + banco, i);
                if (ImGui::Checkbox(t, &b)) dev_pede(DEV_CMD_FLAG, banco, i | (b ? 0x10000 : 0));
                ImGui::PopID();
                if (++mostrados % 6) ImGui::SameLine(0, 18 * g_s);
            }
            if (!mostrados) ImGui::TextDisabled(alvo >= 0 ? "No such flag." : "No flag set in this bank.");
            ImGui::NewLine();
            ImGui::Unindent(16 * g_s);
        }
    }
    nota("Flag names are not known yet: the list shows numbers. Changed flags appear in the overlay with their bank and number.");

    grupo("DEBUG");
    if (tabela("##dev_debug"))
    {
        int ov = (op & DEV_OP_OVERLAY) != 0;
        if (l_chave("Overlay", "FPS, frame time, room, Bruce's coordinates and the flags that just changed.", &ov))
            dev_set_opcoes(op = (op & ~DEV_OP_OVERLAY) | (ov ? DEV_OP_OVERLAY : 0u));
        int pz = (op & DEV_OP_PAUSA) != 0;
        if (l_chave("Pause the game", "Stops the game's logic at the next frame. Step advances exactly one frame.", &pz))
            dev_set_opcoes(op = (op & ~DEV_OP_PAUSA) | (pz ? DEV_OP_PAUSA : 0u));
        if (l_botao("Frame step", "With the game paused: run one frame.", "Step")) dev_passo();
        if (l_botao("Undo dev changes", "Inventory, health and flags back to how they were before the first dev command.", "Undo"))
            dev_pede(DEV_CMD_DESFAZER, 0, 0);
        ImGui::EndTable();
    }
    nota("Free camera is not available yet.");
}

// The overlay: a small panel in the top left corner, drawn over the game every frame while it is on.
extern "C" void imgui_dev_overlay(int w, int h)
{
    if (!dev_ativo() || !(dev_opcoes() & DEV_OP_OVERLAY)) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    DevEstado e; memset(&e, 0, sizeof e); dev_estado(&e);
    static LARGE_INTEGER f, t0; static double ms_med = 16.7, ms_ult = 16.7;
    LARGE_INTEGER t; QueryPerformanceCounter(&t); if (!f.QuadPart) QueryPerformanceFrequency(&f);
    if (t0.QuadPart) { ms_ult = (t.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart; ms_med += (ms_ult - ms_med) * 0.05; }
    t0 = t;
    char l[12][96]; int n = 0;
    snprintf(l[n++], 96, "FPS %.1f   frame %.2f ms (last %.2f)", 1000.0 / ms_med, ms_med, ms_ult);
    snprintf(l[n++], 96, "Stage %d  room %d   %s", e.estagio, e.sala, (dev_opcoes() & DEV_OP_PAUSA) ? "PAUSED" : "");
    snprintf(l[n++], 96, "Bruce  x %.2f  y %.2f  z %.2f", e.x, e.y, e.z);
    snprintf(l[n++], 96, "Health %.0f / %.0f   weapon %d   enemies %d", e.vida_max - e.dano, e.vida_max, e.arma, e.inimigos);
    for (int i = 0; i < e.n_mudas && i < 6; i++)
        snprintf(l[n++], 96, "flag %c%04d -> %d  (VSync %lu)", 'A' + e.mudas[i].banco, e.mudas[i].indice, e.mudas[i].valor, e.mudas[i].vsync);
    ImDrawList* d = ImGui::GetForegroundDrawList();
    const float s = h / 1080.0f, fs = 18 * s, x0 = 12 * s, y0 = 12 * s;
    float wmax = 0; for (int i = 0; i < n; i++) wmax = fmaxf(wmax, ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, l[i]).x);
    d->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + wmax + 20 * s, y0 + n * (fs + 3 * s) + 14 * s), IM_COL32(0, 0, 0, 170));
    for (int i = 0; i < n; i++)
        d->AddText(ImGui::GetFont(), fs, ImVec2(x0 + 10 * s, y0 + 7 * s + i * (fs + 3 * s)), i >= 4 ? IM_COL32(255, 200, 120, 255) : IM_COL32(235, 235, 230, 255), l[i]);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
