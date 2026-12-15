// menu_imgui.cpp — menu de configurações F1 no estilo dos ports nativos de PC (Dear ImGui, licença MIT:
// imgui/LICENSE.txt). Painel por cima do jogo, com seções que abrem e fecham, caixas de marcar, listas e
// barras deslizantes. Tudo muda na hora e fica salvo em config\rda.ini.
// Port nativo do Dead Aim por haaisexyz.
#include <functional>
static int hud_size=100,hud_alpha=100;
extern "C" { int mute_background=0,stick_zone=0,mouse_x_pct=100,mouse_y_pct=100,invert_mouse_x=0; }
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <float.h>
#include <chrono>
#ifndef MENU_TESTE
#include <windows.h>
#include <mmsystem.h>
#endif
#include "imgui/imgui.h"
#include "imgui/imgui_impl_opengl2.h"
#include "menu_cfg.h"
#include "entrada_pc.h"
#include "port_hud.h"
#include "dev_api.h"
#ifndef MENU_TESTE
#include <windows.h>
#include <GL/gl.h>
#include "imgui/imgui_impl_win32.h"
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#else   // teste fora do Windows (desenha o menu numa imagem)
#define MAX_PATH 260
extern float g_teste_w, g_teste_h; extern const char* g_teste_fonte;
#endif

static int g_ok;
static void* g_janela;   // the game window (quit: WM_CLOSE)
static float g_menu_scale = 1.0f;

#ifndef MENU_TESTE
static void hud_blend(const ImDrawList*, const ImDrawCmd*)
{
    using Blend = void (APIENTRY *)(GLenum, GLenum, GLenum, GLenum);
    static const Blend blend = reinterpret_cast<Blend>(wglGetProcAddress("glBlendFuncSeparate"));
    if (blend) blend(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

static ImFont* g_hud_font;    // Bahnschrift (Windows 10+), falls back to the menu font
static ImFont* g_hud_bold;    // Segoe UI Bold for the large ammunition count

// ECG trace, phase 0..1: P wave, QRS complex and T wave.
// weapon slot -> name (slot order from the game's ammo table at 0x2DDFC0: 0xA0 handgun rounds for slots
// 0, 2, 3; 0xA1 shotgun 1; 0xA3 magnum 4; 0xA2 grenades 5; 0xA4 assault rifle 6; 0xA5 particle rifle 7;
// slots 4 and 5 checked in dev-mode captures 2026-12-06: slot 4 is the silver Magnum)
static const char* const k_weapon_names[8] = { "HANDGUN", "SHOTGUN", "SEMI-AUTO HANDGUN", "SILENCER HANDGUN",
                                               "MAGNUM", "GRENADE LAUNCHER", "ASSAULT RIFLE", "PARTICLE RIFLE" };
static float hud_ecg(float t)
{
    auto bump = [](float x, float c, float w) { const float d = (x-c)/w; return expf(-d*d); };
    return 0.10f*bump(t,0.16f,0.030f) - 0.16f*bump(t,0.300f,0.010f) + 1.00f*bump(t,0.325f,0.012f)
         - 0.34f*bump(t,0.352f,0.012f) + 0.24f*bump(t,0.56f,0.055f);
}

extern "C" void imgui_draw_hud(const PortHud* hud, int w, int h)
{
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
    io.DisplayFramebufferScale = ImVec2(1,1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetForegroundDrawList();
    d->AddCallback(hud_blend, nullptr);

    // Timing: fade in when the combat HUD appears, and animate the ECG.
    static ULONGLONG last_ms, shown_ms;
    const ULONGLONG now = GetTickCount64();
    if (now - last_ms > 250) shown_ms = now;
    last_ms = now;
    const float seconds = (now % 600000) / 1000.0f;
    const float fade = fminf(1.0f, (now - shown_ms) / 180.0f)*(hud_alpha/100.f);
    auto alpha = [&](ImU32 c, float a = 1) -> ImU32 {
        const unsigned v = (unsigned)fminf(255, ((c >> IM_COL32_A_SHIFT) & 0xFF) * fade * a);
        return (c & ~IM_COL32_A_MASK) | (v << IM_COL32_A_SHIFT);
    };

    const float s = fminf(h / 1080.0f, w / 1600.0f)*(hud_size/100.f);
    const float inset = 44.0f*s;
    ImFont* font = g_hud_font ? g_hud_font : ImGui::GetFont();
    ImFont* bold = g_hud_bold ? g_hud_bold : font;
    const ImU32 ink = IM_COL32(236,230,214,255), muted = IM_COL32(176,170,156,230), faint = IM_COL32(120,116,106,200);
    const ImU32 amber = IM_COL32(242,182,84,255), red = IM_COL32(236,84,72,255);
    const ImU32 condition_color = hud->condition == 0 ? IM_COL32(124,214,120,255) :
                                  hud->condition == 1 ? amber : red;

    // Letter-spaced text with a soft shadow, so it stays readable over bright scenes.
    // Colors passed here are already faded; the shadow fades with them.
    auto text = [&](ImFont* f, float x, float y, float size, ImU32 color, const char* value, float spacing = 0) {
        float cx = x;
        char one[2] = {0,0};
        const ImU32 shadow = IM_COL32(0,0,0,(unsigned)(150*(((color >> IM_COL32_A_SHIFT) & 0xFF)/255.0f)));
        for (const char* c = value; *c; ++c) {
            one[0] = *c;
            d->AddText(f, size*s, ImVec2(cx+1.5f*s, y+1.5f*s), shadow, one);
            d->AddText(f, size*s, ImVec2(cx, y), color, one);
            cx += f->CalcTextSizeA(size*s, FLT_MAX, 0, one).x + spacing*s;
        }
    };
    auto width = [&](ImFont* f, float size, const char* value, float spacing = 0) {
        float total = 0; char one[2] = {0,0}; int n = 0;
        for (const char* c = value; *c; ++c, ++n) { one[0] = *c; total += f->CalcTextSizeA(size*s, FLT_MAX, 0, one).x; }
        return total + (n > 1 ? (n-1)*spacing*s : 0);
    };
    auto glass = [&](float x0, float y0, float x1, float y1, ImU32 accent) {
        // Smoked glass panel: darker at the bottom, with a thin accent along the top edge.
        d->AddRectFilledMultiColor({x0,y0},{x1,y1}, alpha(IM_COL32(18,22,22,150)), alpha(IM_COL32(18,22,22,150)),
                                   alpha(IM_COL32(6,8,8,205)), alpha(IM_COL32(6,8,8,205)));
        d->AddRect({x0,y0},{x1,y1}, alpha(IM_COL32(255,255,255,26)), 0, 0, s);
        d->AddRectFilled({x0,y0},{x0+(x1-x0)*0.32f,y0+2*s}, alpha(accent));
        d->AddRectFilled({x0+(x1-x0)*0.32f,y0},{x1,y0+s}, alpha(accent, 0.25f));
    };

    // ---- ammunition, bottom right ----
    static unsigned capacity[8];
    const unsigned slot = hud->weapon < 8 ? hud->weapon : 0;
    if (hud->loaded > capacity[slot]) capacity[slot] = hud->loaded;
    const unsigned cap = capacity[slot] ? capacity[slot] : 1;
    const bool empty = hud->loaded == 0;
    const bool low = !empty && cap >= 4 && hud->loaded*4 <= cap;
    const float pulse = 0.55f + 0.45f*sinf(seconds*7.0f);
    const ImU32 count_color = empty ? red : low ? amber : ink;

    char loaded[12], reserve[20];
    snprintf(loaded,sizeof loaded,"%u",hud->loaded);
    if (hud->reserve == UINT16_MAX) snprintf(reserve,sizeof reserve,"INF");
    else snprintf(reserve,sizeof reserve,"%u",hud->reserve);
    const float right = w - inset, bottom = h - inset;
    const float panel_w = 300*s, panel_h = 118*s;
    const float px0 = right - panel_w, py0 = bottom - panel_h;
    glass(px0, py0, right, bottom, count_color);

    text(font, px0+18*s, py0+12*s, 17, alpha(muted), hud->weapon < 8 ? k_weapon_names[hud->weapon] : "WEAPON", 3.0f);
    const float big = 66, small = 30;
    const float reserve_w = width(font, small, reserve);
    const float count_w = width(bold, big, loaded);
    const float rx = right - 20*s - reserve_w;
    text(font, rx, py0+46*s, small, alpha(muted), reserve);
    text(font, rx - 20*s, py0+46*s, small, alpha(faint), "/");
    text(bold, rx - 32*s - count_w, py0+18*s, big, alpha(count_color, empty ? pulse : 1), loaded);

    // Magazine: one pip per round up to 30, otherwise a continuous bar.
    const float mx0 = px0+18*s, mx1 = right-20*s, my = bottom-16*s;
    if (cap <= 30) {
        const float gap = 3*s, pip = ((mx1-mx0) - gap*(cap-1)) / cap;
        for (unsigned i = 0; i < cap; ++i) {
            const float x = mx0 + i*(pip+gap);
            const bool full = i < hud->loaded;
            d->AddRectFilled({x,my-7*s},{x+pip,my}, alpha(full ? count_color : IM_COL32(255,255,255,30)), 1.0f*s);
        }
    } else {
        d->AddRectFilled({mx0,my-6*s},{mx1,my}, alpha(IM_COL32(255,255,255,30)), 2*s);
        d->AddRectFilled({mx0,my-6*s},{mx0+(mx1-mx0)*hud->loaded/(float)cap,my}, alpha(count_color), 2*s);
    }
    if (hud->flags & HUD_RELOADING) {
        text(font, px0+18*s, py0+44*s, 20, alpha(amber), "RELOADING", 1.0f);
    } else if (empty && hud->reserve) {
        text(font, px0+18*s, py0+44*s, 22, alpha(red, pulse), "RELOAD", 2.0f);
        text(font, px0+18*s, py0+70*s, 16, alpha(muted), "[R]", 1.0f);
    }

    // ---- condition, bottom left: animated ECG ----
    const float ex0 = inset, ey1 = bottom, ex1 = ex0 + 300*s, ey0 = ey1 - 118*s;
    glass(ex0, ey0, ex1, ey1, condition_color);
    const char* condition = hud->condition==0 ? "FINE" : hud->condition==1 ? "CAUTION" : hud->health ? "DANGER" : "CRITICAL";
    text(font, ex0+18*s, ey0+12*s, 17, alpha(muted), "CONDITION", 3.0f);
    const float cw = width(font, 22, condition, 2.0f);
    text(font, ex1-18*s-cw, ey0+10*s, 22, alpha(condition_color, hud->condition >= 2 ? pulse : 1), condition, 2.0f);
    const float gx0 = ex0+18*s, gx1 = ex1-18*s, gy0 = ey0+44*s, gy1 = ey1-14*s, mid = (gy0+gy1)*0.5f+8*s;
    for (int i = 1; i < 6; ++i) {
        const float x = gx0 + (gx1-gx0)*i/6.0f;
        d->AddLine({x,gy0},{x,gy1}, alpha(IM_COL32(120,200,120,22)), s);
    }
    d->AddLine({gx0,mid},{gx1,mid}, alpha(IM_COL32(120,200,120,22)), s);
    const float bpm = hud->condition == 0 ? 68 : hud->condition == 1 ? 96 : 128;
    const float beats = 2.2f;                       // beats visible across the trace
    const float sweep = fmodf(seconds*bpm/60.0f/beats, 1.0f);
    const float amp = (gy1-gy0)*0.46f*(hud->health ? 0.75f + hud->health*0.0025f : 0.0f);
    const int n = 140;
    ImVec2 prev;
    for (int i = 0; i <= n; ++i) {
        const float u = i/(float)n;
        // A sweeping monitor: the newest sample is at the write head, older ones fade out.
        float age = sweep - u; if (age < 0) age += 1;
        const ImVec2 q(gx0 + (gx1-gx0)*u, mid - hud_ecg(fmodf(u*beats, 1.0f))*amp);
        if (i && age > 0.015f) d->AddLine(prev, q, alpha(condition_color, fmaxf(0, 1 - age*1.15f)), 2.0f*s);
        prev = q;
    }
    const float head_x = gx0 + (gx1-gx0)*sweep;
    d->AddCircleFilled({head_x, mid - hud_ecg(fmodf(sweep*beats,1.0f))*amp}, 3.2f*s, alpha(IM_COL32(255,255,255,230)));

    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
#endif

// ---- Shared look of the port's interface (settings, inventory, dialogs) ----
// Definitive Edition direction: black and graphite panels, off-white type, dark red used sparingly, square
// corners, hairline rules. Small-caps headings with letter spacing recall stencilled labels on ship equipment.
static ImFont* g_ui_semi;          // Segoe UI Semibold: headings and the selected category
static float g_s = 1.0f;           // menu scale (DPI)
// F1 style: the movable settings panel. RDA_MENU_SIMPLES=1 brings back the plain
// Dear ImGui window of 2026-12-01.
static bool g_simples = false;
static int g_secao = -1;           // selected category
static const char* g_ajuda;        // help text of the option under the cursor (or focused)
static const char* g_row_help;
static const char* g_row_label;    // label of the row being drawn
static const char* g_ajuda_titulo; // label of the option whose help is shown
static float g_row_y0;
static const ImVec4 ACENTO(0.62f, 0.10f, 0.09f, 1.0f);       // dark red
static const ImVec4 ACENTO_VIVO(0.80f, 0.17f, 0.14f, 1.0f);  // the same red, hovered / active
static const ImVec4 TEXTO(0.88f, 0.87f, 0.84f, 1.0f);        // slightly desaturated white
static const ImVec4 APAGADO(0.52f, 0.52f, 0.50f, 1.0f);
static const ImVec4 PAINEL(0.032f, 0.035f, 0.038f, 0.94f);
static const ImVec4 F1_AZUL(0.24f, 0.60f, 0.91f, 1);
static const ImVec4 F1_FUNDO(0.078f, 0.080f, 0.085f, 1);
static const ImVec4 F1_PAINEL(0.067f, 0.069f, 0.073f, 1);
static const ImVec4 F1_BORDA(0.20f, 0.21f, 0.22f, 1);
static const ImVec4 F1_SECUNDARIO(0.68f, 0.70f, 0.72f, 1);
static const char* const F1_FONTES[] = { "85%", "100%", "115%", "130%" };
static const int F1_FONTES_PCT[] = { 85, 100, 115, 130 };
static const char* const F1_TAMANHOS[] = { "70%", "80%", "90%", "100%", "110%", "120%", "130%" };
static const char* const F1_ESCALAS[] = { "Auto", "100%", "115%", "130%", "150%", "175%", "200%" };
static const float F1_ESCALA_FATOR[] = { 1.0f, 1.0f, 1.15f, 1.30f, 1.50f, 1.75f, 2.00f };
static const char* const F1_ATALHOS[] = {
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
};

struct F1Layout
{
    int fonte = 1;
    int largura = 3;
    int altura = 3;
    int escala = 0;
    int atalho = -1;  // Use the launcher's shortcut until the player selects an override.
    int x = 500, y = 500;   // Position in thousandths of the available travel.
};
static F1Layout g_f1;
static int costume_bruce, costume_fongling;
#ifndef MENU_TESTE
extern "C" unsigned rda_costumes;
#endif

// Add progression checks here when the unlock conditions are defined.
static bool costume_unlocked(int character) { (void)character; return true; }
static void apply_costumes()
{
#ifndef MENU_TESTE
    unsigned mask = (costume_unlocked(0) && costume_bruce ? 1u : 0u)
                  | (costume_unlocked(1) && costume_fongling ? 2u : 0u);
    __atomic_store_n(&rda_costumes, mask, __ATOMIC_RELAXED);
#endif
}
static bool g_f1_pendente;
static unsigned g_f1_tecla_launcher = 0x70;
static char g_f1_nome_launcher[64] = "F1";
static struct {
    ImVec2 min, max, origem, curso, pega;
    float borda;
    bool habilitado, movendo;
} g_f1_puxador;

static const char* f1_nome_tecla()
{
    return g_f1.atalho < 0 ? g_f1_nome_launcher : F1_ATALHOS[g_f1.atalho];
}

extern "C" int imgui_f1_usa_tecla(unsigned tecla, int menu_aberto)
{
    if (menu_aberto && tecla >= 'A' && tecla <= 'Z' && ImGui::GetIO().WantTextInput) return 0;
    if (g_f1.atalho < 0) return tecla == g_f1_tecla_launcher || tecla == 0x70;
    const unsigned atalho = g_f1.atalho < 12 ? 0x70 + g_f1.atalho : f1_nome_tecla()[0];
    return tecla == atalho;
}

#ifndef MENU_TESTE
static char g_f1_arquivo[MAX_PATH * 2];

static int f1_le(const char* chave, int padrao, int maximo)
{
    const unsigned v = GetPrivateProfileIntA("F1", chave, padrao, g_f1_arquivo);
    return v <= (unsigned)maximo ? (int)v : padrao;
}

extern "C" void imgui_f1_inicia_prefs(const char* raiz, int tecla_launcher, const char* nome_launcher)
{
    g_f1_tecla_launcher = (unsigned)tecla_launcher;
    snprintf(g_f1_nome_launcher, sizeof g_f1_nome_launcher, "%s", tecla_launcher == VK_F1 ? "F1" : nome_launcher);
    snprintf(g_f1_arquivo, sizeof g_f1_arquivo, "%s\\config", raiz);
    CreateDirectoryA(g_f1_arquivo, NULL);
    strcat(g_f1_arquivo, "\\f1.ini");
    hud_size=f1_le("hud_size",100,140); if(hud_size<60) hud_size=100;
    hud_alpha=f1_le("hud_alpha",100,100); if(hud_alpha<0) hud_alpha=100;
    mute_background=f1_le("mute_background",0,1); if(mute_background<0) mute_background=0;
    stick_zone=f1_le("stick_zone",0,50); if(stick_zone<0) stick_zone=0;
    mouse_x_pct=f1_le("mouse_x_pct",100,250); if(mouse_x_pct<10) mouse_x_pct=100;
    mouse_y_pct=f1_le("mouse_y_pct",100,250); if(mouse_y_pct<10) mouse_y_pct=100;
    invert_mouse_x=f1_le("invert_mouse_x",0,1); if(invert_mouse_x<0) invert_mouse_x=0;
    costume_bruce = f1_le("costume_bruce", 0, 1);
    costume_fongling = f1_le("costume_fongling", 0, 1);
    apply_costumes();
    g_f1.fonte = f1_le("font", g_f1.fonte, IM_ARRAYSIZE(F1_FONTES) - 1);
    g_f1.largura = f1_le("width", g_f1.largura, IM_ARRAYSIZE(F1_TAMANHOS) - 1);
    g_f1.altura = f1_le("height", g_f1.altura, IM_ARRAYSIZE(F1_TAMANHOS) - 1);
    g_f1.escala = f1_le("scale", g_f1.escala, IM_ARRAYSIZE(F1_ESCALAS) - 1);
    g_f1.atalho = f1_le("shortcut", g_f1.atalho, IM_ARRAYSIZE(F1_ATALHOS) - 1);
    g_f1.x = f1_le("x", g_f1.x, 1000);
    g_f1.y = f1_le("y", g_f1.y, 1000);
}
#endif

static void f1_salva_layout()
{
    if (!g_f1_pendente) return;
#ifndef MENU_TESTE
    if (g_f1_arquivo[0])
    {
        char valores[512]{};
        const int n = snprintf(valores, sizeof valores,
                               "font=%d\nwidth=%d\nheight=%d\nscale=%d\nshortcut=%d\nx=%d\ny=%d\ncostume_bruce=%d\ncostume_fongling=%d\nhud_size=%d\nhud_alpha=%d\nmute_background=%d\nstick_zone=%d\nmouse_x_pct=%d\nmouse_y_pct=%d\ninvert_mouse_x=%d\n",
                               g_f1.fonte, g_f1.largura, g_f1.altura, g_f1.escala, g_f1.atalho, g_f1.x, g_f1.y, costume_bruce, costume_fongling,hud_size,hud_alpha,mute_background,stick_zone,mouse_x_pct,mouse_y_pct,invert_mouse_x);
        for (int i = 0; i < n; ++i)
            if (valores[i] == '\n') valores[i] = '\0';
        if (!WritePrivateProfileSectionA("F1", valores, g_f1_arquivo))
            fprintf(stderr, "[menu] Could not save F1 preferences (Windows error %lu)\n", GetLastError());
    }
#endif
    g_f1_pendente = false;
}

// ---- interface sounds: two short synthesized clicks, played from memory (no files, no game audio channel) ----
static int* g_som_on;              // config ui_sons
static int* g_som_vol;             // master volume 0..100
#ifndef MENU_TESTE
static unsigned char g_wav[3][44 + 2 * 2400];
static void wav_monta(unsigned char* w, int amostras, float f0, float f1, float dur, float amp)
{
    const int sr = 48000, bytes = amostras * 2;
    memcpy(w, "RIFF", 4); *(unsigned*)(w + 4) = 36 + bytes; memcpy(w + 8, "WAVEfmt ", 8);
    *(unsigned*)(w + 16) = 16; *(unsigned short*)(w + 20) = 1; *(unsigned short*)(w + 22) = 1;
    *(unsigned*)(w + 24) = sr; *(unsigned*)(w + 28) = sr * 2; *(unsigned short*)(w + 32) = 2; *(unsigned short*)(w + 34) = 16;
    memcpy(w + 36, "data", 4); *(unsigned*)(w + 40) = bytes;
    short* s = (short*)(w + 44); float fase = 0;
    for (int i = 0; i < amostras; i++)
    {
        const float t = (float)i / sr, k = t / dur;
        const float f = f0 + (f1 - f0) * fminf(1, k);
        fase += 6.2831853f * f / sr;
        const float env = k >= 1 ? 0 : (1 - k) * (1 - k) * fminf(1, t * 2000);   // fast attack, quadratic decay
        s[i] = (short)(sinf(fase) * env * amp * 32767);
    }
}
#endif
extern "C" void ui_som(int tipo)   // 0 = move / hover, 1 = change / confirm, 2 = back
{
#ifndef MENU_TESTE
    static int pronto;
    if (!pronto)
    {
        pronto = 1;
        wav_monta(g_wav[0], 2400, 2300, 1900, 0.018f, 0.22f);
        wav_monta(g_wav[1], 2400, 1250, 1600, 0.040f, 0.30f);
        wav_monta(g_wav[2], 2400, 900, 640, 0.045f, 0.28f);
    }
    if ((g_som_on && !*g_som_on) || tipo < 0 || tipo > 2) return;
    // master volume: scale a copy (PlaySound plays the buffer as is)
    static unsigned char tocando[44 + 2 * 2400];
    const float v = g_som_vol ? fminf(1, fmaxf(0, *g_som_vol / 100.0f)) : 1.0f;
    if (v <= 0.001f) return;
    memcpy(tocando, g_wav[tipo], 44);
    const short* a = (const short*)(g_wav[tipo] + 44); short* b = (short*)(tocando + 44);
    for (int i = 0; i < 2400; i++) b[i] = (short)(a[i] * v);
    PlaySoundA((const char*)tocando, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#else
    (void)tipo;
#endif
}

static void tema(void)
{
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0; s.ChildRounding = 0; s.FrameRounding = 1; s.PopupRounding = 0; s.GrabRounding = 0;
    s.ScrollbarRounding = 0; s.TabRounding = 0;
    s.WindowBorderSize = 1; s.ChildBorderSize = 0; s.FrameBorderSize = 0; s.PopupBorderSize = 1;
    s.WindowPadding = ImVec2(8, 8); s.FramePadding = ImVec2(12, 7); s.ItemSpacing = ImVec2(10, 6); s.ItemInnerSpacing = ImVec2(8, 6);
    s.CellPadding = ImVec2(10, 0); s.ScrollbarSize = 6; s.GrabMinSize = 14; s.SelectableTextAlign = ImVec2(0, 0.5f);
    s.DisabledAlpha = 0.34f;
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = TEXTO;
    c[ImGuiCol_TextDisabled] = APAGADO;
    c[ImGuiCol_WindowBg] = PAINEL;
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.05f, 0.055f, 0.06f, 0.99f);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_FrameBg] = ImVec4(1, 1, 1, 0.045f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_FrameBgActive] = ImVec4(1, 1, 1, 0.11f);
    c[ImGuiCol_Button] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_ButtonHovered] = ImVec4(ACENTO.x, ACENTO.y, ACENTO.z, 0.55f);
    c[ImGuiCol_ButtonActive] = ACENTO;
    c[ImGuiCol_Header] = ImVec4(1, 1, 1, 0.07f);
    c[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.10f);
    c[ImGuiCol_SliderGrab] = TEXTO;
    c[ImGuiCol_SliderGrabActive] = ImVec4(1, 1, 1, 1);
    c[ImGuiCol_CheckMark] = TEXTO;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.22f);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.30f);
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_TableRowBg] = c[ImGuiCol_TableRowBgAlt] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_NavCursor] = ImVec4(TEXTO.x, TEXTO.y, TEXTO.z, 0.55f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(ACENTO.x, ACENTO.y, ACENTO.z, 0.6f);
}

extern "C" int imgui_inicia(void* hwnd)
{
    IMGUI_CHECKVERSION();
    if (!ImGui::CreateContext()) return 0;
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = NULL;   // posição do painel não é gravada (as configurações vão para o rda.ini)
    io.LogFilename = NULL;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // fonte do Windows com acentos (Latin-1); sem ela usa a fonte embutida
#ifndef MENU_TESTE
    g_janela = hwnd;
    g_menu_scale = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    if (g_menu_scale < 1.0f) g_menu_scale = 1.0f;
    if (g_menu_scale > 2.0f) g_menu_scale = 2.0f;
    char fonte[MAX_PATH]; UINT n = GetWindowsDirectoryA(fonte, MAX_PATH);
    if (n && n < MAX_PATH - 32)
    {
        strcat(fonte, "\\Fonts\\segoeui.ttf");
        if (GetFileAttributesA(fonte) != INVALID_FILE_ATTRIBUTES && io.Fonts->AddFontFromFileTTF(fonte, 18.0f, NULL, io.Fonts->GetGlyphRangesDefault())) {}
        else io.Fonts->AddFontDefault();
        // HUD fonts. ImGui rasterizes them at the size they are drawn, so they stay sharp at any resolution.
        char dir[MAX_PATH]; memcpy(dir, fonte, sizeof dir); char* barra = strrchr(dir, '\\'); if (barra) barra[1] = 0;
        char f2[MAX_PATH + 32];
        snprintf(f2, sizeof f2, "%sbahnschrift.ttf", dir);
        if (GetFileAttributesA(f2) != INVALID_FILE_ATTRIBUTES) g_hud_font = io.Fonts->AddFontFromFileTTF(f2, 18.0f);
        snprintf(f2, sizeof f2, "%ssegoeuib.ttf", dir);
        if (GetFileAttributesA(f2) != INVALID_FILE_ATTRIBUTES) g_hud_bold = io.Fonts->AddFontFromFileTTF(f2, 18.0f);
        snprintf(f2, sizeof f2, "%sseguisb.ttf", dir);
        if (GetFileAttributesA(f2) != INVALID_FILE_ATTRIBUTES) g_ui_semi = io.Fonts->AddFontFromFileTTF(f2, 18.0f);
    }
    else io.Fonts->AddFontDefault();
#else
    if (!g_teste_fonte || !io.Fonts->AddFontFromFileTTF(g_teste_fonte, 18.0f, NULL, io.Fonts->GetGlyphRangesDefault())) io.Fonts->AddFontDefault();
#endif
    tema();
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(g_menu_scale);
    style.FontSizeBase = 18.0f;
    style.FontScaleDpi = g_menu_scale;
#ifndef MENU_TESTE
    if (!ImGui_ImplWin32_InitForOpenGL(hwnd)) { ImGui::DestroyContext(); return 0; }
#else
    (void)hwnd;
#endif
#ifndef MENU_TESTE
    if (!ImGui_ImplOpenGL2_Init()) { ImGui_ImplWin32_Shutdown(); ImGui::DestroyContext(); return 0; }
#else
    if (!ImGui_ImplOpenGL2_Init()) { ImGui::DestroyContext(); return 0; }
#endif
    g_ok = 1;
    fprintf(stderr, "[menu] menu F1 (Dear ImGui %s) pronto\n", IMGUI_VERSION);
    return 1;
}

extern "C" int imgui_wndproc(void* hwnd, unsigned msg, unsigned long long wp, long long lp)
{
    if (!g_ok) return 0;
#ifndef MENU_TESTE
    auto& p = g_f1_puxador;
    const float x = (short)LOWORD(lp), y = (short)HIWORD(lp);
    if (msg == WM_LBUTTONDOWN && p.habilitado &&
        x >= p.min.x && x < p.max.x && y >= p.min.y && y < p.max.y)
    {
        p.pega = ImVec2(x - p.origem.x, y - p.origem.y);
        p.movendo = true;
    }
    if (p.movendo && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP))
    {
        auto pos_mil = [&](float mouse, float ajuste, float viagem) {
            return (int)lroundf(fminf(1000, fmaxf(0, (mouse - ajuste - p.borda) * 1000 / viagem)));
        };
        const int nx = pos_mil(x, p.pega.x, p.curso.x), ny = pos_mil(y, p.pega.y, p.curso.y);
        if (nx != g_f1.x || ny != g_f1.y)
        {
            g_f1.x = nx;
            g_f1.y = ny;
            g_f1_pendente = true;
        }
    }
    if (msg == WM_LBUTTONUP || msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED || msg == WM_KILLFOCUS)
    {
        if (p.movendo) f1_salva_layout();
        p.movendo = false;
    }
    return ImGui_ImplWin32_WndProcHandler((HWND)hwnd, msg, (WPARAM)wp, (LPARAM)lp) ? 1 : 0;
#else
    (void)hwnd; (void)msg; (void)wp; (void)lp; return 0;
#endif
}

static ImU32 cor(const ImVec4& v, float a = 1.0f) { return ImGui::GetColorU32(ImVec4(v.x, v.y, v.z, v.w * a)); }   // follows style alpha (disabled)
static ImVec4 mistura(const ImVec4& a, const ImVec4& b, float t) { return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t); }
static float anima(ImGuiID id, float alvo, float vel = 14.0f)
{   // smooth 0..1 transition kept per widget
    ImGuiStorage* st = ImGui::GetStateStorage();
    float v = st->GetFloat(id, alvo);
    v += (alvo - v) * fminf(1.0f, ImGui::GetIO().DeltaTime * vel);
    if (fabsf(v - alvo) < 0.002f) v = alvo;
    st->SetFloat(id, v);
    return v;
}
// small caps with letter spacing (headings, labels): returns the width
static float espacado(ImDrawList* d, ImFont* f, float fs, ImVec2 p, ImU32 c, const char* t, float esp)
{
    float x = p.x; char ch[2] = { 0, 0 };
    for (const char* q = t; *q; q++)
    {
        if ((unsigned char)*q >= 0x80) { d->AddText(f, fs, ImVec2(x, p.y), c, q, q + 1); x += f->CalcTextSizeA(fs, FLT_MAX, 0, q, q + 1).x; continue; }
        ch[0] = *q;
        if (d) d->AddText(f, fs, ImVec2(x, p.y), c, ch);
        x += f->CalcTextSizeA(fs, FLT_MAX, 0, ch).x + esp;
    }
    return x - p.x - esp;
}
static float largura_espacado(ImFont* f, float fs, const char* t, float esp)
{
    float x = 0; char ch[2] = { 0, 0 };
    for (const char* q = t; *q; q++) { ch[0] = *q; x += f->CalcTextSizeA(fs, FLT_MAX, 0, ch).x + esp; }
    return x - esp;
}
// four short corner brackets around a rectangle (the selection mark used by every screen of the port)
static void cantos(ImDrawList* d, ImVec2 a, ImVec2 b, float L, ImU32 c, float t)
{
    d->AddLine(a, ImVec2(a.x + L, a.y), c, t); d->AddLine(a, ImVec2(a.x, a.y + L), c, t);
    d->AddLine(ImVec2(b.x, a.y), ImVec2(b.x - L, a.y), c, t); d->AddLine(ImVec2(b.x, a.y), ImVec2(b.x, a.y + L), c, t);
    d->AddLine(ImVec2(a.x, b.y), ImVec2(a.x + L, b.y), c, t); d->AddLine(ImVec2(a.x, b.y), ImVec2(a.x, b.y - L), c, t);
    d->AddLine(b, ImVec2(b.x - L, b.y), c, t); d->AddLine(b, ImVec2(b.x, b.y - L), c, t);
}

// ---- search: typing in the box shows the matching options of every category ----
static char g_busca[64];
static bool g_buscando;          // the box has text: the content lists matches from all categories
static const char* g_busca_cat_nome;   // category being drawn while searching (its name tags each match)
static int g_busca_hits;
static bool contem(const char* texto, const char* parte)
{   // case-insensitive (ASCII)
    if (!texto) return false;
    for (const char* t = texto; *t; t++)
    {
        const char *a = t, *b = parte;
        while (*a && *b && (*a | 32) == (*b | 32)) { a++; b++; }
        if (!*b) return true;
    }
    return false;
}

// segmented control: every value side by side in one flat strip; the chosen cell is lit and underlined in red.
// Click a value, or use the arrow keys / d-pad with the row focused.
// Square status light with the same on/off behavior and keyboard shortcuts.
static bool chave(const char* id, int* v)
{
    bool enabled = *v != 0;
    if (g_simples)
    {
        if (!ImGui::Checkbox(id, &enabled)) return false;
        *v = enabled;
        return true;
    }
    const float fh = ImGui::GetFrameHeight(), w = ImGui::CalcItemWidth();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    bool mudou = ImGui::InvisibleButton(id, ImVec2(fminf(w, 100 * g_s), fh),
                                        ImGuiButtonFlags_EnableNav);
    const bool hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused();
    mudou |= foc && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow) ||
                     ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight));
    if (mudou) { *v = !*v; ui_som(1); }

    ImDrawList* d = ImGui::GetWindowDrawList();
    const float size = 9 * g_s;
    const ImVec2 a(p.x + 3 * g_s, p.y + (fh - size) * 0.5f), b(a.x + size, a.y + size);
    d->AddRectFilled(a, b, cor(*v ? F1_AZUL : F1_BORDA));
    d->AddRect(a, b, cor(hov || foc ? TEXTO : F1_BORDA));
    d->AddText(ImVec2(b.x + 9 * g_s, p.y + (fh - ImGui::GetFontSize()) * 0.5f),
               cor(*v ? TEXTO : F1_SECUNDARIO), *v ? "On" : "Off");
    return mudou;
}

// Open the list to choose a value, or use arrows/Shift-wheel to step through it.
static bool escolha(const char* id, int* v, const char* const* itens, int n)
{
    int x = *v < 0 || *v >= n ? 0 : *v;
    if (g_simples)
    {
        if (!ImGui::Combo(id, &x, itens, n)) return false;
        *v = x;
        return true;
    }

    const bool open = ImGui::BeginCombo(id, itens[x], ImGuiComboFlags_HeightLarge);
    const bool hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused();
    int next = x;
    if (open)
    {
        for (int i = 0; i < n; i++)
        {
            if (ImGui::Selectable(itens[i], i == x)) next = i;
            if (i == x) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    else
    {
        if (foc && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft))) next--;
        if (foc && (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight))) next++;
        const float wheel = ImGui::GetIO().MouseWheel;
        if (hov && wheel != 0 && ImGui::IsKeyDown(ImGuiMod_Shift)) next += wheel > 0 ? -1 : 1;
    }
    if (next < 0 || next >= n || next == x) return false;
    *v = next;
    ui_som(1);
    return true;
}

// Heading of a group of options, hidden while searching.
static void grupo(const char* titulo)
{
    if (g_buscando) return;
    if (g_simples) { ImGui::SeparatorText(titulo); return; }
    ImGui::PushStyleVar(ImGuiStyleVar_SeparatorTextBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Separator, F1_BORDA);
    ImGui::SeparatorText(titulo);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// rows: label on the left, control on the right; the hovered (or focused) row lights up and shows its help
static bool tabela(const char* id)
{
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp)) return false;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, g_simples ? 0.48f : 0.46f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, g_simples ? 0.52f : 0.54f);
    return true;
}
static bool linha(const char* rotulo, const char* ajuda)
{
    if (g_buscando && !contem(rotulo, g_busca) && !contem(ajuda, g_busca)) return false;
    if (g_simples)
    {   // label | control, the help as a tooltip
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(rotulo);
        if (ajuda && ImGui::IsItemHovered()) { ImGui::BeginTooltip(); ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28); ImGui::TextUnformatted(ajuda); ImGui::PopTextWrapPos(); ImGui::EndTooltip(); }
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::PushID(rotulo);
        g_row_help = ajuda; g_row_label = rotulo;
        return true;
    }
    if (g_buscando) g_busca_hits++;
    const float pad = 2.5f * g_s;
    ImGui::TableNextRow(0, ImGui::GetFrameHeight() + 2 * pad);
    ImGui::TableSetColumnIndex(0);
    g_row_y0 = ImGui::GetCursorScreenPos().y;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + pad);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6 * g_s);
    ImGui::AlignTextToFramePadding();
    if (g_buscando && g_busca_cat_nome)
    {   // which category the match lives in
        ImGui::PushStyleColor(ImGuiCol_Text, F1_AZUL);
        ImGui::TextUnformatted(g_busca_cat_nome);
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 8 * g_s);
        ImGui::TextDisabled("\xE2\x80\xBA");
        ImGui::SameLine(0, 8 * g_s);
    }
    ImGui::TextUnformatted(rotulo);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + pad);
    ImGui::SetNextItemWidth(-12 * g_s);
    ImGui::PushID(rotulo);
    g_row_help = ajuda; g_row_label = rotulo;
    return true;
}
static void fim_linha(void)
{
    if (g_simples)
    {
        const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);
        ImGui::PopID();
        if (hov && g_row_help) { ImGui::BeginTooltip(); ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28); ImGui::TextUnformatted(g_row_help); ImGui::PopTextWrapPos(); ImGui::EndTooltip(); }
        return;
    }
    const bool foc = ImGui::IsItemFocused() || ImGui::IsItemActive();
    ImGui::PopID();
    const float y1 = ImGui::GetItemRectMax().y + 5 * g_s;
    const ImVec2 wp = ImGui::GetWindowPos();
    const float ww = ImGui::GetWindowWidth();
    const bool hov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                     ImGui::IsMouseHoveringRect(ImVec2(wp.x, g_row_y0), ImVec2(wp.x + ww, y1), false);
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float t = anima(ImGui::GetID(g_row_label ? g_row_label : "##row"), hov || foc ? 1.0f : 0.0f, 20.0f);
    if (t > 0.01f)
    {   // a flat band behind the row and a red edge at its left
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImVec4(1, 1, 1, (foc ? 0.055f : 0.040f) * t)));
        d->AddRectFilled(ImVec2(wp.x + 2 * g_s, g_row_y0 + 4 * g_s), ImVec2(wp.x + 4.5f * g_s, y1 - 4 * g_s), cor(F1_AZUL, t));
    }
    if (hov || foc) { if (g_row_help && (hov || !g_ajuda)) { g_ajuda = g_row_help; g_ajuda_titulo = g_row_label; } }
}

// Slider with a blue track, square thumb and value box.
// Drag or click anywhere on the track; the mouse wheel and, with the row focused, the arrow keys step it.
static bool deslizante(const char* id, float* v, float a, float b, bool inteiro, const char* fmt)
{
    if (g_simples)
    {
        if (!inteiro) return ImGui::SliderFloat(id, v, a, b, fmt, ImGuiSliderFlags_AlwaysClamp);
        int i = (int)lroundf(*v);
        if (!ImGui::SliderInt(id, &i, (int)a, (int)b, fmt, ImGuiSliderFlags_AlwaysClamp)) return false;
        *v = (float)i; return true;
    }
    const float fh = ImGui::GetFrameHeight(), w = ImGui::CalcItemWidth();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(w, fh), ImGuiButtonFlags_EnableNav);
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive(), foc = ImGui::IsItemFocused();
    char txt[48];
    if (inteiro) snprintf(txt, sizeof txt, fmt, (int)lroundf(*v)); else snprintf(txt, sizeof txt, fmt, *v);
    const float vw = 70 * g_s, tx0 = p.x + 8 * g_s, tx1 = p.x + w - vw - 16 * g_s, my = p.y + fh * 0.5f;
    float nv = *v;
    if (act && tx1 > tx0) nv = a + (b - a) * fminf(1, fmaxf(0, (ImGui::GetIO().MousePos.x - tx0) / (tx1 - tx0)));
    const float passo = inteiro ? fmaxf(1.0f, roundf((b - a) / 100.0f)) : (b - a) / 100.0f;
    if (foc && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft))) nv -= passo;
    if (foc && (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight))) nv += passo;
    if (hov && !act && ImGui::GetIO().MouseWheel != 0 && ImGui::IsKeyDown(ImGuiMod_Shift)) nv += ImGui::GetIO().MouseWheel > 0 ? passo : -passo;
    nv = fminf(b, fmaxf(a, nv));
    if (inteiro) nv = roundf(nv);
    const bool mudou = nv != *v;
    if (mudou)
    {   // a tick while dragging, at most every 60 ms
        *v = nv;
        static double ult; const double ag = ImGui::GetTime();
        if (ag - ult > 0.06) { ui_som(0); ult = ag; }
    }
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float f = b > a ? (*v - a) / (b - a) : 0, kx = tx0 + (tx1 - tx0) * f;
    const float t = anima(ImGui::GetItemID(), act ? 1.0f : hov || foc ? 0.6f : 0.0f, 18.0f);
    const float th = 4 * g_s;
    d->AddRectFilled(ImVec2(tx0, my - th * 0.5f), ImVec2(tx1, my + th * 0.5f), cor(ImVec4(1, 1, 1, 0.13f)));
    d->AddRectFilled(ImVec2(tx0, my - th * 0.5f), ImVec2(kx, my + th * 0.5f), cor(mistura(F1_AZUL, TEXTO, t * 0.22f)));
    for (int i = 0; i <= 4; i++)
    {   // quarter marks
        const float x = tx0 + (tx1 - tx0) * i / 4.0f;
        d->AddRectFilled(ImVec2(x, my + 5 * g_s), ImVec2(x + 1, my + 8 * g_s), cor(ImVec4(1, 1, 1, 0.12f)));
    }
    const float kw = (3.0f + 1.0f * t) * g_s, kh = (8.0f + 2.0f * t) * g_s;
    d->AddRectFilled(ImVec2(kx - kw, my - kh), ImVec2(kx + kw, my + kh), cor(TEXTO));
    const ImVec2 ts = ImGui::CalcTextSize(txt);
    d->AddRectFilled(ImVec2(p.x + w - vw, p.y + 3 * g_s), ImVec2(p.x + w, p.y + fh - 3 * g_s), cor(ImVec4(1, 1, 1, 0.045f)));
    d->AddRect(ImVec2(p.x + w - vw, p.y + 3 * g_s), ImVec2(p.x + w, p.y + fh - 3 * g_s), cor(ImVec4(1, 1, 1, act ? 0.25f : 0.08f)));
    d->AddText(ImVec2(p.x + w - vw + (vw - ts.x) * 0.5f, p.y + (fh - ts.y) * 0.5f - 1), cor(TEXTO), txt);
    return mudou;
}
// a line of small print under a group (hidden while searching)
static void nota(const char* t)
{
    if (g_buscando) return;
    if (g_simples) { ImGui::PushTextWrapPos(0.0f); ImGui::TextDisabled("%s", t); ImGui::PopTextWrapPos(); return; }
    ImGui::Dummy(ImVec2(0, 4 * g_s));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16 * g_s);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::SetWindowFontScale(0.9f);
    ImGui::TextUnformatted(t);
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}
static bool l_chave(const char* rotulo, const char* ajuda, int* v) { if (!linha(rotulo, ajuda)) return false; bool r = chave("##v", v); fim_linha(); return r; }
static bool l_escolha(const char* rotulo, const char* ajuda, int* v, const char* const* itens, int n) { if (!linha(rotulo, ajuda)) return false; bool r = escolha("##v", v, itens, n); fim_linha(); return r; }
static bool l_int(const char* rotulo, const char* ajuda, int* v, int a, int b, const char* fmt = "%d") { if (!linha(rotulo, ajuda)) return false; float f = (float)*v; bool r = deslizante("##v", &f, (float)a, (float)b, true, fmt); if (r) *v = (int)lroundf(f); fim_linha(); return r; }
static bool l_float(const char* rotulo, const char* ajuda, float* v, float a, float b, const char* fmt) { if (!linha(rotulo, ajuda)) return false; bool r = deslizante("##v", v, a, b, false, fmt); fim_linha(); return r; }
static void l_info(const char* rotulo, const char* fmt, ...)
{
    if (!linha(rotulo, NULL)) return;
    char buf[256]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", buf);
    fim_linha();
}
static void tecla(const char* k)
{   // key cap: a square outlined key
    if (g_simples) { ImGui::AlignTextToFramePadding(); ImGui::TextDisabled("[%s]", k); return; }
    ImDrawList* d = ImGui::GetWindowDrawList();
    ImFont* f = g_ui_semi ? g_ui_semi : ImGui::GetFont();
    const float fs = 14 * g_s;
    const ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, k), p = ImGui::GetCursorScreenPos();
    const float px = 8 * g_s, h = ImGui::GetFrameHeight() * 0.80f, y = p.y + (ImGui::GetFrameHeight() - h) * 0.5f;
    const float w = fmaxf(ts.x + 2 * px, h);
    d->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + h), cor(ImVec4(1, 1, 1, 0.06f)));
    d->AddRect(ImVec2(p.x, y), ImVec2(p.x + w, y + h), cor(ImVec4(1, 1, 1, 0.22f)));
    d->AddRectFilled(ImVec2(p.x + 1, y + h - 2 * g_s), ImVec2(p.x + w - 1, y + h - 1), cor(ImVec4(1, 1, 1, 0.10f)));
    d->AddText(f, fs, ImVec2(p.x + (w - ts.x) * 0.5f, y + (h - fs) * 0.5f - 1), cor(TEXTO), k);
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight()));
}
static void l_teclas(const char* acao, const char* k1, const char* k2 = NULL, const char* k3 = NULL, const char* k4 = NULL)
{
    if (!linha(acao, "Key bindings can be changed in the launcher, under Controls.")) return;
    tecla(k1);
    if (k2) { ImGui::SameLine(0, 6 * g_s); tecla(k2); }
    if (k3) { ImGui::SameLine(0, 6 * g_s); tecla(k3); }
    if (k4) { ImGui::SameLine(0, 6 * g_s); tecla(k4); }
    fim_linha();
}

// ---- categories ----
static const char* const g_autor_port = "haaisexyz";
enum { CAT_GAMEPLAY, CAT_INTERFACE, CAT_GRAPHICS, CAT_DISPLAY, CAT_AUDIO, CAT_CONTROLS, CAT_COSTUMES, CAT_CREDITS, CAT_JOURNAL, CAT_DEV, CAT_N };
static const char* const g_cat_nome[CAT_N] = { "Gameplay", "Interface", "Graphics", "Display", "Audio", "Controls", "Costumes", "Credits", "Achievements", "Dev" };
// Dev appears only with dev_cheats=1 in rda.ini.
static int cat_n(void) { return dev_ativo() ? CAT_N : CAT_N - 1; }
static const char* const g_cat_desc[CAT_N] = {
    "Camera, aiming, crosshair and optional assists.",
    "Change the F1 font or window size. Drag the header to move the window.",
    "Rendering resolution, anti-aliasing, image scaling, color and performance.",
    "Window mode, aspect ratio, frame pacing and system information.",
    "Sound levels and interface sounds.",
    "Mouse and keyboard. Key bindings are changed in the launcher.",
    "Choose a costume for each playable character.",
    "Credits for the native PC port and the original game.",
    "Offline achievements and lifetime statistics.",
    "Developer tools: weapons, items, player, rooms, story flags and debug views. Only with dev_cheats=1.",
};

#include "menu_dev.inc"
#ifndef MENU_TESTE
#include "journal_ui.inc"
extern "C" void journal_open(void){g_secao=CAT_JOURNAL;g_busca[0]=0;}
#endif
static void categoria(MenuCfg* c, int cat)
{
    char buf[96];
    switch (cat)
    {
    case CAT_INTERFACE:
        grupo("COMBAT HUD");
        if(tabela("##hud120")){
            if(l_int("HUD size","Modern HUD scale.",&hud_size,60,140,"%d%%")) g_f1_pendente=true;
            if(l_int("HUD opacity","Modern HUD opacity.",&hud_alpha,0,100,"%d%%")) g_f1_pendente=true;
            ImGui::EndTable();
        }
        if(!g_buscando && ImGui::Button("Reset HUD size and opacity")){
            hud_size=hud_alpha=100;g_f1_pendente=true;ui_som(1);
        }
        grupo("SHORTCUT");
        if (tabela("##f1_shortcut"))
        {
            char padrao[96];
            snprintf(padrao, sizeof padrao, "Launcher default (%s)", g_f1_nome_launcher);
            const char* opcoes[IM_ARRAYSIZE(F1_ATALHOS) + 1] = { padrao };
            memcpy(opcoes + 1, F1_ATALHOS, sizeof F1_ATALHOS);
            int escolha_atalho = g_f1.atalho + 1;
            if (l_escolha("Open settings", "Choose the function key or letter that opens and closes advanced settings.",
                          &escolha_atalho, opcoes, IM_ARRAYSIZE(opcoes)))
            {
                g_f1.atalho = escolha_atalho - 1;
                g_f1_pendente = true;
            }
            ImGui::EndTable();
        }
        if (g_simples) break;
        grupo("F1 APPEARANCE");
        if (tabela("##f1_appearance"))
        {
            if (l_escolha("Interface scale", "Auto uses the display DPI and makes the entire F1 interface larger at 1440p and 4K.",
                          &g_f1.escala, F1_ESCALAS, IM_ARRAYSIZE(F1_ESCALAS))) g_f1_pendente = true;
            if (l_escolha("Font size", "Change the size of the text in the F1 window.", &g_f1.fonte,
                          F1_FONTES, IM_ARRAYSIZE(F1_FONTES))) g_f1_pendente = true;
            if (l_escolha("Window width", "Make the F1 window wider or narrower within the game screen.", &g_f1.largura,
                          F1_TAMANHOS, IM_ARRAYSIZE(F1_TAMANHOS))) g_f1_pendente = true;
            if (l_escolha("Window height", "Change how many settings fit before you have to scroll.", &g_f1.altura,
                          F1_TAMANHOS, IM_ARRAYSIZE(F1_TAMANHOS))) g_f1_pendente = true;
            ImGui::EndTable();
        }
        grupo("WINDOW POSITION");
        if (tabela("##f1_position"))
        {
            if (l_botao("Window position", "Drag the header to move the F1 window anywhere on the screen.", "Center window"))
            {
                g_f1.x = g_f1.y = 500;
                g_f1_pendente = true;
            }
            if (l_botao("Interface defaults", "Restore the launcher shortcut, automatic scaling, the default size and the centered position.", "Restore defaults"))
            {
                g_f1 = F1Layout{};
                g_f1_pendente = true;
            }
            ImGui::EndTable();
        }
        nota("Drag the header to move this window.");
        break;
    case CAT_GAMEPLAY:
    {
        grupo("CAMERA");
        if (tabela("##cam"))
        {
            if (c->classico && l_chave("Classic mode", "Everything as on the PS2: the game's own menus, HUD, crosshair and fixed cameras, the original aiming. Your other settings are kept for when you turn it off. Applies after a restart.", c->classico)) c->aplicou(MENU_OMBRO);
            if (c->classico && *c->classico != c->classico_ativo) l_info("Classic mode", "%s after a restart", *c->classico ? "On" : "Off");
            ImGui::BeginDisabled(c->classico_ativo);
            if (c->camera_ombro && l_chave("Shoulder camera", "Over-the-shoulder camera with free aiming. Off: the game's original fixed cameras. Applies after a restart.", c->camera_ombro)) c->aplicou(MENU_OMBRO);
            if (c->camera_ombro) l_info("Camera in use", "%s", c->ombro_ativo ? "Shoulder" : "Original");
            ImGui::EndDisabled();
            if (c->cam_fov)
            {
                const float base = c->cam_fov_base ? c->cam_fov_base() : 0;
                const int padrao = base > 1 ? (int)lroundf(base) : 60;
                static const char* const modos[] = { "Original", "Custom" };
                int modo = *c->cam_fov != 0;
                if (l_escolha("Field of view", "Original: the game's own field of view. Custom: set it with the slider below (shoulder camera only).", &modo, modos, 2))
                { *c->cam_fov = modo ? padrao : 0; c->aplicou(MENU_CAMERA); }
                ImGui::BeginDisabled(!*c->cam_fov);
                int v = *c->cam_fov ? *c->cam_fov : padrao;
                if (l_int("Field of view angle", "Vertical field of view of the shoulder camera, in degrees. Larger shows more around Bruce.", &v, 40, 110, "%d°") && *c->cam_fov)
                { *c->cam_fov = v; c->aplicou(MENU_CAMERA); }
                ImGui::EndDisabled();
            }
            if (c->cam_moveis && l_chave("Pull in for furniture", "Off: the camera stays put and only walls behind Bruce bring it closer. On: tables and counters behind him also pull it in.", c->cam_moveis)) c->aplicou(MENU_CAMERA);
            ImGui::EndTable();
        }
        grupo("AIMING");
        ImGui::BeginDisabled(!*c->mouse_on);
        if (tabela("##aim"))
        {
            if (l_chave("Separate aim and fire", "Hold the right button to aim and use the left button to fire. Off: one button raises and fires, like R1.", c->mouse_separado)) c->aplicou(MENU_MIRA);
            ImGui::BeginDisabled(!*c->mouse_separado);
            if (l_chave("Modern aiming", "W and S walk without lowering the weapon while you hold aim.", c->mira_moderna)) c->aplicou(MENU_MIRA);
            if (l_float("Aim sensitivity", "How fast the sight moves while aiming.", c->mira_sens, 0.1f, 5.0f, "%.2f")) c->aplicou(MENU_MIRA);
            ImGui::EndDisabled();
            ImGui::EndTable();
        }
        ImGui::EndDisabled();
        if (tabela("##laser"))
        {
            if (l_chave("Laser sight", "Draws a red laser from the weapon to the point of aim.", c->aim_laser)) c->aplicou(MENU_MIRA);
            ImGui::EndTable();
        }
        if (c->gun_style)
        {
            grupo("LIGHT GUN");
            if (tabela("##lightgun"))
            {
                static const char* const options[] = {"Green", "Original", "Off"};
                l_escolha("Crosshair", "Green overlay, game sight or no sight.", c->gun_style, options, 3);
                if (l_botao("Aim adjustment", "Shoot both targets to correct position and scale.", "Calibrate")) c->gun_action = 1;
                if (l_botao("Calibration", "Remove the pointer correction.", "Reset")) c->gun_action = 2;
                ImGui::EndTable();
            }
        }
        else {
            grupo("CROSSHAIR");
            if (tabela("##cross"))
            {
                static const char* const styles[] = { "Dynamic", "Cross", "Dot", "Original", "Off" };
                static const char* const colors[] = { "Green", "White", "Red", "Cyan", "Yellow", "Pink" };
                static_assert(IM_ARRAYSIZE(styles) == CROSSHAIR_STYLES && IM_ARRAYSIZE(colors) == CROSSHAIR_COLORS, "crosshair lists");
                l_escolha("Style", "Dynamic opens while moving and closes when you hold still. Original uses the game's own sight.", c->crosshair_style, styles, CROSSHAIR_STYLES);
                ImGui::BeginDisabled(*c->crosshair_style >= CROSSHAIR_ORIGINAL);
                if (l_escolha("Color", "Crosshair color.", c->crosshair_color, colors, CROSSHAIR_COLORS)) c->aplicou(MENU_MIRA);
                if (l_int("Size", "Crosshair size.", c->crosshair_size, 50, 200, "%d%%")) c->aplicou(MENU_MIRA);
                ImGui::EndDisabled();
                ImGui::EndTable();
            }
        }
        grupo("ASSISTS");
        const unsigned flags = c->cheats();
        int health = (flags & CHEAT_HEALTH) != 0, ammo = (flags & CHEAT_AMMO) != 0;
        if (tabela("##cheat"))
        {
            const bool m1 = l_chave("Infinite health", "Bruce takes no damage.", &health);
            const bool m2 = l_chave("Infinite ammo", "Magazines refill. Reload an empty weapon once after turning this on.", &ammo);
            if (m1 || m2) c->set_cheats((health ? CHEAT_HEALTH : 0u) | (ammo ? CHEAT_AMMO : 0u));
            int speed = (c->move_speed() - 100) / 25;
            static const char* const speeds[] = { "Normal", "125%", "150%", "175%" };
            if (speed > 3) l_info("Movement speed", "%d%% (Dev tab)", c->move_speed());
            else if (l_escolha("Movement speed", "Walking and running speed. Above Normal the feet slide: the animations were made for the original speed.", &speed, speeds, 4)) c->set_move_speed(100 + 25 * speed);
            ImGui::EndTable();
        }
        nota("Assists are not saved and reset when you close the game.");
        break;
    }
    case CAT_GRAPHICS:
        grupo("RENDERING");
        ImGui::BeginDisabled(!c->gl_ok);
        if (ImGui::Button("Apply performance preset")) {
            *c->res_int = 2;
            *c->vsync = 1;
            if (c->res_dinamica) *c->res_dinamica = 1;
            *c->aa_r = *c->dith = *c->aa = *c->escala = 0;
            *c->modern_look = *c->dx_sharpen = *c->texturas_hd = 0;
            c->aplicou(MENU_RENDER);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Standard VSync, dynamic 1x-2x, bilinear scaling. Disables AA, dithering, Modern look,\nsharpening and HD textures. Restart to unload HD textures.");
        if (tabela("##ren"))
        {
            static const char* const r[] = { "Automatic", "1x  480p", "2x  960p", "3x  1440p", "4x  1920p" };
            if (l_escolha("Internal resolution", "Renders the 3D scene at a multiple of the original resolution. Automatic follows the window size.", c->res_int, r, 5)) c->aplicou(MENU_RENDER);
            static const char* const dr[] = { "Off", "On" };
            if (c->res_dinamica && l_escolha("Dynamic resolution", "When the graphics card cannot keep up, renders one step lower until it can, instead of slowing the game down. The resolution above is the maximum.", c->res_dinamica, dr, 2)) c->aplicou(MENU_RENDER);
            static const char* const a[] = { "Off", "FXAA", "SMAA" };
            if (l_escolha("Anti-aliasing", "Smooths jagged edges in the 3D scene. SMAA keeps more detail than FXAA.", c->aa_r, a, 3)) c->aplicou(MENU_RENDER);
            static const char* const d[] = { "Off", "Original", "Deband" };
            if (l_escolha("Dithering", "The original game dithered colors to hide banding. Deband smooths gradients without the pattern.", c->dith, d, 3)) c->aplicou(MENU_RENDER);
            ImGui::EndTable();
        }
        ImGui::EndDisabled();
        if (!c->gl_ok) nota("GPU renderer disabled (RDA_DESENHO).");
        else { snprintf(buf, sizeof buf, "Rendering at %dx now.", c->escala_atual); nota(buf); }
        grupo("SCALING");
        if (tabela("##img"))
        {
            static const char* const e[] = { "Bilinear", "Sharp pixels", "Lanczos", "Lanczos + sharpen", "NVIDIA NIS", "AMD FSR 1.0" };
            if (l_escolha("Upscaling", "Preferred filter. The active filter depends on the graphics driver and image size.", c->escala, e, 6)) c->aplicou(MENU_FILTRO);
            if (c->scaling_active) l_info("Active filter", "%s", c->scaling_active);
            ImGui::BeginDisabled(*c->escala < 3);
            if (l_int("Sharpness", "Sharpening strength for Lanczos + sharpen, NIS and FSR.", c->nitidez, 0, 100, "%d%%")) c->aplicou(MENU_NITIDEZ);
            ImGui::EndDisabled();
            if (l_chave("Output anti-aliasing", *c->aa && !c->aa_ok ? "Not available on this graphics card." : "Smooths the game image after scaling. The port draws its menus, HUD and cursor separately at display resolution.", c->aa)) c->aplicou(MENU_AA);
            ImGui::EndTable();
        }
        grupo("IMAGE");
        if (tabela("##cor"))
        {
            ImGui::BeginDisabled(!c->gl_ok);
            if (l_int("Brightness", "Raises or lowers the overall brightness. 0 is the original level.", c->brilho, -50, 50)) c->aplicou(MENU_RENDER);
            if (l_int("Contrast", "100% is the original contrast.", c->contraste, 50, 150, "%d%%")) c->aplicou(MENU_RENDER);
            int g = *c->gama; snprintf(buf, sizeof buf, "%.1f", g / 10.0f);
            if (l_int("Gamma", "Brightens or darkens the midtones. 1.0 is the original curve.", &g, 5, 20, buf)) { *c->gama = g; c->aplicou(MENU_RENDER); }
            if (l_chave("HD textures", "Loads PCSX2-format texture packs from mods\\textures. Applies after a restart.", c->texturas_hd)) c->aplicou(MENU_RENDER);
            ImGui::EndDisabled();
            if (l_chave("Modern look", "Adds local contrast, a gentle color boost and a soft vignette to the final image. It changes the original look.", c->modern_look)) c->aplicou(MENU_FILTRO);
            if (l_chave("Detail sharpening", "Restores fine texture detail after scaling. Not added on top of the Sharpness of Lanczos + sharpen, NIS or FSR (stacked, edges got halos).", c->dx_sharpen)) c->aplicou(MENU_FILTRO);
            if (c->interp && l_chave("Frame interpolation", "Draws extra in-between frames so motion is as smooth as your monitor allows (120, 144 Hz and up), although the game itself updates 60 times per second. Adds about one game frame (16 ms) of delay.", c->interp)) c->aplicou(MENU_INTERP);
            ImGui::EndTable();
        }
        grupo("PERFORMANCE");
        if (tabela("##perf"))
        {
            static const char* const t[] = { "Automatic", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14" };
            int i = *c->threads <= 1 ? 0 : *c->threads - 1; if (i > 13) i = 13;
            if (l_escolha("Render threads", "CPU threads that prepare the graphics. Automatic suits most PCs. Applies after a restart.", &i, t, 14))
            { *c->threads = i == 0 ? 0 : i + 1; c->aplicou(MENU_THREADS); }
            static const char* const v[] = { "Automatic", "On", "Off" };
            int k = *c->vu1par < 0 ? 0 : *c->vu1par ? 1 : 2;
            if (l_escolha("Parallel geometry", "Runs the geometry processing on its own thread. Turn it off only to troubleshoot. Applies after a restart.", &k, v, 3))
            { *c->vu1par = k == 0 ? -1 : k == 1 ? 1 : 0; c->aplicou(MENU_VU1); }
            l_info("Active render threads", "%d", c->n_trab);
            ImGui::EndTable();
        }
        break;
    case CAT_DISPLAY:
        grupo("WINDOW");
        if (tabela("##win"))
        {
            static const char* const m[] = { "Windowed", "Borderless fullscreen" };
            if (l_escolha("Display mode", "Borderless fullscreen covers the monitor at its current resolution. F11 or Alt+Enter also switch.", c->fs, m, 2)) c->aplicou(MENU_FS);
            static const char* const p[] = { "4:3  Original", "16:9  Widescreen" };
            if (l_escolha("Aspect ratio", "16:9 widens the 3D view. Menus and text keep their original proportions.", c->ws, p, 2)) c->aplicou(MENU_TELA);
            static const char* const fm[] = { "Original", "Fullscreen", "Fullscreen (zoom)" };
            if (c->filmes && l_escolha("Movies", "Original shows the movies in a 4:3 box with black bars. Fullscreen fills the screen with the whole picture. Zoom covers the screen and crops a little off the edges. With MOVIE CAPTION on, the bar under the picture stays visible for the captions.", c->filmes, fm, 3)) c->aplicou(MENU_TELA);
            ImGui::EndTable();
        }
        grupo("FRAME PACING");
        if (tabela("##pace"))
        {
            static const char* const sync[] = { "Off", "Standard", "Match monitor (Auto)" };
            if (l_escolha("VSync", "Standard saves GPU power. Match monitor uses the Windows refresh rate and repeats frames between game updates. Off may cause tearing.", c->vsync, sync, 3))
                c->aplicou(MENU_VSYNC);
            if (*c->vsync == 2) l_info("Refresh mode", "%s", c->output && !strcmp(c->output, "Direct3D 12") ? "Auto - game stays at 60 FPS" : "Standard (requires Direct3D 12)");
            if (l_chave("FPS counter", "Shows the frame rate in the top-left corner.", c->fps_on)) c->aplicou(MENU_FPS);
            ImGui::EndTable();
        }
        grupo("SYSTEM");
        if (tabela("##sys"))
        {
            l_info("Output", "%s", c->output ? c->output : "-");
            if (c->gpu && *c->gpu) l_info("Graphics card", "%.*s", (int)strcspn(c->gpu, "/"), c->gpu);   // without the driver's "/PCIe/SSE2" suffix
            l_info("Screen", "%d x %d", c->W, c->H);
            l_info("Game image", "%d x %d", c->fw, c->fh);
            l_info("Frame rate", "%.1f FPS", c->fps);
            ImGui::EndTable();
        }
        break;
    case CAT_AUDIO:
        grupo("VOLUME");
        if (tabela("##aud"))
        {
            if(l_chave("Mute in background","Mute game audio while another window has focus.",&mute_background)){g_f1_pendente=true;c->aplicou(MENU_VOL);}
            if (l_int("Master volume", "Volume of everything: music, sound effects, voices and movies.", c->volume, 0, 100, "%d%%")) c->aplicou(MENU_VOL);
            if (c->vol_musica && l_int("Music", "Volume of the background music only.", c->vol_musica, 0, 100, "%d%%")) c->aplicou(MENU_VOL);
            if (c->vol_efeitos && l_int("Sound effects", "Volume of the game's sounds: shots, enemies, voices, footsteps and the ambience of each place. Movies follow the master volume.", c->vol_efeitos, 0, 100, "%d%%")) c->aplicou(MENU_VOL);
            if (c->ui_sons && l_chave("Interface sounds", "Short, quiet clicks when you move through and change options in the port's menus.", c->ui_sons)) c->aplicou(MENU_SONS);
            ImGui::EndTable();
        }
        if(!g_buscando && ImGui::Button("Reset audio settings")){
            *c->volume=100;mute_background=0;
            if(c->vol_musica)*c->vol_musica=100;
            if(c->vol_efeitos)*c->vol_efeitos=100;
            if(c->ui_sons)*c->ui_sons=1;
            c->aplicou(MENU_VOL);c->aplicou(MENU_SONS);g_f1_pendente=true;ui_som(1);
        }
        break;
    case CAT_CONTROLS:
        if(!g_buscando && ImGui::Button("Reset mouse axes and stick deadzone")){
            mouse_x_pct=mouse_y_pct=100;invert_mouse_x=stick_zone=0;
            g_f1_pendente=true;ui_som(1);
        }
        grupo("MOUSE");
        if (tabela("##mouse"))
        {
            if(l_int("Horizontal input","Relative mouse X multiplier.",&mouse_x_pct,10,250,"%d%%")) g_f1_pendente=true;
            if(l_int("Vertical input","Relative mouse Y multiplier.",&mouse_y_pct,10,250,"%d%%")) g_f1_pendente=true;
            if(l_chave("Invert horizontal","Reverse relative mouse X.",&invert_mouse_x)) g_f1_pendente=true;
            if(l_int("Stick deadzone","Both XInput sticks. Zero restores XInput defaults.",&stick_zone,0,50,"%d%%")) g_f1_pendente=true;
            if (l_chave("Mouse control", "Turn and aim with the mouse. Off: keyboard and controller only.", c->mouse_on)) c->aplicou(MENU_MOUSE);
            ImGui::BeginDisabled(!*c->mouse_on);
            if (l_float("Sensitivity", "How fast the camera turns with the mouse.", c->mouse_sens, 0.1f, 10.0f, "%.1f")) c->aplicou(MENU_SENS);
            if (l_chave("Invert vertical axis", "Moving the mouse up aims down.", c->mouse_inv)) c->aplicou(MENU_INV);
            if (c->mouse_girar && l_chave("Turn while walking", "The mouse also turns Bruce while he walks or runs.", c->mouse_girar)) c->aplicou(MENU_MIRA);
            if (c->mouse_nativo && l_chave("Raw mouse (1:1)", "Original camera: every mouse movement turns Bruce (and the view, past the screen edge while aiming) by the same angle, at once, with no stick-like acceleration or steps. Off: the old stepped turn.", c->mouse_nativo)) c->aplicou(MENU_MIRA);
            ImGui::EndDisabled();
            ImGui::EndTable();
        }
        grupo("CONTROLLER");
        if (tabela("##pad"))
        {
            if (c->stick_camera && l_chave("Left stick follows the camera", "Shoulder camera: the left stick moves Bruce toward where you push it, relative to the camera, like W A S D; a light push walks slowly. Off: the original tank controls.", c->stick_camera)) c->aplicou(MENU_MIRA);
            if (c->stick_sens && l_float("Camera speed (right stick)", "How fast the right stick turns the shoulder camera. Separate from the mouse.", c->stick_sens, 0.25f, 3.0f, "%.2f")) c->aplicou(MENU_MIRA);
            if (c->stick_inv && l_chave("Invert right stick vertical", "Pushing the right stick up looks down.", c->stick_inv)) c->aplicou(MENU_MIRA);
            if (c->stick_mira && l_chave("Right stick moves the crosshair", "Original camera: while aiming, the right stick moves the crosshair across the screen, like the mouse; pushed against the edge it turns Bruce. Off: the game's own stick (sideways turns Bruce).", c->stick_mira)) c->aplicou(MENU_MIRA);
            ImGui::EndTable();
        }
        grupo("KEYBOARD");
        if (tabela("##keys"))
        {
            l_teclas("Move", "W", "A", "S", "D");
            l_teclas("Run", "Shift");
            l_teclas("Aim / Fire", "RMB", "LMB");
            l_teclas("Reload", "R");
            l_teclas("Quick turn", "Q");
            l_teclas("Interact", "Space", "E");
            l_teclas("Inventory / Map", "Tab", "M");
            l_teclas("Pause", "Esc");
            l_teclas("Settings", f1_nome_tecla());
            l_teclas("Release the mouse", "F10");
            l_teclas("Fullscreen", "F11", "Alt+Enter");
            ImGui::EndTable();
        }
        nota("Key bindings can be changed in the launcher, under Controls.");
        break;
    case CAT_COSTUMES:
    {
        static const char* const bruce[] = { "Original", "Bloodied" };
        static const char* const fong[] = { "Original", "Zombie" };
        grupo("CHARACTER COSTUMES");
        if (tabela("##costumes"))
        {
            bool changed = false;
            if (costume_unlocked(0))
                changed |= l_escolha("Bruce McGivern", "Blood stains on Bruce's face and clothing.", &costume_bruce, bruce, 2);
            else l_info("Bruce McGivern", "%s", "Locked");
            if (costume_unlocked(1))
                changed |= l_escolha("Fongling", "Pale skin, clouded eyes and bloodstained clothing.", &costume_fongling, fong, 2);
            else l_info("Fongling", "%s", "Locked");
            ImGui::EndTable();
            if (changed) { apply_costumes(); g_f1_pendente = true; }
        }
        nota("Costumes apply during gameplay. Pre-rendered movies keep the original outfits.");
        break;
    }
    case CAT_JOURNAL:
#ifndef MENU_TESTE
        if(!g_buscando) logbook::panel();
#endif
        break;
    case CAT_CREDITS:
        grupo("CREDITS");
        if (tabela("##credits"))
        {
            l_info("Native PC port", "%s", g_autor_port);
            l_info("Original game", "Capcom");
            ImGui::EndTable();
        }
        break;
    case CAT_DEV:
        if (dev_ativo()) categoria_dev(c);
        break;
    }
}

static float ease_out(float t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return 1 - (1 - t) * (1 - t) * (1 - t); }

// key prompt: a square key cap followed by its action; returns true when clicked
static bool prompt(ImDrawList* d, ImVec2 p, const char* key, const char* acao, float* largura)
{
    ImFont* f = g_ui_semi ? g_ui_semi : ImGui::GetFont();
    const float ks = 12.5f * g_s, as = 14.5f * g_s, px = 7 * g_s, h = 24 * g_s;
    const float kw = fmaxf(f->CalcTextSizeA(ks, FLT_MAX, 0, key).x + 2 * px, h), aw = ImGui::GetFont()->CalcTextSizeA(as, FLT_MAX, 0, acao).x;
    const ImVec2 a(p.x, p.y), b(p.x + kw + 9 * g_s + aw, p.y + h);
    const bool hov = ImGui::IsMouseHoveringRect(a, b);
    d->AddRectFilled(a, ImVec2(a.x + kw, b.y), cor(ImVec4(1, 1, 1, hov ? 0.16f : 0.07f)));
    d->AddRect(a, ImVec2(a.x + kw, b.y), cor(hov ? TEXTO : ImVec4(1, 1, 1, 0.22f), hov ? 0.7f : 1.0f));
    const float kt = f->CalcTextSizeA(ks, FLT_MAX, 0, key).x;
    d->AddText(f, ks, ImVec2(a.x + (kw - kt) * 0.5f, a.y + (h - ks) * 0.5f - 1), cor(TEXTO), key);
    d->AddText(ImGui::GetFont(), as, ImVec2(a.x + kw + 9 * g_s, a.y + (h - as) * 0.5f - 1), cor(hov ? TEXTO : F1_SECUNDARIO), acao);
    if (largura) *largura = b.x - a.x;
    return hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
}

// ---- quit the game ----
// The F1 menu has a "Quit game" button in its footer, and the game's own menus show a QUIT GAME button in the
// bottom right corner while the port's pointer is on screen (win_main.c). Both ask first, in the same box: a quit
// loses whatever was not saved. Quitting closes the window the normal way (WM_CLOSE), so the port shuts down
// cleanly (config saved, the crash marker removed).
static int g_sair_aberto, g_sair_do_jogo, g_sair_pedido;
extern "C" void imgui_pede_sair(int do_jogo) { g_sair_pedido = 1; g_sair_do_jogo = do_jogo; }
static void sair_agora(void)
{
#ifndef MENU_TESTE
    HWND w = g_janela ? GetAncestor((HWND)g_janela, GA_ROOT) : NULL;
    if (w) PostMessage(w, WM_CLOSE, 0, 0);
#endif
}
// the game-menu button, in window pixels (win_main.c tests clicks against the same rectangle)
extern "C" void imgui_botao_sair_ret(int W, int H, float r[4])
{
    const float s = fmaxf(0.85f, fminf(H / 1080.0f, W / 1600.0f)) * g_menu_scale;
    const float bw = 128 * s, bh = 30 * s, m = 22 * s, mb = 7 * s;
    r[0] = W - m - bw; r[1] = H - mb - bh; r[2] = W - m; r[3] = H - mb;
}
extern "C" void imgui_botao_sair(int W, int H, int mx, int my)
{
    if (!g_ok || W < 320 || H < 240) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetForegroundDrawList();
    float r[4]; imgui_botao_sair_ret(W, H, r);
    const float s = (r[3] - r[1]) / 30.0f;
    const bool hov = mx >= r[0] && mx <= r[2] && my >= r[1] && my <= r[3];
    static bool hov_ant; if (hov && !hov_ant) ui_som(0); hov_ant = hov;
    d->AddRectFilled(ImVec2(r[0], r[1]), ImVec2(r[2], r[3]), hov ? IM_COL32(120, 22, 18, 235) : IM_COL32(8, 9, 10, 210));
    d->AddRect(ImVec2(r[0], r[1]), ImVec2(r[2], r[3]), hov ? IM_COL32(205, 46, 36, 255) : IM_COL32(255, 255, 255, 46), 0, 0, 1.0f * s);
    d->AddRectFilled(ImVec2(r[0], r[1]), ImVec2(r[0] + 3 * s, r[3]), IM_COL32(158, 26, 23, 255));
    {   // power icon
        const ImVec2 c(r[0] + 18 * s, (r[1] + r[3]) * 0.5f + 1 * s);
        const ImU32 ic = IM_COL32(226, 222, 214, 255);
        d->PathArcTo(c, 6.0f * s, -1.5708f + 0.75f, -1.5708f + 6.2832f - 0.75f, 16);
        d->PathStroke(ic, 0, 1.6f * s);
        d->AddLine(ImVec2(c.x, c.y - 8 * s), ImVec2(c.x, c.y - 1 * s), ic, 1.6f * s);
    }
    ImFont* f = g_ui_semi ? g_ui_semi : ImGui::GetFont();
    const float fs = 12.5f * s;
    espacado(d, f, fs, ImVec2(r[0] + 32 * s, (r[1] + r[3]) * 0.5f - fs * 0.58f), IM_COL32(232, 229, 222, 255), "QUIT GAME", 1.6f * s);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}

// a confirmation dialog in the port's style: dark panel, a red rule on top, stencilled title, two flat buttons.
// Returns 1 (first button), 2 (second) or 0. Used by the quit box.
static int dialogo(ImDrawList* d, const char* titulo, const char* texto, const char* b1, const char* k1, const char* b2, const char* k2, float alfa, bool perigo)
{
    const ImVec2 D = ImGui::GetIO().DisplaySize;
    d->AddRectFilled(ImVec2(0, 0), D, IM_COL32(0, 0, 0, (int)(165 * alfa)));
    const float bw = fminf(540 * g_s, D.x - 40 * g_s), bh = 210 * g_s;
    const float sobe = (1 - alfa) * 10 * g_s;
    const ImVec2 a((D.x - bw) * 0.5f, (D.y - bh) * 0.5f + sobe), b(a.x + bw, a.y + bh);
    const int A = (int)(255 * alfa);
    d->AddRectFilled(ImVec2(a.x + 6 * g_s, a.y + 8 * g_s), ImVec2(b.x + 6 * g_s, b.y + 8 * g_s), IM_COL32(0, 0, 0, (int)(90 * alfa)));
    d->AddRectFilled(a, b, IM_COL32(10, 11, 12, (int)(250 * alfa)));
    d->AddRect(a, b, IM_COL32(255, 255, 255, (int)(34 * alfa)), 0, 0, 1.0f * g_s);
    d->AddRectFilled(a, ImVec2(b.x, a.y + 2 * g_s), IM_COL32(158, 26, 23, A));
    cantos(d, ImVec2(a.x - 4 * g_s, a.y - 4 * g_s), ImVec2(b.x + 4 * g_s, b.y + 4 * g_s), 10 * g_s, IM_COL32(255, 255, 255, (int)(60 * alfa)), 1.0f * g_s);
    ImFont* fs = g_ui_semi ? g_ui_semi : ImGui::GetFont();
    ImFont* fr = ImGui::GetFont();
    espacado(d, fs, 20 * g_s, ImVec2(a.x + 32 * g_s, a.y + 30 * g_s), IM_COL32(232, 229, 222, A), titulo, 3.0f * g_s);
    d->AddText(fr, 16 * g_s, ImVec2(a.x + 32 * g_s, a.y + 72 * g_s), IM_COL32(150, 150, 146, A), texto, NULL, bw - 64 * g_s);
    const float h = 42 * g_s, w = (bw - 64 * g_s - 12 * g_s) * 0.5f, y = b.y - 30 * g_s - h;
    const ImVec2 qa(a.x + 32 * g_s, y), qb(qa.x + w, y + h), ca(qb.x + 12 * g_s, y), cb(ca.x + w, y + h);
    const bool hq = ImGui::IsMouseHoveringRect(qa, qb, false), hc = ImGui::IsMouseHoveringRect(ca, cb, false);
    static int hov_ant; const int hv = hq ? 1 : hc ? 2 : 0; if (hv && hv != hov_ant) ui_som(0); hov_ant = hv;
    if (perigo) d->AddRectFilled(qa, qb, hq ? IM_COL32(170, 30, 25, A) : IM_COL32(122, 22, 18, A));
    else d->AddRectFilled(qa, qb, hq ? IM_COL32(255, 255, 255, (int)(40 * alfa)) : IM_COL32(255, 255, 255, (int)(20 * alfa)));
    d->AddRect(qa, qb, hq ? IM_COL32(230, 226, 218, (int)(160 * alfa)) : IM_COL32(255, 255, 255, (int)(40 * alfa)));
    d->AddRectFilled(ca, cb, hc ? IM_COL32(255, 255, 255, (int)(40 * alfa)) : IM_COL32(255, 255, 255, (int)(18 * alfa)));
    d->AddRect(ca, cb, hc ? IM_COL32(230, 226, 218, (int)(160 * alfa)) : IM_COL32(255, 255, 255, (int)(40 * alfa)));
    auto rotulo = [&](ImVec2 p0, ImVec2 p1, const char* t, const char* k) {
        const float f1 = 14 * g_s, ks = 12 * g_s;
        const float tw = largura_espacado(fs, f1, t, 2.0f * g_s), kw = fr->CalcTextSizeA(ks, FLT_MAX, 0, k).x;
        const float x = (p0.x + p1.x - tw - kw - 12 * g_s) * 0.5f, cy = (p0.y + p1.y) * 0.5f;
        espacado(d, fs, f1, ImVec2(x, cy - f1 * 0.58f), IM_COL32(238, 235, 228, A), t, 2.0f * g_s);
        d->AddText(fr, ks, ImVec2(x + tw + 12 * g_s, cy - ks * 0.55f), IM_COL32(255, 255, 255, (int)(120 * alfa)), k);
    };
    rotulo(qa, qb, b1, k1);
    rotulo(ca, cb, b2, k2);
    const bool clique = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if ((hq && clique) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown)) { ui_som(1); return 1; }
    if ((hc && clique) || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) { ui_som(2); return 2; }
    return 0;
}

// the confirmation box, over the F1 menu; returns true while it is open (the menu behind takes no input)
static bool sair_caixa(MenuCfg* c, float alfa)
{
    if (!g_sair_aberto) return false;
    static double desde = -10; static int aberto_ant;
    if (!aberto_ant) desde = ImGui::GetTime();
    aberto_ant = 1;
    const float a = fminf(alfa, ease_out((float)((ImGui::GetTime() - desde) / 0.16)));
    const int r = dialogo(ImGui::GetForegroundDrawList(), "QUIT GAME?", "Anything since your last save will be lost.", "QUIT", "Enter", "CANCEL", "Esc", a, true);
    if (r == 1) { g_sair_aberto = 0; aberto_ant = 0; sair_agora(); return true; }
    if (r == 2)
    {   // back to the F1 menu, or straight back to the game when the box came from the game's menu
        g_sair_aberto = 0; aberto_ant = 0;
        if (g_sair_do_jogo && c->fechar) c->fechar();
    }
    return true;
}

// ---- the title's menus (PRESS START, LOAD GAME / NEW GAME / OPTION, EASY / NORMAL / HARD) ----
// The game's own text is not drawn (gs_gl.c); the logo, the eye and the copyright stay the game's art. The entries
// follow the game's cursor (pad and keyboard still drive it), and the pointer drives the game's title task
// directly (mods.c titulo_gancho).
static const ImVec4 TITULO_APAGADO(0.66f, 0.65f, 0.62f, 1.0f);   // entries not chosen (over the art: brighter than APAGADO)
static void titulo_texto(ImDrawList* d, ImFont* f, float fs, ImVec2 p, ImU32 c, const char* t, float esp, float sombra_a)
{
    if (sombra_a > 0) {
        const ImU32 sh = IM_COL32(0, 0, 0, (int)(sombra_a * 255));
        espacado(d, f, fs, ImVec2(p.x + fs * 0.06f, p.y + fs * 0.08f), sh, t, esp);
    }
    espacado(d, f, fs, p, c, t, esp);
}
#include "menu_diagnostics.inc"
extern "C" void imgui_titulo(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const int est = g_titulo_estado, cur = g_titulo_cursor;
    const bool pronto = g_titulo_pronto != 0;
    const float s = ih / 480.0f;
    const float k = titulo_k(iw, ih);   // the title keeps 4:3 proportions on a wide picture (as gs_gl.c draws its logo)
    auto P = [&](float gx, float gy) { return ImVec2(ix + (320.0f + (gx - 320.0f) * k) * iw / 640.0f, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    // fade in on each screen, out when the game leaves it
    static int est_ant = -1; static float vis;
    if (est != est_ant) { est_ant = est; vis = 0; }
    vis = pronto ? fminf(1.0f, vis + io.DeltaTime * 5.0f) : fmaxf(0.0f, vis - io.DeltaTime * 8.0f);
    const float a = vis * vis * (3 - 2 * vis) * (1.0f - g_gs_escuro);
    static float t; t += io.DeltaTime;
    if (a > 0.001f)
    {
        {   // a soft dark band behind the entries, so they read over the lit cheek
            const ImVec2 b0 = P(0, 300), b1 = P(0, 430), m = P(0, 365);
            const float x0 = ix, x1 = ix + iw;
            const ImU32 z = IM_COL32(0, 0, 0, 0), e = IM_COL32(0, 0, 0, (int)(110 * a));
            d->AddRectFilledMultiColor(ImVec2(x0, b0.y), ImVec2(x1, m.y), z, z, e, e);
            d->AddRectFilledMultiColor(ImVec2(x0, m.y), ImVec2(x1, b1.y), e, e, z, z);
        }
        if (est == 17)
        {   // PRESS START: a slow breath, a red hairline under it
            const float fs = 17.0f * s, esp = 4.2f * s;
            const char* txt = "PRESS START";
            const float w = largura_espacado(f, fs, txt, esp);
            const ImVec2 c = P(320, 366);
            const float foco = anima(ImGui::GetID("title_options"), g_titulo_pronto && g_titulo_options_mouse ? 1.0f : 0.0f, 16.0f);
            const float pulso = 0.76f + 0.24f * (0.5f + 0.5f * sinf(t * 2.4f));
            const float destaque = pulso * (1.0f - 0.22f * foco);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.55f), cor(TEXTO, a * destaque),
                         txt, esp, 0.75f * a * destaque);

            const ImVec2 op = P(320, TITULO_OPTIONS_Y);
            const float os = 13.0f * s, oe = 3.2f * s;
            const float ow = largura_espacado(f, os, "OPTIONS", oe);
            titulo_texto(d, f, os, ImVec2(op.x - ow * 0.5f, op.y - os * 0.54f),
                         cor(mistura(ImVec4(0.77f, 0.76f, 0.73f, 1), TEXTO, foco), a),
                         "OPTIONS", oe, 0.72f * a);

            const float mx = c.x + (op.x - c.x) * foco;
            const float my = c.y + fs * 0.76f + (op.y + os * 0.76f - c.y - fs * 0.76f) * foco;
            const float linha = (0.34f * w + (ow * 0.70f - 0.34f * w) * foco) * 0.5f;
            d->AddLine(ImVec2(mx - linha, my), ImVec2(mx + linha, my),
                       cor(ACENTO_VIVO, a * (0.73f + 0.27f * foco)), fmaxf(1.0f, 1.15f * s));
        }
        else if (est == 20)
        {   // LOAD GAME / NEW GAME / OPTION, one under the other
            static const char* nomes[4] = { "LOAD GAME", "NEW GAME", "OPTIONS", "ACHIEVEMENTS" };
            const float fs = 14.5f * s, esp = 3.4f * s;
            for (int i = 0; i < 4; i++)
            {
                const bool ok = i==TITLE_JOURNAL || (i >= g_titulo_min && i <= g_titulo_max);
                const float sel = anima(ImGui::GetID(nomes[i]), i == (journal_hover ? TITLE_JOURNAL : cur) ? 1.0f : 0.0f, 16.0f);
                const TitleRect row=title_rect(est,i); const ImVec2 c=P(row.x,row.y);
                const float w = largura_espacado(f, fs, nomes[i], esp);
                ImVec4 tc = ok ? mistura(TITULO_APAGADO, TEXTO, sel) : ImVec4(0.34f, 0.34f, 0.33f, 1);
                const ImVec2 p(c.x - w * 0.5f, c.y - fs * 0.55f);
                titulo_texto(d, f, fs, p, cor(tc, a), nomes[i], esp, 0.6f * a);
                if (sel > 0.01f)
                {   // the mark: a red bar on the left that slides in, and a hairline under the entry
                    const float bh = fs * 0.80f, bx = p.x - 16 * s;
                    d->AddRectFilled(ImVec2(bx - 3.0f * s * sel, c.y - bh * 0.5f), ImVec2(bx, c.y + bh * 0.5f), cor(ACENTO_VIVO, a * sel));
                    const float lw = (w + 8 * s) * sel;
                    d->AddRectFilled(ImVec2(c.x - lw * 0.5f, c.y + fs * 0.72f), ImVec2(c.x + lw * 0.5f, c.y + fs * 0.72f + fmaxf(1.0f, 0.8f * s)), cor(TEXTO, a * sel * 0.35f));
                }
            }
        }
        else if (est == 22)
        {   // the difficulty: a small heading, the three choices side by side
            static const char* nomes[3] = { "EASY", "NORMAL", "HARD" };
            const float fs = 14.5f * s, esp = 3.4f * s;
            {
                const float hs = 9.5f * s, he = 3.0f * s; const char* h = "DIFFICULTY";
                const float hw = largura_espacado(f, hs, h, he);
                const ImVec2 c = P(320, TITULO_DIF_Y - 30);
                d->AddRectFilled(ImVec2(c.x - hw * 0.5f - 12 * s, c.y - 1.5f * s), ImVec2(c.x - hw * 0.5f - 6 * s, c.y + 1.5f * s), cor(ACENTO_VIVO, a));
                titulo_texto(d, f, hs, ImVec2(c.x - hw * 0.5f, c.y - hs * 0.55f), cor(TITULO_APAGADO, a), h, he, 0.6f * a);
            }
            for (int i = 0; i < 3; i++)
            {
                const float sel = anima(ImGui::GetID(nomes[i]), i == cur ? 1.0f : 0.0f, 16.0f);
                const TitleRect row=title_rect(est,i); const ImVec2 c=P(row.x,row.y);
                const float w = largura_espacado(f, fs, nomes[i], esp);
                titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.55f), cor(mistura(TITULO_APAGADO, TEXTO, sel), a), nomes[i], esp, 0.6f * a);
                if (sel > 0.01f)
                {
                    const float lw = (w + 6 * s) * sel;
                    d->AddRectFilled(ImVec2(c.x - lw * 0.5f, c.y + fs * 0.74f), ImVec2(c.x + lw * 0.5f, c.y + fs * 0.74f + fmaxf(1.5f, 1.6f * s)), cor(ACENTO_VIVO, a * sel));
                }
            }
            {   // how to go back
                const float hs = 8.5f * s, he = 2.4f * s; const char* h = "RIGHT CLICK  BACK";
                const float hw = largura_espacado(f, hs, h, he);
                const ImVec2 c = P(320, TITULO_DIF_Y + 36);
                titulo_texto(d, f, hs, ImVec2(c.x - hw * 0.5f, c.y - hs * 0.55f), cor(TITULO_APAGADO, a * 0.8f), h, he, 0.6f * a);
            }
        }
    }
    debug_areas(DBG_TITLE,ix,iy,iw,ih);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
// ---- Load Games: heading, message, YES / NO and footer (the panel and the slot rows are drawn in gs_gl.c) ----
extern "C" void imgui_carga(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float s = ih / 480.0f, sx = iw / 640.0f;
    auto P = [&](float gx, float gy) { return ImVec2(ix + gx * sx, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    static float vis;
    { static int ultimo = -100; const int fc = ImGui::GetFrameCount(); if (fc - ultimo > 6) vis = 0; ultimo = fc; }   // fades in each time the list opens
    vis = fminf(1.0f, vis + io.DeltaTime * 6.0f);
    const float a = vis * (1.0f - g_gs_escuro);   // (and with the game's fade to black)
    const bool ocupada = !carga_nativa();          // checking the card before the list, loading the save after it
    const bool feito = !ocupada && g_carga_modo == 0xC;   // saved: the game waits for START
    const bool prompt = !ocupada && !feito && g_carga_prompt != 0;
    const bool salvar = g_carga_modo >= 8 && g_carga_modo <= 0xC;   // the same list at a save point (8 the list, 9-B writing, C saved): SAVE GAME
    const bool cheio = ((g_carga_slots >> g_carga_cursor) & 1) != 0;
    {   // heading: a red tick, LOAD GAME / SAVE GAME, and how many slots hold a save
        const float fs = 15.0f * s, esp = 4.0f * s;
        const ImVec2 p = P(CARGA_X0, 44);
        d->AddRectFilled(ImVec2(p.x, p.y - fs * 0.45f), ImVec2(p.x + 3 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x + 11 * s, p.y - fs * 0.56f), cor(TEXTO, a), salvar ? "SAVE GAME" : "LOAD GAME", esp, 0.5f * a);
        int n = 0; for (int i = 0; i < 7; i++) n += (g_carga_slots >> i) & 1;
        char t[48]; snprintf(t, sizeof t, "%d / 7 SAVED", n);
        const float hs = 9.0f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
        const ImVec2 q = P(CARGA_X1, 44);
        titulo_texto(d, f, hs, ImVec2(q.x - w, q.y - hs * 0.5f), cor(APAGADO, a), t, he, 0);
    }
    {   // the message, and YES / NO while the game asks
        const float fs = 12.5f * s, esp = 3.2f * s;
        const char* m = feito ? "SAVE COMPLETE"
            : salvar
            ? (ocupada ? (g_carga_viu_lista == 2 ? "SAVING..." : g_carga_viu_lista ? "" : "CHECKING SAVE DATA...")
                       : prompt ? (cheio ? "OVERWRITE THIS SAVE?" : "SAVE IN THIS SLOT?") : (cheio ? "SELECT A SLOT TO SAVE (OVERWRITES)" : "SELECT A SLOT TO SAVE"))
            : (ocupada ? (g_carga_viu_lista == 2 ? "LOADING..." : g_carga_viu_lista ? "" : "CHECKING SAVE DATA...")
                       : prompt ? "LOAD THIS SAVE?" : (cheio ? "SELECT A SAVE TO LOAD" : "THIS SLOT IS EMPTY"));
        const float w = largura_espacado(f, fs, m, esp);
        const ImVec2 c = P(320, 360);
        titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.55f), cor(prompt || ocupada ? TEXTO : TITULO_APAGADO, a), m, esp, 0);
        if (prompt)
        {
            static const char* nomes[2] = { "NO", "YES" };
            for (int v = 1; v >= 0; v--)
            {
                const float sel = anima(ImGui::GetID(nomes[v]), g_carga_sim == v ? 1.0f : 0.0f, 18.0f);
                const ImVec2 m0 = P(v ? CARGA_SIM_X : CARGA_NAO_X, CARGA_BOTAO_Y);
                const MenuBox answer=menu_answer(v,CARGA_BOTAO_Y);
                const ImVec2 r0=P(answer.x0,answer.y0),r1=P(answer.x1,answer.y1);
                d->AddRectFilled(r0, r1, cor(mistura(ImVec4(0.06f, 0.065f, 0.07f, 1), ImVec4(0.42f, 0.08f, 0.07f, 1), sel), a));
                d->AddRect(r0, r1, cor(mistura(ImVec4(1, 1, 1, 0.16f), ACENTO_VIVO, sel), a), 0, 0, fmaxf(1.0f, s * 0.8f));
                const float bs = 10.5f * s, be = 3.0f * s, bw = largura_espacado(f, bs, nomes[v], be);
                titulo_texto(d, f, bs, ImVec2(m0.x - bw * 0.5f, m0.y - bs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, sel), a), nomes[v], be, 0);
            }
        }
    }
    if (!ocupada)
    {   // footer: what the mouse does here
        const float fs = 9.5f * s, esp = 2.6f * s;
        const char* t = feito ? "LEFT CLICK  CONTINUE" : prompt ? "LEFT CLICK  CONFIRM     RIGHT CLICK  CANCEL" : "LEFT CLICK  SELECT     WHEEL  MOVE     RIGHT CLICK  BACK";
        const float w = largura_espacado(f, fs, t, esp);
        const ImVec2 c = P(320, 448);
        titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.5f), cor(APAGADO, a * 0.85f), t, esp, 0);
    }
    debug_areas(DBG_SLOTS,ix,iy,iw,ih);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
// ---- The memory card check at boot: "checking", then "no save data: start anyway?" (the game's screen is hidden in
// gs_gl.c; mods.c cartao_* drives the game's own question) ----
extern "C" void imgui_cartao(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float s = ih / 480.0f, sx = iw / 640.0f;
    auto P = [&](float gx, float gy) { return ImVec2(ix + gx * sx, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    static float vis;
    { static int ultimo = -100; const int fc = ImGui::GetFrameCount(); if (fc - ultimo > 6) vis = 0; ultimo = fc; }
    vis = fminf(1.0f, vis + io.DeltaTime * 6.0f);
    const float a = vis * (1.0f - g_gs_escuro);
    const int fase = g_cartao_fase;
    // (4: answered; after YES the game runs one last check while it fades out: the question stays)
    const bool pergunta = fase == 3 || fase == 4 || (g_cartao_modo == 1 && g_cartao_sim == 1);
    {   // heading: a red tick and SAVE
        const float fs = 15.0f * s, esp = 4.0f * s;
        const ImVec2 p = P(CARGA_X0, 44);
        d->AddRectFilled(ImVec2(p.x, p.y - fs * 0.45f), ImVec2(p.x + 3 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x + 11 * s, p.y - fs * 0.56f), cor(TEXTO, a), "SAVE", esp, 0.5f * a);
        const char* t = ""; const float hs = 9.0f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
        const ImVec2 q = P(CARGA_X1, 44);
        titulo_texto(d, f, hs, ImVec2(q.x - w, q.y - hs * 0.5f), cor(APAGADO, a), t, he, 0);
        d->AddRectFilled(P(CARGA_X0, 64), P(CARGA_X1, 64.0f + fmaxf(1.0f, 1.0f / s)), cor(ImVec4(1, 1, 1, 0.12f), a));
    }
    {   // the box: a red edge on the left, a small label, the message
        const ImVec2 b0 = P(CARTAO_X0, CARTAO_Y0), b1 = P(CARTAO_X1, pergunta ? CARTAO_Y1 : CARTAO_Y0 + 104);
        d->AddRectFilled(b0, b1, cor(ImVec4(0.055f, 0.06f, 0.065f, 0.98f), a));
        d->AddRect(b0, b1, cor(ImVec4(1, 1, 1, 0.14f), a), 0, 0, fmaxf(1.0f, s * 0.8f));
        d->AddRectFilled(b0, ImVec2(b0.x + 3 * s, b1.y), cor(ACENTO_VIVO, a));
        const float hs = 9.0f * s, he = 2.6f * s;
        titulo_texto(d, f, hs, ImVec2(P(CARTAO_X0 + 16, 0).x, P(0, CARTAO_Y0 + 18).y - hs * 0.5f), cor(APAGADO, a),
                     pergunta ? "NO SAVE DATA" : "PLEASE WAIT", he, 0);
        if (pergunta)
        {
            static const char* linhas[3] = { "NO SAVE DATA FOR THIS GAME", "WAS FOUND ON THIS PC.", "START ANYWAY?" };
            for (int k = 0; k < 3; k++)
            {
                const float fs = 12.5f * s, esp = 3.0f * s, w = largura_espacado(f, fs, linhas[k], esp);
                const ImVec2 c = P(320, CARTAO_Y0 + 50 + k * 22 + (k == 2 ? 12 : 0));
                titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.55f), cor(k == 2 ? TEXTO : TITULO_APAGADO, a), linhas[k], esp, 0);
            }
            static const char* nomes[2] = { "NO", "YES" };
            for (int v = 1; v >= 0; v--)
            {
                const float sel = anima(ImGui::GetID(v ? "cartao_sim" : "cartao_nao"), g_cartao_sim == v ? 1.0f : 0.0f, 18.0f);
                const ImVec2 m0 = P(v ? CARGA_SIM_X : CARGA_NAO_X, CARTAO_BOTAO_Y);
                const MenuBox answer=menu_answer(v,CARTAO_BOTAO_Y);
                const ImVec2 r0=P(answer.x0,answer.y0),r1=P(answer.x1,answer.y1);
                d->AddRectFilled(r0, r1, cor(mistura(ImVec4(0.06f, 0.065f, 0.07f, 1), ImVec4(0.42f, 0.08f, 0.07f, 1), sel), a));
                d->AddRect(r0, r1, cor(mistura(ImVec4(1, 1, 1, 0.16f), ACENTO_VIVO, sel), a), 0, 0, fmaxf(1.0f, s * 0.8f));
                const float bs = 10.5f * s, be = 3.0f * s, bw = largura_espacado(f, bs, nomes[v], be);
                titulo_texto(d, f, bs, ImVec2(m0.x - bw * 0.5f, m0.y - bs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, sel), a), nomes[v], be, 0);
            }
        }
        else
        {   // checking: the message and a thin bar that runs along the box
            const char* m = "CHECKING SAVE DATA...";
            const float fs = 12.5f * s, esp = 3.2f * s, w = largura_espacado(f, fs, m, esp);
            const ImVec2 c = P(320, CARTAO_Y0 + 56);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.55f), cor(TEXTO, a), m, esp, 0);
            const float x0 = CARTAO_X0 + 40, x1 = CARTAO_X1 - 40, y = CARTAO_Y0 + 80;
            d->AddRectFilled(P(x0, y), P(x1, y + 1.5f), cor(ImVec4(1, 1, 1, 0.08f), a));
            const float t = fmodf((float)ImGui::GetTime() * 0.8f, 1.0f), xm = x0 + (x1 - x0 - 60) * t;
            d->AddRectFilled(P(xm, y), P(xm + 60, y + 1.5f), cor(ACENTO_VIVO, a));
        }
    }
    if (pergunta)
    {   // footer: what the mouse does here
        const float fs = 9.5f * s, esp = 2.6f * s;
        const char* t = "LEFT CLICK  CONFIRM     WHEEL  YES / NO";
        const float w = largura_espacado(f, fs, t, esp);
        const ImVec2 c = P(320, 448);
        titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.5f), cor(APAGADO, a * 0.85f), t, esp, 0);
    }
    debug_areas(DBG_CARD,ix,iy,iw,ih);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
// ---- OPTION: the whole list (the game's text is hidden in gs_gl.c; its sub-screens stay the game's) ----
static const char* opt_nome(int id)
{
    switch (id) {
    case OPT_GUN_ID: case 0: return "AIM ADJUSTMENT"; case 1: return "GUNCON 2 BUTTONS"; case 2: return "CONTROLLER SETTINGS";
    case 4: return "MONITOR TUNING"; case 5: return "SCREEN ADJUSTMENT"; case 8: return "SOUND"; case 6: return "VIBRATION";
    case 9: return "MOVIE CAPTIONS"; case OPT_VOL_ID: return "MASTER VOLUME"; case OPT_VOL_ID + 1: return "MUSIC";
    case OPT_VOL_ID + 2: return "SOUND EFFECTS"; case OPT_KEYBINDS_ID: return "KEYBINDS";
    case OPT_COSTUMES_ID: return "COSTUMES";
    case OPT_BRUCE_ID: return "BRUCE";
    case OPT_FONG_ID: return "FONGLING";
    case OPT_COSTUME_BACK: return "BACK";
    case 12: return "RESTART"; case 13: return "EXIT"; default: return "OPTIONS";
    }
}
static void opt_seta(ImDrawList* d, ImVec2 c, float r, int dir, ImU32 col)
{   // a small solid triangle pointing left (-1) or right (1)
    d->AddTriangleFilled(ImVec2(c.x + dir * r, c.y), ImVec2(c.x - dir * r * 0.6f, c.y - r), ImVec2(c.x - dir * r * 0.6f, c.y + r), col);
}
static void opt_sub_desenha(ImDrawList* d, ImFont* f, float s, float sx, float a, const std::function<ImVec2(float, float)>& P)
{   // GUNCON 2 BUTTONS / CONTROLLER SETTINGS / MONITOR TUNING: the heading, the button type and BACK
    const int tela = g_opt_tela, foco = g_opt_sub_foco;
    const char* nome = tela == 1 ? "GUNCON 2 BUTTONS" : tela == 2 ? "CONTROLLER SETTINGS" : "MONITOR TUNING";
    {
        const float fs = 15.0f * s, esp = 4.0f * s;
        const ImVec2 p = P(CARGA_X0, 44);
        d->AddRectFilled(ImVec2(p.x, p.y - fs * 0.45f), ImVec2(p.x + 3 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x + 11 * s, p.y - fs * 0.56f), cor(TEXTO, a), nome, esp, 0.5f * a);
        const char* t = "OPTION"; const float hs = 9.0f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
        const ImVec2 q = P(CARGA_X1, 44);
        titulo_texto(d, f, hs, ImVec2(q.x - w, q.y - hs * 0.5f), cor(APAGADO, a), t, he, 0);
        if (tela != 4) d->AddRectFilled(P(CARGA_X0, 64), P(CARGA_X1, 64.0f + fmaxf(1.0f, 1.0f / s)), cor(ImVec4(1, 1, 1, 0.12f), a));
    }
    if (tela == 1 || tela == 2)
    {   // the button type between two arrows (each arrow lights on hover; at an end it dims)
        char v[16]; snprintf(v, sizeof v, "%c-TYPE", 'A' + (g_opt_tipo < 0 ? 0 : g_opt_tipo > 25 ? 25 : g_opt_tipo));
        const float fs = 12.5f * s, esp = 3.4f * s, w = largura_espacado(f, fs, v, esp);
        const ImVec2 c = P(OPT_TIPO_X, OPT_TIPO_Y);
        titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.56f), cor(TEXTO, a), v, esp, 0);
        for (int dir = -1; dir <= 1; dir += 2)
        {
            const bool fim = dir < 0 ? g_opt_tipo <= 0 : g_opt_tipo >= g_opt_tipo_max;
            const float h = anima(ImGui::GetID(dir < 0 ? "opt_esq" : "opt_dir"), foco == dir && !fim ? 1.0f : 0.0f, 18.0f);
            const ImVec2 q = P(OPT_TIPO_X + dir * OPT_TIPO_DX, OPT_TIPO_Y);
            const MenuBox box=option_arrow(dir);
            const ImVec2 r0=P(box.x0,box.y0),r1=P(box.x1,box.y1);
            d->AddRectFilled(r0, r1, cor(mistura(ImVec4(0.06f, 0.065f, 0.07f, 1), ImVec4(0.42f, 0.08f, 0.07f, 1), h), a));
            d->AddRect(r0, r1, cor(mistura(ImVec4(1, 1, 1, fim ? 0.06f : 0.16f), ACENTO_VIVO, h), a), 0, 0, fmaxf(1.0f, s * 0.8f));
            opt_seta(d, q, 4.2f * s, dir, cor(fim ? ImVec4(0.30f, 0.30f, 0.30f, 1) : mistura(TITULO_APAGADO, TEXTO, h), a));
        }
    }
    else
    {   // what the bars are for
        const char* l[2] = { "ADJUST YOUR MONITOR'S BRIGHTNESS UNTIL THE DARKEST BAR", "CAN BARELY BE TOLD APART FROM THE BLACK AROUND IT" };
        const float fs = 10.5f * s, esp = 2.6f * s;
        for (int i = 0; i < 2; i++)
        {
            const float w = largura_espacado(f, fs, l[i], esp); const ImVec2 c = P(320, 352 + i * 20);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.56f), cor(TITULO_APAGADO, a), l[i], esp, 0.6f * a);
        }
    }
    {   // BACK: a square button, and the right click
        const float h = anima(ImGui::GetID("opt_volta"), foco == 2 ? 1.0f : 0.0f, 18.0f);
        const ImVec2 m0 = P(OPT_VOLTA_X, OPT_VOLTA_Y);
        const ImVec2 r0(m0.x - OPT_VOLTA_W * sx, m0.y - OPT_VOLTA_H * s), r1(m0.x + OPT_VOLTA_W * sx, m0.y + OPT_VOLTA_H * s);
        d->AddRectFilled(r0, r1, cor(mistura(ImVec4(0.06f, 0.065f, 0.07f, 1), ImVec4(0.42f, 0.08f, 0.07f, 1), h), a));
        d->AddRect(r0, r1, cor(mistura(ImVec4(1, 1, 1, 0.16f), ACENTO_VIVO, h), a), 0, 0, fmaxf(1.0f, s * 0.8f));
        const float bs = 10.0f * s, be = 3.0f * s, bw = largura_espacado(f, bs, "BACK", be);
        titulo_texto(d, f, bs, ImVec2(m0.x - bw * 0.5f, m0.y - bs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, h), a), "BACK", be, 0);
        const char* t = tela == 4 ? "RIGHT CLICK  BACK" : "WHEEL  CHANGE     RIGHT CLICK  BACK";
        const float hs = 8.5f * s, he = 2.4f * s, w = largura_espacado(f, hs, t, he);
        const ImVec2 q = P(CARGA_X1, OPT_VOLTA_Y);
        titulo_texto(d, f, hs, ImVec2(q.x - w, q.y - hs * 0.5f), cor(APAGADO, a * 0.85f), t, he, 0);
    }
}
extern "C" void imgui_opt(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float s = ih / 480.0f, sx = iw / 640.0f;
    auto P = [&](float gx, float gy) { return ImVec2(ix + gx * sx, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    static float vis;
    { static int ultimo = -100; const int fc = ImGui::GetFrameCount(); if (fc - ultimo > 6) vis = 0; ultimo = fc; }
    vis = fminf(1.0f, vis + io.DeltaTime * 6.0f);
    // (and with the game's fade to black; RESTART's question dims the screen to 96 / 128 itself: that much is not a fade)
    const float esc = g_opt_tela == 6 ? fmaxf(0.0f, (g_gs_escuro - 0.76f) / 0.24f) : g_gs_escuro;
    const float a = vis * (1.0f - esc);
    if (g_opt_tela != 0 && g_opt_tela != 6)
    {
        opt_sub_desenha(d, f, s, sx, a, P);
        debug_areas(DBG_OPTIONS,ix,iy,iw,ih);
    ImGui::Render();
        ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
        return;
    }
    const bool costumes = g_opt_n == 3 && g_opt_ids[0] == OPT_BRUCE_ID;
    const unsigned toggle = __atomic_exchange_n(&g_costume_toggle, 0, __ATOMIC_ACQ_REL);
    if (toggle) {
        if ((toggle & 1) && costume_unlocked(0)) costume_bruce ^= 1;
        if ((toggle & 2) && costume_unlocked(1)) costume_fongling ^= 1;
        apply_costumes();
        g_f1_pendente = true;
        f1_salva_layout();
    }
    {   // heading
        const float fs = 15.0f * s, esp = 4.0f * s;
        const ImVec2 p = P(CARGA_X0, 44);
        d->AddRectFilled(ImVec2(p.x, p.y - fs * 0.45f), ImVec2(p.x + 3 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x + 11 * s, p.y - fs * 0.56f), cor(TEXTO, a), costumes ? "COSTUMES" : "OPTIONS", esp, 0.5f * a);
        d->AddRectFilled(P(CARGA_X0, 64), P(CARGA_X1, 64.0f + fmaxf(1.0f, 1.0f / s)), cor(ImVec4(1, 1, 1, 0.12f), a));
    }
    const float fs = 11.5f * s, esp = 2.8f * s;
    for (int i = 0; i < g_opt_n && i < 16; i++)
    {
        const int id = g_opt_ids[i];
        const float y = opt_linha_y(i, id);
        const float sel = anima(ImGui::GetID(opt_nome(id)), id == g_opt_atual ? 1.0f : 0.0f, 18.0f);
        const MenuBox box=menu_row(OPT_X0,OPT_X1,y,OPT_DY);
        const ImVec2 r0=P(box.x0,box.y0),r1=P(box.x1,box.y1);
        {   // a hairline above the first of the entries that leave (RESTART in play, else EXIT)
            bool tem12 = false; for (int k = 0; k < g_opt_n && k < 16; k++) if (g_opt_ids[k] == 12) tem12 = true;
            if (id == 12 || (id == 13 && !tem12)) d->AddRectFilled(P(OPT_X0, y - OPT_DY * 0.8f), P(OPT_X1, y - OPT_DY * 0.8f + fmaxf(1.0f, 1.0f / s)), cor(ImVec4(1, 1, 1, 0.08f), a));
        }
        if (sel > 0.01f)
        {
            d->AddRectFilled(r0, r1, cor(ImVec4(0.10f, 0.105f, 0.115f, 0.95f), a * sel));
            d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a * sel));
        }
        const ImVec4 tc = mistura(TITULO_APAGADO, TEXTO, sel);
        const ImVec2 c = P(OPT_X0 + 16, y);
        titulo_texto(d, f, fs, ImVec2(c.x, c.y - fs * 0.56f), cor(tc, a), opt_nome(id), esp, 0);
        if (opt_tem_valor(id))
        {   // the value between two arrows
            char pct[16]; if (id >= OPT_VOL_ID && id < OPT_KEYBINDS_ID) snprintf(pct, sizeof pct, "%d%%", opt_vol_le(id - OPT_VOL_ID));
            const char* v = id == OPT_BRUCE_ID ? (!costume_unlocked(0) ? "LOCKED" : costume_bruce ? "BLOODIED" : "ORIGINAL")
                          : id == OPT_FONG_ID ? (!costume_unlocked(1) ? "LOCKED" : costume_fongling ? "ZOMBIE" : "ORIGINAL")
                          : id >= OPT_VOL_ID ? pct : id == 8 ? (g_opt_som ? "MONO" : "STEREO") : id == 6 ? (g_opt_vib ? "ON" : "OFF") : (g_opt_leg ? "ON" : "OFF");
            const float xa = OPT_X1 - 150 + OPT_SETA_W * 0.5f, xb = OPT_X1 - OPT_SETA_W * 0.5f;
            const ImU32 sc = cor(mistura(ImVec4(0.40f, 0.40f, 0.39f, 1), ACENTO_VIVO, sel), a);
            opt_seta(d, P(xa, y), 3.6f * s, -1, sc);
            opt_seta(d, P(xb, y), 3.6f * s, 1, sc);
            const float w = largura_espacado(f, fs, v, esp), xm = (P(xa, y).x + P(xb, y).x) * 0.5f;
            titulo_texto(d, f, fs, ImVec2(xm - w * 0.5f, c.y - fs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, sel), a), v, esp, 0);
        }
        else if (id != 13 && id != OPT_COSTUME_BACK)
        {   // opens a screen of its own: a chevron
            const ImVec2 q = P(OPT_X1 - 16, y); const float r = 3.4f * s;
            d->AddLine(ImVec2(q.x - r * 0.5f, q.y - r), ImVec2(q.x + r * 0.5f, q.y), cor(tc, a * 0.8f), fmaxf(1.0f, 1.2f * s));
            d->AddLine(ImVec2(q.x + r * 0.5f, q.y), ImVec2(q.x - r * 0.5f, q.y + r), cor(tc, a * 0.8f), fmaxf(1.0f, 1.2f * s));
        }
    }
    {   // footer
        const float hs = 9.5f * s, he = 2.6f * s;
        const char* t = costumes ? "ARROWS  CHANGE     ENTER  SELECT     ESC  BACK" : g_opt_tela == 6 ? "LEFT CLICK  CONFIRM     WHEEL  YES / NO     RIGHT CLICK  CANCEL"
                        : g_titulo_estado == 26 ? "ENTER  SELECT     ARROWS  CHANGE     TAB  KEYBINDS     ESC  BACK"
                        : "LEFT CLICK  SELECT     ARROWS  CHANGE     WHEEL  MOVE     RIGHT CLICK  BACK";
        const float w = largura_espacado(f, hs, t, he);
        const ImVec2 c = P(320, 448);
        titulo_texto(d, f, hs, ImVec2(c.x - w * 0.5f, c.y - hs * 0.5f), cor(APAGADO, a * 0.85f), t, he, 0);
    }
    if (g_opt_tela == 6)
    {   // RESTART's question: the list stays behind, dimmed; a box with the question and YES / NO
        d->AddRectFilled(P(CARGA_X0 - 6, 70), P(CARGA_X1 + 6, 420), cor(ImVec4(0.02f, 0.022f, 0.025f, 0.78f), a));
        const ImVec2 b0 = P(OPT_PERG_X0, OPT_PERG_Y0), b1 = P(OPT_PERG_X1, OPT_PERG_Y1);
        d->AddRectFilled(b0, b1, cor(ImVec4(0.055f, 0.06f, 0.065f, 0.98f), a));
        d->AddRect(b0, b1, cor(ImVec4(1, 1, 1, 0.14f), a), 0, 0, fmaxf(1.0f, s * 0.8f));
        d->AddRectFilled(b0, ImVec2(b0.x + 3 * s, b1.y), cor(ACENTO_VIVO, a));
        {
            const float hs = 9.0f * s, he = 2.6f * s; const char* h = "RESTART";
            titulo_texto(d, f, hs, ImVec2(P(OPT_PERG_X0 + 16, 0).x, P(0, OPT_PERG_Y0 + 18).y - hs * 0.5f), cor(APAGADO, a), h, he, 0);
        }
        static const char* linhas[2] = { "QUIT THE GAME AND GO BACK", "TO THE TITLE SCREEN?" };
        for (int k = 0; k < 2; k++)
        {
            const float fs = 12.5f * s, esp = 3.0f * s, w = largura_espacado(f, fs, linhas[k], esp);
            const ImVec2 c = P(320, OPT_PERG_Y0 + 46 + k * 22);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.55f), cor(TEXTO, a), linhas[k], esp, 0);
        }
        static const char* nomes[2] = { "YES", "NO" };
        for (int v = 0; v < 2; v++)
        {
            const float sel = anima(ImGui::GetID(v ? "opt_nao" : "opt_sim"), g_opt_perg == v ? 1.0f : 0.0f, 18.0f);
            const ImVec2 m0 = P(v ? CARGA_NAO_X : CARGA_SIM_X, OPT_PERG_BOTAO_Y);
            const MenuBox answer=menu_answer(!v,OPT_PERG_BOTAO_Y);
                const ImVec2 r0=P(answer.x0,answer.y0),r1=P(answer.x1,answer.y1);
            d->AddRectFilled(r0, r1, cor(mistura(ImVec4(0.06f, 0.065f, 0.07f, 1), ImVec4(0.42f, 0.08f, 0.07f, 1), sel), a));
            d->AddRect(r0, r1, cor(mistura(ImVec4(1, 1, 1, 0.16f), ACENTO_VIVO, sel), a), 0, 0, fmaxf(1.0f, s * 0.8f));
            const float bs = 10.5f * s, be = 3.0f * s, bw = largura_espacado(f, bs, nomes[v], be);
            titulo_texto(d, f, bs, ImVec2(m0.x - bw * 0.5f, m0.y - bs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, sel), a), nomes[v], be, 0);
        }
    }
    debug_areas(DBG_OPTIONS,ix,iy,iw,ih);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
static int g_bind_captura = -1;
static int g_bind_foco;
static bool g_bind_rolar;
static const char* g_bind_erro;

extern "C" void imgui_keybinds_reinicia()
{
    g_bind_captura = -1;
    g_bind_erro = nullptr;
}

extern "C" int imgui_keybinds_tecla(unsigned tecla)
{
#ifndef MENU_TESTE
    if (g_bind_captura < 0)
    {
        if (tecla == VK_UP || tecla == VK_DOWN)
        {
            g_bind_foco = (g_bind_foco + PC_N + (tecla == VK_UP ? -1 : 1)) % PC_N;
            g_bind_rolar = true;
        }
        else if (tecla == VK_RETURN) g_bind_captura = g_bind_foco;
        else if (tecla == VK_DELETE) pc_bind_muda(g_bind_foco, 0);
        else return 0;
        return 1;
    }
    if (tecla == VK_ESCAPE) imgui_keybinds_reinicia();
    else
    {
        const int resultado = pc_bind_muda(g_bind_captura, tecla);
        if (resultado > 0) imgui_keybinds_reinicia();
        else g_bind_erro = resultado < 0 ? "That key is already assigned. Choose another key."
                                       : "That key is reserved. Choose another key.";
    }
    return 1;
#else
    (void)tecla;
    return 0;
#endif
}

static void nome_da_tecla(unsigned vk, char* buf, int tamanho)
{
    if (!vk) { snprintf(buf, tamanho, "Unbound"); return; }
#ifndef MENU_TESTE
    wchar_t nome[48];
    const unsigned scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    const LONG info = (LONG)((scan & 0xff) << 16 | (scan & 0xff00 ? 1u << 24 : 0));
    if (scan && GetKeyNameTextW(info, nome, IM_ARRAYSIZE(nome)) &&
        WideCharToMultiByte(CP_UTF8, 0, nome, -1, buf, tamanho, NULL, NULL)) return;
#endif
    snprintf(buf, tamanho, "Key %u", vk);
}

extern "C" int imgui_keybinds_wndproc(void* hwnd, unsigned msg, unsigned long long wp, long long lp)
{
#ifndef MENU_TESTE
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
        msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP)
    {
        // Click messages carry the position even when Windows has not sent a move.
        ImGui::GetIO().AddMousePosEvent((float)(short)LOWORD(lp), (float)(short)HIWORD(lp));
    }
#endif
    return imgui_wndproc(hwnd, msg, wp, lp);
}

extern "C" void imgui_keybinds(int w, int h)
{
    if (!g_ok || w < 320 || h < 240) return;

    ImGuiIO& io = ImGui::GetIO();
    const ImGuiConfigFlags config_flags = io.ConfigFlags;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplOpenGL2_NewFrame();
#ifndef MENU_TESTE
    ImGui_ImplWin32_NewFrame();
#else
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DeltaTime = 1.0f / 60;
#endif
    const float largura = io.DisplaySize.x;
    const float altura = io.DisplaySize.y;
    if (largura <= 0 || altura <= 0)
    {
        io.ConfigFlags = config_flags;
        return;
    }
    // Match Win32 client coordinates even when the presenter uses a different framebuffer size.
    const ImVec2 escala_anterior = io.DisplayFramebufferScale;
    io.DisplayFramebufferScale = ImVec2(w / largura, h / altura);
    ImGui::NewFrame();

    const float s = fminf(2.4f, fmaxf(0.65f, fminf(largura / 1050.0f, altura / 720.0f)));
    const float margem = fminf(60 * s, largura * 0.065f);
    const float painel_w = fminf(806 * s, largura - 2 * margem);
    const float painel_x = (largura - painel_w) * 0.5f;
    const float painel_y = 101 * s;
    const float rodape_y = altura - 62 * s;
    bool aberto = true;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    auto* fonte = g_hud_font ? g_hud_font : g_ui_semi ? g_ui_semi : ImGui::GetFont();
    ImGui::PushFont(fonte, 18.5f * s / ImGui::GetStyle().FontScaleDpi);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * s, 4 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(15 * s, 3.5f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.22f, 0.23f, 0.24f, 1));
    ImGui::PushStyleColor(ImGuiCol_TableBorderLight, ImVec4(0.15f, 0.16f, 0.17f, 1));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.11f, 0.12f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.32f, 0.12f, 0.12f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ACENTO);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.24f, 0.13f, 0.13f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.31f, 0.14f, 0.14f, 1));
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##OptionsKeybinds", nullptr, flags))
    {
        ImDrawList* d = ImGui::GetWindowDrawList();
        const ImU32 linha = IM_COL32(255, 255, 255, 25);
        d->AddRectFilledMultiColor(ImVec2(0, 0), io.DisplaySize,
                                  IM_COL32(20, 22, 24, 255), IM_COL32(20, 22, 24, 255),
                                  IM_COL32(8, 9, 10, 255), IM_COL32(8, 9, 10, 255));
        d->AddRectFilled(ImVec2(margem, 42 * s), ImVec2(margem + 3 * s, 62 * s), cor(ACENTO_VIVO));
        espacado(d, fonte, 23 * s, ImVec2(margem + 15 * s, 37 * s),
                 cor(TEXTO), "KEYBINDS", 4.5f * s);
        d->AddLine(ImVec2(margem, 76 * s), ImVec2(largura - margem, 76 * s), linha);

        d->AddRectFilled(ImVec2(painel_x, painel_y), ImVec2(painel_x + painel_w, rodape_y - 14 * s),
                         IM_COL32(17, 18, 20, 255));
        d->AddRect(ImVec2(painel_x, painel_y), ImVec2(painel_x + painel_w, rodape_y - 14 * s), linha);
        ImGui::SetCursorScreenPos(ImVec2(painel_x + 1, painel_y + 1));
        if (ImGui::BeginChild("##bindings", ImVec2(painel_w - 2, rodape_y - painel_y - 15 * s)))
        {
            static const char* const acoes[PC_N] = {
                "Move forward", "Move backward", "Move left", "Move right", "Aim", "Fire",
                "Reload", "Interact / confirm", "Quick turn", "Run", "Map", "Inventory / pause"
            };
            const auto tabela = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH |
                                ImGuiTableFlags_PadOuterX;
            if (ImGui::BeginTable("##actions", 3, tabela))
            {
                ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 0.60f);
                ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthStretch, 0.26f);
                ImGui::TableSetupColumn("Clear", ImGuiTableColumnFlags_WidthStretch, 0.14f);
                ImGui::TableNextRow(ImGuiTableRowFlags_Headers, 28 * s);
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(26, 28, 30, 255));
                ImGui::TableNextColumn();
                {
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    espacado(ImGui::GetWindowDrawList(), fonte, 13 * s, ImVec2(p.x, p.y + 5 * s),
                             cor(F1_SECUNDARIO), "ACTION", 1.9f * s);
                    ImGui::Dummy(ImVec2(0, 18 * s));
                }
                ImGui::TableNextColumn();
                {
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    const float tw = largura_espacado(fonte, 13 * s, "BINDING", 1.9f * s);
                    const float dx = (ImGui::GetContentRegionAvail().x - tw) * 0.5f;
                    espacado(ImGui::GetWindowDrawList(), fonte, 13 * s, ImVec2(p.x + dx, p.y + 5 * s),
                             cor(F1_SECUNDARIO), "BINDING", 1.9f * s);
                    ImGui::Dummy(ImVec2(0, 18 * s));
                }
                unsigned por_botao[PC_MOUSE_BUTTONS];
                pc_bind_mouse(por_botao);
                for (int a = 0; a < PC_N; ++a)
                {
                    ImGui::PushID(a);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (g_bind_foco == a)
                    {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(36, 29, 29, 255));
                        const ImVec2 r = ImGui::GetCursorScreenPos();
                        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(r.x - 8 * s, r.y),
                            ImVec2(r.x - 5 * s, r.y + ImGui::GetFrameHeight()), cor(ACENTO_VIVO));
                    }
                    ImGui::AlignTextToFramePadding();
                    bool captura = ImGui::Selectable(acoes[a], false, 0, ImVec2(0, ImGui::GetFrameHeight()));
                    ImGui::TableNextColumn();
                    const int vk = pc_bind_le(a);
                    static const char* const botoes[PC_MOUSE_BUTTONS] = {
                        "MOUSE1", "MOUSE2", "MOUSE3", "MOUSE4/5"
                    };
                    char tecla[160] = {};
                    if (vk) nome_da_tecla(vk, tecla, sizeof tecla);
                    for (int i = 0; i < PC_MOUSE_BUTTONS; ++i)
                    {
                        if (!(por_botao[i] & (1u << a))) continue;
                        const size_t usado = strlen(tecla);
                        snprintf(tecla + usado, sizeof tecla - usado, "%s%s", usado ? " / " : "", botoes[i]);
                    }
                    if (!tecla[0]) nome_da_tecla(0, tecla, sizeof tecla);
                    if (g_bind_captura == a) ImGui::PushStyleColor(ImGuiCol_Border, ACENTO_VIVO);
                    captura |= ImGui::Button(g_bind_captura == a ? "Press a key..." : tecla, ImVec2(-FLT_MIN, 0));
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                        ImGui::SetTooltip("Assign a keyboard shortcut");
                    if (g_bind_captura == a) ImGui::PopStyleColor();
                    if (captura)
                    {
                        g_bind_foco = g_bind_captura = a;
                        g_bind_erro = nullptr;
                        ui_som(1);
                    }
                    if (g_bind_rolar && g_bind_foco == a)
                    {
                        ImGui::SetScrollHereY();
                        g_bind_rolar = false;
                    }
                    ImGui::TableNextColumn();
                    ImGui::BeginDisabled(!vk && g_bind_captura != a);
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                    ImGui::PushStyleColor(ImGuiCol_Text, F1_SECUNDARIO);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
                    const bool limpar = ImGui::Button("Clear", ImVec2(-FLT_MIN, 0));
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor(2);
                    if (limpar)
                    {
                        pc_bind_muda(a, 0);
                        g_bind_foco = a;
                        imgui_keybinds_reinicia();
                        ui_som(2);
                    }
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();

        ImGui::SetCursorScreenPos(ImVec2(painel_x, rodape_y));
        if (ImGui::Button("Restore defaults"))
        {
            pc_bind_restaura();
            imgui_keybinds_reinicia();
            ui_som(1);
        }
        const float voltar_w = ImGui::CalcTextSize("Back to Options").x + 24 * s;
        ImGui::SetCursorScreenPos(ImVec2(painel_x + painel_w - voltar_w, rodape_y));
        if (ImGui::Button("Back to Options", ImVec2(voltar_w, 0))) aberto = false;

        const char* status = g_bind_erro ? g_bind_erro : g_bind_captura >= 0 ?
            "Press the new key. Esc cancels." : "Select an action to assign a keyboard shortcut.";
        const float fs = 14 * s;
        const float tw = fonte->CalcTextSizeA(fs, FLT_MAX, 0, status).x;
        d->AddText(fonte, fs, ImVec2((largura - tw) * 0.5f, rodape_y + 35 * s),
                   cor(g_bind_erro ? ACENTO_VIVO : F1_SECUNDARIO), status);

        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            if (g_bind_captura >= 0) imgui_keybinds_reinicia();
            else aberto = false;
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(7);
    ImGui::PopStyleVar(5);
    ImGui::PopFont();
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
    io.DisplayFramebufferScale = escala_anterior;
    io.ConfigFlags = config_flags;
    if (!aberto) menu_keybinds_fecha();
}

// ---- the inventory's ITEM page: headings, Menu Select, the cursor (icons, counts and text are the game's) ----
volatile int g_inv_mouse = -1;
extern "C" void imgui_inv(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float s = ih / 480.0f, sx = iw / 640.0f;
    auto P = [&](float gx, float gy) { return ImVec2(ix + gx * sx, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    static float vis;
    { static int ultimo = -100; const int fc = ImGui::GetFrameCount(); if (fc - ultimo > 6) vis = 0; ultimo = fc; }
    vis = fminf(1.0f, vis + io.DeltaTime * 6.0f);
    const float a = vis * (1.0f - g_gs_escuro);   // (and with the game's fade to black)
    const int foco = g_inv_foco, col = g_inv_col, rato = g_inv_mouse, pagina = g_inv_pagina;
    const float lw = fmaxf(1.0f, 1.0f * s);
    {   // the page's title, above the frame
        const float fs = 13.0f * s, esp = 4.0f * s;
        const float w = largura_espacado(f, fs, "INVENTORY", esp);   // on the right (the FPS readout sits top left)
        const ImVec2 p = P(621, 19);
        d->AddRectFilled(ImVec2(p.x - w - 10 * s, p.y - fs * 0.45f), ImVec2(p.x - w - 7 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x - w, p.y - fs * 0.56f), cor(TEXTO, a), "INVENTORY", esp, 0.5f * a);
    }
    auto cabeca = [&](float x0, float x1, float y, const char* t, float acende, bool centro)
    {   // a small spaced heading; lit = white with a red underline
        const float hs = 8.5f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
        const float x = centro ? (P(x0, y).x + P(x1, y).x - w) * 0.5f : P(x0, y).x;
        const ImVec2 q(x, P(x0, y).y);
        titulo_texto(d, f, hs, ImVec2(q.x, q.y - hs * 0.5f), cor(mistura(TITULO_APAGADO, TEXTO, acende), a), t, he, 0.5f * a);
        if (acende > 0.01f) d->AddRectFilled(ImVec2(q.x, q.y + hs * 0.75f), ImVec2(q.x + w * acende, q.y + hs * 0.75f + fmaxf(1.0f, 1.2f * s)), cor(ACENTO_VIVO, a * acende));
    };
    static const char* nomes_col[3] = { "WEAPONS", "AMMO", "ITEMS" };
    char municao[24]; snprintf(municao, sizeof municao, "AMMO  %d / 6", g_inv_n[1] > 3 ? g_inv_n[1] - 3 : 0);   // boxes carried (the game's limit: 6)
    const char* rotulos[3] = { nomes_col[0], municao, nomes_col[2] };
    if (pagina == 0)
    {
        for (int c = 0; c < 3; c++)
            cabeca(inv_col_x0[c], inv_col_x1[c], 58, rotulos[c], anima(ImGui::GetID(nomes_col[c]), foco == 1 && col == c + 1 ? 1.0f : 0.0f, 16.0f), true);
        cabeca(432, 612, 64, "EQUIPMENT", 0, true);
        cabeca(438, 605, 181, "STATUS", 0, true);
    }
    cabeca(40, 420, 357, "INFORMATION", 0, false);
    cabeca(26, 111, 64, "MENU", anima(ImGui::GetID("inv_menu_h"), foco == 0 ? 1.0f : 0.0f, 16.0f), true);
    {   // Menu Select
        static const char* nomes[5] = { "ITEM", "MAP", "FILE", "OPTION", "EXIT" };
        const float fs = 10.5f * s, esp = 2.8f * s;
        for (int i = 0; i < 5; i++)
        {
            const float yc = INV_MENU_Y0 + INV_MENU_DY * (i + 0.5f);
            const bool atual = foco == 0 ? g_inv_menu == i : i == pagina;
            const float sel = anima(ImGui::GetID(nomes[i]), atual ? (foco == 0 ? 1.0f : 0.55f) : (rato == i ? 0.35f : 0.0f), 18.0f);
            const MenuBox box=inventory_row(i);
            const ImVec2 r0=P(box.x0,box.y0),r1=P(box.x1,box.y1);
            if (sel > 0.01f)
            {
                d->AddRectFilled(r0, r1, cor(ImVec4(0.12f, 0.125f, 0.135f, 0.95f), a * sel));
                if (atual) d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a * sel));
            }
            const float w = largura_espacado(f, fs, nomes[i], esp);
            const ImVec2 c = P((INV_MENU_X0 + INV_MENU_X1) * 0.5f, yc);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, fminf(1.0f, sel * 1.4f)), a), nomes[i], esp, 0);
        }
    }
    auto celula = [&](int c, int r, ImVec2& r0, ImVec2& r1)
    {
        const MenuBox b=inventory_cell(c,r);
        r0=P(b.x0,b.y0);r1=P(b.x1,b.y1);
    };
    if (pagina == 1 || pagina == 2)
    {   // MAP / FILE: the page's heading, the floors (the game's labels, lit and clickable), the arrows and the open button
        const bool mapa = pagina == 1;
        const int sel = g_inv_vsel, topo = g_inv_vtopo, base = g_inv_vbase, n = g_inv_vn;
        cabeca(INV_VISTA_X0 + 4, 400, 58, mapa ? "MAP" : "FILES", anima(ImGui::GetID("inv_vista_h"), foco == 1 ? 1.0f : 0.0f, 16.0f), false);
        if (!mapa && n > 0)
        {   // which file of how many (the ring: up = toward the top id, the newest)
            int u = -1; for (int i = 0; i < 8 && i < n; i++) if (g_inv_vanel[i] == topo) { u = i; break; }
            if (u >= 0)
            {
                char t[32]; snprintf(t, sizeof t, "%d / %d", n - u, n);
                const float hs = 8.5f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
                const ImVec2 q = P(INV_VISTA_X1 - 4, 58);
                titulo_texto(d, f, hs, ImVec2(q.x - w, q.y - hs * 0.5f), cor(APAGADO, a), t, he, 0);
            }
        }
        if (mapa)
        {
            cabeca(INV_PISO_X0, INV_PISO_X1, 186, "FLOOR", 0, true);
            const int np = g_inv_pisos_n;
            for (int i = 0; i < np && i < 8; i++)
            {
                const int id = inv_piso_id(i, np);
                const float y = g_inv_pisos_y[i];
                const ImVec2 r0 = P(INV_PISO_X0, y - 4), r1 = P(INV_PISO_X1, y + 21);
                const float k = anima(ImGui::GetID(0x6000 + i), id == sel ? 1.0f : (rato == (0x100 | (id & 0xFF)) ? 0.4f : 0.0f), 18.0f);
                if (k > 0.01f) d->AddRectFilled(r0, r1, cor(ImVec4(1, 1, 1, 0.06f), a * k));
                if (id == sel) d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a * k));
                else if (rato == (0x100 | (id & 0xFF))) d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, 0.25f), a), 0, 0, lw);
            }
        }
        auto seta = [&](float y, bool cima, bool pode, bool sobre)
        {
            const ImVec2 c = P(INV_SETA_X, y);
            const float h = 5.5f * s, w = 9.0f * s;
            const float k = pode ? (sobre ? 1.0f : 0.6f) : 0.15f;
            if (sobre && pode) d->AddRect(P(INV_SETA_X - 18, y - 11), P(INV_SETA_X + 18, y + 11), cor(ImVec4(1, 1, 1, 0.22f), a), 0, 0, lw);
            if (cima) d->AddTriangleFilled(ImVec2(c.x - w, c.y + h), ImVec2(c.x + w, c.y + h), ImVec2(c.x, c.y - h), cor(mistura(APAGADO, TEXTO, k), a * (0.35f + 0.65f * k)));
            else d->AddTriangleFilled(ImVec2(c.x - w, c.y - h), ImVec2(c.x + w, c.y - h), ImVec2(c.x, c.y + h), cor(mistura(APAGADO, TEXTO, k), a * (0.35f + 0.65f * k)));
        };
        if (n > 1)
        {
            seta(INV_SETA_CIMA_Y, true, sel != topo, rato == INV_V_CIMA);
            seta(INV_SETA_BAIXO_Y, false, sel != base, rato == INV_V_BAIXO);
        }
        {   // the open button: the floor's detailed map / read the file (the game's decide)
            const char* t = mapa ? "VIEW MAP" : "READ";
            const ImVec2 r0 = P(INV_BOTAO_X0, INV_BOTAO_Y0), r1 = P(INV_BOTAO_X1, INV_BOTAO_Y1);
            const float k = anima(ImGui::GetID("inv_abre"), rato == INV_V_ABRE ? 1.0f : 0.0f, 18.0f);
            d->AddRectFilled(r0, r1, cor(ImVec4(0.10f + 0.05f * k, 0.105f + 0.05f * k, 0.115f + 0.05f * k, 0.95f), a));
            d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, 0.12f + 0.2f * k), a), 0, 0, lw);
            d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a));
            const float fs = 8.5f * s, esp = 2.6f * s, w = largura_espacado(f, fs, t, esp);
            const ImVec2 c = P((INV_BOTAO_X0 + INV_BOTAO_X1) * 0.5f + 1.5f, (INV_BOTAO_Y0 + INV_BOTAO_Y1) * 0.5f);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, 0.6f + 0.4f * k), a), t, esp, 0);
        }
    }
    if (pagina == 0 && rato >= 0x100)
    {   // the cell under the pointer
        const int c = (rato >> 8) - 1, r = rato & 0xFF;
        if (c >= 0 && c < 3 && !(foco == 1 && c + 1 == col && r == 0) && g_inv_anel[c][r] >= 0)
        {
            ImVec2 r0, r1; celula(c, r, r0, r1);
            d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, 0.22f), a), 0, 0, lw);
        }
    }
    if (pagina == 0 && foco == 1 && col >= 1 && col <= 3)
    {   // The selected entry stays on row 0 as the list scrolls.
        ImVec2 r0, r1; celula(col - 1, 0, r0, r1);
        const float k = anima(ImGui::GetID("inv_cursor"), 1.0f, 10.0f);
        const ImVec4 copper(0.82f, 0.52f, 0.23f, 1.0f);
        d->AddRectFilled(r0, r1, cor(ImVec4(copper.x, copper.y, copper.z, 0.075f), a * k), 2 * s);
        d->AddRect(r0, r1, cor(copper, a * k * 0.45f), 2 * s, lw);
        const float arm = 8 * s, weight = fmaxf(1.35f, 1.65f * s);
        for (int i = 0; i < 4; i++) {
            const float dx = (i & 1) ? -1.0f : 1.0f;
            const float dy = (i & 2) ? -1.0f : 1.0f;
            const float x = (i & 1) ? r1.x : r0.x;
            const float y = (i & 2) ? r1.y : r0.y;
            const ImVec2 points[] = { ImVec2(x + dx * arm, y), ImVec2(x, y), ImVec2(x, y + dy * arm) };
            d->AddPolyline(points, 3, cor(TEXTO, a * k), weight);
        }
    }
    {   // footer: what the mouse does here
        const float hs = 8.5f * s, he = 2.4f * s;
        const char* t = foco == 0 ? "LEFT CLICK  OPEN     WHEEL  MOVE     RIGHT CLICK  CLOSE"
                      : pagina == 1 ? "LEFT CLICK  FLOOR / VIEW MAP     WHEEL  FLOOR     RIGHT CLICK  BACK"
                      : pagina == 2 ? "LEFT CLICK  READ     WHEEL  BROWSE     RIGHT CLICK  BACK"
                                    : "LEFT CLICK  SELECT     CLICK THE FRAMED ENTRY  USE / EQUIP     WHEEL  SCROLL     RIGHT CLICK  BACK";
        const float w = largura_espacado(f, hs, t, he);
        const ImVec2 c = P(320, 470);
        titulo_texto(d, f, hs, ImVec2(c.x - w * 0.5f, c.y - hs * 0.5f), cor(APAGADO, a * 0.85f), t, he, 0);
    }
    debug_areas(DBG_INVENTORY,ix,iy,iw,ih);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
// ---- GET ITEM (picking an item up): the page's title, Menu Select (ITEM lit, as the inventory's page behind it),
// INFORMATION, LIMIT for ammo, a frame on the chosen YES / NO and the footer. The panels are gs_gl.c's; the item's
// model, the message and YES / NO are the game's (mods.c pega_*) ----
extern "C" void imgui_pega(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float s = ih / 480.0f, sx = iw / 640.0f;
    auto P = [&](float gx, float gy) { return ImVec2(ix + gx * sx, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    static float vis;
    { static int ultimo = -100; const int fc = ImGui::GetFrameCount(); if (fc - ultimo > 6) vis = 0; ultimo = fc; }
    vis = fminf(1.0f, vis + io.DeltaTime * 6.0f);
    const float a = vis * (1.0f - g_gs_escuro);
    const float lw = fmaxf(1.0f, 1.0f * s);
    {   // the page's title, above the frame, on the right (as INVENTORY)
        const float fs = 13.0f * s, esp = 4.0f * s;
        const float w = largura_espacado(f, fs, "GET ITEM", esp);
        const ImVec2 p = P(621, 19);
        d->AddRectFilled(ImVec2(p.x - w - 10 * s, p.y - fs * 0.45f), ImVec2(p.x - w - 7 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x - w, p.y - fs * 0.56f), cor(TEXTO, a), "GET ITEM", esp, 0.5f * a);
    }
    auto cabeca = [&](float x0, float x1, float y, const char* t, bool centro, bool direita)
    {
        const float hs = 8.5f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
        const float x = centro ? (P(x0, y).x + P(x1, y).x - w) * 0.5f : direita ? P(x1, y).x - w : P(x0, y).x;
        titulo_texto(d, f, hs, ImVec2(x, P(x0, y).y - hs * 0.5f), cor(TITULO_APAGADO, a), t, he, 0.5f * a);
    };
    cabeca(26, 111, 64, "MENU", true, false);
    cabeca(40, 420, 357, "INFORMATION", false, false);
    {   // Menu Select: only shown (the inventory's ITEM page is behind this screen)
        static const char* nomes[5] = { "ITEM", "MAP", "FILE", "OPTION", "EXIT" };
        const float fs = 10.5f * s, esp = 2.8f * s;
        for (int i = 0; i < 5; i++)
        {
            const float yc = INV_MENU_Y0 + INV_MENU_DY * (i + 0.5f);
            const MenuBox box=inventory_row(i);
            const ImVec2 r0=P(box.x0,box.y0),r1=P(box.x1,box.y1);
            if (i == 0)
            {
                d->AddRectFilled(r0, r1, cor(ImVec4(0.12f, 0.125f, 0.135f, 0.95f), a * 0.55f));
                d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a * 0.55f));
            }
            const float w = largura_espacado(f, fs, nomes[i], esp);
            const ImVec2 c = P((INV_MENU_X0 + INV_MENU_X1) * 0.5f, yc);
            titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, i == 0 ? 0.77f : 0.0f), a), nomes[i], esp, 0);
        }
    }
    extern unsigned long g_vsync_count;
    if (g_vsync_count - g_pega_limite_v <= 4)
    {   // ammo: the boxes carried, of the six the game allows
        char t[24]; snprintf(t, sizeof t, "LIMIT  %d / 6", g_pega_caixas < 0 ? 0 : g_pega_caixas > 6 ? 6 : g_pega_caixas);
        cabeca(440, 612, 357, t, false, true);
    }
    const int pergunta = pega_pergunta();
    if (pergunta && g_pega_ret_ok)
    {   // YES / NO: the chosen one framed with the red edge, the one under the pointer outlined
        for (int k = 0; k < 2; k++)
        {
            const ImVec2 r0 = P(g_pega_ret[k][0] - 4, g_pega_ret[k][1] - 3), r1 = P(g_pega_ret[k][2] + 3, g_pega_ret[k][3] + 3);   // (clear of the "/")
            const bool atual = (g_pega_sim ? 1 : 0) == k;
            const float sel = anima(ImGui::GetID(k ? "pega_sim" : "pega_nao"), atual ? 1.0f : 0.0f, 18.0f);
            if (sel > 0.01f)
            {
                d->AddRectFilled(r0, r1, cor(ImVec4(1, 1, 1, 0.05f), a * sel));
                d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, 0.22f), a * sel), 0, 0, lw);
                d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a * sel));
            }
            else if (g_pega_mouse == k) d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, 0.22f), a), 0, 0, lw);
        }
    }
    {   // footer: what the mouse does here
        const float hs = 8.5f * s, he = 2.4f * s;
        const char* t = pergunta ? "LEFT CLICK  CONFIRM     WHEEL  YES / NO     RIGHT CLICK  CANCEL" : "LEFT CLICK  CONTINUE";
        const float w = largura_espacado(f, hs, t, he);
        const ImVec2 c = P(320, 470);
        titulo_texto(d, f, hs, ImVec2(c.x - w * 0.5f, c.y - hs * 0.5f), cor(APAGADO, a * 0.85f), t, he, 0);
    }
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
// ---- the detailed floor map and the file reader: heading, BACK, side arrows, page count (the map, the markers,
// the file model and its text are the game's) ----
volatile int g_vista_mouse = -1;
extern "C" void imgui_vista(int W, int H, float ix, float iy, float iw, float ih)
{
    if (!g_ok || W < 320 || H < 240 || iw <= 0 || ih <= 0) return;
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    const float s = ih / 480.0f, sx = iw / 640.0f;
    auto P = [&](float gx, float gy) { return ImVec2(ix + gx * sx, iy + gy * s); };
    ImFont* f = g_hud_font ? g_hud_font : (g_ui_semi ? g_ui_semi : ImGui::GetFont());
    static float vis;
    { static int ultimo = -100; const int fc = ImGui::GetFrameCount(); if (fc - ultimo > 6) vis = 0; ultimo = fc; }
    vis = fminf(1.0f, vis + io.DeltaTime * 6.0f);
    const float a = vis, lw = fmaxf(1.0f, 1.0f * s);
    const int mapa = mv_visivel(), rato = g_vista_mouse;
    {   // heading, top left
        const char* t = mapa ? "FLOOR MAP" : "FILE";
        const float fs = 13.0f * s, esp = 4.0f * s;
        const float w = largura_espacado(f, fs, t, esp);   // right of centre (the FPS readout sits top left)
        const ImVec2 p = P(544, 19);
        d->AddRectFilled(ImVec2(p.x - w - 10 * s, p.y - fs * 0.45f), ImVec2(p.x - w - 7 * s, p.y + fs * 0.45f), cor(ACENTO_VIVO, a));
        titulo_texto(d, f, fs, ImVec2(p.x - w, p.y - fs * 0.56f), cor(TEXTO, a), t, esp, 0.5f * a);
    }
    if (!mapa && g_fv_max >= 0)
    {   // which page of how many
        char t[32]; snprintf(t, sizeof t, "PAGE  %d / %d", g_fv_pag + 1, g_fv_max + 1);
        const float hs = 8.5f * s, he = 2.6f * s, w = largura_espacado(f, hs, t, he);
        const ImVec2 q = P(320, 20);
        titulo_texto(d, f, hs, ImVec2(q.x - w * 0.5f, q.y - hs * 0.5f), cor(APAGADO, a), t, he, 0);
    }
    {   // BACK, top right
        const ImVec2 r0=P(viewer_back.x0,viewer_back.y0), r1=P(viewer_back.x1,viewer_back.y1);
        const float k = anima(ImGui::GetID("vista_volta"), rato == VISTA_VOLTA ? 1.0f : 0.0f, 18.0f);
        d->AddRectFilled(r0, r1, cor(ImVec4(0.10f + 0.05f * k, 0.105f + 0.05f * k, 0.115f + 0.05f * k, 0.95f), a));
        d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, 0.12f + 0.2f * k), a), 0, 0, lw);
        d->AddRectFilled(r0, ImVec2(r0.x + 3 * s, r1.y), cor(ACENTO_VIVO, a));
        const float fs = 8.5f * s, esp = 2.6f * s, w = largura_espacado(f, fs, "BACK", esp);
        const ImVec2 c = P(593.5f, 19);
        titulo_texto(d, f, fs, ImVec2(c.x - w * 0.5f, c.y - fs * 0.56f), cor(mistura(TITULO_APAGADO, TEXTO, 0.6f + 0.4f * k), a), "BACK", esp, 0);
    }
    for (int dir = VISTA_ESQ; dir <= VISTA_BAIXO; dir++)
    {   // the side arrows: the map shows them where it can still move, the reader always (right = next / close)
        bool mostra, pode;
        if (mapa)
        {
            const bool eixo = dir <= VISTA_DIR ? g_mv_x0 < g_mv_x1 : g_mv_y0 < g_mv_y1;
            mostra = eixo; pode = mv_pode(dir);
        }
        else { mostra = dir <= VISTA_DIR; pode = dir == VISTA_DIR || g_fv_pag > 0; }
        if (!mostra) continue;
        float gx, gy; vista_seta_pos(mapa, dir, &gx, &gy);
        const ImVec2 c = P(gx, gy);
        const bool sobre = rato == dir && pode;
        const float k = anima(ImGui::GetID(0x7000 + dir), sobre ? 1.0f : 0.0f, 18.0f);
        const MenuBox box=viewer_arrow(mapa,dir);
        const ImVec2 r0=P(box.x0,box.y0),r1=P(box.x1,box.y1);
        d->AddRectFilled(r0, r1, cor(ImVec4(0.08f + 0.06f * k, 0.085f + 0.06f * k, 0.095f + 0.06f * k, pode ? 0.9f : 0.5f), a));
        d->AddRect(r0, r1, cor(ImVec4(1, 1, 1, pode ? 0.12f + 0.25f * k : 0.05f), a), 0, 0, lw);
        const float h = 6.0f * s, w = 4.5f * s;
        const ImU32 cc = cor(mistura(APAGADO, TEXTO, pode ? 0.5f + 0.5f * k : 0.0f), a * (pode ? 1.0f : 0.35f));
        if (dir == VISTA_ESQ) d->AddTriangleFilled(ImVec2(c.x + w, c.y - h), ImVec2(c.x + w, c.y + h), ImVec2(c.x - w, c.y), cc);
        else if (dir == VISTA_DIR) d->AddTriangleFilled(ImVec2(c.x - w, c.y - h), ImVec2(c.x + w, c.y), ImVec2(c.x - w, c.y + h), cc);
        else if (dir == VISTA_CIMA) d->AddTriangleFilled(ImVec2(c.x - h, c.y + w), ImVec2(c.x + h, c.y + w), ImVec2(c.x, c.y - w), cc);
        else d->AddTriangleFilled(ImVec2(c.x - h, c.y - w), ImVec2(c.x, c.y + w), ImVec2(c.x + h, c.y - w), cc);
    }
    {   // footer: what the mouse does here
        const float hs = 8.5f * s, he = 2.4f * s;
        const char* t = mapa ? "DRAG  MOVE THE MAP     WHEEL  SCROLL     RIGHT CLICK  BACK"
                      : g_fv_pag >= g_fv_max ? "LEFT CLICK  CLOSE     WHEEL  TURN PAGES     RIGHT CLICK  BACK"
                                             : "LEFT CLICK  NEXT PAGE     WHEEL  TURN PAGES     RIGHT CLICK  BACK";
        const ImVec2 c = P(24, 466);
        titulo_texto(d, f, hs, ImVec2(c.x, c.y - hs * 0.5f), cor(APAGADO, a * 0.85f), t, he, 0);
    }
    debug_areas(DBG_VIEW,ix,iy,iw,ih);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}

// ---- F1, simple: one movable Dear ImGui window with a collapsing header per category (RDA_MENU_SIMPLES=1) ----
static void tema_simples(void)
{
    ImGuiStyle& st = ImGui::GetStyle();
    const float dpi = st.FontScaleDpi;
    st = ImGuiStyle();
    st.FontScaleDpi = dpi;
    ImGui::StyleColorsDark(&st);
    st.WindowRounding = 0; st.FrameRounding = 1; st.GrabRounding = 0; st.PopupRounding = 0; st.ScrollbarRounding = 0;
    st.WindowPadding = ImVec2(10, 10); st.FramePadding = ImVec2(6, 4); st.ItemSpacing = ImVec2(8, 5);
    st.WindowBorderSize = 1; st.FrameBorderSize = 0; st.CellPadding = ImVec2(4, 2);
    ImVec4* k = st.Colors;
    const ImVec4 red = ACENTO;
    k[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.055f, 0.06f, 0.96f);
    k[ImGuiCol_TitleBg] = ImVec4(0.08f, 0.08f, 0.09f, 1); k[ImGuiCol_TitleBgActive] = ImVec4(0.24f, 0.05f, 0.05f, 1);
    k[ImGuiCol_Header] = ImVec4(red.x, red.y, red.z, 0.45f); k[ImGuiCol_HeaderHovered] = ImVec4(red.x, red.y, red.z, 0.70f); k[ImGuiCol_HeaderActive] = red;
    k[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.14f, 0.15f, 1); k[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.20f, 0.20f, 1); k[ImGuiCol_FrameBgActive] = ImVec4(0.28f, 0.18f, 0.18f, 1);
    k[ImGuiCol_Button] = ImVec4(0.20f, 0.20f, 0.21f, 1); k[ImGuiCol_ButtonHovered] = ImVec4(red.x, red.y, red.z, 0.75f); k[ImGuiCol_ButtonActive] = red;
    k[ImGuiCol_CheckMark] = TEXTO; k[ImGuiCol_SliderGrab] = ACENTO_VIVO; k[ImGuiCol_SliderGrabActive] = TEXTO;
    k[ImGuiCol_Text] = TEXTO; k[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.12f); k[ImGuiCol_NavCursor] = TEXTO;
    k[ImGuiCol_TableRowBg] = k[ImGuiCol_TableRowBgAlt] = ImVec4(0, 0, 0, 0);
    st.ScaleAllSizes(g_menu_scale);
}
static void desenha_simples(MenuCfg* c)
{
    ImGui_ImplOpenGL2_NewFrame();
#ifndef MENU_TESTE
    ImGui_ImplWin32_NewFrame();
#else
    ImGui::GetIO().DisplaySize = ImVec2(g_teste_w, g_teste_h); ImGui::GetIO().DeltaTime = 1.0f / 60;
#endif
    static bool tema_ok;
    if (!tema_ok) { tema_simples(); tema_ok = true; }
    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = false;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    if (g_sair_aberto || g_sair_pedido) io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::NewFrame();
#ifndef MENU_TESTE
    SetCursor(NULL);   // the Windows pointer stays hidden: the menu draws its own
#endif
    g_s = g_menu_scale;
    static double ultimo = -10;
    const double agora = ImGui::GetTime();
    if (agora - ultimo > 0.3) g_sair_aberto = 0;   // reopened: no quit box left over
    ultimo = agora;
    if (g_sair_pedido) { g_sair_pedido = 0; g_sair_aberto = 1; }
    const ImVec2 mouse_real = io.MousePos;
    const bool caixa = g_sair_aberto != 0;
    if (caixa) io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
    const ImVec2 D = io.DisplaySize;
    if (D.x < 320 || D.y < 240) { ImGui::EndFrame(); return; }
    ImGui::SetNextWindowPos(ImVec2(24 * g_s, 24 * g_s), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(520 * g_s, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(400 * g_s, 120 * g_s), ImVec2(D.x - 20 * g_s, D.y - 48 * g_s));
    bool aberto = true;
    const bool so_caixa = caixa && g_sair_do_jogo;
    if (!so_caixa && ImGui::Begin("Resident Evil: Dead Aim - Settings (F1)###rda_f1", &aberto, ImGuiWindowFlags_NoCollapse))
    {
        g_ajuda = NULL;
        ImGui::TextDisabled("Native PC port by %s", g_autor_port);
        ImGui::Spacing();
        for (int i = 0; i < cat_n(); i++)
        {
            const ImGuiTreeNodeFlags f = (i == CAT_GAMEPLAY || i == CAT_DISPLAY) ? ImGuiTreeNodeFlags_DefaultOpen : 0;
            if (!ImGui::CollapsingHeader(g_cat_nome[i], f)) continue;
            ImGui::PushID(i);
            categoria(c, i);
            ImGui::PopID();
            ImGui::Spacing();
        }
        ImGui::Separator();
        if (ImGui::Button("Quit game")) { g_sair_aberto = 1; g_sair_do_jogo = 0; }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("F1 or Esc closes. Hover an option for help.");
    }
    if (!so_caixa) ImGui::End();
    io.MousePos = mouse_real;
    if (caixa) sair_caixa(c, 1.0f);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
    if (!aberto && c->fechar) c->fechar();
}

// ---- F1, the settings screen ----
// A full-screen panel over the dimmed game: categories down the left side (numbered, a red bar marks the open
// one), the options in the middle, a description of the option under the pointer at the right, key prompts and
// Quit game along the bottom. Click a category or use Q / E, PageUp / PageDown, LB / RB; the arrow keys and the
// d-pad move through and change the options; Ctrl+F searches; Esc or the right mouse button goes back.
static void icone_secao(ImDrawList* d, int secao, ImVec2 centro, float s, ImU32 cor_icone)
{
    constexpr float pi = 3.14159265358979323846f;
    auto p = [&](float x, float y) { return ImVec2(centro.x + x * s, centro.y + y * s); };
    auto linha = [&](float x0, float y0, float x1, float y1) {
        d->AddLine(p(x0, y0), p(x1, y1), cor_icone, 1.5f * s);
    };
    auto caixa = [&](float x0, float y0, float x1, float y1) {
        d->AddRect(p(x0, y0), p(x1, y1), cor_icone, 0, 0, 1.5f * s);
    };
    auto circulo = [&](float x, float y, float r) {
        d->AddCircle(p(x, y), r * s, cor_icone, 24, 1.5f * s);
    };
    switch (secao)
    {
    case CAT_INTERFACE:
        for (int i = 0; i < 3; ++i)
        {
            const float y = -7.0f + i * 7;
            const float x = i == 1 ? 4.0f : -4.0f;
            linha(-10, y, 10, y);
            d->AddCircleFilled(p(x, y), 2.3f * s, cor_icone);
        }
        break;
    case CAT_GAMEPLAY:
        circulo(0, 0, 8);
        linha(-11, 0, -4, 0);
        linha(4, 0, 11, 0);
        linha(0, -11, 0, -4);
        linha(0, 4, 0, 11);
        break;
    case CAT_GRAPHICS:
        circulo(0, 0, 5);
        for (int i = 0; i < 8; ++i)
        {
            const float x = cosf(i * pi / 4), y = sinf(i * pi / 4);
            linha(x * 8, y * 8, x * 11, y * 11);
        }
        break;
    case CAT_DISPLAY:
        caixa(-10, -8, 10, 5);
        linha(0, 5, 0, 9);
        linha(-5, 9, 5, 9);
        break;
    case CAT_AUDIO:
        linha(-9, -3, -5, -3);
        linha(-9, -3, -9, 3);
        linha(-9, 3, -5, 3);
        linha(-5, -3, 1, -8);
        linha(-5, 3, 1, 8);
        linha(1, -8, 1, 8);
        d->PathArcTo(p(0, 0), 7 * s, -0.8f, 0.8f, 12);
        d->PathStroke(cor_icone, 0, 1.5f * s);
        d->PathArcTo(p(0, 0), 11 * s, -0.8f, 0.8f, 12);
        d->PathStroke(cor_icone, 0, 1.5f * s);
        break;
    case CAT_CONTROLS:
        caixa(-11, -6, 11, 6);
        linha(-8, 0, -2, 0);
        linha(-5, -3, -5, 3);
        d->AddCircleFilled(p(4, 2), 1.2f * s, cor_icone);
        d->AddCircleFilled(p(7, -2), 1.2f * s, cor_icone);
        break;
    case CAT_COSTUMES:
        linha(-4,-9,-11,-5); linha(-11,-5,-8,1); linha(-8,1,-6,0);
        linha(-6,0,-6,9); linha(-6,9,6,9); linha(6,9,6,0);
        linha(6,0,8,1); linha(8,1,11,-5); linha(11,-5,4,-9);
        d->PathArcTo(p(0,-9),4*s,0,pi,12);
        d->PathStroke(cor_icone,0,1.5f*s);
        break;
    case CAT_JOURNAL: circulo(0,-3,7); linha(-4,3,-5,10); linha(4,3,5,10); break;
    case CAT_CREDITS:
        circulo(0, -5, 4);
        d->PathArcTo(p(0, 8), 8 * s, pi, 2 * pi, 16);
        d->PathStroke(cor_icone, 0, 1.5f * s);
        linha(-8, 8, 8, 8);
        break;
    case CAT_DEV:
        caixa(-11, -8, 11, 8);
        linha(-7, -3, -3, 0);
        linha(-3, 0, -7, 3);
        linha(0, 3, 6, 3);
        break;
    }
}

static void painel_f1(ImDrawList* d, ImVec2 a, ImVec2 b, const char* titulo, float s)
{
    d->AddRectFilled(a, b, cor(F1_PAINEL));
    d->AddRect(a, b, cor(F1_BORDA));
    ImFont* font = g_ui_semi ? g_ui_semi : ImGui::GetFont();
    const float fs = 15 * s;
    const float tw = font->CalcTextSizeA(fs, FLT_MAX, 0, titulo).x;
    d->AddRectFilled(ImVec2(a.x + 9 * s, a.y - 3 * s), ImVec2(a.x + 21 * s + tw, a.y + 5 * s), cor(F1_FUNDO));
    d->AddText(font, fs, ImVec2(a.x + 15 * s, a.y - fs * 0.5f), cor(TEXTO), titulo);
}

extern "C" void imgui_f1_overlay(int w, int h, int menu_aberto)
{
    if (!g_ok) return;
    if (!menu_aberto)
    {
        g_f1_puxador.habilitado = g_f1_puxador.movendo = false;
        f1_salva_layout();
    }

    using Clock = std::chrono::steady_clock;
    static bool concluido;
    if (menu_aberto) concluido = true;
    if (concluido || w < 320 || h < 240) return;

    static const auto inicio = Clock::now();
    const float tempo = std::chrono::duration<float>(Clock::now() - inicio).count();
    constexpr float entrada = 1.0f, saida = 2.0f, fim = 6.7f;
    if (tempo >= fim) { concluido = true; return; }
    auto fade = [](float x) {
        const float t = fminf(1, fmaxf(0, x));
        return t * t * (3 - 2 * t);
    };
    const float alpha = fade(tempo / entrada) * fade((fim - tempo) / saida);

#ifndef MENU_TESTE
    glViewport(0, 0, w, h);
#endif
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
    ImDrawList* d = ImGui::GetForegroundDrawList();
    ImFont* font = g_ui_semi ? g_ui_semi : ImGui::GetFont();
    char mensagem[80];
    snprintf(mensagem, sizeof mensagem, "PRESS %s TO OPEN ADVANCED SETTINGS", f1_nome_tecla());
    const float largura_base = font->CalcTextSizeA(24, FLT_MAX, 0, mensagem).x + 78;
    const float s = fminf(w / largura_base, fminf(2.1f, fmaxf(g_menu_scale, h / 1020.0f)));
    const float fs = 24 * s;
    const ImVec2 texto = font->CalcTextSizeA(fs, FLT_MAX, 0, mensagem);
    const float cx = w * 0.5f, y = 18 * s, padx = 27 * s, pady = 14 * s;
    const ImVec2 a(cx - texto.x * 0.5f - padx, y);
    const ImVec2 b(cx + texto.x * 0.5f + padx, y + texto.y + 2 * pady);
    d->AddRectFilled(a, b, cor(F1_PAINEL, alpha * 0.97f), 4 * s);
    d->AddRect(a, b, cor(F1_BORDA, alpha), 4 * s);
    d->AddRectFilled(ImVec2(a.x + 8 * s, a.y + 1), ImVec2(b.x - 8 * s, a.y + 2.5f * s), cor(F1_AZUL, alpha));
    d->AddText(font, fs, ImVec2(cx - texto.x * 0.5f, y + pady), cor(TEXTO, alpha), mensagem);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}

extern "C" void imgui_gun_target(int W,int H,float x,float y,int step)
{
    ImGui_ImplOpenGL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(W,H);
    io.DisplayFramebufferScale = ImVec2(1,1);
    io.DeltaTime = 1.f/60;
    ImGui::NewFrame();
    auto d = ImGui::GetForegroundDrawList();
    d->AddRectFilled({0,0},{(float)W,(float)H},IM_COL32(12,16,20,255));
    const float r = H * .036f;
    d->AddCircle({x,y},r,IM_COL32_WHITE,48,2);
    d->AddCircleFilled({x,y},4,IM_COL32(90,255,120,255));
    const char* msg = step < 0 ? "Invalid position. Try again.   Esc: cancel" :
                      step == 1 ? "Shoot target 1 of 2   /   Esc: cancel" : "Shoot target 2 of 2   /   Esc: cancel";
    d->AddText({(W-ImGui::CalcTextSize(msg).x)/2,H*.5f},IM_COL32_WHITE,msg);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
extern "C" void imgui_desenha(MenuCfg* c)
{
    if (!g_ok) return;
    {   static int simples = -1; if (simples < 0) { simples = getenv("RDA_MENU_SIMPLES") != NULL; if (simples) g_simples = true; } }
    g_som_on = c->ui_sons; g_som_vol = c->volume;
    if (g_simples) { desenha_simples(c); return; }
    ImGui_ImplOpenGL2_NewFrame();
#ifndef MENU_TESTE
    ImGui_ImplWin32_NewFrame();
#else
    ImGui::GetIO().DisplaySize = ImVec2(g_teste_w, g_teste_h); ImGui::GetIO().DeltaTime = 1.0f / 60;
#endif
    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = false;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    if (g_sair_aberto || g_sair_pedido) io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);   // the quit box: arrows do not change settings behind it
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::NewFrame();
#ifndef MENU_TESTE
    SetCursor(NULL);   // the menu draws its own pointer
#endif
    g_s = g_menu_scale;
    if (g_secao < 0) { const char* e = getenv("RDA_MENU_SECAO"); g_secao = e ? atoi(e) % cat_n() : 0; }
    { static int ciclo = -1; if (ciclo < 0) ciclo = getenv("RDA_MENU_CICLO") != NULL; if (ciclo) g_secao = (ImGui::GetFrameCount() / 40) % cat_n(); }   // test: every category in turn
    {   static int busca_teste = -1;   // test: RDA_MENU_BUSCA=text fills the search box
        if (busca_teste < 0) { const char* e = getenv("RDA_MENU_BUSCA"); busca_teste = e != NULL; if (e) snprintf(g_busca, sizeof g_busca, "%s", e); } }
    if (g_secao < 0 || g_secao >= cat_n()) g_secao = 0;
    // open animation
    static double ultimo = -10, aberto_em;
    const double agora = ImGui::GetTime();
    if (agora - ultimo > 0.3) { aberto_em = agora; g_sair_aberto = 0; ui_som(1); }   // reopened: no quit box left over
    ultimo = agora;
    if (g_sair_pedido) { g_sair_pedido = 0; g_sair_aberto = 1; }   // QUIT GAME clicked in the game's menu
    const ImVec2 mouse_real = io.MousePos;
    const bool caixa = g_sair_aberto != 0;
    if (caixa) io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
    const float alfa = ease_out((float)((agora - aberto_em) / 0.18));
    const ImVec2 D = io.DisplaySize;
    const bool so_caixa = caixa && g_sair_do_jogo;   // QUIT GAME from the game's menu: only the box
    if (!so_caixa)
    {   // dim the game behind, darker toward the edges
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        bg->AddRectFilled(ImVec2(0, 0), D, IM_COL32(2, 2, 3, (int)(200 * alfa)));
        bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(D.x * 0.25f, D.y), IM_COL32(0, 0, 0, (int)(80 * alfa)), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, (int)(80 * alfa)));
        bg->AddRectFilledMultiColor(ImVec2(D.x * 0.75f, 0), D, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, (int)(80 * alfa)), IM_COL32(0, 0, 0, (int)(80 * alfa)), IM_COL32(0, 0, 0, 0));
    }
    if (D.x < 320 || D.y < 240) { ImGui::EndFrame(); return; }
    float s = g_menu_scale * F1_ESCALA_FATOR[g_f1.escala];
    if (g_f1.escala == 0 && D.y >= 1360) s = fmaxf(s, fminf(2.1f, D.y / 1020.0f));
    s = fmaxf(0.62f, fminf(s, fminf(D.x / 750.0f, D.y / 560.0f)));
    g_s = s;
    const float fonte = F1_FONTES_PCT[g_f1.fonte] / 100.0f;
    const float PW = fminf(1080 * s * (0.7f + g_f1.largura * 0.1f), D.x - 24 * s);
    const float PH = fminf(680 * s * (0.7f + g_f1.altura * 0.1f), D.y - 24 * s);
    const float borda = 6 * s;
    const ImVec2 curso(D.x - PW - 2 * borda, D.y - PH - 2 * borda);
    auto posicao = [&] {
        return ImVec2(borda + curso.x * (g_f1.x / 1000.0f), borda + curso.y * (g_f1.y / 1000.0f));
    };
    const ImVec2 P0 = posicao(), P1(P0.x + PW, P0.y + PH);
    const float TOPO = 63 * s, RODAPE = 49 * s, LADO = 96 * s, MARGEM = 18 * s;
    const bool com_painel = PW >= 790 * s;
    const bool compacto = PW < 620 * s;
    const float DW = com_painel ? fminf(270 * s, PW * 0.28f) : 0;
    const float busca_w = fminf(280 * s, PW - LADO - 2 * MARGEM);
    bool puxador = false;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(D);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, fmaxf(alfa, 0.01f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    bool aberto = true;
    const ImGuiWindowFlags wf = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    const bool vis = !so_caixa && ImGui::Begin("##rda_settings", NULL, wf);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (vis)
    {
        g_f1_puxador.habilitado = false;
        if (!caixa)
        {
            const ImVec2 a(P0.x + 2 * s, P0.y + 4 * s);
            const ImVec2 tamanho(PW - MARGEM - busca_w - 8 * s, TOPO - 14 * s);
            g_f1_puxador.min = a;
            g_f1_puxador.max = ImVec2(a.x + tamanho.x, a.y + tamanho.y);
            g_f1_puxador.origem = P0;
            g_f1_puxador.curso = curso;
            g_f1_puxador.borda = borda;
            g_f1_puxador.habilitado = true;
            ImGui::SetCursorScreenPos(a);
            ImGui::InvisibleButton("##move_f1_window", tamanho);
            puxador = ImGui::IsItemHovered() || g_f1_puxador.movendo;
            if (!g_f1_puxador.movendo && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("Drag to move the F1 window");
        }
        g_ajuda = NULL; g_ajuda_titulo = NULL;
        ImDrawList* d = ImGui::GetWindowDrawList();
        ImFont* fb = g_hud_bold ? g_hud_bold : ImGui::GetFont();
        ImFont* fsemi = g_ui_semi ? g_ui_semi : ImGui::GetFont();
        ImFont* fr = ImGui::GetFont();
        d->AddRectFilled(ImVec2(P0.x + 5 * s, P0.y + 7 * s), ImVec2(P1.x + 5 * s, P1.y + 7 * s), cor(ImVec4(0, 0, 0, 0.40f)));
        d->AddRectFilled(P0, P1, cor(F1_FUNDO));
        d->PushClipRect(P0, P1, true);
        for (float x = P0.x; x < P1.x + PH; x += 5 * s)
            d->AddLine(ImVec2(x, P0.y), ImVec2(x - PH, P1.y), cor(TEXTO, 0.018f));
        d->PopClipRect();
        d->AddRectFilled(P0, ImVec2(P0.x + LADO, P1.y), cor(ImVec4(0.047f, 0.048f, 0.052f, 1)));
        d->AddLine(ImVec2(P0.x + LADO, P0.y), ImVec2(P0.x + LADO, P1.y), cor(F1_BORDA));
        d->AddRect(P0, P1, cor(F1_BORDA));
        d->AddRectFilledMultiColor(ImVec2(P0.x + 1, P0.y + 1), ImVec2(P1.x - 1, P0.y + 2.5f * s),
                                  cor(F1_AZUL), cor(ImVec4(0.61f, 0.57f, 0.36f, 1)),
                                  cor(ImVec4(0.61f, 0.57f, 0.36f, 1)), cor(F1_AZUL));

        ImGui::PushFont(fr, 16.5f * fonte * s / ImGui::GetStyle().FontScaleDpi);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7 * s, 3 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * s, 5 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, F1_BORDA);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.115f, 0.118f, 0.123f, 1));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.12f, 0.123f, 0.128f, 1));
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.15f, 0.25f, 0.34f, 1));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, F1_SECUNDARIO);

        // ---- header: the title over the sidebar, the search box at the right ----
        {
            const float ty = P0.y + 15 * s;
            const float fonte_cab = fminf(fonte, 1.15f);
            d->PushClipRect(ImVec2(P0.x, P0.y), ImVec2(P0.x + 58 * s, P0.y + TOPO), true);
            d->AddText(fsemi, 18 * fonte_cab * s, ImVec2(P0.x + 17 * s, ty), cor(F1_AZUL), f1_nome_tecla());
            d->PopClipRect();
            for (int i = 0; i < 6; ++i)
                d->AddCircleFilled(ImVec2(P0.x + (60 + i % 2 * 5) * s, ty + (4 + i / 2 * 5) * s),
                                   1.25f * s, cor(puxador ? F1_AZUL : F1_SECUNDARIO));
            if (!compacto)
                d->AddText(fsemi, 20 * fonte_cab * s, ImVec2(P0.x + LADO + MARGEM, ty), cor(TEXTO), "Dead Aim Settings");
            // search (Ctrl+F)
            const float bw = busca_w, bh = fmaxf(32 * s, ImGui::GetFrameHeight());
            const float bx = P1.x - MARGEM - bw, by = P0.y + (55 * s - bh) * 0.5f;
            const bool foco_busca = ImGui::IsKeyDown(ImGuiMod_Ctrl) && ImGui::IsKeyPressed(ImGuiKey_F);
            d->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), cor(ImVec4(1, 1, 1, g_buscando ? 0.07f : 0.04f)));
            d->AddRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), cor(g_buscando ? TEXTO : ImVec4(1, 1, 1, 0.10f), g_buscando ? 0.5f : 1.0f));
            {   // magnifier
                const ImVec2 lc(bx + 17 * s, by + bh * 0.5f - 1 * s);
                d->AddCircle(lc, 5.0f * s, cor(F1_SECUNDARIO), 16, 1.5f * s);
                d->AddLine(ImVec2(lc.x + 3.6f * s, lc.y + 3.6f * s), ImVec2(lc.x + 8 * s, lc.y + 8 * s), cor(F1_SECUNDARIO), 1.7f * s);
            }
            ImGui::SetCursorScreenPos(ImVec2(bx + 30 * s, by + (bh - ImGui::GetFrameHeight()) * 0.5f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
            ImGui::SetNextItemWidth(bw - 60 * s);
            if (foco_busca) ImGui::SetKeyboardFocusHere();
            ImGui::InputTextWithHint("##busca", "Search settings   (Ctrl+F)", g_busca, sizeof g_busca);
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar();
            if (g_busca[0])
            {   // clear
                const ImVec2 xc(bx + bw - 16 * s, by + bh * 0.5f);
                const bool hx = ImGui::IsMouseHoveringRect(ImVec2(xc.x - 10 * s, xc.y - 10 * s), ImVec2(xc.x + 10 * s, xc.y + 10 * s));
                d->AddLine(ImVec2(xc.x - 4 * s, xc.y - 4 * s), ImVec2(xc.x + 4 * s, xc.y + 4 * s), cor(hx ? TEXTO : F1_SECUNDARIO), 1.5f * s);
                d->AddLine(ImVec2(xc.x + 4 * s, xc.y - 4 * s), ImVec2(xc.x - 4 * s, xc.y + 4 * s), cor(hx ? TEXTO : F1_SECUNDARIO), 1.5f * s);
                if (hx && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { g_busca[0] = 0; ui_som(2); }
            }
        }
        g_buscando = g_busca[0] != 0;
        const bool digitando = io.WantTextInput;

        // ---- categories down the sidebar ----
        int novo = g_secao;
        {
            const float ey0 = P0.y + TOPO - 9 * s;
            const float eh = fminf(68 * s, (P1.y - RODAPE - ey0) / cat_n());
            static int hov_ant = -1; int hov_agora = -1;
            for (int i = 0; i < cat_n(); i++)
            {
                const ImVec2 a(P0.x + 6 * s, ey0 + i * eh), b(P0.x + LADO - 6 * s, ey0 + (i + 1) * eh - 3 * s);
                ImGui::SetCursorScreenPos(a);
                if (ImGui::InvisibleButton(g_cat_nome[i], ImVec2(b.x - a.x, b.y - a.y), ImGuiButtonFlags_EnableNav) && !caixa)
                {
                    novo = i;
                    g_busca[0] = 0;
                    g_buscando = false;
                }
                const bool hov = !caixa && (ImGui::IsItemHovered() || ImGui::IsItemFocused());
                const bool sel = g_secao == i && !g_buscando;
                if (hov) hov_agora = i;
                if (sel || hov)
                {
                    d->AddRectFilled(a, b, cor(F1_FUNDO));
                    d->AddRect(a, b, cor(F1_BORDA));
                }
                if (sel) d->AddRectFilled(a, ImVec2(a.x + 2 * s, b.y), cor(F1_AZUL));
                const ImVec4 tinta = sel || i == CAT_INTERFACE ? F1_AZUL : hov ? TEXTO : F1_SECUNDARIO;
                const float mx = (a.x + b.x) * 0.5f;
                const bool legenda = eh >= 36 * s;
                icone_secao(d, i, ImVec2(mx, (a.y + b.y) * 0.5f - (legenda ? 7 * s : 0)),
                            fminf(1.16f * s, eh / 26), cor(tinta));
                if (legenda)
                {
                    const float fs = 12 * fminf(fonte, 1.15f) * s;
                    const float tw = fsemi->CalcTextSizeA(fs, FLT_MAX, 0, g_cat_nome[i]).x;
                    d->AddText(fsemi, fs, ImVec2(mx - tw * 0.5f, (a.y + b.y) * 0.5f + 8 * s),
                               cor(sel || i == CAT_INTERFACE ? TEXTO : tinta), g_cat_nome[i]);
                }
                else if (hov) ImGui::SetTooltip("%s", g_cat_nome[i]);
            }
            if (hov_agora >= 0 && hov_agora != hov_ant) ui_som(0);
            hov_ant = hov_agora;
        }
        if (!caixa && !digitando && (ImGui::IsKeyPressed(ImGuiKey_PageUp) || ImGui::IsKeyPressed(ImGuiKey_GamepadL1) || ImGui::IsKeyPressed(ImGuiKey_Q))) { novo = (g_secao + cat_n() - 1) % cat_n(); g_busca[0] = 0; }
        if (!caixa && !digitando && (ImGui::IsKeyPressed(ImGuiKey_PageDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadR1) || ImGui::IsKeyPressed(ImGuiKey_E))) { novo = (g_secao + 1) % cat_n(); g_busca[0] = 0; }
        if (novo != g_secao) { g_secao = novo; ui_som(1); }
        g_buscando = g_busca[0] != 0;

        // ---- the options ----
        const float cy0 = P0.y + TOPO + 7 * s, cx0 = P0.x + LADO + MARGEM;
        const float cx1 = P1.x - (com_painel ? DW + 2 * MARGEM : MARGEM);
        const float base = P1.y - RODAPE - 8 * s;
        painel_f1(d, ImVec2(cx0, cy0 - 7 * s), ImVec2(cx1, base),
                  g_buscando ? "Search results" : g_cat_nome[g_secao], s);
        ImGui::SetCursorScreenPos(ImVec2(cx0 + 1, cy0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9 * s, 4 * s));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 7 * s);
        ImGui::PushID(g_buscando ? CAT_N : g_secao);
        const bool cvis = ImGui::BeginChild("##content", ImVec2(cx1 - cx0 - 2, base - cy0 - 1),
                                            ImGuiChildFlags_AlwaysUseWindowPadding, 0);
        if (cvis)
        {
            if (g_buscando)
            {   // every category, only the matching options, each tagged with its category
                g_busca_hits = 0;
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * s, 0));
                for (int i = 0; i < cat_n(); i++) { g_busca_cat_nome = g_cat_nome[i]; categoria(c, i); }
                ImGui::PopStyleVar();
                g_busca_cat_nome = NULL;
                if (!g_busca_hits)
                {
                    ImGui::Dummy(ImVec2(0, 30 * s));
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16 * s);
                    ImGui::TextDisabled("No setting matches \"%s\".", g_busca);
                }
            }
            else categoria(c, g_secao);
            ImGui::Dummy(ImVec2(0, 18 * s));
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();

        // ---- description panel (the option under the pointer, or the category) ----
        if (com_painel)
        {
            const ImVec2 a(cx1 + MARGEM, cy0 - 7 * s), b(P1.x - MARGEM, base);
            painel_f1(d, a, b, "Details", s);
            const float px = a.x + MARGEM, w = b.x - a.x - 2 * MARGEM;
            float y = a.y + 24 * s;
            const char* titulo = g_ajuda && g_ajuda_titulo ? g_ajuda_titulo : g_buscando ? "Search" : g_cat_nome[g_secao];
            d->AddText(fb, 20 * s * fonte, ImVec2(px, y), cor(F1_AZUL), titulo, NULL, w);
            y += fb->CalcTextSizeA(20 * s * fonte, FLT_MAX, w, titulo).y + 10 * s;
            d->AddRectFilled(ImVec2(px, y), ImVec2(px + w, y + 1), cor(F1_BORDA));
            y += 12 * s;
            const char* texto = g_ajuda ? g_ajuda : g_buscando ? "Type part of a setting's name or of its description. Click a category to leave the search."
                                                               : g_cat_desc[g_secao];
            d->AddText(fr, 16 * s * fonte, ImVec2(px, y), cor(F1_SECUNDARIO), texto, NULL, w);
            if (g_ajuda && contem(g_ajuda, "restart"))
            {   // this one needs a restart
                const float bh = 28 * s, by = b.y - 26 * s - bh;
                const char* t = "APPLIES AFTER A RESTART";
                const float tw2 = largura_espacado(fsemi, 11 * s, t, 1.8f * s);
                d->AddRect(ImVec2(px, by), ImVec2(px + tw2 + 34 * s, by + bh), cor(F1_BORDA));
                d->AddRectFilled(ImVec2(px + 12 * s, by + bh * 0.5f - 3 * s), ImVec2(px + 18 * s, by + bh * 0.5f + 3 * s), cor(F1_AZUL));
                espacado(d, fsemi, 11 * s, ImVec2(px + 26 * s, by + (bh - 11 * s) * 0.5f - 1), cor(TEXTO), t, 1.8f * s);
            }
        }

        // ---- footer: status at the left, prompts and Quit game at the right ----
        const float fy = P1.y - RODAPE;
        d->AddRectFilled(ImVec2(P0.x, fy), ImVec2(P1.x, fy + 1), cor(ImVec4(1, 1, 1, 0.07f)));
        {
            char c0[32], c1[40];
            snprintf(c0, sizeof c0, "%.0f FPS", c->fps); snprintf(c1, sizeof c1, "%d \xC3\x97 %d", c->W, c->H);
            const char* chips[3] = { c0, c1, c->output ? c->output : "-" };
            float x = cx0;
            const float fs2 = 14 * s, cy = fy + (RODAPE - fs2) * 0.5f - 1;
            for (int i = 0; i < (compacto ? 1 : 3); i++)
            {
                if (i == 0) { d->AddRectFilled(ImVec2(x, cy + fs2 * 0.5f - 2.5f * s), ImVec2(x + 5 * s, cy + fs2 * 0.5f + 2.5f * s), cor(c->fps >= 55 ? ImVec4(0.45f, 0.70f, 0.45f, 1) : ImVec4(0.85f, 0.62f, 0.25f, 1))); x += 12 * s; }
                d->AddText(fr, fs2, ImVec2(x, cy), cor(i == 0 ? TEXTO : F1_SECUNDARIO), chips[i]);
                x += fr->CalcTextSizeA(fs2, FLT_MAX, 0, chips[i]).x + 12 * s;
                if (!compacto && i < 2) { d->AddRectFilled(ImVec2(x, cy + 2 * s), ImVec2(x + 1, cy + fs2), cor(ImVec4(1, 1, 1, 0.15f))); x += 13 * s; }
            }
            // Quit game (asks first), right end
            const float qfs = 12.5f * s, qw = largura_espacado(fsemi, qfs, "QUIT GAME", 1.6f * s) + 50 * s, qh = 32 * s;
            const ImVec2 qa(P1.x - 30 * s - qw, fy + (RODAPE - qh) * 0.5f), qb(P1.x - 30 * s, qa.y + qh);
            const bool hq = !caixa && ImGui::IsMouseHoveringRect(qa, qb);
            static bool hq_ant; if (hq && !hq_ant) ui_som(0); hq_ant = hq;
            const float tq = anima(ImGui::GetID("##quit_hover"), hq ? 1.0f : 0.0f, 16.0f);
            d->AddRectFilled(qa, qb, cor(mistura(F1_PAINEL, ImVec4(0.16f, 0.21f, 0.27f, 1), tq)));
            d->AddRect(qa, qb, cor(mistura(F1_BORDA, F1_AZUL, tq)));
            const ImVec2 ic(qa.x + 18 * s, (qa.y + qb.y) * 0.5f + 1 * s);
            const ImU32 icor = cor(TEXTO);
            d->PathArcTo(ic, 5.5f * s, -1.5708f + 0.75f, -1.5708f + 6.2832f - 0.75f, 16);
            d->PathStroke(icor, 0, 1.6f * s);
            d->AddLine(ImVec2(ic.x, ic.y - 7.5f * s), ImVec2(ic.x, ic.y - 1 * s), icor, 1.6f * s);
            espacado(d, fsemi, qfs, ImVec2(qa.x + 32 * s, (qa.y + qb.y) * 0.5f - qfs * 0.58f), icor, "QUIT GAME", 1.6f * s);
            if (hq) { g_ajuda = "Close the game. You will be asked first: anything since your last save is lost."; g_ajuda_titulo = "Quit game"; }
            if (hq && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { g_sair_aberto = 1; g_sair_do_jogo = 0; ui_som(1); }
            // key prompts, left of Quit game
            float w1, w2, w3;
            const float py = fy + (RODAPE - 24 * s) * 0.5f;
            float px = qa.x - 28 * s - 330 * s;
            if (px > x + 10 * s)
            {
                prompt(d, ImVec2(px, py), "\xE2\x86\x90 \xE2\x86\x92", "Change", &w1); px += w1 + 18 * s;
                if (prompt(d, ImVec2(px, py), "Q / E", "Category", &w2)) { g_secao = (g_secao + 1) % cat_n(); g_busca[0] = 0; ui_som(1); }
                px += w2 + 18 * s;
                if (prompt(d, ImVec2(px, py), "Esc", "Back", &w3)) aberto = false;
            }
        }
        if (!com_painel && g_ajuda)
        {   // narrow window: the help sits over the bottom of the list
            const float hy = P1.y - RODAPE - 46 * s;
            d->AddRectFilled(ImVec2(P0.x + LADO, hy), ImVec2(P1.x, hy + 46 * s), cor(ImVec4(0.02f, 0.022f, 0.025f, 0.97f)));
            d->AddText(fr, 16 * s * fonte, ImVec2(P0.x + LADO + 16 * s, hy + 12 * s), cor(TEXTO), g_ajuda, NULL, PW - LADO - 32 * s);
        }
        // the right mouse button goes back (outside the search box)
        if (!caixa && !digitando && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) aberto = false;
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
            g_f1_puxador.habilitado = false;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !g_f1_puxador.movendo) f1_salva_layout();
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(4);
        ImGui::PopFont();
    }
    if (vis) ImGui::End();
    else if (!so_caixa) ImGui::End();
    ImGui::PopStyleVar();   // Alpha
    io.MousePos = mouse_real;
    if (caixa) sair_caixa(c, so_caixa ? 1.0f : alfa);
    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
    g_s = g_menu_scale;
    if (!aberto) { ui_som(2); if (c->fechar) c->fechar(); }
}
