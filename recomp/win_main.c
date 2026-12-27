// win_main.c — rda_jogo.exe: o jogo recompilado rodando numa janela do Windows.
// Lê a ISO do jogador (config\rda.ini, chave disc=), roda o código do jogo numa thread
// e mostra cada quadro do GS na janela, escalado. Port nativo do Dead Aim por haaisexyz.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>   // joyGetPosEx (the launcher's build does not force it in like build_local.sh does)
#include <xinput.h>
#include <commdlg.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "menu_cfg.h"
#include "port_hud.h"
#include "entrada_pc.h"
#include "dx11_window.h"
#include "dx12_window.h"
#include "config_io.h"

int ee_main(int argc, char** argv);
int gs_frame_rgba(uint32_t* out, int* w, int* h);
extern void (*g_present)(void);

static HWND g_wnd;
static CRITICAL_SECTION g_lock;
static uint32_t* g_frame;            // (não usado: ver g_bufq)
static int g_fw = 640, g_fh = 448, g_new;
// três buffers de quadro: o desenho escreve num livre e marca como "pronto"; a janela mostra o pronto.
// Nenhum dos dois espera o outro (antes o desenho ficava parado enquanto a janela esperava o monitor).
#define BUFQ_PX ((size_t)2560 * 2048)   // até 4x de resolução interna
static uint32_t* g_bufq[3]; static int g_bw[3] = { 640, 640, 640 }, g_bh[3] = { 448, 448, 448 };
static GLuint g_btex[3];   // imagem na placa (renderizador gsgl, sem cópia); 0 = está em g_bufq
static int g_gl_ok;
// Classic mode (rda.ini modo_classico=1, launcher "Classic mode", F1): the game as on the PS2: its own menus (the port's
// screens off: mods.c mods_inicia leaves their hooks out), its HUD and crosshair, fixed cameras, the original aiming
// and no modern post-process. The player's own values of those settings stay in rda.ini (salva_config) for when it is
// turned off. g_classico is the mode in use (read once at start), g_classico_cfg the saved choice.
int g_classico; static int g_classico_cfg;
static struct { int crosshair, laser, modern, mira_moderna; } g_classico_guarda;
static HWND g_wnd_saida;   // child window for the D3D swap chain when the driver refuses the OpenGL window
static int g_use_dx12 = 1, g_dx_output, g_dx_sharpen, g_modern_look, g_cfg_rev;   // modern_look: pós-processamento da saída D3D
static int g_dx_redraw;
static unsigned long long refresh_count;
static int refresh_repeat, refresh_active;
static GLuint g_output_fbo;
static volatile int g_pronto = -1, g_lendo = -1;
static volatile LONG g_n_present;    // quadros entregues à janela (contador de fps)
static volatile LONGLONG g_t_present; // instante (QueryPerformanceCounter) da última entrega
static FILE* g_bench_frames;
static LONGLONG g_recent_present[128];
unsigned present_intervals(float *ms,unsigned capacity)
{
    LARGE_INTEGER freq;
    if(!QueryPerformanceFrequency(&freq) || !freq.QuadPart)return 0;
    unsigned index=(unsigned)InterlockedCompareExchange(&g_n_present,0,0);
    unsigned count=0;
    LONGLONG end=InterlockedCompareExchange64(&g_recent_present[index&127],0,0);
    while(count<capacity && count<127 && end>0){
        LONGLONG begin=InterlockedCompareExchange64(&g_recent_present[(--index)&127],0,0);
        if(begin<=0 || begin>=end)break;
        ms[count++]=(float)((end-begin)*1000.0/freq.QuadPart);
        end=begin;
    }
    return count;
}
static void conta_present(void)
{
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    g_t_present = q.QuadPart;
    LONG index = InterlockedIncrement(&g_n_present);
    InterlockedExchange64(&g_recent_present[(unsigned)index & 127], q.QuadPart);
    if (g_bench_frames)
    {
        extern unsigned long g_vsync_count;
        fprintf(g_bench_frames, "%lld,%lu\n", (long long)q.QuadPart, g_vsync_count);
        if ((g_n_present & 63) == 0) fflush(g_bench_frames);
    }
}
static int g_font_alt = 18, g_font_base = 14; static INT g_font_larg[256]; static float g_fps_cor[3] = { 0.30f, 0.85f, 0.45f };
static int g_fps_largura(const char* t) { int w = 0; for (; *t; t++) w += g_font_larg[(unsigned char)*t] ? g_font_larg[(unsigned char)*t] : 8; return w; }
static char g_fps_txt[96]; static int g_fps_on = 1;   // contador de fps no canto da tela (fps=0 no rda.ini esconde)
// configurações do menu F1 (as que valem na hora) — salvas em config\rda.ini
extern volatile int gsgl_cfg_escala, gsgl_cfg_aa, gsgl_cfg_dith, gsgl_cfg_brilho, gsgl_cfg_contraste, gsgl_cfg_gama;   // renderizador gsgl (recvx)
extern volatile int gsgl_cfg_wide;
static int g_ri, g_raa = 2, g_rdith, g_rbri, g_rcon = 100, g_rgam = 10, g_texturas_hd = 1, g_rdin = 1;   // as mesmas opções, no menu/config
static int g_aim_laser;
static void gsgl_opcoes(void) { { extern volatile int gsgl_cfg_drs; gsgl_cfg_drs = g_rdin; } gsgl_cfg_escala = g_ri; gsgl_cfg_aa = g_raa; gsgl_cfg_dith = g_rdith; gsgl_cfg_brilho = g_rbri; gsgl_cfg_contraste = g_rcon; gsgl_cfg_gama = g_rgam; }
volatile int g_ws_atual = -1;   // proporção escolhida (lida pela thread do jogo: projeção 3D, mods.c)
int g_progressivo = 1;   // ee_rt.c: full-height progressive display buffer (config progressivo=, env RDA_PROGRESSIVO)
static int g_filmes_cheios = 0;   // F1 -> Display -> Movies: 0 original (4:3 box), 1 fill the screen (whole picture), 2 zoom (crops the edges)
volatile int g_legendas_filme;      // the game's MOVIE CAPTION option (0x2DDFB8, ee_rt.c every VSync): captions show in the bar under the picture
static int g_ws = 1, g_fs = 2, g_escala = 4, g_nitidez = 25, g_aa = 1, g_vsync = 1, g_volume = 100, g_vol_musica = 100, g_vol_efeitos = 100, g_threads_cfg, g_vu1par_cfg = -1, g_entrelacado;
// Sharpening strength the filters really use: half of the bar's value. At the old full strength (NIS/FSR at
// their maximum) every edge of the HD-pack textures got a dark/bright halo and surfaces looked painted.
static float nitidez_efetiva(void) { return g_nitidez / 100.f * 0.5f; }
static int g_gl_filtro_ap = -1;
static volatile int g_menu, g_menu_sel; static DWORD g_menu_fechou;
static int g_keybind_menu;
volatile int g_opt_pointer;

static int g_teste_s;   // teste automático (config teste_segundos=N)
static int g_imgui_ok; static float g_fps_val; static char g_gpu_nome[128];   // menu F1 no estilo dos ports de PC (Dear ImGui)
extern int g_crosshair_style;
extern uint32_t mod_crosshair_frame(void);
static int g_crosshair_color, g_crosshair_size = 100;
static uint32_t g_crosshair[3];
static PortHud g_hud_frames[3];
#define WM_MENU_APLICA (WM_APP + 7)   // mudanças que mexem na janela: feitas fora do desenho
void audio_volume(float v); void audio_volumes_grupos(float musica, float efeitos);
extern volatile unsigned long g_flip_count;
#include "journal.h"
volatile int title_extra;
void title_open_extra(int item){PostMessage(g_wnd,WM_MENU_APLICA,item==TITLE_QUIT?3:4,0);}
unsigned long long pointer_debug_sample;
static char g_root[MAX_PATH];
extern volatile uint32_t g_host_pad;   // botões do controle no formato do PS2 (lido pelo servidor de controle)
extern volatile int g_host_lx, g_host_ly, g_host_rx, g_host_ry;

// renderizador gsgl com contextos compartilhados: a imagem fica numa textura que a janela mostra direto.
// fonte: o quadro executado (gs_frame_tex) ou uma imagem intermediária (gsgl_intermedio_tex)
static void present_tex(unsigned int (*fonte)(int, int*, int*))
{
    int w, h;
    EnterCriticalSection(&g_lock);
    int k = 0; while (k == g_pronto || k == g_lendo) k++;
    LeaveCriticalSection(&g_lock);
    GLuint t = fonte(k, &w, &h);
    if (!t) return;
    g_btex[k] = t; g_bw[k] = w; g_bh[k] = h;
    g_crosshair[k] = mod_crosshair_frame();
    g_hud_frames[k] = mod_hud_frame();
    EnterCriticalSection(&g_lock);
    g_pronto = k; g_new = 1;
    LeaveCriticalSection(&g_lock);
    conta_present();
    extern volatile int g_interp_cfg;
    if (g_interp_cfg==3 && PostMessageW(g_wnd,WM_APP+18,0,0)) return;
    InvalidateRect(g_wnd, 0, FALSE);
}
// quadros intermediários (gsgl_ponte.c): a janela já pegou a última imagem entregue?
int rda_janela_livre(void) { return g_gl_ok && g_wnd && (g_pronto < 0 || g_lendo == g_pronto); }
void rda_entrega_intermedio(void) { extern unsigned int gsgl_intermedio_tex(int, int*, int*); present_tex(gsgl_intermedio_tex); }
// Warm-up: the whole disc image, then the HD texture pack, read once in the background at start (low I/O
// priority, so the game's own reads go first). Areas, movies and HD textures then come from memory (the
// Windows file cache) the first time they are needed instead of from the drive: entering a new area no longer
// stalls the game thread on a cold read.
static char g_aquece_iso[MAX_PATH * 2], g_aquece_hd[MAX_PATH * 2];
static unsigned long long g_aquece_bytes;
static void aquece_arquivo(const char* path, uint8_t* buf, DWORD cap)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, 0);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    while (ReadFile(f, buf, cap, &n, 0) && n) g_aquece_bytes += n;
    CloseHandle(f);
}
static void aquece_pasta(const char* dir, uint8_t* buf, DWORD cap, int fundo)
{
    char pat[MAX_PATH * 2]; snprintf(pat, sizeof pat, "%s\*", dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char p[MAX_PATH * 2]; snprintf(p, sizeof p, "%s\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (fundo < 8) aquece_pasta(p, buf, cap, fundo + 1); }
        else aquece_arquivo(p, buf, cap);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
static DWORD WINAPI aquece_thread(LPVOID unused)
{
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);   // low CPU and I/O priority
    const DWORD cap = 4u << 20; uint8_t* buf = (uint8_t*)VirtualAlloc(0, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) return 0;
    const DWORD t0 = GetTickCount();
    if (g_aquece_iso[0]) aquece_arquivo(g_aquece_iso, buf, cap);
    const unsigned long long iso = g_aquece_bytes; const DWORD t1 = GetTickCount();
    fprintf(stderr, "[aquece] disco %.0f MB na memória em %.1f s\n", iso / 1048576.0, (t1 - t0) / 1000.0);
    if (g_aquece_hd[0]) aquece_pasta(g_aquece_hd, buf, cap, 0);
    fprintf(stderr, "[aquece] disco %.0f MB em %.1f s, texturas HD %.0f MB em %.1f s: tudo na memória\n", iso / 1048576.0, (t1 - t0) / 1000.0,
            (g_aquece_bytes - iso) / 1048576.0, (GetTickCount() - t1) / 1000.0);
    VirtualFree(buf, 0, MEM_RELEASE);
    return 0;
}
static void aquece_inicia(void)
{
    if (getenv("RDA_SEM_AQUECER")) return;
    HANDLE h = CreateThread(0, 0, aquece_thread, 0, 0, 0);
    if (h) CloseHandle(h);
}
// ------------------------------------------------------------------ quadro: chamado pelo runtime a cada VSync
static void present(void)
{
    static uint32_t tmp[1024 * 1024];
    int w, h;
    extern int gsgl_compartilhado(void); extern unsigned int gs_frame_tex(int k, int* w, int* h);
    if (g_gl_ok && gsgl_compartilhado()) { present_tex(gs_frame_tex); return; }
    extern const uint32_t* gs_frame_hd(int* w, int* h);
    const uint32_t* hd = gs_frame_hd(&w, &h);   // renderizador gsgl: já vem na resolução interna, em BGRA
    if (hd)
    {
        if ((size_t)w * h > BUFQ_PX) return;
        EnterCriticalSection(&g_lock);
        int k = 0; while (k == g_pronto || k == g_lendo) k++;
        LeaveCriticalSection(&g_lock);
        memcpy(g_bufq[k], hd, (size_t)w * h * 4);
        g_btex[k] = 0; g_bw[k] = w; g_bh[k] = h;
        g_crosshair[k] = mod_crosshair_frame();
        g_hud_frames[k] = mod_hud_frame();
        EnterCriticalSection(&g_lock);
        g_pronto = k; g_new = 1;
        LeaveCriticalSection(&g_lock);
        conta_present();
        InvalidateRect(g_wnd, 0, FALSE);
        return;
    }
    if (!gs_frame_rgba(tmp, &w, &h)) return;
    // desentrelaçamento: em modo campo o jogo alterna a imagem meia linha para cima e para baixo
    // a cada quadro (feito para TV). Misturar os dois últimos campos tira o tremor, como no PCSX2.
    {
        static uint32_t prev[1024 * 1024]; static int pw, ph;
        if (h <= 256 && pw == w && ph == h)
            for (int i = 0; i < w * h; i++)
            {
                uint32_t a = tmp[i], b = prev[i];
                prev[i] = a;
                tmp[i] = ((a & 0xFEFEFEFEu) >> 1) + ((b & 0xFEFEFEFEu) >> 1) + (a & b & 0x01010101u);
            }
        else { memcpy(prev, tmp, (size_t)w * h * 4); pw = w; ph = h; }
    }
    EnterCriticalSection(&g_lock);
    int k = 0; while (k == g_pronto || k == g_lendo) k++;   // buffer livre (nem o pronto, nem o que a janela mostra)
    LeaveCriticalSection(&g_lock);
    uint32_t* dst = g_bufq[k];
    for (int i = 0; i < w * h; i++) { uint32_t c = tmp[i]; dst[i] = ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }   // RGBA -> BGRX
    g_btex[k] = 0; g_bw[k] = w; g_bh[k] = h;
    g_crosshair[k] = mod_crosshair_frame();
    g_hud_frames[k] = mod_hud_frame();
    EnterCriticalSection(&g_lock);
    g_pronto = k; g_new = 1;
    LeaveCriticalSection(&g_lock);
    conta_present();
    InvalidateRect(g_wnd, 0, FALSE);
}

// ------------------------------------------------------------------ entrada (teclado + XInput) -> botões do PS2
typedef DWORD (WINAPI *XGetState)(DWORD, XINPUT_STATE*);
static XGetState g_xget;
static DWORD g_xslot = XUSER_MAX_COUNT;
static int g_pad_needs_release;
static ULONGLONG g_xretry;

static HMODULE carrega_xinput(void)
{
    static const char* const dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (unsigned i = 0; i < sizeof dlls / sizeof dlls[0]; ++i)
    {
        HMODULE dll = LoadLibraryExA(dlls[i], NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) continue;
        g_xget = (XGetState)GetProcAddress(dll, "XInputGetState");
        if (g_xget) return dll;
        FreeLibrary(dll);
    }
    return NULL;
}

// ---- Controllers that are not XInput (2026-12-07: "the game doesn't support a controller"): DualShock 4, DualSense
// and other DirectInput pads through winmm's joystick API, used only while no XInput pad answers. A thread of its own
// scans and polls them (a scan can block for a while on some drivers), the window thread reads the last sample as an
// XInput state. Button order of the Sony pads and of most DirectInput pads: 1 square, 2 cross, 3 circle, 4 triangle,
// 5 L1, 6 R1, 7 L2, 8 R2, 9 share/back, 10 options/start, 11 L3, 12 R3; axes X/Y left stick, Z/R right stick; POV d-pad.
static volatile LONG g_joy_seq;               // odd while being written
static XINPUT_STATE g_joy_amostra;
static volatile LONG g_joy_ok, g_joy_quer;    // a pad answered / someone asked for one recently
static short joy_eixo(DWORD v, UINT lo, UINT hi)
{
    if (hi <= lo) return 0;
    const double t = ((double)v - lo) / (double)(hi - lo) * 2.0 - 1.0;   // -1..1
    const int r = (int)(t * 32767.0);
    return (short)(r < -32768 ? -32768 : r > 32767 ? 32767 : r);
}
static DWORD WINAPI joy_thread(LPVOID unused)
{
    (void)unused;
    int id = -1; JOYCAPSA caps; DWORD pacote = 0;
    for (;;)
    {
        if (!InterlockedCompareExchange(&g_joy_quer, 0, 0)) { InterlockedExchange(&g_joy_ok, 0); id = -1; Sleep(500); continue; }
        if (id < 0)
        {
            const UINT n = joyGetNumDevs();
            for (UINT i = 0; i < n && i < 16; i++)
            {
                JOYCAPSA candidate;
                JOYINFOEX ji; memset(&ji, 0, sizeof ji); ji.dwSize = sizeof ji; ji.dwFlags = JOY_RETURNALL;
                if (joyGetPosEx(i, &ji) != JOYERR_NOERROR) continue;
                if (joyGetDevCapsA(i, &candidate, sizeof candidate) != JOYERR_NOERROR || candidate.wNumButtons < 4) continue;
                // Keep the first fallback, but prefer a pad over keyboard receivers without a hat.
                if (id >= 0 && !(candidate.wCaps & JOYCAPS_HASPOV)) continue;
                id = (int)i;
                caps = candidate;
                if (caps.wCaps & JOYCAPS_HASPOV) break;
            }
            if (id < 0) { InterlockedExchange(&g_joy_ok, 0); Sleep(2000); continue; }
            fprintf(stderr, "[controle] DirectInput: %s (id %d, %u botões, %u eixos)\n", caps.szPname, id, caps.wNumButtons, caps.wNumAxes);
        }
        JOYINFOEX ji; memset(&ji, 0, sizeof ji); ji.dwSize = sizeof ji; ji.dwFlags = JOY_RETURNALL;
        if (joyGetPosEx((UINT)id, &ji) != JOYERR_NOERROR) { InterlockedExchange(&g_joy_ok, 0); id = -1; Sleep(1000); continue; }
        XINPUT_STATE x; memset(&x, 0, sizeof x);
        XINPUT_GAMEPAD* g = &x.Gamepad; const DWORD b = ji.dwButtons;
        static const WORD mapa[12] = { XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_Y,
                                       XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, 0, 0,
                                       XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB };
        for (int i = 0; i < 12; i++) if (b >> i & 1) g->wButtons |= mapa[i];
        if (b & 0x40) g->bLeftTrigger = 255;
        if (b & 0x80) g->bRightTrigger = 255;
        // Devices without a POV hat can report zero at rest, which would mean Up.
        if ((caps.wCaps & JOYCAPS_HASPOV) && ji.dwPOV != JOY_POVCENTERED && ji.dwPOV <= 36000)
        {
            const DWORD a = ji.dwPOV;   // hundredths of a degree, 0 = up, clockwise
            if (a >= 31500 || a <= 4500) g->wButtons |= XINPUT_GAMEPAD_DPAD_UP;
            if (a >= 4500 && a <= 13500) g->wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;
            if (a >= 13500 && a <= 22500) g->wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;
            if (a >= 22500 && a <= 31500) g->wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;
        }
        g->sThumbLX = joy_eixo(ji.dwXpos, caps.wXmin, caps.wXmax);
        g->sThumbLY = (short)(-1 - joy_eixo(ji.dwYpos, caps.wYmin, caps.wYmax));   // XInput: up is positive
        if (caps.wNumAxes >= 4)
        {
            g->sThumbRX = joy_eixo(ji.dwZpos, caps.wZmin, caps.wZmax);
            g->sThumbRY = (short)(-1 - joy_eixo(ji.dwRpos, caps.wRmin, caps.wRmax));
        }
        x.dwPacketNumber = ++pacote;
        InterlockedIncrement(&g_joy_seq); MemoryBarrier();
        g_joy_amostra = x;
        MemoryBarrier(); InterlockedIncrement(&g_joy_seq);
        InterlockedExchange(&g_joy_ok, 1);
        Sleep(4);
    }
    return 0;
}
static BOOL joy_estado(XINPUT_STATE* st)
{
    static int iniciado;
    InterlockedExchange(&g_joy_quer, 1);
    if (!iniciado) { iniciado = 1; HANDLE h = CreateThread(NULL, 0, joy_thread, NULL, 0, NULL); if (h) CloseHandle(h); }
    if (!InterlockedCompareExchange(&g_joy_ok, 0, 0)) return FALSE;
    for (int t = 0; t < 4; t++)
    {
        const LONG a = g_joy_seq; MemoryBarrier();
        if (a & 1) continue;
        *st = g_joy_amostra; MemoryBarrier();
        if (g_joy_seq == a) return TRUE;
    }
    return FALSE;
}

// Gameplay and ImGui use the same controller on the window thread. Keep its slot while connected.
BOOL rda_xinput_state(XINPUT_STATE* state)
{
    static XINPUT_STATE cached;
    static ULONGLONG sampled_at = (ULONGLONG)-1;
    if (!g_wnd || IsIconic(g_wnd) || GetForegroundWindow() != g_wnd) return FALSE;
    if (!g_xget) return joy_estado(state);

    const ULONGLONG now = GetTickCount64();
    if (sampled_at != now)
    {
        sampled_at = now;
        if (g_xslot < XUSER_MAX_COUNT && g_xget(g_xslot, &cached) != ERROR_SUCCESS)
        {
            g_xslot = XUSER_MAX_COUNT;
            g_xretry = now + 250;
        }
        if (g_xslot == XUSER_MAX_COUNT && now >= g_xretry)
        {
            for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot)
            {
                if (g_xget(slot, &cached) != ERROR_SUCCESS) continue;
                g_xslot = slot;
                break;
            }
            g_xretry = now + 250;
        }
    }
    if (g_xslot == XUSER_MAX_COUNT) return joy_estado(state);   // no XInput pad: a DirectInput one, if any
    InterlockedExchange(&g_joy_quer, 0);
    *state = cached;
    return TRUE;
}

extern int mute_background,stick_zone,mouse_x_pct,mouse_y_pct,invert_mouse_x;
static void sync_volume(void){
    audio_volume(mute_background && GetForegroundWindow()!=g_wnd ? 0.f : g_volume/100.f);
}
static int pad_axis(int value, int deadzone)
{
    int zone=__atomic_load_n(&stick_zone,__ATOMIC_RELAXED);
    if(zone)deadzone=32767*zone/100;
    if (value > deadzone) return 128 + (value - deadzone) * 127 / (32767 - deadzone);
    if (value < -deadzone) return 128 + (value + deadzone) * 128 / (32768 - deadzone);
    return 128;
}

enum { B_SELECT = 0x0001, B_L3 = 0x0002, B_R3 = 0x0004, B_START = 0x0008, B_UP = 0x0010, B_RIGHT = 0x0020, B_DOWN = 0x0040, B_LEFT = 0x0080,
       B_L2 = 0x0100, B_R2 = 0x0200, B_L1 = 0x0400, B_R1 = 0x0800, B_TRI = 0x1000, B_CIR = 0x2000, B_CROSS = 0x4000, B_SQR = 0x8000 };

// ------------------------------------------------------------------ mouse (mira livre)
// O mouse fica preso na janela (cursor escondido) e o movimento vira o analógico: mirando (botão direito),
// mexe a mira para os lados e para cima/baixo; andando, vira o personagem. F10 solta/prende o mouse.
// Ajustes no config\rda.ini: mouse_sens=1.0, mouse_inverter_y=0, mouse=0 (desliga).
static volatile LONG g_mdx, g_mdy;
extern int g_shoulder_aim;
static int g_mouse_trava;   // a mouse button held across a game/menu change: ignored until let go
static volatile int g_mb_esq, g_mb_dir, g_mb_meio;                    // botões do mouse apertados (entrada bruta)
static uint32_t g_bind_esq = 0x4000, g_bind_dir = 0x0800;  // esquerdo = X (atira, testado no jogo), direito = R1 (mira)
static int g_mouse_on = 1, g_mouse_preso, g_mouse_inv;
static volatile int g_img_x, g_img_y, g_img_w, g_img_h;   // where the game image is in the window (mouse in the game's menus)
static float g_mouse_sens = 1.0f;
static int g_menu_cursor;   // pointer shown in a game menu
#include "gun_calibration.h"
extern int g_lightgun, g_gun_style, g_gun_request;
static GunCalibration gun_cal = {1500,1500,8500,8500}, gun_pending;
static int gun_step, gun_from_options;
void imgui_gun_target(int,int,float,float,int);
void lightgun_pointer(int x, int y, int width, int height, unsigned buttons, int active);
// The port draws one pointer of its own (F1 and the game's menus); the Windows cursor stays hidden over the
// window while it is shown (SetCursor(NULL) alone let the system cursor show on top of it on some PCs).
static int ponteiro_proprio(void) { return g_menu || g_keybind_menu || g_menu_cursor; }
static void cursor_os(int mostra)
{   // Reads the display count with a step TOWARD the wanted state and one back, so a visible cursor never dips below 0
    // for an instant (the old FALSE-then-TRUE read hid it for a moment on every pass: the cursor blinked, issue #14).
    if (mostra) { int n = ShowCursor(TRUE); if (n > 0) ShowCursor(FALSE); else while (n < 0) n = ShowCursor(TRUE); }
    else { int n = ShowCursor(FALSE); if (n < -1) ShowCursor(TRUE); else while (n >= 0) n = ShowCursor(FALSE); }
}
// Light gun (lightgun=1): in play the gun pointer is the mouse cursor, so over the focused window the Windows cursor
// hides and the port draws the crosshair where it points (the game draws no sight of its own in GunCon mode).
static volatile int g_gun_mira;   // in play with the light gun: poll_input sets it
static int cursor_some(void) { return ponteiro_proprio() || g_mouse_preso || (g_lightgun && GetForegroundWindow() == g_wnd); }
// Every pass of the window loop: over the game window, with the port's pointer up (or the mouse captured), the
// Windows cursor is hidden; anywhere else it shows. One place decides it, so no path that brings the port's pointer
// up can leave the Windows arrow on top of it.
static volatile int g_cursor_escondido;   // the Windows cursor is hidden over the window: only then the port draws its own
static void cursor_garante(void)
{
    if (!g_wnd) return;
    POINT pt; int sobre = 0;
    // (focused or not: the window under the mouse decides the cursor, so a game window the mouse passes over while
    // another window has the focus must hide it too, or both arrows show)
    HWND under = GetCursorPos(&pt) ? WindowFromPoint(pt) : NULL;
    if (under == g_wnd || (under && under == g_wnd_saida))
    {
        RECT r; POINT c = pt; ScreenToClient(g_wnd, &c);
        sobre = GetClientRect(g_wnd, &r) && c.x >= 0 && c.y >= 0 && c.x < r.right && c.y < r.bottom;
    }
    const int esconde = sobre && cursor_some();
    cursor_os(!esconde);   // (every pass: other paths change the count too)
    g_cursor_escondido = esconde;
    {   static int ant = -1;
        if (esconde != ant) { ant = esconde; CURSORINFO ci = { sizeof ci }; GetCursorInfo(&ci);
            fprintf(stderr, "[ponteiro] windows %s (sobre %d proprio %d preso %d, visivel agora %d)\n", esconde ? "escondido" : "visivel", sobre, ponteiro_proprio(), g_mouse_preso, (int)(ci.flags & CURSOR_SHOWING)); } }
    if (esconde) SetCursor(NULL);
}
static void prende_mouse(int on)
{
    if (!g_mouse_on || g_lightgun || !g_wnd) on = 0;
    if (on == g_mouse_preso) return;
    g_mouse_preso = on;
    if (on)
    {
        RECT r; GetClientRect(g_wnd, &r); POINT a = { r.left, r.top }, b = { r.right, r.bottom };
        ClientToScreen(g_wnd, &a); ClientToScreen(g_wnd, &b); RECT c = { a.x, a.y, b.x, b.y };
        // Keep relative input away from the resize border in windowed mode.
        if (r.right > 4 && r.bottom > 4) InflateRect(&c, -2, -2);
        ClipCursor(&c); cursor_os(0);
    }
    else { ClipCursor(0); cursor_os(!ponteiro_proprio() || GetForegroundWindow() != g_wnd); }
    InterlockedExchange(&g_mdx, 0); InterlockedExchange(&g_mdy, 0);
    __atomic_store_n(&g_pc_mdx, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_pc_mdy, 0, __ATOMIC_RELAXED);
}
// ------------------------------------------------------------------ entrada
// Três caminhos separados (ver mods.c):
//  1. Teclado e mouse no jogo: AÇÕES do PC (andar, virar, mirar, atirar, recarregar, examinar...) que entram
//     direto como comandos do jogo (g_pc_*), sem virar botão de controle.
//  2. Teclado e mouse nos menus do jogo (inventário, mapa, pausa, título), que só leem os botões do PS2:
//     setas/WASD navegam, E/Espaço confirmam, Esc/Backspace voltam, Enter é START.
//  3. Controle (XInput): botões e analógicos do PS2, como no console.
// Uma tecla que estava apertada quando o jogo troca entre jogo e menu só volta a valer depois de solta.
extern volatile uint32_t g_host_pad;
extern float g_mouse_sens_pc; extern int g_mouse_inv_pc;   // mods.c

// Teclas de cada ação: as do launcher (config\rda.ini, key_0..key_11, "Controles > Teclado e mouse").
// Os nomes são os do launcher (.NET Keys: "R", "Tab", "D1", "F5"...; "Shift", "Ctrl", "Espaço", "Esc";
// "Botão direito do mouse" etc.). WASD e as setas sempre andam.
#define VK_MOUSE_ESQ 0x101
#define VK_MOUSE_DIR 0x102
#define VK_MOUSE_MEIO 0x103
#define VK_MOUSE_LADO 0x104
static const int g_acao_launcher[12] = { -1, PC_CORRER, PC_MIRAR, PC_ATIRAR, PC_RECARREGAR, PC_VIRAR, PC_ACAO, PC_ACAO, PC_MENU, PC_MAPA, PC_MENU, -2 };
static const char* const g_tecla_padrao[12] = { "W A S D", "Shift", "Botão direito do mouse", "Botão esquerdo do mouse", "R", "Q", "Espaço", "E", "Tab", "M", "Esc", "F1" };
static char g_tecla_nome[12][64];
static int g_tecla_vk[12];          // código de cada ação do launcher (0 = nenhuma)
static int g_vk_menu_port = VK_F1;  // abre o menu do port (key_11)
static unsigned char g_pc_keys[256], g_pc_key_taps[256];
static int g_pc_bind[PC_N], g_mouse_bind[PC_N]; // -1 inherits launcher, 0 clears, otherwise button mask
static char g_pc_bind_path[MAX_PATH * 2];
static const int g_pc_andar[] = { 'W', 'S', 'A', 'D' };
static const int g_pc_setas[] = { VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT };
static volatile int g_mb_lado;      // botão lateral do mouse
static int vk_do_nome(const char* n)
{
    static const struct { const char* nome; int vk; } t[] = {
        { "Shift", VK_SHIFT }, { "ShiftKey", VK_SHIFT }, { "LShiftKey", VK_LSHIFT }, { "RShiftKey", VK_RSHIFT }, { "Ctrl", VK_CONTROL }, { "ControlKey", VK_CONTROL },
        { "Espaço", VK_SPACE }, { "Space", VK_SPACE }, { "Esc", VK_ESCAPE }, { "Escape", VK_ESCAPE }, { "Tab", VK_TAB }, { "Return", VK_RETURN }, { "Enter", VK_RETURN },
        { "Back", VK_BACK }, { "Capital", VK_CAPITAL }, { "CapsLock", VK_CAPITAL }, { "Menu", VK_MENU }, { "Alt", VK_MENU },
        { "Up", VK_UP }, { "Down", VK_DOWN }, { "Left", VK_LEFT }, { "Right", VK_RIGHT }, { "Insert", VK_INSERT }, { "Delete", VK_DELETE },
        { "Home", VK_HOME }, { "End", VK_END }, { "PageUp", VK_PRIOR }, { "Prior", VK_PRIOR }, { "PageDown", VK_NEXT }, { "Next", VK_NEXT },
        { "Oemtilde", VK_OEM_3 }, { "Oem3", VK_OEM_3 }, { "OemMinus", VK_OEM_MINUS }, { "Oemplus", VK_OEM_PLUS }, { "Oemcomma", VK_OEM_COMMA }, { "OemPeriod", VK_OEM_PERIOD },
        { "OemQuestion", VK_OEM_2 }, { "Oem2", VK_OEM_2 }, { "OemSemicolon", VK_OEM_1 }, { "Oem1", VK_OEM_1 }, { "OemQuotes", VK_OEM_7 }, { "Oem7", VK_OEM_7 },
        { "OemOpenBrackets", VK_OEM_4 }, { "Oem4", VK_OEM_4 }, { "OemCloseBrackets", VK_OEM_6 }, { "Oem6", VK_OEM_6 }, { "OemPipe", VK_OEM_5 }, { "Oem5", VK_OEM_5 },
        { "OemBackslash", VK_OEM_102 }, { "Oem102", VK_OEM_102 },
        { "Botão esquerdo do mouse", VK_MOUSE_ESQ }, { "Botão direito do mouse", VK_MOUSE_DIR }, { "Botão do meio do mouse", VK_MOUSE_MEIO }, { "Botão lateral do mouse", VK_MOUSE_LADO },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(n, t[i].nome)) return t[i].vk;
    if (n[0] >= 'A' && n[0] <= 'Z' && !n[1]) return n[0];                                      // letras
    if (n[0] == 'D' && n[1] >= '0' && n[1] <= '9' && !n[2]) return n[1];                       // D0..D9
    if (!strncmp(n, "NumPad", 6) && n[6] >= '0' && n[6] <= '9' && !n[7]) return VK_NUMPAD0 + n[6] - '0';
    if (n[0] == 'F' && n[1] >= '1' && n[1] <= '9') { int k = atoi(n + 1); if (k >= 1 && k <= 24) return VK_F1 + k - 1; }
    return 0;
}
static void teclas_do_launcher(void)
{
    for (int i = 0; i < 12; i++)
    {
        const char* n = g_tecla_nome[i][0] ? g_tecla_nome[i] : g_tecla_padrao[i];
        g_tecla_vk[i] = i == 0 ? 0 : vk_do_nome(n);
        if (i && !g_tecla_vk[i]) { fprintf(stderr, "[teclas] \"%s\" (key_%d) não reconhecida; usando %s\n", n, i, g_tecla_padrao[i]); g_tecla_vk[i] = vk_do_nome(g_tecla_padrao[i]); }
    }
    if (g_tecla_vk[11] > 0 && g_tecla_vk[11] < 0x100) g_vk_menu_port = g_tecla_vk[11];
    fprintf(stderr, "[teclas] correr %s | mirar %s | atirar %s | recarregar %s | virar 180 %s | ação %s / %s | inventário %s | mapa %s | pausa %s | menu do port %s\n",
            g_tecla_nome[1][0] ? g_tecla_nome[1] : g_tecla_padrao[1], g_tecla_nome[2][0] ? g_tecla_nome[2] : g_tecla_padrao[2], g_tecla_nome[3][0] ? g_tecla_nome[3] : g_tecla_padrao[3],
            g_tecla_nome[4][0] ? g_tecla_nome[4] : g_tecla_padrao[4], g_tecla_nome[5][0] ? g_tecla_nome[5] : g_tecla_padrao[5], g_tecla_nome[6][0] ? g_tecla_nome[6] : g_tecla_padrao[6],
            g_tecla_nome[7][0] ? g_tecla_nome[7] : g_tecla_padrao[7], g_tecla_nome[8][0] ? g_tecla_nome[8] : g_tecla_padrao[8], g_tecla_nome[9][0] ? g_tecla_nome[9] : g_tecla_padrao[9],
            g_tecla_nome[10][0] ? g_tecla_nome[10] : g_tecla_padrao[10], g_tecla_nome[11][0] ? g_tecla_nome[11] : g_tecla_padrao[11]);
}
static int vk_seguro(int vk)
{
    switch (vk)
    {
    case VK_MOUSE_ESQ: return g_mb_esq && !g_mouse_trava; case VK_MOUSE_DIR: return g_mb_dir && !g_mouse_trava; case VK_MOUSE_MEIO: return g_mb_meio && !g_mouse_trava; case VK_MOUSE_LADO: return (g_mb_lado&1) && !g_mouse_trava; case VK_MOUSE_LADO+1: return (g_mb_lado&2) && !g_mouse_trava;
    case 0: return 0;
    default: return (GetAsyncKeyState(vk) & 0x8000) != 0;
    }
}

static void mouse_mapping(unsigned por_botao[PC_MOUSE_BUTTONS])
{
    memset(por_botao, 0, PC_MOUSE_BUTTONS * sizeof *por_botao);
    for (int i = 1; i < 11; ++i)
    {
        const int botao = g_tecla_vk[i] - VK_MOUSE_ESQ;
        if (botao >= 0 && botao < PC_MOUSE_BUTTONS)
            por_botao[botao] |= 1u << g_acao_launcher[i];
    }
    if (!por_botao[VK_MOUSE_MEIO - VK_MOUSE_ESQ])
        por_botao[VK_MOUSE_MEIO - VK_MOUSE_ESQ] = 1u << PC_RECARREGAR;

    por_botao[4]=por_botao[3]; // the launcher groups the two side buttons
    for(int a=0;a<PC_N;a++)if(g_mouse_bind[a]>=0){
        for(int b=0;b<PC_MOUSE_BUTTONS;b++){
            por_botao[b]&=~(1u<<a);
            if(g_mouse_bind[a]&(1<<b))por_botao[b]|=1u<<a;
        }
    }
}
void pc_bind_mouse(unsigned por_botao[PC_MOUSE_BUTTONS]){
    mouse_mapping(por_botao);
}
static void mouse_gameplay(unsigned por_botao[PC_MOUSE_BUTTONS]){
    mouse_mapping(por_botao);
    if(g_lightgun){memset(por_botao,0,PC_MOUSE_BUTTONS*sizeof(unsigned));return;}
    extern int g_mouse_separado;
    if (!g_mouse_separado)
        for (int i = 0; i < PC_MOUSE_BUTTONS; ++i)
            if (por_botao[i] & (1u << PC_MIRAR))
                por_botao[i] = (por_botao[i] & ~(1u << PC_MIRAR)) | (1u << PC_ATIRAR);
}
static int pc_bind_valido(unsigned vk)
{
    return vk == 0 || (vk >= VK_BACK && vk <= VK_OEM_102 &&
           vk != VK_ESCAPE && vk != VK_F8 && vk != VK_F9 && vk != VK_F10 && vk != VK_F11 &&
           vk != VK_LWIN && vk != VK_RWIN && vk != VK_MENU && vk != VK_LMENU && vk != VK_RMENU);
}

static void pc_bind_carrega(void)
{
    snprintf(g_pc_bind_path, sizeof g_pc_bind_path, "%s\\config\\keybinds.ini", g_root);
    for (int a = 0; a < PC_N; ++a)
    {
        char id[12];
        snprintf(id, sizeof id, "action_%d", a);
        const unsigned vk = GetPrivateProfileIntA("Keyboard", id, -1, g_pc_bind_path);
        g_pc_bind[a] = pc_bind_valido(vk) ? (int)vk : -1;
        unsigned mask=GetPrivateProfileIntA("Mouse",id,-1,g_pc_bind_path);
        g_mouse_bind[a]=mask<(1u<<PC_MOUSE_BUTTONS)?(int)mask:-1;
    }
}

static int bind_save(const char* section,const int values[PC_N]){
    char entries[PC_N*24+1]={0};
    int used=0;
    for(int a=0;a<PC_N;a++)
        used+=snprintf(entries+used,sizeof entries-used,"action_%d=%d",a,values[a])+1;
    return WritePrivateProfileSectionA(section,entries,g_pc_bind_path)!=0;
}
int pc_bind_mouse_set(int action,int button){
    if(action<0||action>=PC_N||button< -1||button>=PC_MOUSE_BUTTONS)return 0;
    unsigned map[PC_MOUSE_BUTTONS];mouse_mapping(map);
    if(button>=0){
        for(int a=0;a<PC_N;a++)if(a!=action && (map[button]&(1u<<a)))return -1-a;
    }
    int old=g_mouse_bind[action];
    g_mouse_bind[action]=button<0?0:1<<button;
    if(!bind_save("Mouse",g_mouse_bind)){g_mouse_bind[action]=old;return -100;}
    return 1;
}

int pc_bind_le(int acao)
{
    if (acao < 0 || acao >= PC_N) return 0;
    if (g_pc_bind[acao] >= 0) return g_pc_bind[acao];
    if (acao <= PC_DIR) return g_pc_andar[acao];
    for (int i = 1; i < 11; ++i)
        if (g_acao_launcher[i] == acao && g_tecla_vk[i] > 0 && g_tecla_vk[i] < 256)
            return g_tecla_vk[i];
    return 0;
}

static int pc_bind_usa(int acao, int vk)
{
    if (g_pc_bind[acao] >= 0) return g_pc_bind[acao] == vk;
    if (acao <= PC_DIR) return g_pc_andar[acao] == vk || g_pc_setas[acao] == vk;
    for (int i = 1; i < 11; ++i)
        if (g_acao_launcher[i] == acao && g_tecla_vk[i] == vk) return 1;
    return 0;
}

int pc_bind_muda(int acao, unsigned vk)
{
    if (acao < 0 || acao >= PC_N || !pc_bind_valido(vk) ||
        (vk && g_imgui_ok && imgui_f1_usa_tecla(vk, 0))) return 0;
    for (int a = 0; a < PC_N; ++a)
        if (a != acao && vk && pc_bind_usa(a, (int)vk)) return -1-a;
    int old=g_pc_bind[acao];
    g_pc_bind[acao] = (int)vk;
    if(!bind_save("Keyboard",g_pc_bind)){g_pc_bind[acao]=old;return -100;}
    fprintf(stderr, "[keybind] action %d = VK %u\n", acao, vk);
    return 1;
}

int pc_bind_restaura(void)
{
    int defaults[PC_N];
    for(int a=0;a<PC_N;a++)defaults[a]=-1;
    if(!bind_save("Keyboard",defaults))return 0;
    if(!bind_save("Mouse",defaults)){
        bind_save("Keyboard",g_pc_bind);
        return 0;
    }
    memcpy(g_pc_bind,defaults,sizeof defaults);
    memcpy(g_mouse_bind,defaults,sizeof defaults);
    return 1;
}

static int pc_tecla(const unsigned char trava[256], int vk)
{
    return vk > 0 && vk < 256 && !trava[vk] && (g_pc_keys[vk] || g_pc_key_taps[vk]);
}

static int pc_acao_teclado(const unsigned char trava[256], int acao)
{
    if (g_pc_bind[acao] >= 0) return pc_tecla(trava, g_pc_bind[acao]);
    if (acao <= PC_DIR)
    {
        return pc_tecla(trava, g_pc_andar[acao]) || pc_tecla(trava, g_pc_setas[acao]);
    }
    for (int i = 1; i < 11; ++i)
        if (g_acao_launcher[i] == acao && pc_tecla(trava, g_tecla_vk[i])) return 1;
    return 0;
}

static void grava_glitch_auto(void)
{   // a primeira leitura de alvo com páginas sobrescritas (o caso do glitch roxo/verde): grava 8 quadros
    extern char g_dump_req_path[512]; extern void gs_dump_pedir(int);
    snprintf(g_dump_req_path, sizeof g_dump_req_path, "%s\\logs\\glitch_auto.gsd", g_root);
    gs_dump_pedir(8);
}
int tela_classica(void);   // mods.c: classic mode, the game's own GET ITEM / file reader / floor map is up
static int em_jogo_agora(void)
{   // o jogo entregou comandos ao jogador nos últimos VSyncs: está no jogo (fora de menus)
    extern unsigned long g_vsync_count;
    if (pega_visivel()) return 0;   // GET ITEM: a menu, even while the game still hands the player commands
    if (fv_nativo() || mv_nativo() || tela_classica()) return 0;   // a file read from the floor: the reader, not play
    return g_pc_em_jogo_vs && g_vsync_count - g_pc_em_jogo_vs < 4;
}

static int em_menu_firme(void)
{
    extern unsigned long g_vsync_count;
    if (pega_visivel() || fv_nativo() || mv_nativo() || tela_classica()) return 1;
    return !g_pc_em_jogo_vs || g_vsync_count - g_pc_em_jogo_vs >= 15;
}
// ---- mouse in the game's own menus ----
// The renderer publishes the text sprites of each frame (gs_gl.c). Moving the mouse in a menu releases it
// and shows the pointer. Hovering an entry moves the game's highlight there, and a click confirms it: the
// port presses the d-pad toward the entry, one step at a time, until the highlighted entry (the one tinted
// differently from its column or row) is the one under the pointer, then presses X.
typedef struct { float x0, y0, x1, y1; uint32_t key, cor; } GsMenuItem;   // cor: 0xAABBGGRR on screen, alpha 128 = opaque (gs_gl.c)
extern GsMenuItem g_gs_menu_itens[2][96]; extern volatile int g_gs_menu_n[2], g_gs_menu_pub; extern volatile unsigned g_gs_menu_seq;
extern int g_progressivo;
static volatile int g_menu_mouse_moveu;
static volatile unsigned g_mb_esq_toques, g_mb_dir_toques;   // left presses (a quick click can start and end between two reads)
static int menu_itens(GsMenuItem* out)
{
    int w = __atomic_load_n(&g_gs_menu_pub, __ATOMIC_ACQUIRE);
    if (w < 0) return 0;
    int n = g_gs_menu_n[w]; if (n > 96) n = 96;
    memcpy(out, g_gs_menu_itens[w], n * sizeof *out);
    return n;
}
static int menu_alinhado(const GsMenuItem* a, const GsMenuItem* b)
{
    const float ax = (a->x0 + a->x1) * 0.5f, bx = (b->x0 + b->x1) * 0.5f, ay = (a->y0 + a->y1) * 0.5f, by = (b->y0 + b->y1) * 0.5f;
    return fabsf(a->x0 - b->x0) < 8 || fabsf(ax - bx) < 8 || fabsf(ay - by) < 6;
}
static int menu_mesmo(const GsMenuItem* a, const GsMenuItem* b)
{   // the same entry (a text and its shadow are drawn a pixel or two apart)
    return fabsf(a->x0 - b->x0) < 5 && fabsf(a->y0 - b->y0) < 5 && fabsf(a->x1 - b->x1) < 5;
}
static int menu_sob(const GsMenuItem* it, int n, float x, float y)
{
    int best = -1; float area = 1e9f;
    for (int i = 0; i < n; i++)
        if (x >= it[i].x0 - 6 && x <= it[i].x1 + 6 && y >= it[i].y0 - 4 && y <= it[i].y1 + 4)
        { float a = (it[i].x1 - it[i].x0) * (it[i].y1 - it[i].y0); if (a < area) { area = a; best = i; } }
    return best;
}
static int menu_destaque(const GsMenuItem* it, int n, int t)
{   // among the entries aligned with t: the one whose tint/palette no other aligned entry shares
    int al[96], na = 0;
    for (int i = 0; i < n; i++) if (menu_alinhado(&it[i], &it[t])) al[na++] = i;
    {   // only the list t belongs to: the aligned entries reached from t in steps of at most 48 px down a
        // column (220 px along a row). Text far below in the same column (the map screen's information line)
        // was taken for the highlight, and steering toward it changed the floor on its own.
        int dentro[96] = { 0 }, mudou = 1, k = 0;
        for (int a = 0; a < na; a++) if (al[a] == t) dentro[a] = 1;
        while (mudou) {
            mudou = 0;
            for (int a = 0; a < na; a++) if (!dentro[a])
                for (int b = 0; b < na; b++) if (dentro[b]) {
                    const GsMenuItem *A = &it[al[a]], *B = &it[al[b]];
                    const float dx = fabsf((A->x0 + A->x1) - (B->x0 + B->x1)) * 0.5f, dy = fabsf((A->y0 + A->y1) - (B->y0 + B->y1)) * 0.5f;
                    if ((dy <= 48 && dx <= 40) || (dy <= 6 && dx <= 220)) { dentro[a] = 1; mudou = 1; break; }
                }
        }
        for (int a = 0; a < na; a++) if (dentro[a]) al[k++] = al[a];
        na = k;
    }
    {   // the title and option menus enlarge the highlighted entry
        int maior = -1, n_maior = 0;
        for (int a = 0; a < na; a++)
        {
            const float h = it[al[a]].y1 - it[al[a]].y0; int menores = 0;
            for (int b = 0; b < na; b++) if (b != a && h > (it[al[b]].y1 - it[al[b]].y0) * 1.15f) menores++;
            if (na >= 2 && menores == na - 1) { if (maior < 0 || !menu_mesmo(&it[maior], &it[al[a]])) n_maior++; maior = al[a]; }
        }
        if (n_maior == 1) return maior;
    }
    int achado = -1, distintos = 0;
    for (int a = 0; a < na; a++)
    {
        int cnt = 0; for (int b = 0; b < na; b++) if (it[al[b]].key == it[al[a]].key) cnt++;
        if (cnt == 1) { if (achado < 0 || !menu_mesmo(&it[achado], &it[al[a]])) distintos++; achado = al[a]; }
    }
    if (na >= 3 && distintos == 1) return achado;
    {   // two entries (a YES / NO prompt, a list with two saves): no shared tint to go by, so the colour decides.
        // A coloured entry beside a grey one is the highlight (YES in green), else a clearly brighter one (the
        // chosen save; the other is dimmed). Separators ("/") and single digits are left out. Before, nothing
        // was found here and a click confirmed whatever was highlighted: a click on NO loaded the save.
        int c2[96], k = 0; float largura = 0;
        for (int a = 0; a < na; a++) largura = fmaxf(largura, it[al[a]].x1 - it[al[a]].x0);
        for (int a = 0; a < na; a++)
        {
            const GsMenuItem* A = &it[al[a]];
            if (largura >= 24 && A->x1 - A->x0 < 16) continue;
            int dup = -1; for (int b = 0; b < k; b++) if (menu_mesmo(&it[c2[b]], A)) dup = b;
            if (dup < 0) c2[k++] = al[a];
        }
        if (k == 2)
        {
            int sat[2], lum[2];
            for (int i = 0; i < 2; i++) {
                const uint32_t c = it[c2[i]].cor; const int r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255;
                const int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
                const int al = (int)(c >> 24); sat[i] = (mx - mn) * al / 128; lum[i] = (r + g + b) * al / 128;   // dimmed entries: lower alpha
            }
            if (abs(sat[0] - sat[1]) > 40) return sat[0] > sat[1] ? c2[0] : c2[1];
            if (abs(lum[0] - lum[1]) > 60) return lum[0] > lum[1] ? c2[0] : c2[1];
        }
    }
    return -1;
}
// The pickup question's YES and NO (GET ITEM): the game draws them as text sprites at the end of the question's last
// line, the chosen one in green, with only a "/" between them. Found from the frame's text: the green entry and its
// closest neighbour on the same line (the "/" is too narrow to count; the question's text, or the LIMIT box, sits
// further away), the left one of the two being YES. Not from the game's answer in RAM: that changes a frame before the
// picture does. The last pair found is kept while the question stays up (a frame can miss the text).
volatile float g_pega_ret[2][4]; volatile int g_pega_ret_ok, g_pega_mouse = -1;
static int pega_verde(uint32_t c)
{
    const int r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255;
    return g > 90 && g > r + 40 && g > b + 40;
}
static int pega_em(const GsMenuItem* it, int n, float x, float y)
{
    static GsMenuItem par[2]; static int tem; static unsigned long visto;
    extern unsigned long g_vsync_count;
    if (g_vsync_count - visto > 30) tem = 0;   // a new question
    visto = g_vsync_count;
    int h = -1;
    for (int i = 0; i < n; i++)
        if (pega_verde(it[i].cor) && it[i].x1 - it[i].x0 >= 16 && it[i].y0 >= 240 && (h < 0 || it[i].y0 > it[h].y0)) h = i;
    if (h >= 0)
    {
        const float hy = (it[h].y0 + it[h].y1) * 0.5f;
        // the other answer: the closest neighbour with the "/" (a narrow entry) between the two; without a "/" on the
        // line, the closest one less than 16 px away (the gap across a "/"; the question's text sits further). The
        // gap depends on the layout: with the port's frame the game no longer narrows this text (about 25 px).
        int o = -1, o_barra = 0; float melhor = 1e9f;
        for (int i = 0; i < n; i++)
        {
            const GsMenuItem* A = &it[i];
            if (i == h || menu_mesmo(A, &it[h]) || A->x1 - A->x0 < 20 || fabsf((A->y0 + A->y1) * 0.5f - hy) > 6) continue;
            if (A->x1 - A->x0 > 3.0f * (it[h].x1 - it[h].x0) + 24) continue;   // (YES and NO: short words)
            const int direita = A->x0 >= it[h].x1 - 2;
            if (!direita && A->x1 > it[h].x0 + 2) continue;
            const float g0 = direita ? it[h].x1 : A->x1, g1 = direita ? A->x0 : it[h].x0, vao = g1 - g0;
            int barra = 0;
            for (int k = 0; k < n && !barra; k++)
            {
                const GsMenuItem* B = &it[k];
                const float bx = (B->x0 + B->x1) * 0.5f;
                barra = B->x1 - B->x0 < 20 && fabsf((B->y0 + B->y1) * 0.5f - hy) <= 6 && bx > g0 - 1 && bx < g1 + 1;
            }
            if (barra > o_barra || (barra == o_barra && vao < melhor)) { if (barra || vao < 16.0f) { melhor = vao; o = i; o_barra = barra; } }
        }
        if (o >= 0)
        {
            const int sim_e_h = it[h].x0 < it[o].x0;   // the left one is YES
            par[sim_e_h ? 1 : 0] = it[h]; par[sim_e_h ? 0 : 1] = it[o]; tem = 1;
            for (int k = 0; k < 2; k++) { g_pega_ret[k][0] = par[k].x0; g_pega_ret[k][1] = par[k].y0; g_pega_ret[k][2] = par[k].x1; g_pega_ret[k][3] = par[k].y1; }
            static int lg = -1; static float lx = -1; if (lg < 0) lg = getenv("RDA_PEGA_LOG") != NULL;
            if (lg && fabsf(par[0].x0 - lx) > 0.5f) { lx = par[0].x0; fprintf(stderr, "[pega] NO %.0f,%.0f-%.0f,%.0f YES %.0f,%.0f-%.0f,%.0f\n",
                par[0].x0, par[0].y0, par[0].x1, par[0].y1, par[1].x0, par[1].y0, par[1].x1, par[1].y1); }
        }
    }
    g_pega_ret_ok = tem;
    if (!tem) return -1;
    for (int k = 0; k < 2; k++)
        if (x >= par[k].x0 - 6 && x <= par[k].x1 + 6 && y >= par[k].y0 - 5 && y <= par[k].y1 + 5) return k;
    return -1;
}
static void menu_mouse_fim(int ativo)
{
    if (g_menu_cursor) { g_menu_cursor = 0; if (ativo) prende_mouse(1); else if (!g_menu) cursor_os(1); InvalidateRect(g_wnd, 0, FALSE); }
    g_menu_mouse_moveu = 0;
}
extern GsMenuItem g_gs_menu_cursor[2];
static int menu_cursor(GsMenuItem* out)
{   // the inventory's gold cursor frame this frame (gs_gl.c), if there is one
    int w = __atomic_load_n(&g_gs_menu_pub, __ATOMIC_ACQUIRE);
    if (w < 0) return 0;
    *out = g_gs_menu_cursor[w];
    return out->key == 1;
}
// where the pointer steers the inventory's frame: the item grid and Menu Select (game-screen coordinates)
static int inv_area(float x, float y) { return (x >= 110 && x <= 432 && y >= 70 && y <= 392) || (x >= 20 && x <= 112 && y >= 70 && y <= 250); }
static float g_rolou_x = -1, g_rolou_y = -1;   // inventory: the row cell a hover or click last scrolled to
static int g_pulso_x, g_pulso_tri;
static volatile LONG g_roda;   // wheel notches not yet sent (game menus)
static DWORD g_confirmou_t;   // when a click last confirmed an entry
// The EE may poll after the pointer has moved. Pair the press with
// its client position and discard it if the viewport changed meanwhile.
static SRWLOCK press_lock=SRWLOCK_INIT;
static struct { unsigned serial; POINT pt; int x,y,w,h; } menu_press;
static unsigned g_menu_toques_ant;   // last left click handled by the game's menus
#define CONFIRMA() (g_pulso_x = 3, g_confirmou_t = GetTickCount())
// something on screen the pointer can use: menu text this frame (gs_gl.c), or the inventory's frame
static int menu_tem_alvo(void)
{
    if (pega_visivel() || cartao_nativo() || titulo_nativo() || carga_nativa() || opt_nativa() || inv_nativo() || mv_nativo() || fv_nativo() || ui_transicao()) return 1;   // the title's menus and Load Games, drawn by the port
    const int w = __atomic_load_n(&g_gs_menu_pub, __ATOMIC_ACQUIRE);
    if (w >= 0 && g_gs_menu_n[w] > 0) return 1;
    extern volatile int g_inventario_aberto;
    return __atomic_load_n(&g_inventario_aberto, __ATOMIC_RELAXED) != 0;
}
static int menu_mouse(uint32_t* b)
{   // returns 1 when the left button was handled here
    // nav: steering the game's highlight to the entry (or inventory cell) under the pointer, one d-pad press at
    // a time: press for two reads, then wait until the highlight moved (or give up: nothing there to reach)
    static struct { int on, clique, passos, fase, segura, linhas, espera, quer; uint32_t dir; float x, y; GsMenuItem antes; unsigned seq; } nav;
    static float hx = -1, hy = -1; static DWORD hover_t;
    if (!g_mouse_on && !opt_nativa()) return 0;
    // The pointer is for menus only. Out of control without one on screen (a door, a cutscene, an event
    // camera, a death) moving the mouse used to bring it up over the picture all the same, and it stayed.
    // Now it comes up only over a menu, and goes away (the mouse captured again) a second after the menu.
    {
        static int sem_alvo;
        const int alvo_ok = menu_tem_alvo();
        { static int teste = -1; if (teste < 0) teste = getenv("RDA_CLIQUE") != NULL || getenv("RDA_PONTEIRO") != NULL; if (teste) sem_alvo = 0; }
        sem_alvo = alvo_ok ? 0 : sem_alvo + 1;
        { static int lg = -1; if (lg < 0) lg = getenv("RDA_ALVO_LOG") != NULL; extern unsigned long g_vsync_count;
          if (lg && g_vsync_count % 30 == 0) fprintf(stderr, "[alvo] v%lu menu na tela %d\n", g_vsync_count, alvo_ok); }
        if (!alvo_ok) g_menu_mouse_moveu = 0;
        if (g_menu_cursor && sem_alvo > 60 && getenv("RDA_CLIQUE") == NULL && getenv("RDA_PONTEIRO") == NULL)
        {   g_menu_cursor = 0; if (GetForegroundWindow() == g_wnd) prende_mouse(1); InvalidateRect(g_wnd, 0, FALSE); }
    }
    if (g_menu_mouse_moveu || (g_lightgun && !g_menu_cursor && menu_tem_alvo()))
    {
        g_menu_mouse_moveu = 0;
        if (!g_menu_cursor || g_mouse_preso)
        {   // the pointer shows up in the middle of the picture (the hidden cursor sat wherever play left it, often an edge)
            const int novo = !g_menu_cursor;
            g_menu_cursor = 1; prende_mouse(0);
            if (novo && !g_lightgun && g_img_w > 0) { POINT c = { g_img_x + g_img_w / 2, g_img_y + g_img_h / 2 }; ClientToScreen(g_wnd, &c); SetCursorPos(c.x, c.y); }
        }
    }
    { static int teste = -1; if (teste < 0) teste = getenv("RDA_CLIQUE") != NULL || getenv("RDA_PONTEIRO") != NULL; if (teste) g_menu_cursor = 1; }
    if (!g_menu_cursor || g_img_w <= 0 || g_img_h <= 0) { g_menu_toques_ant = g_mb_esq_toques; nav.on = 0; return 0; }
    POINT pt;
    static int scripted=-1;
    if(scripted<0) scripted=getenv("RDA_CLIQUE") || getenv("RDA_PONTEIRO");
    if (!GetCursorPos(&pt) || !ScreenToClient(g_wnd,&pt) || (!scripted && GetForegroundWindow()!=g_wnd)) {
        g_menu_toques_ant=g_mb_esq_toques; nav.on=0; return 1;
    }
    const unsigned toques=__atomic_load_n(&g_mb_esq_toques,__ATOMIC_ACQUIRE);
    if(toques!=g_menu_toques_ant && !scripted && !g_lightgun){
        AcquireSRWLockShared(&press_lock);
        if(menu_press.serial==toques && menu_press.x==g_img_x && menu_press.y==g_img_y &&
           menu_press.w==g_img_w && menu_press.h==g_img_h)pt=menu_press.pt;
        else g_menu_toques_ant=toques;
        ReleaseSRWLockShared(&press_lock);
    }
    int simulated=0;
    float gx = (pt.x - g_img_x) * 640.0f / g_img_w, gy = (pt.y - g_img_y) * (g_progressivo ? 480.0f : 448.0f) / g_img_h;
    int clique_teste = 0;
    {   // test: RDA_CLIQUE="x,y@vsync;..." clicks at those game-screen coordinates (the test pointer stays there)
        static const char* cl = (const char*)1; static unsigned long feito; static float tx = -1, ty;
        if (cl == (const char*)1) cl = getenv("RDA_CLIQUE");
        extern unsigned long g_vsync_count;
        for (const char* p = cl; p && *p; ) { float x, y; unsigned long v; int k = 0;
            if (sscanf(p, "%f,%f@%lu%n", &x, &y, &v, &k) != 3) break;
            if (g_vsync_count >= v && feito < v) { feito = v; tx = x; ty = y; clique_teste = 1; fprintf(stderr, "[clique] %.0f,%.0f\n", x, y); }
            p += k; if (*p == ';') p++; }
        {   // test: RDA_PONTEIRO="x,y@vsync;..." only moves the test pointer there (hover)
            static const char* po = (const char*)1; static unsigned long feito_p;
            if (po == (const char*)1) po = getenv("RDA_PONTEIRO");
            for (const char* p = po; p && *p; ) { float x, y; unsigned long v; int k = 0;
                if (sscanf(p, "%f,%f@%lu%n", &x, &y, &v, &k) != 3) break;
                if (g_vsync_count >= v && feito_p < v) { feito_p = v; tx = x; ty = y; fprintf(stderr, "[ponteiro] %.0f,%.0f\n", x, y); }
                p += k; if (*p == ';') p++; }
            if (po) cl = cl ? cl : "";
        }
        if (cl && tx >= 0)
        {   // Mirror the test pointer in window coordinates.
            simulated=1; gx = tx; gy = ty;
            pt.x = (LONG)(g_img_x + tx * g_img_w / 640.0f); pt.y = (LONG)(g_img_y + ty * g_img_h / (g_progressivo ? 480.0f : 448.0f));
        }
    }
    static GsMenuItem it[96]; const int n = menu_itens(it);
    GsMenuItem cur; const int grade = menu_cursor(&cur);
    if (g_rolou_x >= 0 && (!grade || fabsf(gx - g_rolou_x) > 30 || fabsf(gy - g_rolou_y) > 30)) g_rolou_x = -1;   // left that row cell   // the inventory: the frame is the highlight
    const unsigned seq = __atomic_load_n(&g_gs_menu_seq, __ATOMIC_ACQUIRE);
    int clicou = (toques != g_menu_toques_ant && !g_mouse_trava) || clique_teste; g_menu_toques_ant = toques;
    // the second click of a double click that already confirmed (on the entry that was highlighted): the next
    // screen is coming in, often still empty, and it took that click as one more X (NO reopened the prompt)
    static POINT previous_press;
    if (clicou && !simulated) {
        if (g_confirmou_t && GetTickCount()-g_confirmou_t<GetDoubleClickTime() &&
            labs(pt.x-previous_press.x)*2<=GetSystemMetrics(SM_CXDOUBLECLK) &&
            labs(pt.y-previous_press.y)*2<=GetSystemMetrics(SM_CYDOUBLECLK)) clicou=0;
        else previous_press=pt;
    }
    // GS sprites and port overlays have different logical heights.
    const float sprite_y=gy;
    if(!simulated) gy=menu_y(pt.y,g_img_y,g_img_h,480);
    { extern int g_dev_cheats; if(g_dev_cheats){
        float xy[2]={gx,gy};unsigned long long sample;
        memcpy(&sample,xy,sizeof sample);
        __atomic_store_n(&pointer_debug_sample,sample,__ATOMIC_RELEASE);
    }}
    if (mv_nativo() || fv_nativo())
    {   // the detailed floor map (drag it, arrows glide it) / the file reader (a click turns the page, the arrows turn
        // back and forth); BACK on both (mods.c mv_* / fv_*: the map's own position, the game's page commands)
        const int mapa = mv_nativo();
        const int item = vista_em(gx, gy, mapa);
        static int arrasta; static float ax, ay;
        g_vista_mouse = arrasta ? VISTA_AREA : item;
        if (mapa)
        {
            if (clicou && item == VISTA_AREA && g_mb_esq) { arrasta = 1; ax = gx; ay = gy; }
            if (arrasta)
            {
                if (!g_mb_esq) arrasta = 0;
                else
                {   // whole pixels only; the rest stays for the next move
                    const int dx = (int)(gx - ax), dy = (int)(gy - ay);
                    if (dx || dy) { __atomic_add_fetch(&g_mv_dx, dx, __ATOMIC_ACQ_REL); __atomic_add_fetch(&g_mv_dy, dy, __ATOMIC_ACQ_REL); ax += dx; ay += dy; }
                }
            }
        }
        else arrasta = 0;
        if (clicou && item >= 0)
        {
            if (item == VISTA_VOLTA) { if (mapa) __atomic_store_n(&g_mv_cmd, MV_VOLTA, __ATOMIC_RELEASE); else __atomic_store_n(&g_fv_cmd, FV_VOLTA, __ATOMIC_RELEASE); }
            else if (mapa)
            {
                if (item == VISTA_ESQ && mv_pode(item)) __atomic_add_fetch(&g_mv_gx, MV_PASSO, __ATOMIC_ACQ_REL);
                else if (item == VISTA_DIR && mv_pode(item)) __atomic_add_fetch(&g_mv_gx, -MV_PASSO, __ATOMIC_ACQ_REL);
                else if (item == VISTA_CIMA && mv_pode(item)) __atomic_add_fetch(&g_mv_gy, MV_PASSO, __ATOMIC_ACQ_REL);
                else if (item == VISTA_BAIXO && mv_pode(item)) __atomic_add_fetch(&g_mv_gy, -MV_PASSO, __ATOMIC_ACQ_REL);
            }
            else if (item == VISTA_ESQ) __atomic_store_n(&g_fv_cmd, FV_ANT, __ATOMIC_RELEASE);
            else if (item == VISTA_DIR || item == VISTA_AREA) __atomic_store_n(&g_fv_cmd, FV_PROX, __ATOMIC_RELEASE);
            g_confirmou_t = GetTickCount();
        }
        nav.on = 0; hover_t = 0;
        return 1;
    }
    g_vista_mouse = -1;
    if (inv_nativo())
    {   // the inventory's ITEM page (the port's): hovering a Menu Select entry or a column chooses it, a click opens
        // the entry / brings the clicked item under the cursor, a click on the framed item uses or equips it
        // (mods.c inv_*: the game's own selectors and column commands)
        static float ix_ant = -1, iy_ant = -1; static int item_ant = -2;
        const int pagina = g_inv_pagina;
        int item = inv_item_em(gx, gy);
        const int mexeu = gx != ix_ant || gy != iy_ant; ix_ant = gx; iy_ant = gy;
        if (pagina != 0 && !(item >= 0 && item < 0x100))
        {   // MAP / FILE: a floor, an arrow, the open button or the picture (mods.c inv_vista_gancho: the game's commands)
            item = inv_vista_em(gx, gy, pagina == 1);
            g_inv_mouse = item;
            if (clicou && item >= 0)
            {
                int cmd = 0;
                if (item >= 0x100 && item < 0x200) cmd = INV_PISO << 16 | (item & 0xFF) << 8;
                else if (item == INV_V_CIMA || item == INV_V_BAIXO) cmd = g_inv_foco == 1 ? INV_RODA << 16 | (item == INV_V_BAIXO) << 8 : INV_MENU << 16 | pagina << 8;
                else if (item == INV_V_ABRE) cmd = INV_ABRE << 16;
                if (cmd) { __atomic_store_n(&g_inv_cmd, cmd, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
            }
            if (mexeu) item_ant = item;
            nav.on = 0; hover_t = 0;
            return 1;
        }
        g_inv_mouse = item;
        if (clicou)
        {
            if (item >= 0 && item < 0x100) { __atomic_store_n(&g_inv_cmd, INV_MENU << 16 | item << 8, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
            else if (item >= 0x100 && pagina == 0) { __atomic_store_n(&g_inv_cmd, INV_CELULA << 16 | item, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
        }
        else if (mexeu && item != item_ant)
        {
            if (item >= 0 && item < 0x100 && g_inv_foco == 0) {
                int pending = __atomic_load_n(&g_inv_cmd, __ATOMIC_ACQUIRE);
                if (!pending || (pending >> 16) == INV_SOBRE_MENU)
                    __atomic_compare_exchange_n(&g_inv_cmd,&pending,INV_SOBRE_MENU << 16 | item << 8,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
            }
            else if (item >= 0x100 && g_inv_foco == 1 && (item >> 8) != g_inv_col) __atomic_store_n(&g_inv_cmd, INV_SOBRE_COL << 16 | (item >> 8) << 8, __ATOMIC_RELEASE);
        }
        if (mexeu) item_ant = item;
        nav.on = 0; hover_t = 0;
        return 1;
    }
    g_inv_mouse = -1;
    if (opt_nativa())
    {   // OPTION (the port's list): hovering an entry chooses it, a click opens it or, on a value's arrow (or the
        // value's row), changes the value (mods.c opt_gancho)
        if (g_opt_tela < 0) return 1;
        if (g_opt_tela == 6)
        {   // RESTART's question: hovering YES / NO chooses it, a click confirms it (mods.c opt_pergunta)
            static float px_ant = -1, py_ant = -1;
            const int v = opt_perg_em(gx, gy);
            const int mexeu = gx != px_ant || gy != py_ant; px_ant = gx; py_ant = gy;
            if (clicou && v >= 0) { __atomic_store_n(&g_opt_cmd, TITULO_DECIDE << 8 | v, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
            else if (mexeu && v >= 0 && v != g_opt_perg) {
                int idle = 0;
                __atomic_compare_exchange_n(&g_opt_cmd,&idle,TITULO_SOBRE << 8 | v,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
            }
            nav.on = 0; hover_t = 0;
            return 1;
        }
        if (g_opt_tela != 0)
        {   // its sub-screens: the type's arrows change it, BACK leaves (the game's own exit)
            int foco = opt_sub_em(gx, gy);
            if (g_opt_tela != 1 && g_opt_tela != 2 && foco != 2) foco = 0;
            g_opt_sub_foco = foco;
            if (clicou && foco)
            {
                const int tipo = foco < 0 ? OPT_ESQ : foco == 1 ? OPT_DIR : TITULO_DECIDE;
                __atomic_store_n(&g_opt_cmd, tipo << 8, __ATOMIC_RELEASE); g_confirmou_t = foco == 2 ? GetTickCount() : 0;
            }
            nav.on = 0; hover_t = 0;
            return 1;
        }
        g_opt_sub_foco = 0;
        static float ox_ant = -1, oy_ant = -1;
        int parte = 0; const int id = opt_item_em(gx, gy, &parte);
        g_opt_pointer=(id+1)*parte;
        const int mexeu = gx != ox_ant || gy != oy_ant; ox_ant = gx; oy_ant = gy;
        if (clicou) { if (id >= 0) {
            const int volume=id>=OPT_VOL_ID && id<OPT_VOL_ID+3;
            const int tipo = parte < 0 ? OPT_ESQ : parte > 0 ? OPT_DIR : volume ? TITULO_SOBRE : TITULO_DECIDE;
            __atomic_store_n(&g_opt_cmd, tipo << 8 | id, __ATOMIC_RELEASE); g_confirmou_t = opt_tem_valor(id) ? 0 : GetTickCount(); } }
        else if (mexeu && id >= 0 && id != g_opt_atual) {
            int pending=__atomic_load_n(&g_opt_cmd,__ATOMIC_ACQUIRE);
            if(!pending || (pending>>8)==TITULO_SOBRE)
                __atomic_compare_exchange_n(&g_opt_cmd,&pending,(TITULO_SOBRE<<8)|id,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
        }
        nav.on = 0; hover_t = 0;
        return 1;
    }
    if (pega_visivel() && !pega_pergunta())
    {   // GET ITEM's messages ("... taken.", "You cannot carry any more."): a click goes on, as the game's X
        g_pega_mouse = -1; g_pega_ret_ok = 0;
        if (clicou) { __atomic_store_n(&g_pega_cmd, TITULO_DECIDE << 8, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
        nav.on = 0; hover_t = 0;
        return 1;
    }
    if (pega_pergunta())
    {   // the pickup question (GET ITEM, drawn by the game): hovering YES / NO chooses it, a click confirms it, as the
        // game's left / right and X (mods.c pega_gancho)
        static float px_ant = -1, py_ant = -1;
        const int v = pega_em(it, n, gx, sprite_y);
        g_pega_mouse = v;
        const int mexeu = fabsf(gx - px_ant) > 0.5f || fabsf(gy - py_ant) > 0.5f; px_ant = gx; py_ant = gy;
        if (clicou && v >= 0) { __atomic_store_n(&g_pega_cmd, TITULO_DECIDE << 8 | v, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
        else if (mexeu && v >= 0 && v != g_pega_sim) __atomic_store_n(&g_pega_cmd, TITULO_SOBRE << 8 | v, __ATOMIC_RELEASE);
        nav.on = 0; hover_t = 0;
        return 1;
    }
    if (cartao_nativo())
    {   // the memory card check at boot: hovering YES / NO chooses it, a click confirms it (mods.c cartao_gancho)
        static float cx_ant = -1, cy_ant = -1;
        const int v = g_cartao_fase == 3 ? cartao_em(gx, gy) : -1;
        const int mexeu = fabsf(gx - cx_ant) > 0.5f || fabsf(gy - cy_ant) > 0.5f; cx_ant = gx; cy_ant = gy;
        if (clicou && v >= 0) { __atomic_store_n(&g_cartao_cmd, TITULO_DECIDE << 8 | v, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
        else if (mexeu && v >= 0 && v != g_cartao_sim) __atomic_store_n(&g_cartao_cmd, TITULO_SOBRE << 8 | v, __ATOMIC_RELEASE);
        nav.on = 0; hover_t = 0;
        return 1;
    }
    if (carga_nativa())
    {   // Load Games (the port's screen): hovering a slot or YES / NO moves the game's cursor there, a click decides
        // it (mods.c carga_gancho)
        static float lx_ant = -1, ly_ant = -1;
        const int item = carga_item_em(g_carga_prompt, gx, gy);
        const int mexeu = fabsf(gx - lx_ant) > 0.5f || fabsf(gy - ly_ant) > 0.5f; lx_ant = gx; ly_ant = gy;
        const int atual = g_carga_prompt ? (0x10 | (g_carga_sim & 1)) : g_carga_cursor;
        if (clicou && g_carga_modo == 0xC) { __atomic_store_n(&g_carga_cmd, TITULO_DECIDE << 8 | 0xFF, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }   // saved: any click goes on
        else if (clicou) { if (item >= 0) { __atomic_store_n(&g_carga_cmd, TITULO_DECIDE << 8 | item, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); } }
        else if (mexeu && item >= 0 && item != atual) __atomic_store_n(&g_carga_cmd, TITULO_SOBRE << 8 | item, __ATOMIC_RELEASE);
        nav.on = 0; hover_t = 0;
        return 1;
    }
    if (ui_transicao())
    {   // between two of the port's screens (the title fading out, Load Games checking / loading): nothing to click
        nav.on = 0; hover_t = 0;
        return 1;
    }
    if (titulo_nativo())
    {   // the title's menus are the port's (menu_imgui.cpp imgui_titulo): hovering an entry moves the game's cursor
        // there and a click decides it, straight on the game's title task (mods.c titulo_gancho), no pad presses
        static float tx_ant = -1, ty_ant = -1;
        const float kx = titulo_k((float)g_img_w, (float)g_img_h);
        const int est = g_titulo_estado;
        const float ty = gy;
        const int item = titulo_item_em(est, est==20 ? gx/kx : 320.0f + (gx - 320.0f) / kx, ty);
        const int mexeu = gx!=tx_ant || gy!=ty_ant;
        tx_ant=gx;ty_ant=gy;
        if(est!=20 || clicou || (mexeu && item>=0)) title_extra=est==20 && item>=TITLE_JOURNAL ? item : 0;
        if(est==20 && item>=TITLE_JOURNAL){
            if(clicou && g_titulo_pronto) title_open_extra(item);
            nav.on=0;return 1;
        }


        if (clicou)
        {
            int cmd = 0;
            if (est == 17) { if (gx >= 0 && gx <= 640 && gy >= 0 && gy <= 480) cmd = TITULO_DECIDE << 8 | 0xFF; }
            else if (item >= 0) cmd = TITULO_DECIDE << 8 | item;
            if (cmd) { __atomic_store_n(&g_titulo_cmd, cmd, __ATOMIC_RELEASE); g_confirmou_t = GetTickCount(); }
        }
        else if (mexeu && item >= 0 && item != g_titulo_cursor && g_titulo_pronto)
            __atomic_store_n(&g_titulo_cmd, TITULO_SOBRE << 8 | item, __ATOMIC_RELEASE);
        nav.on = 0; hover_t = 0;
        return 1;
    }
    gy=sprite_y;
    // what the pointer is on: a cell or Menu Select entry in the inventory, else an entry's text
    int alvo = 0; float ax = gx, ay = gy;
    if (grade) alvo = inv_area(gx, gy);
    else { const int sob = menu_sob(it, n, gx, gy); if (sob >= 0) { alvo = 1; ax = (it[sob].x0 + it[sob].x1) * 0.5f; ay = (it[sob].y0 + it[sob].y1) * 0.5f; } }
    if (clicou)
    {
        if (!alvo) { if (!grade && n == 0) CONFIRMA(); return 1; }   // a screen without entries (a message): X; elsewhere nothing
        if (nav.on && nav.clique && fabsf(ax - nav.x) < 12 && fabsf(ay - nav.y) < 12)
            nav.quer = 1;   // a double click: the highlight is still on its way there, so confirm once it arrives
                            // (restarting from the highlight before it moved pressed once too often: OPTION -> EXIT)
        else { nav.on = 1; nav.clique = 1; nav.passos = 0; nav.fase = 0; nav.segura = 0; nav.linhas = 0; nav.espera = 0; nav.quer = 0; nav.x = ax; nav.y = ay; }
    }
    // (2026-12-01: hovering no longer moves the game's highlight. It steered the menus on its own while the
    // pointer only passed over them. Now a click moves the highlight to the entry and a click on the entry
    // that is already highlighted confirms it, so a double click picks anything.)
    (void)hx; (void)hy; (void)hover_t;
    {   // test log of the frame's entries
        static int lg = -1; static unsigned ult; if (lg < 0) lg = getenv("RDA_CLIQUE_LOG") != NULL;
        if (lg && nav.on && seq - ult > 30) { ult = seq; for (int i = 0; i < n; i++) fprintf(stderr, "[itens] %d: %.0f,%.0f-%.0f,%.0f key %08X cor %06X\n", i, it[i].x0, it[i].y0, it[i].x1, it[i].y1, it[i].key, it[i].cor);
            if (grade) fprintf(stderr, "[itens] moldura %.0f,%.0f-%.0f,%.0f\n", cur.x0, cur.y0, cur.x1, cur.y1); }
    }
    if (!nav.on) return 1;
    if (nav.segura > 0) { *b |= nav.dir; nav.segura--; return 1; }
    if (nav.linhas)
    {   // an item column: the list scrolls under a frame that stays put, so the presses are counted, not watched
        if (nav.espera > 0) { nav.espera--; return 1; }
        nav.dir = nav.linhas > 0 ? B_DOWN : B_UP; nav.linhas += nav.linhas > 0 ? -1 : 1;
        *b |= nav.dir; nav.segura = 1; nav.espera = 5;
        if (!nav.linhas) { nav.espera = 0; if (nav.quer) nav.fase = 2; else nav.on = 0; }   // scrolled to the item: selected (a second click uses it)
        return 1;
    }
    if (nav.fase == 2) { if (++nav.espera < 6) return 1; CONFIRMA(); nav.on = 0; g_rolou_x = -1; return 1; }   // scrolled there: confirm
    // the highlight now and the entry wanted
    GsMenuItem h, t; int tem = 0;
    if (grade) { h = cur; t.x0 = t.x1 = nav.x; t.y0 = t.y1 = nav.y; tem = 1; }
    else {
        const int ti = menu_sob(it, n, nav.x, nav.y), hi = ti >= 0 ? menu_destaque(it, n, ti) : -1;
        if (ti >= 0 && hi >= 0) { h = it[hi]; t = it[ti]; tem = 1; }
        else if (ti >= 0 && nav.clique && nav.fase == 0) { CONFIRMA(); nav.on = 0; return 1; }   // no telling highlight: just confirm
    }
    if (!tem) { nav.on = 0; return 1; }
    const int chegou = grade ? (nav.x >= h.x0 - 2 && nav.x <= h.x1 + 2 && nav.y >= h.y0 - 2 && nav.y <= h.y1 + 2) : menu_mesmo(&h, &t);
    if (nav.fase == 1)
    {   // after a press: wait for the highlight to move (the game animates some moves)
        const int moveu = fabsf(h.x0 - nav.antes.x0) > 1 || fabsf(h.y0 - nav.antes.y0) > 1 || fabsf(h.x1 - nav.antes.x1) > 1;
        if (!moveu && seq - nav.seq < 14) return 1;
        if (!moveu) { nav.on = 0; return 1; }   // blocked: nothing that way
        if (seq - nav.seq < 2) return 1;
        nav.fase = 0;
    }
    if (chegou) { if (nav.clique && (nav.passos == 0 || nav.quer)) CONFIRMA(); nav.on = 0; return 1; }   // already there: confirm; moved there: selected
    if (++nav.passos > 24) { nav.on = 0; return 1; }
    const float dx = (t.x0 + t.x1 - h.x0 - h.x1) * 0.5f, dy = (t.y0 + t.y1 - h.y0 - h.y1) * 0.5f, hw = (h.x1 - h.x0) * 0.5f;
    // the grid: across when the pointer is beside the frame's column, else up/down
    if (grade && fabsf(dx) <= hw && h.y1 - h.y0 > 60)
    {   // in the frame's item column, another row: scroll by rows (76 px apart); only a click does it, hovering
        // would scroll the list again and again under a still pointer
        // The list scrolls the item to the frame, so under a still pointer that row now shows another item:
        // each row is scrolled to once (hover or click), and a click on the row hovering already scrolled to
        // confirms what it brought up instead of scrolling again.
        const int linhas = (int)floorf(dy / 76.0f + 0.5f);
        const int mesma = g_rolou_x >= 0 && fabsf(nav.x - g_rolou_x) < 30 && fabsf(nav.y - g_rolou_y) < 30;
        if (!linhas || mesma) { if (nav.clique) CONFIRMA(); nav.on = 0; if (nav.clique) g_rolou_x = -1; return 1; }   // the row already scrolled to: confirm
        g_rolou_x = nav.x; g_rolou_y = nav.y;
        nav.linhas = linhas; nav.espera = 0;
        return 1;
    }
    if (grade) nav.dir = fabsf(dx) > hw ? (dx > 0 ? B_RIGHT : B_LEFT) : (dy > 0 ? B_DOWN : B_UP);
    else nav.dir = fabsf(dy) >= fabsf(dx) ? (dy > 0 ? B_DOWN : B_UP) : (dx > 0 ? B_RIGHT : B_LEFT);
    { static int lg = -1; if (lg < 0) lg = getenv("RDA_CLIQUE") != NULL; if (lg) fprintf(stderr, "[clique] passo %d: destaque %.0f,%.0f -> alvo %.0f,%.0f\n", nav.passos, h.x0, h.y0, t.x0, t.y0); }
    *b |= nav.dir; nav.segura = 1; nav.fase = 1; nav.antes = h; nav.seq = seq;
    return 1;
}

static LONG axis_scale(LONG delta,int percent,int *carry){
    if(percent==100){*carry=0;return delta;}
    long long scaled=(long long)delta*percent+*carry;
    *carry=(int)(scaled%100);
    return (LONG)(scaled/100);
}
static void mouse_relativo(LONG dx, LONG dy)
{
    // a game menu: show the pointer, but only once the game has given the player no command for a quarter of a
    // second (a slow or loading frame in play used to release the mouse and show the pointer mid-game)
    if (g_mouse_preso && !g_menu && (dx || dy) && em_menu_firme()) g_menu_mouse_moveu = 1;
    if (!g_mouse_preso || g_menu) return;
    static int cx,cy;
    dx=axis_scale(dx,invert_mouse_x?-mouse_x_pct:mouse_x_pct,&cx);
    dy=axis_scale(dy,mouse_y_pct,&cy);
    if (g_shoulder_aim) {
        if (!em_jogo_agora()) return;
        __atomic_add_fetch(&g_pc_mdx,(int)dx,__ATOMIC_RELEASE);
        __atomic_add_fetch(&g_pc_mdy,(int)dy,__ATOMIC_RELEASE);
        return;
    }
    InterlockedExchangeAdd(&g_mdx,dx);
    InterlockedExchangeAdd(&g_mdy,dy);
}

static void poll_lightgun(int ativo)
{
    static unsigned blocked_buttons;
    unsigned buttons = (g_mb_esq ? 0x20u : 0) | (g_mb_dir ? 0x800u : 0)
                     | (g_mb_meio ? 0x400u : 0) | (g_mb_lado ? 0x200u : 0);
    if (!ativo) blocked_buttons = buttons;
    blocked_buttons &= buttons;
    buttons &= ~blocked_buttons;
    POINT pt;
    if (ativo && GetCursorPos(&pt) && ScreenToClient(g_wnd, &pt))
    {
        const int w = g_img_w, h = g_img_h;
        lightgun_pointer(gun_axis(pt.x - g_img_x, w, gun_cal.left, gun_cal.right),
                         gun_axis(pt.y - g_img_y, h, gun_cal.top, gun_cal.bottom), w, h, buttons, 1);
        return;
    }
    lightgun_pointer(0, 0, 0, 0, 0, 0);
}

// Movies (issue #13, "cutscenes autoskip"): the game's movie player (CBioMPEG, vtable 0x2FB2F8, the object at
// gp-25656 = 0x31A8B8 while a movie plays) ends a movie from its 31st frame on as soon as any button of its skip
// mask (object +2504, 0x02200000) is down in the game's input word (0x439260 +176). One input that stays down (a
// button held since before the movie, a stuck key, a controller that reports a trigger or button at rest) ended
// every movie after about a second. While a movie plays the port keeps that mask at zero; a new press (one that
// was not already down when the movie began) shows PRESS AGAIN TO SKIP, and a second new press within 3 s gives
// the mask back, so the game skips the movie as it always did.
static volatile DWORD g_aviso_pular_ate;   // GetTickCount() until which PRESS AGAIN TO SKIP shows (0 = hidden)
static void filme_protege_pulo(uint32_t out, uint32_t pad)
{
    extern unsigned long g_vsync_count, g_ipu_csc_mb; extern uint8_t* ram;
    enum { OBJ_PTR = 0x31A8B8, VT_MPEG = 0x2FB2F8, ENTRADA = 0x439260 + 176 };
    static unsigned long csc_ant, csc_em, csc_inicio;
    static int filme, confirmado, viu, pulou;
    static uint32_t preso, livre_ant, mascara = 0x02200000u, obj_mascara;
    if (!ram) return;
    if (g_ipu_csc_mb != csc_ant) { csc_ant = g_ipu_csc_mb; csc_em = g_vsync_count ? g_vsync_count : 1; }
    const int agora = csc_em && g_vsync_count - csc_em < 20;   // the IPU converted a picture in the last 20 VSyncs
    const uint32_t botoes = 0xFFFFu & ~(uint32_t)(B_UP | B_DOWN | B_LEFT | B_RIGHT);
    uint32_t obj; memcpy(&obj, ram + OBJ_PTR, 4);
    uint32_t vt = 0; if (obj && obj < (32u << 20) - 4096) memcpy(&vt, ram + obj + 2496, 4);
    const int mpeg = vt == VT_MPEG;
    uint32_t* m = mpeg ? (uint32_t*)(ram + obj + 2504) : NULL;
    if (mpeg && obj != obj_mascara) { obj_mascara = obj; if (*m) mascara = *m; }
    const DWORD t = GetTickCount();
    if (agora && !filme)
    {   // a movie began: what is already down does not count until it is let go
        preso = out & botoes; livre_ant = 0; confirmado = viu = pulou = 0; g_aviso_pular_ate = 0; csc_inicio = g_ipu_csc_mb;
        fprintf(stderr, "[filme] começou no VSync %lu (botões já apertados %04X, controle %04X)\n", g_vsync_count, preso, pad & 0xFFFF);
    }
    if (filme && !agora)
    {   // the movie is over: the mask goes back for the next one
        if (m && !*m) *m = mascara;
        g_aviso_pular_ate = 0;
        // why it ended (log): the player's exit code at gp-0x44BC (1 end of the stream data, 2 decode error,
        // 3 display, 4 no picture), and how many pictures the IPU converted
        int32_t saida; memcpy(&saida, ram + 0x31C834, 4);
        fprintf(stderr, "[filme] acabou no VSync %lu: saída %d, %lu macroblocos convertidos%s\n", g_vsync_count, saida,
                g_ipu_csc_mb - csc_inicio, pulou ? " (pulado)" : "");
    }
    filme = agora;
    if (!filme || !m) return;
    preso &= out;
    const uint32_t livre = out & botoes & ~preso, novos = livre & ~livre_ant;
    livre_ant = livre;
    if (!confirmado && novos)
    {
        if (g_aviso_pular_ate && (LONG)(g_aviso_pular_ate - t) > 0) { confirmado = 1; g_aviso_pular_ate = 0; }
        else g_aviso_pular_ate = t + 3000;
        fprintf(stderr, "[filme] aperto novo %04X no VSync %lu: %s\n", novos, g_vsync_count, confirmado ? "pula" : "PRESS AGAIN TO SKIP");
    }
    {   // scripted tests (RDA_TECLAS) press buttons in the game's input word, not the port's: let those skip
        static int roteiro = -1; if (roteiro < 0) roteiro = getenv("RDA_TECLAS") != NULL;
        uint32_t ent0; memcpy(&ent0, ram + ENTRADA, 4);
        if (roteiro && !confirmado && (ent0 & mascara)) { confirmado = 1; fprintf(stderr, "[filme] roteiro de teste pula no VSync %lu\n", g_vsync_count); }
    }
    if (confirmado) { if (*m != mascara) *m = mascara; }
    else if (*m) *m = 0;
    {   // diagnosis: what in the game's input word would have skipped the movie, and from where
        uint32_t ent; memcpy(&ent, ram + ENTRADA, 4);
        if (!confirmado && (ent & mascara) && !viu)
        {
            viu = 1;
            char teclas[128] = ""; int n = 0;
            for (int vk = 1; vk < 256 && n < (int)sizeof teclas - 8; vk++) if (g_pc_keys[vk]) n += snprintf(teclas + n, sizeof teclas - n, " %d", vk);
            fprintf(stderr, "[filme] o jogo pularia o filme (VSync %lu): entrada %08X máscara %08X | controle %04X | botões do port %04X | "
                            "teclas presas:%s | mouse %d%d%d%d | pistola %d\n", g_vsync_count, ent, mascara, pad & 0xFFFF, out & 0xFFFF,
                    n ? teclas : " nenhuma", g_mb_esq, g_mb_dir, g_mb_meio, g_mb_lado, g_lightgun);
        }
        int32_t fim; memcpy(&fim, ram + obj + 2476, 4);
        if (fim && !pulou) { pulou = 1; fprintf(stderr, "[filme] pulado no VSync %lu (entrada %08X)\n", g_vsync_count, ent); }
    }
}

static void poll_input(void)
{
    uint32_t b = 0;   // botões do PS2: só controle e menus
    int lx = 128, ly = 128, rx = 128, ry = 128;
    int ativo = GetForegroundWindow() == g_wnd && !IsIconic(g_wnd) && !g_menu && !g_keybind_menu && GetTickCount() - g_menu_fechou > 300;
    { static int teste = -1; if (teste < 0) teste = getenv("RDA_CLIQUE") != NULL || getenv("RDA_PONTEIRO") != NULL || getenv("RDA_TESTE_FUNDO") != NULL; if (teste) ativo = !g_menu && !g_keybind_menu; }
    {   // test: RDA_VK="69@4500+10,32@5000" holds Windows key codes (69 = E, 32 = Space) during those VSyncs, as real keys
        static const char* e = (const char*)1; if (e == (const char*)1) e = getenv("RDA_VK");
        static unsigned char seguro[256];
        extern unsigned long g_vsync_count;
        for (const char* q = e; q && *q; )
        {
            unsigned long vk = strtoul(q, (char**)&q, 10), at = 0, dur = 8;
            if (*q == '@') at = strtoul(q + 1, (char**)&q, 10);
            if (*q == '+') dur = strtoul(q + 1, (char**)&q, 10);
            if (vk && vk < 256)
            {
                const int dentro = g_vsync_count >= at && g_vsync_count < at + dur;
                if (dentro && !seguro[vk]) { g_pc_keys[vk] = g_pc_key_taps[vk] = 1; seguro[vk] = 1; }
                else if (!dentro && seguro[vk] && g_vsync_count >= at + dur && g_vsync_count < at + dur + 4) { g_pc_keys[vk] = 0; seguro[vk] = 0; }
            }
            if (*q == ',') q++; else break;
        }
    }
    static int jogo_ant = -1; static uint8_t trava[256];   // tecla presa na troca jogo<->menu: espera soltar
    // in play -> menu only once the game has given the player no command for a quarter of a second; back to
    // play at once. A slow frame in play used to flip to menu mode for an instant, and a held key or mouse
    // button (W, aim, fire) then stayed dead until it was let go.
    int jogo = !opt_nativa() && (em_jogo_agora() || (jogo_ant == 1 && !em_menu_firme()));
    // Only movement held continuously from gameplay may cross a door/stair
    // transition. A key first pressed in a menu still waits for release.
    static unsigned char move_trava[256];
    if (jogo != jogo_ant)
    {
        for (int vk = 1; vk < 256; vk++) {
            if (jogo_ant < 0) move_trava[vk] = g_pc_keys[vk];
            trava[vk] = g_pc_keys[vk];
        }
        jogo_ant = jogo;
        g_mouse_trava = g_mb_esq || g_mb_dir || g_mb_meio || g_mb_lado;
        extern unsigned long g_vsync_count;
        fprintf(stderr, "[entrada] vsync %lu: %s\n", g_vsync_count, jogo ? "jogo (teclas como ações)" : "menu (teclas navegam)");
    }
    if (g_lightgun) poll_lightgun(ativo && jogo && !g_mouse_trava);
    g_gun_mira = g_lightgun && ativo && jogo;
    for (int vk = 1; vk < 256; vk++) {
        if (!g_pc_keys[vk]) trava[vk] = 0;
        // Released in a menu: block any new press until released in play.
        if (!ativo) move_trava[vk] = 1;
        else if (!g_pc_keys[vk]) move_trava[vk] = !jogo;
    }
    uint32_t teclado = 0;
    if (ativo)
        for (int a = 0; a < PC_N; ++a)
            if (pc_acao_teclado(jogo && a <= PC_DIR ? move_trava : trava, a)) teclado |= 1u << a;

    // ---- 1. ações do PC (teclado + mouse) ----
    uint32_t acoes = 0;
    if (jogo && ativo)
    {
        unsigned por_botao[PC_MOUSE_BUTTONS];
        mouse_gameplay(por_botao);
        acoes = teclado;
        for (int i = 0; i < PC_MOUSE_BUTTONS; ++i)
            if (por_botao[i] && vk_seguro(VK_MOUSE_ESQ + i)) acoes |= por_botao[i];
    }
    // mouse buttons held across a change between game and menu count only after they are let go (aiming with
    // the right button while opening the inventory closed it again at once, and a shot became an X)
    if (g_mouse_trava && !g_mb_esq && !g_mb_dir && !g_mb_meio && !g_mb_lado) g_mouse_trava = 0;
    // Options and its overlay keep a free pointer even when input is temporarily suspended.
    const int cursor_opcoes = g_keybind_menu || (opt_nativa() && g_opt_n > 0) || opt_saindo();
    if (cursor_opcoes)
    {
        g_menu_cursor = 1;
        prende_mouse(0);
    }
    {
        static unsigned dir_ant, esq_ant;
        const unsigned dir = g_mb_dir_toques, esq = g_mb_esq_toques;
        if (!jogo && ativo)
        {   // nos menus do jogo: esquerdo confirma (ou escolhe o item clicado, com o ponteiro), direito volta
            if (mv_nativo() || fv_nativo())
            {   // the detailed map / the reader: right click goes back to the inventory, as the game's back
                menu_mouse(&b);
                if (dir != dir_ant && !g_mouse_trava)
                {
                    if (mv_nativo()) __atomic_store_n(&g_mv_cmd, MV_VOLTA, __ATOMIC_RELEASE);
                    else __atomic_store_n(&g_fv_cmd, FV_VOLTA, __ATOMIC_RELEASE);
                }
            }
            else if (inv_nativo())
            {   // the inventory: right click goes back (a page -> Menu Select -> closed)
                menu_mouse(&b);
                if (dir != dir_ant && !g_mouse_trava) __atomic_store_n(&g_inv_cmd, INV_VOLTA << 16, __ATOMIC_RELEASE);
            }
            else if (opt_nativa())
            {   // OPTION: right click goes back to the title, as the game's back
                menu_mouse(&b);
                if (g_opt_tela >= 0 && dir != dir_ant && !g_mouse_trava) __atomic_store_n(&g_opt_cmd, TITULO_VOLTA << 8, __ATOMIC_RELEASE);
            }
            else if (pega_visivel())
            {   // GET ITEM: right click leaves the item (or goes on from a message), as the game's back
                menu_mouse(&b);
                if (dir != dir_ant && !g_mouse_trava) __atomic_store_n(&g_pega_cmd, TITULO_VOLTA << 8, __ATOMIC_RELEASE);
            }
            else if (cartao_nativo()) menu_mouse(&b);   // the memory card question: no back
            else if (carga_nativa())
            {   // Load Games: right click goes back (closes YES / NO, or leaves the list), as the game's back
                menu_mouse(&b);
                if (dir != dir_ant && !g_mouse_trava) __atomic_store_n(&g_carga_cmd, TITULO_VOLTA << 8, __ATOMIC_RELEASE);
            }
            else if (titulo_nativo())
            {   // the title (the port's menus): right click goes back from the difficulty; a click while the pointer
                // is hidden still answers PRESS START
                if (!menu_mouse(&b) && esq != esq_ant && !g_mouse_trava && g_titulo_estado == 17)
                    __atomic_store_n(&g_titulo_cmd, TITULO_DECIDE << 8 | 0xFF, __ATOMIC_RELEASE);
                if (dir != dir_ant && !g_mouse_trava && g_titulo_estado == 22)
                    __atomic_store_n(&g_titulo_cmd, TITULO_VOLTA << 8, __ATOMIC_RELEASE);
            }
            else if (ui_transicao()) menu_mouse(&b);   // a screen change: clicks wait for the next screen
            else {
            if (!menu_mouse(&b) && esq != esq_ant && !g_mouse_trava) g_pulso_x = 3;
            if (dir != dir_ant && !g_mouse_trava) g_pulso_tri = 3;
            }
        }
        else { if (!cursor_opcoes) menu_mouse_fim(ativo); g_pulso_x = g_pulso_tri = 0; }
        dir_ant = dir; esq_ant = esq;
        {   // one wheel notch = one d-pad press (two reads down, two up)
            static int fase; static uint32_t bit;
            if (jogo || !ativo) { InterlockedExchange(&g_roda, 0); fase = 0; }
            else if (fase > 0) { if (fase > 2) b |= bit; fase--; }
            else if (mv_nativo())
            {   // the detailed map: a notch glides it (down = further right, or further down when it only moves up / down)
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r)
                {
                    const int passo = r < 0 ? -64 : 64;
                    if (g_mv_x0 < g_mv_x1) __atomic_add_fetch(&g_mv_gx, passo, __ATOMIC_ACQ_REL);
                    else __atomic_add_fetch(&g_mv_gy, passo, __ATOMIC_ACQ_REL);
                }
            }
            else if (fv_nativo())
            {   // the reader: a notch down turns to the next page, up to the previous one
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r) __atomic_store_n(&g_fv_cmd, r < 0 ? FV_PROX : FV_ANT, __ATOMIC_RELEASE);
            }
            else if (inv_nativo())
            {   // the inventory: a notch scrolls the column (or moves on Menu Select); down = the next entry
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r) __atomic_store_n(&g_inv_cmd, INV_RODA << 16 | (r < 0 ? 1 : 0) << 8, __ATOMIC_RELEASE);
            }
            else if (opt_nativa())
            {   // OPTION: a notch chooses the entry above / below
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r && g_opt_tela == 6) __atomic_store_n(&g_opt_cmd, TITULO_SOBRE << 8 | (g_opt_perg ? 0 : 1), __ATOMIC_RELEASE);
                else if (r && (g_opt_tela == 1 || g_opt_tela == 2))   // a sub-screen's button type: up = the previous one
                    __atomic_store_n(&g_opt_cmd, (r > 0 ? OPT_ESQ : OPT_DIR) << 8, __ATOMIC_RELEASE);
                else if (r && g_opt_tela == 0 && g_opt_n > 0)
                {
                    int k = 0; for (int i = 0; i < g_opt_n; i++) if (g_opt_ids[i] == g_opt_atual) k = i;
                    k += r > 0 ? -1 : 1; if (k < 0) k = 0; if (k >= g_opt_n) k = g_opt_n - 1;
                    if (g_opt_ids[k] != g_opt_atual) __atomic_store_n(&g_opt_cmd, TITULO_SOBRE << 8 | g_opt_ids[k], __ATOMIC_RELEASE);
                }
            }
            else if (pega_pergunta())
            {   // the pickup question: a notch switches YES / NO
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r) __atomic_store_n(&g_pega_cmd, TITULO_SOBRE << 8 | (g_pega_sim ? 0 : 1), __ATOMIC_RELEASE);
            }
            else if (cartao_nativo())
            {   // the memory card question: a notch switches YES / NO
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r && g_cartao_fase == 3) __atomic_store_n(&g_cartao_cmd, TITULO_SOBRE << 8 | (g_cartao_sim ? 0 : 1), __ATOMIC_RELEASE);
            }
            else if (carga_nativa())
            {   // Load Games: a notch moves along the slots, or between YES and NO
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r && g_carga_prompt) __atomic_store_n(&g_carga_cmd, TITULO_SOBRE << 8 | 0x10 | (r > 0 ? 1 : 0), __ATOMIC_RELEASE);
                else if (r)
                {
                    int alvo = g_carga_cursor + (r > 0 ? -1 : 1);
                    if (alvo < 0) alvo = 0; if (alvo > g_carga_max) alvo = g_carga_max;
                    if (alvo != g_carga_cursor) __atomic_store_n(&g_carga_cmd, TITULO_SOBRE << 8 | alvo, __ATOMIC_RELEASE);
                }
            }
            else if (ui_transicao()) InterlockedExchange(&g_roda, 0);
            else if (titulo_nativo())
            {   // the title: one notch = the entry above (or left) / below (or right), set on the game's cursor
                const LONG r = InterlockedExchange(&g_roda, 0);
                if (r && g_titulo_pronto && (g_titulo_estado == 20 || g_titulo_estado == 22))
                {
                    int main_list=g_titulo_estado==20;
                    int alvo = (main_list && title_extra ? title_extra : g_titulo_cursor) + (r > 0 ? -1 : 1);
                    if(main_list && alvo>=TITLE_JOURNAL){title_extra=alvo>TITLE_QUIT?TITLE_QUIT:alvo;alvo=g_titulo_cursor;}
                    else title_extra=0;
                    if (alvo < g_titulo_min) alvo = g_titulo_min; if (alvo > g_titulo_max) alvo = g_titulo_max;
                    if (alvo != g_titulo_cursor) __atomic_store_n(&g_titulo_cmd, TITULO_SOBRE << 8 | alvo, __ATOMIC_RELEASE);
                }
            }
            else { LONG r = g_roda; if (r) { InterlockedAdd(&g_roda, r > 0 ? -1 : 1); bit = r > 0 ? B_UP : B_DOWN; b |= bit; fase = 4; } }
        }
        if (g_pulso_x > 0) { b |= B_CROSS; g_pulso_x--; }
        if (g_pulso_tri > 0) { b |= B_TRI; g_pulso_tri--; }
    }
    {   // toques novos de cada ação (o jogo vê o "apertado" uma vez por toque, mesmo que mais curto que um quadro)
        static uint32_t ant;
        const uint32_t novas = acoes & ~ant;
        for (int a = 0; a < PC_N; a++) if ((acoes >> a & 1) && !(ant >> a & 1)) __atomic_add_fetch(&g_pc_toques[a], 1, __ATOMIC_ACQ_REL);
        if (ativo && jogo)
        {
            unsigned menu = 0;
            if (novas >> PC_MENU & 1) menu |= PC_UI_START;
            if (novas >> PC_MAPA & 1) menu |= PC_UI_MAP;
            if (menu) __atomic_fetch_or(&g_pc_abre_menu, menu, __ATOMIC_ACQ_REL);
        }
        else __atomic_store_n(&g_pc_abre_menu, 0, __ATOMIC_RELEASE);
        ant = acoes;
    }
    g_pc_seg = acoes; g_pc_ativo = ativo && jogo;
    g_mouse_sens_pc = g_mouse_sens; g_mouse_inv_pc = g_mouse_inv;

    // The Windows keyboard goes to action words, never to the virtual controller.
    uint32_t teclas_menu = 0;
    static uint32_t menu_anterior;
    if (ativo && !jogo)
    {
        if ((teclado >> PC_FRENTE & 1) || pc_tecla(trava, VK_UP)) teclas_menu |= PC_UI_UP;
        if ((teclado >> PC_TRAS & 1) || pc_tecla(trava, VK_DOWN)) teclas_menu |= PC_UI_DOWN;
        if ((teclado >> PC_ESQ & 1) || pc_tecla(trava, VK_LEFT)) teclas_menu |= PC_UI_LEFT;
        if ((teclado >> PC_DIR & 1) || pc_tecla(trava, VK_RIGHT)) teclas_menu |= PC_UI_RIGHT;
        if ((teclado >> PC_ACAO & 1) || pc_tecla(trava, VK_RETURN)) teclas_menu |= PC_UI_CONFIRM;
        if (pc_tecla(trava, VK_ESCAPE) || pc_tecla(trava, VK_BACK)) teclas_menu |= PC_UI_BACK;
        if (((teclado >> PC_MENU & 1) && !pc_tecla(trava, VK_ESCAPE)) || pc_tecla(trava, VK_RETURN))
            teclas_menu |= PC_UI_START;
        if (teclado >> PC_MAPA & 1) teclas_menu |= PC_UI_MAP;
        __atomic_fetch_or(&g_pc_menu_pressed, teclas_menu & ~menu_anterior, __ATOMIC_ACQ_REL);
        // The game's own screens that no port menu covers (cutscenes, movies, logos, game over, results) read the
        // controller, not the dispatcher's words: there the keys press the virtual controller, as before 1.4.0
        if (!(mv_nativo() || fv_nativo() || inv_nativo() || opt_nativa() || pega_visivel() || cartao_nativo() ||
              carga_nativa() || titulo_nativo() || ui_transicao()))
        {
            if (teclas_menu & PC_UI_UP) b |= B_UP;
            if (teclas_menu & PC_UI_DOWN) b |= B_DOWN;
            if (teclas_menu & PC_UI_LEFT) b |= B_LEFT;
            if (teclas_menu & PC_UI_RIGHT) b |= B_RIGHT;
            if (teclas_menu & PC_UI_CONFIRM) b |= B_CROSS;
            if (teclas_menu & PC_UI_BACK) b |= B_TRI;
            if (teclas_menu & PC_UI_START) b |= B_START;
            if (teclas_menu & PC_UI_MAP) b |= B_SELECT;
            __atomic_store_n(&g_pc_menu_pressed, 0, __ATOMIC_RELEASE);   // only one of the two ways, or a key counts twice
            teclas_menu = 0;
        }
    }
    else __atomic_store_n(&g_pc_menu_pressed, 0, __ATOMIC_RELEASE);
    menu_anterior = teclas_menu;
    __atomic_store_n(&g_pc_menu_held, teclas_menu, __ATOMIC_RELEASE);
    memset(g_pc_key_taps, 0, sizeof g_pc_key_taps);

    // ---- mouse: movimento vai inteiro para o jogo (mods.c decide: girar andando, mover a mira mirando) ----
    {
        LONG dx = InterlockedExchange(&g_mdx, 0), dy = InterlockedExchange(&g_mdy, 0);
        if (g_mouse_preso && ativo && jogo)
        {
            __atomic_add_fetch(&g_pc_mdx, (int)dx, __ATOMIC_ACQ_REL); __atomic_add_fetch(&g_pc_mdy, (int)dy, __ATOMIC_ACQ_REL);
            // limite do que fica guardado (jogo parado/lento): não dispara um giro enorme depois
            if (g_pc_mdx > 4000) g_pc_mdx = 4000; if (g_pc_mdx < -4000) g_pc_mdx = -4000;
            if (g_pc_mdy > 4000) g_pc_mdy = 4000; if (g_pc_mdy < -4000) g_pc_mdy = -4000;
        }
    }

    // Keep the game's native timing for the physical controller. The queue below stretches PC menu clicks.
    uint32_t pad = 0;
    XINPUT_STATE st;
    static DWORD pad_slot = XUSER_MAX_COUNT;
    static uint32_t blocked_buttons;
    static int block_left, block_right;
    if (rda_xinput_state(&st))
    {
        const XINPUT_GAMEPAD* gp = &st.Gamepad;
        const WORD w = gp->wButtons;
        if (w & XINPUT_GAMEPAD_DPAD_UP) pad |= B_UP;
        if (w & XINPUT_GAMEPAD_DPAD_DOWN) pad |= B_DOWN;
        if (w & XINPUT_GAMEPAD_DPAD_LEFT) pad |= B_LEFT;
        if (w & XINPUT_GAMEPAD_DPAD_RIGHT) pad |= B_RIGHT;
        if (w & XINPUT_GAMEPAD_START) pad |= B_START;
        if (w & XINPUT_GAMEPAD_BACK) pad |= B_SELECT;
        if (w & XINPUT_GAMEPAD_LEFT_THUMB) pad |= B_L3;
        if (w & XINPUT_GAMEPAD_RIGHT_THUMB) pad |= B_R3;
        if (w & XINPUT_GAMEPAD_LEFT_SHOULDER) pad |= B_L1;
        if (w & XINPUT_GAMEPAD_RIGHT_SHOULDER) pad |= B_R1;
        if (w & XINPUT_GAMEPAD_A) pad |= B_CROSS;
        if (w & XINPUT_GAMEPAD_B) pad |= B_CIR;
        if (w & XINPUT_GAMEPAD_X) pad |= B_SQR;
        static int held_y;
        if ((w & XINPUT_GAMEPAD_Y) && g_imgui_ok && titulo_nativo() && g_titulo_estado==20 && g_titulo_pronto) {
            if(!held_y && ativo) PostMessage(g_wnd,WM_MENU_APLICA,4,0);
        } else if(w & XINPUT_GAMEPAD_Y) pad |= B_TRI;
        held_y=(w & XINPUT_GAMEPAD_Y)!=0;
        if (gp->bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) pad |= B_L2;
        if (gp->bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) pad |= B_R2;

        lx = pad_axis(gp->sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
        ly = pad_axis(-1 - gp->sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
        rx = pad_axis(gp->sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
        ry = pad_axis(-1 - gp->sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
        if (!ativo || g_pad_needs_release || pad_slot != g_xslot)
        {
            blocked_buttons = pad;
            block_left = lx != 128 || ly != 128;
            block_right = rx != 128 || ry != 128;
        }
        g_pad_needs_release = 0;
        pad_slot = ativo ? g_xslot : XUSER_MAX_COUNT;
        blocked_buttons &= pad;
        pad &= ~blocked_buttons;
        if (lx == 128 && ly == 128) block_left = 0;
        if (rx == 128 && ry == 128) block_right = 0;
        if (block_left) lx = ly = 128;
        if (block_right) rx = ry = 128;
    }
    else pad_slot = XUSER_MAX_COUNT;
    // Botões virtuais de teclado/mouse nos menus: cada toque vira um aperto que o jogo enxerga: mínimo de 100 ms
    // apertado e 60 ms solto (e 2 quadros do jogo em cada fase); toques rápidos ficam numa fila
    extern volatile unsigned long g_flip_count;
    static uint32_t prev; static int queued[32]; static DWORD until[32]; static int phase[32]; static unsigned long fstart[32];   // fase: 0 solto, 1 apertado (mínimo), 2 solto (mínimo)
    DWORD now = GetTickCount(); unsigned long fl = g_flip_count;
    static unsigned long lastfl; static DWORD lastfl_t;
    if (fl != lastfl) { lastfl = fl; lastfl_t = now; }
    int parado = now - lastfl_t > 300;   // tela parada (o jogo não está trocando quadros): vale só o tempo
    uint32_t out = 0;
    for (int k = 0; k < 16; k++)
    {
        if (!ativo) { queued[k] = phase[k] = 0; continue; }
        uint32_t bit = 1u << k;
        if ((b & bit) && !(prev & bit)) queued[k]++;   // toque novo
        if (phase[k] == 0 && queued[k]) { queued[k]--; phase[k] = 1; until[k] = now + 100; fstart[k] = fl; }
        else if (phase[k] == 1 && (int)(now - until[k]) >= 0 && (fl - fstart[k] >= 3 || parado) && !((b & bit) && !queued[k])) { phase[k] = 2; until[k] = now + 60; fstart[k] = fl; }
        else if (phase[k] == 2 && (int)(now - until[k]) >= 0 && (fl - fstart[k] >= 3 || parado)) phase[k] = 0;
        if (phase[k] == 1) out |= bit;
        if (queued[k] > 8) queued[k] = 8;
    }
    prev = b;
    static uint32_t last_title_pad;
    if(ativo && !g_menu && (pad & ~last_title_pad) && g_titulo_estado==17 && g_titulo_pronto && titulo_nativo())
        __atomic_store_n(&g_titulo_cmd,(TITULO_DECIDE<<8)|255,__ATOMIC_RELEASE);
    last_title_pad=pad;
    out |= pad;
    filme_protege_pulo(out, pad);
    {   // diagnóstico: RDA_RAM_VS="v1,v2,..." grava a RAM do EE em logs\ram_<v>.bin nesses VSyncs
        static const char* rv = (const char*)1; if (rv == (const char*)1) rv = getenv("RDA_RAM_VS");
        extern unsigned long g_vsync_count; static unsigned long feito;
        if (rv) { const char* p = rv; while (*p) { unsigned long v = strtoul(p, (char**)&p, 10);
            if (v && g_vsync_count >= v && feito < v) { feito = v; char n[600]; snprintf(n, sizeof n, "%s\\logs\\ram_%lu.bin", g_root, v);
                FILE* f = fopen(n, "wb"); if (f) { extern uint8_t* ram; fwrite(ram, 1, 32u << 20, f); fclose(f); } }
            if (*p == ',') p++; else break; } }
    }
    { extern volatile uint32_t g_teste_pad_extra; g_teste_pad_extra = out; }
    { static int roteiro = -1; if (roteiro < 0) roteiro = getenv("RDA_TECLAS") != 0; if (roteiro) return; }   // teste com teclas programadas: não sobrescreve
    g_host_pad = out; g_host_lx = lx; g_host_ly = ly; g_host_rx = rx; g_host_ry = ry;
}

static void mouse_botoes(USHORT f)
{
    static int nlog;
    if (f & RI_MOUSE_LEFT_BUTTON_DOWN)  { g_mb_esq = 1;
        if(g_menu_cursor && !g_menu && !g_keybind_menu && GetForegroundWindow()==g_wnd){
            DWORD pos=GetMessagePos();
            POINT p={(short)LOWORD(pos),(short)HIWORD(pos)};
            if(ScreenToClient(g_wnd,&p)){
                AcquireSRWLockExclusive(&press_lock);
                menu_press.serial=g_mb_esq_toques+1;
                menu_press.pt=p;menu_press.x=g_img_x;menu_press.y=g_img_y;
                menu_press.w=g_img_w;menu_press.h=g_img_h;
                ReleaseSRWLockExclusive(&press_lock);
            }
        }
        __atomic_add_fetch(&g_mb_esq_toques,1,__ATOMIC_RELEASE);
        if (nlog++ < 40) fprintf(stderr, "[mouse] esquerdo apertado\n"); }
    if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) { g_mb_dir = 1; g_mb_dir_toques++; if (nlog++ < 40) fprintf(stderr, "[mouse] direito apertado\n"); }
    if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN) g_mb_meio = 1;
    if (f & RI_MOUSE_BUTTON_4_DOWN) g_mb_lado |= 1;
    if (f & RI_MOUSE_BUTTON_5_DOWN) g_mb_lado |= 2;
    // Record press and release separately, even if both arrive before the next window tick.
    if ((g_shoulder_aim || g_lightgun) && (f & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN |
        RI_MOUSE_MIDDLE_BUTTON_DOWN | RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN))) poll_input();
    if (f & RI_MOUSE_LEFT_BUTTON_UP)    { g_mb_esq = 0; if (nlog++ < 40) fprintf(stderr, "[mouse] esquerdo solto\n"); }
    if (f & RI_MOUSE_RIGHT_BUTTON_UP)   { g_mb_dir = 0; if (nlog++ < 40) fprintf(stderr, "[mouse] direito solto\n"); }
    if (f & RI_MOUSE_MIDDLE_BUTTON_UP)   g_mb_meio = 0;
    if (f & RI_MOUSE_BUTTON_4_UP) g_mb_lado &= ~1;
    if (f & RI_MOUSE_BUTTON_5_UP) g_mb_lado &= ~2;
    if ((g_shoulder_aim || g_lightgun) && (f & (RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP |
        RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP))) poll_input();
}

// ------------------------------------------------------------------ apresentação pela placa de vídeo (OpenGL)
// O quadro vai para uma textura da GPU e é escalado por ela (filtro bilinear) com sincronia vertical.
// Se o OpenGL não estiver disponível, cai para o GDI (StretchDIBits).
static HDC g_gldc; static HGLRC g_glrc, g_glrc_div; static GLuint g_tex, g_font; static int g_texw, g_texh;
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
static void gl_init(HWND h)
{
    HWND h_gl = h;
    if (getenv("RDA_SEM_GPU")) return;
    // The OpenGL context lives on a hidden window of its own, never on the game window: OpenGL only
    // draws into framebuffer objects, and Direct3D presents on the game window. A GL pixel format on a
    // borderless window that covers the monitor made AMD drivers take the window as exclusive
    // fullscreen, and DXGI then refused its swap chain ("Could not initialize Direct3D output").
    // RDA_GL_NA_JANELA=1 restores the old behaviour (context on the game window).
    if (!getenv("RDA_GL_NA_JANELA")) {
        WNDCLASSA wc = { 0 }; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(0); wc.lpszClassName = "rda_gl_contexto";
        RegisterClassA(&wc);
        HWND oculta = CreateWindowA("rda_gl_contexto", "", WS_POPUP, 0, 0, 1, 1, 0, 0, wc.hInstance, 0);
        if (oculta) h_gl = oculta;
        else fprintf(stderr, "[gpu] no hidden window for OpenGL (error %lu); using the game window\n", (unsigned long)GetLastError());
    }
    g_gldc = GetDC(h_gl);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    pfd.cDepthBits = 0; pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(g_gldc, &pfd);
    if (!pf || !SetPixelFormat(g_gldc, pf, &pfd)) { fprintf(stderr, "[gpu] sem formato de pixel OpenGL; usando GDI\n"); return; }
    g_glrc = wglCreateContext(g_gldc);
    if (!g_glrc || !wglMakeCurrent(g_gldc, g_glrc)) { fprintf(stderr, "[gpu] sem contexto OpenGL; usando GDI\n"); return; }
    typedef BOOL(WINAPI* SwapInt)(int); SwapInt si = (SwapInt)wglGetProcAddress("wglSwapIntervalEXT");
    if (si) si(1);
    {   // segundo contexto que divide texturas com este, para a thread do desenho (renderizador gsgl):
        // criado aqui porque a divisão só pode ser feita antes de o contexto da janela ficar ocupado
        g_glrc_div = wglCreateContext(g_gldc);
        if (g_glrc_div && !wglShareLists(g_glrc, g_glrc_div)) { fprintf(stderr, "[gpu] sem contexto dividido (erro %lu)\n", (unsigned long)GetLastError()); wglDeleteContext(g_glrc_div); g_glrc_div = 0; }
    }
    glGenTextures(1, &g_tex); glBindTexture(GL_TEXTURE_2D, g_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g_gl_ok = 1;
    {   // fonte para o contador de fps
        HFONT f = CreateFontA(-14, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_SWISS | VARIABLE_PITCH, "Segoe UI");
        if (f)
        {
            SelectObject(g_gldc, f); g_font = glGenLists(256); if (!wglUseFontBitmapsA(g_gldc, 0, 256, g_font)) g_font = 0;
            TEXTMETRICA tm; if (GetTextMetricsA(g_gldc, &tm)) { g_font_alt = tm.tmHeight; g_font_base = tm.tmAscent; }
            GetCharWidth32A(g_gldc, 0, 255, g_font_larg);
        }
    }
    fprintf(stderr, "[gpu] apresentação pela placa de vídeo: %s / %s\n", (const char*)glGetString(GL_VENDOR), (const char*)glGetString(GL_RENDERER));
    snprintf(g_gpu_nome, sizeof g_gpu_nome, "%s", (const char*)glGetString(GL_RENDERER));
    if (!getenv("RDA_MENU_ANTIGO")) g_imgui_ok = imgui_inicia(h);
}
static void menu_desenha_gl(int W, int H);
// ------------------------------------------------------------------ escala da imagem na placa de vídeo
// "Alta qualidade" = ampliação Lanczos (4x4 amostras, com trava contra halos como no FSR 1) seguida de
// nitidez adaptativa ao contraste (no estilo do CAS da AMD). Tudo em shaders na placa de vídeo, a partir
// da imagem final do jogo. Se a placa não aceitar os shaders, volta para a escala simples.
typedef char GLchar_;
typedef GLuint (APIENTRY* PFcreateShader)(GLenum); typedef void (APIENTRY* PFshaderSource)(GLuint, GLsizei, const GLchar_* const*, const GLint*);
typedef void (APIENTRY* PFcompileShader)(GLuint); typedef void (APIENTRY* PFgetShaderiv)(GLuint, GLenum, GLint*); typedef void (APIENTRY* PFgetInfoLog)(GLuint, GLsizei, GLsizei*, GLchar_*);
typedef GLuint (APIENTRY* PFcreateProgram)(void); typedef void (APIENTRY* PFattachShader)(GLuint, GLuint); typedef void (APIENTRY* PFlinkProgram)(GLuint);
typedef void (APIENTRY* PFuseProgram)(GLuint); typedef GLint (APIENTRY* PFgetUniformLocation)(GLuint, const GLchar_*);
typedef void (APIENTRY* PFuniform1i)(GLint, GLint); typedef void (APIENTRY* PFuniform1f)(GLint, GLfloat); typedef void (APIENTRY* PFuniform2f)(GLint, GLfloat, GLfloat);
typedef void (APIENTRY* PFgenFramebuffers)(GLsizei, GLuint*); typedef void (APIENTRY* PFbindFramebuffer)(GLenum, GLuint);
typedef void (APIENTRY* PFframebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint); typedef GLenum (APIENTRY* PFcheckFramebufferStatus)(GLenum);
static PFcreateShader pCreateShader; static PFshaderSource pShaderSource; static PFcompileShader pCompileShader; static PFgetShaderiv pGetShaderiv, pGetProgramiv;
static PFgetInfoLog pGetShaderInfoLog, pGetProgramInfoLog; static PFcreateProgram pCreateProgram; static PFattachShader pAttachShader; static PFlinkProgram pLinkProgram;
static PFuseProgram pUseProgram; static PFgetUniformLocation pGetUniformLocation; static PFuniform1i pUniform1i; static PFuniform1f pUniform1f; static PFuniform2f pUniform2f;
static PFgenFramebuffers pGenFramebuffers; static PFbindFramebuffer pBindFramebuffer; static PFframebufferTexture2D pFramebufferTexture2D; static PFcheckFramebufferStatus pCheckFramebufferStatus;
static int gl_load_framebuffers(void)
{
    pGenFramebuffers = (PFgenFramebuffers)wglGetProcAddress("glGenFramebuffers");
    pBindFramebuffer = (PFbindFramebuffer)wglGetProcAddress("glBindFramebuffer");
    pFramebufferTexture2D = (PFframebufferTexture2D)wglGetProcAddress("glFramebufferTexture2D");
    pCheckFramebufferStatus = (PFcheckFramebufferStatus)wglGetProcAddress("glCheckFramebufferStatus");
    return pGenFramebuffers && pBindFramebuffer && pFramebufferTexture2D && pCheckFramebufferStatus;
}
static int g_sh = -1;                 // -1 ainda não tentou, 0 indisponível, 1 pronto
static GLuint g_prog_lz, g_prog_cas, g_fbo, g_fbo_tex; static int g_fbo_w, g_fbo_h;
static const char* const VS_TXT =
    "#version 120\n"
    "varying vec2 tc;\n"
    "void main() { tc = gl_MultiTexCoord0.xy; gl_FrontColor = gl_Color; gl_Position = gl_Vertex; }\n";
static const char* const FS_LANCZOS =
    "#version 120\n"
    "uniform sampler2D src; uniform vec2 srcSize; uniform vec2 texSize;\n"
    "varying vec2 tc;\n"
    "float lz(float x) { x = abs(x); if (x < 1e-5) return 1.0; if (x >= 2.0) return 0.0; float p = 3.14159265 * x; return 2.0 * sin(p) * sin(p * 0.5) / (p * p); }\n"
    "void main() {\n"
    "  vec2 p = tc * srcSize - 0.5; vec2 f = fract(p); vec2 b = floor(p);\n"
    "  vec3 acc = vec3(0.0); float ws = 0.0; vec3 mn = vec3(1.0); vec3 mx = vec3(0.0);\n"
    "  for (int j = -1; j <= 2; j++) { float wy = lz(float(j) - f.y);\n"
    "    for (int i = -1; i <= 2; i++) { float w = lz(float(i) - f.x) * wy;\n"
    "      vec2 q = clamp(b + vec2(float(i), float(j)), vec2(0.0), srcSize - 1.0);\n"
    "      vec3 c = texture2D(src, (q + 0.5) / texSize).rgb; acc += c * w; ws += w;\n"
    "      if (i >= 0 && i <= 1 && j >= 0 && j <= 1) { mn = min(mn, c); mx = max(mx, c); } } }\n"
    "  gl_FragColor = vec4(clamp(acc / ws, mn, mx), 1.0);\n"   /* trava contra halos */
    "}\n";
static const char* const FS_CAS =
    "#version 120\n"
    "uniform sampler2D img; uniform vec2 size; uniform float sharp;\n"
    "varying vec2 tc;\n"
    "void main() {\n"
    "  vec2 px = 1.0 / size;\n"
    "  vec3 a = texture2D(img, tc + vec2(0.0, -px.y)).rgb, b = texture2D(img, tc + vec2(-px.x, 0.0)).rgb, c = texture2D(img, tc).rgb;\n"
    "  vec3 d = texture2D(img, tc + vec2(px.x, 0.0)).rgb, e = texture2D(img, tc + vec2(0.0, px.y)).rgb;\n"
    "  vec3 mn = min(min(min(a, b), min(d, e)), c), mx = max(max(max(a, b), max(d, e)), c);\n"
    "  vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));\n"
    "  vec3 w = amp * (-1.0 / mix(8.0, 5.0, sharp));\n"
    "  gl_FragColor = vec4(clamp((c + (a + b + d + e) * w) / (1.0 + 4.0 * w), 0.0, 1.0), 1.0);\n"
    "}\n";
// FXAA na área do jogo já escalada, antes do HUD e dos menus nativos.
static const char* const FS_AA =
    "#version 120\n"
    "uniform sampler2D src; uniform vec2 inv;\n"
    "varying vec2 tc;\n"
    "float lu(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "void main() {\n"
    "  vec3 m = texture2D(src, tc).rgb;\n"
    "  vec3 nw = texture2D(src, tc + vec2(-1.0, -1.0) * inv).rgb, ne = texture2D(src, tc + vec2(1.0, -1.0) * inv).rgb;\n"
    "  vec3 sw = texture2D(src, tc + vec2(-1.0, 1.0) * inv).rgb, se = texture2D(src, tc + vec2(1.0, 1.0) * inv).rgb;\n"
    "  float lm = lu(m), lnw = lu(nw), lne = lu(ne), lsw = lu(sw), lse = lu(se);\n"
    "  float mn = min(lm, min(min(lnw, lne), min(lsw, lse))), mx = max(lm, max(max(lnw, lne), max(lsw, lse)));\n"
    "  if (mx - mn < max(0.025, mx * 0.125)) { gl_FragColor = vec4(m, 1.0); return; }\n"
    "  vec2 d = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));\n"
    "  float red = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128.0);\n"
    "  d = clamp(d / (min(abs(d.x), abs(d.y)) + red), vec2(-8.0), vec2(8.0)) * inv;\n"
    "  vec3 a = 0.5 * (texture2D(src, tc - d / 6.0).rgb + texture2D(src, tc + d / 6.0).rgb);\n"
    "  vec3 b = a * 0.5 + 0.25 * (texture2D(src, tc - d * 0.5).rgb + texture2D(src, tc + d * 0.5).rgb);\n"
    "  float lb = lu(b);\n"
    "  gl_FragColor = vec4((lb < mn || lb > mx) ? a : b, 1.0);\n"
    "}\n";
static const char* const FS_POINTER =
    "#version 120\n"
    "varying vec2 tc;\n"
    "float arrow(vec2 p) {\n"
    "  vec2 tip = vec2(0.0), points[7];\n"
    "  points[0] = vec2(3.8,24.0); points[1] = vec2(9.3,17.5); points[2] = vec2(14.5,26.0);\n"
    "  points[3] = vec2(18.2,23.8); points[4] = vec2(13.3,15.9); points[5] = vec2(21.0,13.9); points[6] = tip;\n"
    "  float dist2 = 1e6; bool inside = false;\n"
    "  vec2 a = tip;\n"
    "  for (int i=0; i<7; ++i) {\n"
    "    vec2 b = points[i], e = b-a, q = p-a;\n"
    "    vec2 nearest = q-e*clamp(dot(q,e)/dot(e,e),0.0,1.0);\n"
    "    dist2 = min(dist2,dot(nearest,nearest));\n"
    "    float side = e.x*q.y-e.y*q.x;\n"
    "    if ((a.y>p.y)!=(b.y>p.y) && (side>0.0)==(e.y>0.0)) inside = !inside;\n"
    "    a = b;\n"
    "  }\n"
    "  return (inside ? -1.0 : 1.0)*sqrt(dist2);\n"
    "}\n"
    "void main() {\n"
    "  float d = arrow(tc), aa = 0.5 * length(vec2(dFdx(tc.x),dFdy(tc.y)));\n"
    "  float body = 1.0-smoothstep(-aa,aa,d);\n"
    "  float fill = 1.0-smoothstep(-1.0-aa,-1.0+aa,d);\n"
    "  float bevel = (1.0-smoothstep(2.8-aa,2.8+aa,tc.x-0.158*tc.y))*(1.0-smoothstep(16.0,23.0,tc.y));\n"
    "  float facet = smoothstep(-aa,aa,tc.x-0.60*tc.y);\n"
    "  vec3 metal = mix(vec3(0.17,0.18,0.20),vec3(0.31,0.32,0.34),facet);\n"
    "  float cut = max(abs(tc.x-0.60*tc.y-0.45)-1.65,7.0-tc.y+0.40*tc.x);\n"
    "  vec3 red = mix(vec3(0.88,0.14,0.14),vec3(0.52,0.035,0.065),smoothstep(10.0,23.0,tc.y));\n"
    "  metal = mix(metal,red,1.0-smoothstep(-aa,aa,cut));\n"
    "  metal = mix(metal,vec3(0.91,0.90,0.87),bevel);\n"
    "  vec3 rim = mix(vec3(0.06,0.05,0.06),vec3(0.65,0.64,0.63),1.0-smoothstep(0.0,4.0,tc.y));\n"
    "  vec3 ink = mix(rim,metal,fill);\n"
    "  float shadow = 0.59*(1.0-smoothstep(-0.6,2.4,arrow(tc-vec2(1.2,2.0))));\n"
    "  float alpha = body+shadow*(1.0-body);\n"
    "  gl_FragColor = vec4(ink*body/max(alpha,0.001),alpha);\n"
    "}\n";
static const char* const FS_RETICLE =
    "#version 120\n"
    "uniform vec2 arms; uniform float radius;\n"
    "varying vec2 tc;\n"
    "void main() {\n"
    "  vec2 p = abs(tc);\n"
    "  float d = length(p)-radius;\n"
    "  if (arms.y > 0.0) {\n"
    "    vec2 fromArm = p-clamp(p,arms.x,arms.y);\n"
    "    float h = length(vec2(fromArm.x,p.y)), v = length(vec2(p.x,fromArm.y));\n"
    "    d = min(d,min(h,v)-max(0.65,radius*0.52));\n"
    "  }\n"
    "  float ink = 1.0-smoothstep(-0.5,0.5,d);\n"
    "  float outline = 0.86*(1.0-smoothstep(0.55,1.55,d))*(1.0-ink);\n"
    "  float alpha = ink+outline;\n"
    "  gl_FragColor = vec4(gl_Color.rgb*ink/max(alpha,0.001),alpha);\n"
    "}\n";
static GLuint g_prog_aa, g_aa_tex, g_aa_fbo, g_prog_pointer, g_prog_reticle;
static int g_aa_w, g_aa_h;
static GLuint sh_compila(GLenum tipo, const char* src)
{
    GLuint sh = pCreateShader(tipo); pShaderSource(sh, 1, &src, 0); pCompileShader(sh);
    GLint ok = 0; pGetShaderiv(sh, 0x8B81 /*COMPILE_STATUS*/, &ok);
    if (!ok) { char log[1024] = { 0 }; pGetShaderInfoLog(sh, sizeof log, 0, log); fprintf(stderr, "[gpu] shader não compilou: %s\n", log); return 0; }
    return sh;
}
static GLuint sh_programa(const char* fs)
{
    GLuint v = sh_compila(0x8B31 /*VERTEX*/, VS_TXT), f = sh_compila(0x8B30 /*FRAGMENT*/, fs);
    if (!v || !f) return 0;
    GLuint p = pCreateProgram(); pAttachShader(p, v); pAttachShader(p, f); pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, 0x8B82 /*LINK_STATUS*/, &ok);
    if (!ok) { char log[1024] = { 0 }; pGetProgramInfoLog(p, sizeof log, 0, log); fprintf(stderr, "[gpu] shader não ligou: %s\n", log); return 0; }
    return p;
}
static void sh_inicia(void)
{
    g_sh = 0;
    #define CARREGA(V, T, N) V = (T)wglGetProcAddress(N); if (!V) { fprintf(stderr, "[gpu] sem %s: escala simples\n", N); return; }
    CARREGA(pCreateShader, PFcreateShader, "glCreateShader"); CARREGA(pShaderSource, PFshaderSource, "glShaderSource"); CARREGA(pCompileShader, PFcompileShader, "glCompileShader");
    CARREGA(pGetShaderiv, PFgetShaderiv, "glGetShaderiv"); CARREGA(pGetProgramiv, PFgetShaderiv, "glGetProgramiv"); CARREGA(pGetShaderInfoLog, PFgetInfoLog, "glGetShaderInfoLog");
    CARREGA(pGetProgramInfoLog, PFgetInfoLog, "glGetProgramInfoLog"); CARREGA(pCreateProgram, PFcreateProgram, "glCreateProgram"); CARREGA(pAttachShader, PFattachShader, "glAttachShader");
    CARREGA(pLinkProgram, PFlinkProgram, "glLinkProgram"); CARREGA(pUseProgram, PFuseProgram, "glUseProgram"); CARREGA(pGetUniformLocation, PFgetUniformLocation, "glGetUniformLocation");
    CARREGA(pUniform1i, PFuniform1i, "glUniform1i"); CARREGA(pUniform1f, PFuniform1f, "glUniform1f"); CARREGA(pUniform2f, PFuniform2f, "glUniform2f");
    #undef CARREGA
    if (!gl_load_framebuffers()) return;
    g_prog_lz = sh_programa(FS_LANCZOS); g_prog_cas = sh_programa(FS_CAS);
    if (!g_prog_lz || !g_prog_cas) return;
    pGenFramebuffers(1, &g_fbo); glGenTextures(1, &g_fbo_tex);
    g_prog_aa = sh_programa(FS_AA);   // opcional: sem ele, só não há anti-serrilhado
    if (g_prog_aa) { pGenFramebuffers(1, &g_aa_fbo); glGenTextures(1, &g_aa_tex); }
    g_prog_pointer = sh_programa(FS_POINTER);
    g_prog_reticle = sh_programa(FS_RETICLE);
    g_sh = 1;
    fprintf(stderr, "[gpu] escala de alta qualidade pronta (Lanczos + nitidez adaptativa)\n");
}
// desenha a imagem do jogo (textura g_tex, fw x fh) no retângulo dw x dh com Lanczos (+ nitidez)
static int sh_desenha(int W, int H, int ox, int oy, int dw, int dh, int fw, int fh, GLuint src, float tw, float th)
{
    if (g_sh < 0) sh_inicia();
    if (g_sh != 1 || dw <= 0 || dh <= 0) return 0;
    if (dw != g_fbo_w || dh != g_fbo_h)
    {   // textura intermediária do tamanho da área de imagem na tela
        glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, dw, dh, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        pBindFramebuffer(0x8D40, g_fbo); pFramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, g_fbo_tex, 0);
        GLenum st = pCheckFramebufferStatus(0x8D40); pBindFramebuffer(0x8D40, g_output_fbo);
        if (st != 0x8CD5) { fprintf(stderr, "[gpu] FBO incompleto (%x): escala simples\n", st); g_sh = 0; return 0; }
        g_fbo_w = dw; g_fbo_h = dh;
    }
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glColor3f(1, 1, 1);
    // 1) Lanczos: imagem do jogo -> textura intermediária
    pBindFramebuffer(0x8D40, g_fbo); glViewport(0, 0, dw, dh);
    glBindTexture(GL_TEXTURE_2D, src);
    pUseProgram(g_prog_lz);
    pUniform1i(pGetUniformLocation(g_prog_lz, "src"), 0);
    pUniform2f(pGetUniformLocation(g_prog_lz, "srcSize"), (float)fw, (float)fh);
    pUniform2f(pGetUniformLocation(g_prog_lz, "texSize"), tw, th);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(-1, -1); glTexCoord2f(1, 1); glVertex2f(1, -1);
    glTexCoord2f(1, 0); glVertex2f(1, 1);   glTexCoord2f(0, 0); glVertex2f(-1, 1);
    glEnd();
    // 2) nitidez adaptativa (ou cópia direta, se nitidez 0 / modo Lanczos puro) -> tela
    pBindFramebuffer(0x8D40, g_output_fbo); glViewport(ox, H - oy - dh, dw, dh);
    glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
    float sharp = g_escala >= 3 ? nitidez_efetiva() : 0.f;
    pUseProgram(g_prog_cas);
    pUniform1i(pGetUniformLocation(g_prog_cas, "img"), 0);
    pUniform2f(pGetUniformLocation(g_prog_cas, "size"), (float)dw, (float)dh);
    pUniform1f(pGetUniformLocation(g_prog_cas, "sharp"), sharp);
    if (g_escala == 2) pUseProgram(0);   // Lanczos puro: só copia
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(-1, -1); glTexCoord2f(1, 0); glVertex2f(1, -1);
    glTexCoord2f(1, 1); glVertex2f(1, 1);   glTexCoord2f(0, 1); glVertex2f(-1, 1);
    glEnd();
    pUseProgram(0);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    (void)W;
    return 1;
}
// ------------------------------------------------------------------ NVIDIA Image Scaling (NIS)
// Escala oficial da NVIDIA (SDK aberto, licença MIT): ampliação com filtro adaptativo às bordas
// + nitidez, em compute shader. Só aceita até 2x por passada, então amplia em várias passadas
// (ex.: 448 -> 1080 linhas = 2 passadas de ~1,55x) e aplica a nitidez só na última.
#include "nis_gl.h"
typedef void (APIENTRY* PFdispatchCompute)(GLuint, GLuint, GLuint);
typedef void (APIENTRY* PFbindImageTexture)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);
typedef void (APIENTRY* PFmemoryBarrier)(GLbitfield); typedef void (APIENTRY* PFgenBuffers)(GLsizei, GLuint*);
typedef void (APIENTRY* PFbindBufferBase)(GLenum, GLuint, GLuint); typedef void (APIENTRY* PFbindBuffer)(GLenum, GLuint);
typedef void (APIENTRY* PFbufferData)(GLenum, ptrdiff_t, const void*, GLenum); typedef void (APIENTRY* PFactiveTexture)(GLenum);
typedef void (APIENTRY* PFgenSamplers)(GLsizei, GLuint*);
typedef void (APIENTRY* PFsamplerParameteri)(GLuint, GLenum, GLint);
typedef void (APIENTRY* PFbindSampler)(GLuint, GLuint);
static PFdispatchCompute pDispatchCompute; static PFbindImageTexture pBindImageTexture; static PFmemoryBarrier pMemoryBarrier;
static PFgenBuffers pGenBuffers; static PFbindBufferBase pBindBufferBase; static PFbindBuffer pBindBuffer; static PFbufferData pBufferData; static PFactiveTexture pActiveTexture;
static PFbindSampler pBindSampler;
static int g_nis = -1;                // -1 não tentou, 0 indisponível, 1 pronto
static const char* g_scaling_active;
static GLuint g_nis_sampler;
static GLuint g_nis_prog, g_nis_ubo, g_nis_coef[2], g_nis_in, g_nis_tex[4]; static int g_nis_in_w, g_nis_in_h, g_nis_w[4], g_nis_h[4];
typedef struct { float f[18]; uint32_t u[8]; float r[2]; } NisCfg;   // mesmo leiaute std140 do shader (112 bytes)
// porte direto de NVScalerUpdateConfig (NIS_Config.h), modo SDR
static void nis_config(NisCfg* c, float sharp, int iw, int ih, int ow, int oh)
{
    if (sharp < 0) sharp = 0; if (sharp > 1) sharp = 1;
    float sl = sharp - 0.5f;
    float MaxScale = sl >= 0 ? 1.25f : 1.75f, MinScale = sl >= 0 ? 1.25f : 1.0f, LimitScale = sl >= 0 ? 1.25f : 1.0f;
    float kDetectRatio = 2 * 1127.f / 1024.f, kDetectThres = 64.0f / 1024.0f, kMinContrastRatio = 2.0f, kMaxContrastRatio = 10.0f;
    float kSharpStartY = 0.45f, kSharpEndY = 0.9f;
    float kSharpStrengthMin = 0.4f + sl * MinScale * 1.2f; if (kSharpStrengthMin < 0) kSharpStrengthMin = 0;
    float kSharpStrengthMax = 1.6f + sl * MaxScale * 1.8f;
    float kSharpLimitMin = 0.14f + sl * LimitScale * 0.32f; if (kSharpLimitMin < 0.1f) kSharpLimitMin = 0.1f;
    float kSharpLimitMax = 0.5f + sl * LimitScale * 0.6f;
    float* f = c->f;
    f[0] = kDetectRatio; f[1] = kDetectThres; f[2] = kMinContrastRatio; f[3] = 1.0f / (kMaxContrastRatio - kMinContrastRatio);
    f[4] = 1.0f; f[5] = 1.0f / 255.0f; f[6] = kSharpStartY; f[7] = 1.0f / (kSharpEndY - kSharpStartY);
    f[8] = kSharpStrengthMin; f[9] = kSharpStrengthMax - kSharpStrengthMin; f[10] = kSharpLimitMin; f[11] = kSharpLimitMax - kSharpLimitMin;
    f[12] = iw / (float)ow; f[13] = ih / (float)oh; f[14] = 1.f / ow; f[15] = 1.f / oh; f[16] = 1.f / iw; f[17] = 1.f / ih;
    c->u[0] = 0; c->u[1] = 0; c->u[2] = iw; c->u[3] = ih; c->u[4] = 0; c->u[5] = 0; c->u[6] = ow; c->u[7] = oh;
    c->r[0] = c->r[1] = 0;
}
static void tex_rgba(GLuint t, GLint fmt, int w, int h, GLenum tipo, const void* dados, GLint filtro)
{
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, fmt, w, h, 0, GL_RGBA, tipo, dados);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filtro); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filtro);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
static int compute_scaler_load(void)
{
    if (g_sh < 0) sh_inicia();
    if (!pCreateShader || !pCreateProgram || !pGetProgramiv) return 0;
    #define CARREGA(V, T, N) do { \
        PROC proc = wglGetProcAddress(N); \
        if ((UINT_PTR)proc <= 3 || proc == (PROC)-1) { fprintf(stderr, "[gpu] Missing %s for compute scaling\n", N); return 0; } \
        V = (T)proc; \
    } while (0)
    CARREGA(pDispatchCompute, PFdispatchCompute, "glDispatchCompute"); CARREGA(pBindImageTexture, PFbindImageTexture, "glBindImageTexture");
    CARREGA(pMemoryBarrier, PFmemoryBarrier, "glMemoryBarrier"); CARREGA(pGenBuffers, PFgenBuffers, "glGenBuffers");
    CARREGA(pBindBufferBase, PFbindBufferBase, "glBindBufferBase"); CARREGA(pBindBuffer, PFbindBuffer, "glBindBuffer");
    CARREGA(pBufferData, PFbufferData, "glBufferData"); CARREGA(pActiveTexture, PFactiveTexture, "glActiveTexture");
    #undef CARREGA
    return 1;
}
static void nis_inicia(void)
{
    g_nis = 0;
    if (!compute_scaler_load()) return;
    PFgenSamplers genSamplers;
    PFsamplerParameteri samplerParameteri;
    #define CARREGA(V, T, N) do { \
        PROC proc = wglGetProcAddress(N); \
        if ((UINT_PTR)proc <= 3 || proc == (PROC)-1) { fprintf(stderr, "[gpu] Missing %s for NVIDIA NIS\n", N); return; } \
        V = (T)proc; \
    } while (0)
    CARREGA(genSamplers, PFgenSamplers, "glGenSamplers"); CARREGA(samplerParameteri, PFsamplerParameteri, "glSamplerParameteri");
    CARREGA(pBindSampler, PFbindSampler, "glBindSampler");
    #undef CARREGA
    GLuint cs = sh_compila(0x91B9 /*COMPUTE_SHADER*/, NIS_SHADER);
    if (!cs) return;
    GLuint p = pCreateProgram(); pAttachShader(p, cs); pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, 0x8B82, &ok);
    if (!ok) { char log[1024] = { 0 }; pGetProgramInfoLog(p, sizeof log, 0, log); fprintf(stderr, "[gpu] NIS não ligou: %s\n", log); return; }
    g_nis_prog = p;
    glGenTextures(2, g_nis_coef); glGenTextures(1, &g_nis_in); glGenTextures(4, g_nis_tex);
    tex_rgba(g_nis_coef[0], 0x8814 /*RGBA32F*/, 2, 64, GL_FLOAT, NIS_COEF_SCALE, GL_NEAREST);
    tex_rgba(g_nis_coef[1], 0x8814, 2, 64, GL_FLOAT, NIS_COEF_USM, GL_NEAREST);
    pGenBuffers(1, &g_nis_ubo);
    genSamplers(1, &g_nis_sampler);
    samplerParameteri(g_nis_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    samplerParameteri(g_nis_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    samplerParameteri(g_nis_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    samplerParameteri(g_nis_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    g_nis = 1;
    fprintf(stderr, "[gpu] NVIDIA Image Scaling (NIS) pronto\n");
}
static int nis_desenha(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint pronta)
{
    if (g_nis < 0) nis_inicia();
    if (g_nis != 1 || dw < fw || dh < fh || fw <= 0 || fh <= 0) return 0;   // NIS só amplia
    // entrada: textura do tamanho exato da imagem do jogo (as bordas não leem lixo)
    if (!pronta)
    {
        if (fw != g_nis_in_w || fh != g_nis_in_h) { tex_rgba(g_nis_in, GL_RGBA8, fw, fh, GL_UNSIGNED_BYTE, 0, GL_LINEAR); g_nis_in_w = fw; g_nis_in_h = fh; }
        glBindTexture(GL_TEXTURE_2D, g_nis_in);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, fw, fh, GL_BGRA_EXT, GL_UNSIGNED_BYTE, frame);
    }
    // quantas passadas de no máximo 2x
    double rx = (double)dw / fw, ry = (double)dh / fh, rm = rx > ry ? rx : ry;
    int n = 1; while (n < 4 && pow(2.0, n) < rm - 1e-6) n++;
    pUseProgram(g_nis_prog);
    pBindBuffer(0x8A11 /*UNIFORM_BUFFER*/, g_nis_ubo); pBindBufferBase(0x8A11, 0, g_nis_ubo);
    pActiveTexture(0x84C0 + 1); glBindTexture(GL_TEXTURE_2D, g_nis_coef[0]);
    pActiveTexture(0x84C0 + 2); glBindTexture(GL_TEXTURE_2D, g_nis_coef[1]);
    pActiveTexture(0x84C0);
    // NIS uses bilinear edge taps even when presentation set the shared texture to nearest.
    pBindSampler(0, g_nis_sampler);
    GLuint ent = pronta ? pronta : g_nis_in; int iw = fw, ih = fh;
    for (int i = 0; i < n; i++)
    {
        int ow = i == n - 1 ? dw : (int)(fw * pow(rx, (i + 1.0) / n) + 0.5), oh = i == n - 1 ? dh : (int)(fh * pow(ry, (i + 1.0) / n) + 0.5);
        if (ow < iw) ow = iw; if (oh < ih) oh = ih;
        if (ow != g_nis_w[i] || oh != g_nis_h[i]) { tex_rgba(g_nis_tex[i], GL_RGBA8, ow, oh, GL_UNSIGNED_BYTE, 0, GL_LINEAR); g_nis_w[i] = ow; g_nis_h[i] = oh; }
        NisCfg c; nis_config(&c, i == n - 1 ? nitidez_efetiva() : 0.f, iw, ih, ow, oh);
        pBufferData(0x8A11, sizeof c, &c, 0x88E8 /*DYNAMIC_DRAW*/);
        glBindTexture(GL_TEXTURE_2D, ent);
        pBindImageTexture(0, g_nis_tex[i], 0, GL_FALSE, 0, 0x88B9 /*WRITE_ONLY*/, GL_RGBA8);
        pDispatchCompute((ow + 31) / 32, (oh + 23) / 24, 1);
        pMemoryBarrier(0xFFFFFFFF);
        ent = g_nis_tex[i]; iw = ow; ih = oh;
    }
    pBindSampler(0, 0);
    pUseProgram(0);
    // resultado final -> tela (cópia direta, pixel a pixel)
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glViewport(ox, H - oy - dh, dw, dh);
    glEnable(GL_TEXTURE_2D); glColor3f(1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, ent);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(-1, -1); glTexCoord2f(1, 1); glVertex2f(1, -1);
    glTexCoord2f(1, 0); glVertex2f(1, 1);   glTexCoord2f(0, 0); glVertex2f(-1, 1);
    glEnd();
    glBindTexture(GL_TEXTURE_2D, g_tex);
    (void)W;
    return 1;
}
// ------------------------------------------------------------------ AMD FidelityFX FSR 1.0 (EASU + RCAS)
// Ampliação espacial da AMD (MIT, terceiros/LICENSE_AMD_FidelityFX_FSR.txt), em shaders de computação:
// EASU amplia para o tamanho da tela, RCAS dá a nitidez (barra "Nitidez"). Só amplia, como o NIS.
#include "fsr_gl.h"
void fsr_con_easu(uint32_t con[16], float iw, float ih, float ow, float oh);
void fsr_con_rcas(uint32_t con[16], float nitidez_stops);
static int g_fsr = -1; static GLuint g_fsr_easu, g_fsr_rcas, g_fsr_ubo, g_fsr_in, g_fsr_mid, g_fsr_out; static int g_fsr_in_w, g_fsr_in_h, g_fsr_w, g_fsr_h;
static GLuint fsr_programa(const char* src, const char* nome)
{
    GLuint cs = sh_compila(0x91B9 /*COMPUTE_SHADER*/, src);
    if (!cs) { fprintf(stderr, "[gpu] FSR %s não compilou\n", nome); return 0; }
    GLuint p = pCreateProgram(); pAttachShader(p, cs); pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, 0x8B82, &ok);
    if (!ok) { char log[1024] = { 0 }; pGetProgramInfoLog(p, sizeof log, 0, log); fprintf(stderr, "[gpu] FSR %s não ligou: %s\n", nome, log); return 0; }
    return p;
}
static void fsr_inicia(void)
{
    g_fsr = 0;
    if (!compute_scaler_load()) return;
    g_fsr_easu = fsr_programa(FSR_EASU_SHADER, "EASU"); g_fsr_rcas = fsr_programa(FSR_RCAS_SHADER, "RCAS");
    if (!g_fsr_easu || !g_fsr_rcas) return;
    pGenBuffers(1, &g_fsr_ubo); glGenTextures(1, &g_fsr_in); glGenTextures(1, &g_fsr_mid); glGenTextures(1, &g_fsr_out);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    g_fsr = 1;
    fprintf(stderr, "[gpu] AMD FidelityFX FSR 1.0 pronto\n");
}
static int fsr_desenha(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint pronta)
{
    if (g_fsr < 0) fsr_inicia();
    if (g_fsr != 1 || dw < fw || dh < fh || fw <= 0 || fh <= 0) return 0;   // só amplia
    GLuint ent = pronta;
    if (!ent)
    {
        if (fw != g_fsr_in_w || fh != g_fsr_in_h) { tex_rgba(g_fsr_in, GL_RGBA8, fw, fh, GL_UNSIGNED_BYTE, 0, GL_LINEAR); g_fsr_in_w = fw; g_fsr_in_h = fh; }
        glBindTexture(GL_TEXTURE_2D, g_fsr_in);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, fw, fh, GL_BGRA_EXT, GL_UNSIGNED_BYTE, frame);
        ent = g_fsr_in;
    }
    else { glBindTexture(GL_TEXTURE_2D, ent); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); }
    if (dw != g_fsr_w || dh != g_fsr_h)
    {
        tex_rgba(g_fsr_mid, GL_RGBA8, dw, dh, GL_UNSIGNED_BYTE, 0, GL_NEAREST); tex_rgba(g_fsr_out, GL_RGBA8, dw, dh, GL_UNSIGNED_BYTE, 0, GL_NEAREST);
        g_fsr_w = dw; g_fsr_h = dh;
    }
    uint32_t con[16];
    pBindBuffer(0x8A11 /*UNIFORM_BUFFER*/, g_fsr_ubo); pBindBufferBase(0x8A11, 0, g_fsr_ubo);
    pActiveTexture(0x84C0);
    // EASU: imagem do jogo -> tamanho da tela
    fsr_con_easu(con, (float)fw, (float)fh, (float)dw, (float)dh);
    pBufferData(0x8A11, sizeof con, con, 0x88E8 /*DYNAMIC_DRAW*/);
    pUseProgram(g_fsr_easu);
    glBindTexture(GL_TEXTURE_2D, ent);
    pBindImageTexture(0, g_fsr_mid, 0, GL_FALSE, 0, 0x88B9 /*WRITE_ONLY*/, GL_RGBA8);
    pDispatchCompute((dw + 15) / 16, (dh + 15) / 16, 1);
    pMemoryBarrier(0xFFFFFFFF);
    // RCAS: nitidez (0% da barra = suave, 100% = o máximo do FSR)
    fsr_con_rcas(con, 2.0f * (1.0f - nitidez_efetiva()));
    pBufferData(0x8A11, sizeof con, con, 0x88E8);
    pUseProgram(g_fsr_rcas);
    glBindTexture(GL_TEXTURE_2D, g_fsr_mid);
    pBindImageTexture(0, g_fsr_out, 0, GL_FALSE, 0, 0x88B9, GL_RGBA8);
    pDispatchCompute((dw + 15) / 16, (dh + 15) / 16, 1);
    pMemoryBarrier(0xFFFFFFFF);
    pUseProgram(0);
    // resultado -> tela (pixel a pixel)
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glViewport(ox, H - oy - dh, dw, dh);
    glEnable(GL_TEXTURE_2D); glColor3f(1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, g_fsr_out);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(-1, -1); glTexCoord2f(1, 1); glVertex2f(1, -1);
    glTexCoord2f(1, 0); glVertex2f(1, 1);   glTexCoord2f(0, 0); glVertex2f(-1, 1);
    glEnd();
    glBindTexture(GL_TEXTURE_2D, g_tex);
    (void)W;
    return 1;
}
static int aa_prepara(int w, int h)
{
    if (!g_aa) return 0;
    if (g_sh < 0) sh_inicia();
    if (!g_prog_aa) return 0;
    if (w != g_aa_w || h != g_aa_h)
    {
        tex_rgba(g_aa_tex, GL_RGBA8, w, h, GL_UNSIGNED_BYTE, 0, GL_LINEAR);
        pBindFramebuffer(0x8D40, g_aa_fbo); pFramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, g_aa_tex, 0);
        GLenum st = pCheckFramebufferStatus(0x8D40); pBindFramebuffer(0x8D40, g_output_fbo);
        if (st != 0x8CD5) { fprintf(stderr, "[gpu] anti-serrilhado indisponível (FBO %x)\n", st); g_prog_aa = 0; return 0; }
        g_aa_w = w; g_aa_h = h;
    }
    return 1;
}

static void aa_desenha(int x, int y, int w, int h)
{
    glViewport(x, y, w, h);
    glBindTexture(GL_TEXTURE_2D, g_aa_tex);
    pUseProgram(g_prog_aa);
    pUniform1i(pGetUniformLocation(g_prog_aa, "src"), 0);
    pUniform2f(pGetUniformLocation(g_prog_aa, "inv"), 1.f / w, 1.f / h);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(-1, -1); glTexCoord2f(1, 0); glVertex2f(1, -1);
    glTexCoord2f(1, 1); glVertex2f(1, 1);   glTexCoord2f(0, 1); glVertex2f(-1, 1);
    glEnd();
    pUseProgram(0);
}
static int dlss_cfg,live_cfg,dlss_started,live_started;
static int g_ombro_cfg = -1, g_ui_sons = 1;   // câmera de ombro pedida (vale ao reiniciar); sons da interface
static const char* const g_bot_nome[] = { "X", "Quadrado", "Círculo", "Triângulo", "R1", "R2", "L1", "L2" };
static const uint32_t g_bot_bit[] = { 0x4000, 0x8000, 0x2000, 0x1000, 0x0800, 0x0200, 0x0400, 0x0100 };
static const char* const g_bot_ini[] = { "X", "Q", "O", "T", "R1", "R2", "L1", "L2" };
static int bot_idx(uint32_t bit) { for (int i = 0; i < 8; i++) if (g_bot_bit[i] == bit) return i; return 0; }
static void salva_config(void); static void menu_abre(int on); extern int gs_n_trab(void);
static int g_mi_esq, g_mi_dir, g_mi_fs;
static void menu_aplicou(int item)
{
    switch (item)
    {
    case MENU_VOL: sync_volume(); audio_volumes_grupos(g_vol_musica / 100.f, g_vol_efeitos / 100.f); break;
    case MENU_RENDER: gsgl_opcoes(); break;
    case MENU_TELA: g_ws_atual = gsgl_cfg_wide = g_ws; break;
    case MENU_BESQ: g_bind_esq = g_bot_bit[g_mi_esq & 7]; break;
    case MENU_BDIR: g_bind_dir = g_bot_bit[g_mi_dir & 7]; break;
    case MENU_FS: PostMessage(g_wnd, WM_MENU_APLICA, 1, g_mi_fs); return;   // tela cheia: fora do desenho (salva lá)
    }
    salva_config();
}
// OPTION's volume rows (mods.c): the same values as F1 -> Audio, saved the same way
int opt_vol_le(int qual) { return qual == 0 ? g_volume : qual == 1 ? g_vol_musica : g_vol_efeitos; }
int opt_vol_muda(int qual, int delta)
{
    int* v = qual == 0 ? &g_volume : qual == 1 ? &g_vol_musica : &g_vol_efeitos;
    int n = *v + delta; n = n < 0 ? 0 : n > 100 ? 100 : n;
    if (n == *v) return 0;
    *v = n; menu_aplicou(MENU_VOL);
    return 1;
}
static void menu_fechar(void) { PostMessage(g_wnd, WM_MENU_APLICA, 2, 0); }
static void menu_imgui(int W, int H)
{
    static MenuCfg c;
    int crosshair_style = __atomic_load_n(&g_crosshair_style, __ATOMIC_RELAXED);
    g_mi_esq = bot_idx(g_bind_esq); g_mi_dir = bot_idx(g_bind_dir); g_mi_fs = g_fs;
    c.mouse_sens = &g_mouse_sens; c.mouse_inv = &g_mouse_inv; c.mouse_on = &g_mouse_on; c.bot_esq = &g_mi_esq; c.bot_dir = &g_mi_dir;
    extern unsigned mod_cheats(void); extern void mod_set_cheats(unsigned);
    c.cheats = mod_cheats; c.set_cheats = mod_set_cheats;
    extern int mod_move_speed(void); extern void mod_set_move_speed(int);
    c.move_speed = mod_move_speed; c.set_move_speed = mod_set_move_speed;
    c.volume = &g_volume; c.vol_musica = &g_vol_musica; c.vol_efeitos = &g_vol_efeitos; c.fps_on = &g_fps_on; c.ws = &g_ws; c.filmes = &g_filmes_cheios; c.fs = &g_mi_fs; c.escala = &g_escala; c.nitidez = &g_nitidez; c.aa = &g_aa;
    extern int dx12_dlss_active(void);
    c.dlss=&dlss_cfg; c.live_view=&live_cfg;
    c.dlss_started=dlss_started; c.live_started=live_started;
    c.dlss_ready=dx12_dlss_active();
    c.vsync = &g_vsync; c.threads = &g_threads_cfg; c.vu1par = &g_vu1par_cfg; c.entrel = &g_entrelacado;
    c.bot_nomes = g_bot_nome; c.n_bot = 8;
    { extern int g_mouse_separado, g_mira_moderna; extern float g_mira_sens; c.mouse_separado = &g_mouse_separado; c.mira_moderna = &g_mira_moderna; c.mira_sens = &g_mira_sens;
      extern int g_mouse_girar, g_mouse_nativo; c.mouse_girar = &g_mouse_girar; c.mouse_nativo = &g_mouse_nativo; }
    { extern float g_stick_sens; extern int g_stick_inv, g_stick_camera, g_stick_mira; c.stick_sens = &g_stick_sens; c.stick_inv = &g_stick_inv; c.stick_camera = &g_stick_camera; c.stick_mira = &g_stick_mira; }
    c.classico = &g_classico_cfg; c.classico_ativo = g_classico;
    c.res_int = &g_ri; c.res_dinamica = &g_rdin; c.texturas_hd = &g_texturas_hd; c.aa_r = &g_raa; c.dith = &g_rdith; c.brilho = &g_rbri; c.contraste = &g_rcon; c.gama = &g_rgam;
    c.aim_laser = &g_aim_laser;
    c.crosshair_style = &crosshair_style;
    c.crosshair_color = &g_crosshair_color;
    c.crosshair_size = &g_crosshair_size;
    c.modern_look = &g_modern_look; c.dx_sharpen = &g_dx_sharpen;
    c.interp = 0;   // quadros intermediários fora do menu por enquanto (ver gsgl_ponte.c)
    { extern int g_shoulder_aim; if (g_ombro_cfg < 0) g_ombro_cfg = g_shoulder_aim; c.camera_ombro = &g_ombro_cfg; c.ombro_ativo = g_shoulder_aim; }
    c.ui_sons = &g_ui_sons;
    { extern int g_cam_fov, g_cam_moveis; extern float mod_cam_fov_base(void); c.cam_fov = &g_cam_fov; c.cam_moveis = &g_cam_moveis; c.cam_fov_base = mod_cam_fov_base; extern int g_shoulder_aim;
      if (!g_shoulder_aim) c.cam_fov = c.cam_moveis = 0; }
    { extern int gs_gl_ativo(void); extern int gsgl_escala_atual(void); c.gl_ok = gs_gl_ativo(); c.escala_atual = c.gl_ok ? gsgl_escala_atual() : 1; }
    c.aa_ok = g_prog_aa != 0; c.W = W; c.H = H; c.fw = g_fw; c.fh = g_fh; c.n_trab = gs_n_trab(); c.fps = g_fps_val; c.gpu = g_gpu_nome;
    c.scaling_active = g_scaling_active;
    c.output = g_dx_output == 12 ? "Direct3D 12" : "Direct3D 11";
    c.aplicou = menu_aplicou; c.fechar = menu_fechar;
    if (gun_step) {
        RECT rc;
        if (GetClientRect(g_wnd, &rc) && rc.right && rc.bottom) {
            float t = gun_step == 2 ? .85f : .15f;
            imgui_gun_target(W,H,(g_img_x+t*g_img_w)*W/rc.right,(g_img_y+t*g_img_h)*H/rc.bottom,gun_step);
        }
        return;
    }
    int gun_style = __atomic_load_n(&g_gun_style, __ATOMIC_RELAXED);
    c.gun_style = g_lightgun ? &gun_style : NULL;
    c.gun_action = 0;
    imgui_desenha(&c);
    if (c.gun_action == 1) gun_step = 1;
    if (c.gun_action == 2) gun_cal = gun_identity;
    if (c.gun_action == 2 || gun_style != __atomic_load_n(&g_gun_style, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_gun_style, gun_style, __ATOMIC_RELAXED);
        salva_config();
    }
    if (crosshair_style != __atomic_load_n(&g_crosshair_style, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_crosshair_style, crosshair_style, __ATOMIC_RELAXED);
        salva_config();
    }
}
// cercas entre a janela e a thread do desenho (renderizador gsgl com texturas compartilhadas)
typedef struct __GLsync* GLsync_;
extern void* volatile gsgl_cerca_pronto[3]; extern void* volatile gsgl_cerca_usado[3];
static GLsync_ (APIENTRY* pFenceSync)(GLenum, GLbitfield); static void (APIENTRY* pWaitSync)(GLsync_, GLbitfield, unsigned long long);
static void (APIENTRY* pDeleteSync)(GLsync_); static int g_cercas = -1;
static int cercas_ok(void)
{
    if (g_cercas < 0)
    {
        pFenceSync = (GLsync_(APIENTRY*)(GLenum, GLbitfield))wglGetProcAddress("glFenceSync");
        pWaitSync = (void (APIENTRY*)(GLsync_, GLbitfield, unsigned long long))wglGetProcAddress("glWaitSync");
        pDeleteSync = (void (APIENTRY*)(GLsync_))wglGetProcAddress("glDeleteSync");
        g_cercas = pFenceSync && pWaitSync && pDeleteSync;
    }
    return g_cercas;
}
static void cerca_espera(int k) { GLsync_ p = (GLsync_)gsgl_cerca_pronto[k]; if (p && cercas_ok()) pWaitSync(p, 0, 0xFFFFFFFFFFFFFFFFull); else glFinish(); }
static void cerca_usado(int k)
{
    if (!cercas_ok()) { glFinish(); return; }
    GLsync_ f = pFenceSync(0x9117 /*GL_SYNC_GPU_COMMANDS_COMPLETE*/, 0); glFlush();
    GLsync_ v = (GLsync_)__atomic_exchange_n(&gsgl_cerca_usado[k], (void*)f, __ATOMIC_ACQ_REL);
    if (v) pDeleteSync(v);
}
void* rda_glrc_janela(void) { return g_gl_ok ? (void*)g_glrc_div : 0; }   // contexto já dividido com o da janela
int rda_pf_janela(void) { return g_gl_ok ? GetPixelFormat(g_gldc) : 0; }
// imagem da resolução interna maior que a área na tela: redução com mipmaps (média de blocos, sem serrilhado)
static void reduz_desenha(int ox, int oy, int dw, int dh, int H, float u, float v)
{
    typedef void (APIENTRY* GenMip)(GLenum); static GenMip gm; static int tentou;
    if (!tentou) { tentou = 1; gm = (GenMip)wglGetProcAddress("glGenerateMipmap"); }
    glViewport(ox, H - oy - dh, dw, dh);
    if (gm) { gm(GL_TEXTURE_2D); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, 0x2703 /*GL_LINEAR_MIPMAP_LINEAR*/); }
    glBegin(GL_QUADS);
    glTexCoord2f(0, v); glVertex2f(-1, -1); glTexCoord2f(u, v); glVertex2f(1, -1);
    glTexCoord2f(u, 0); glVertex2f(1, 1);   glTexCoord2f(0, 0); glVertex2f(-1, 1);
    glEnd();
}
// Draw a small shader quad in top-left pixel coordinates, with local coordinates at the hotspot.
static void hud_quad(int w, int h, float x, float y, float scale, float l, float t, float r, float b)
{
    const float x0 = (x + l * scale) * 2 / w - 1, x1 = (x + r * scale) * 2 / w - 1;
    const float y0 = 1 - (y + t * scale) * 2 / h, y1 = 1 - (y + b * scale) * 2 / h;
    glBegin(GL_QUADS);
    glTexCoord2f(l, b); glVertex2f(x0, y1); glTexCoord2f(r, b); glVertex2f(x1, y1);
    glTexCoord2f(r, t); glVertex2f(x1, y0); glTexCoord2f(l, t); glVertex2f(x0, y0);
    glEnd();
}

static void desenha_ponteiro(int W, int H)
{
    if (g_sh < 0) sh_inicia();
    if (!g_prog_pointer) return;
    static int teste = -1;
    if (teste < 0) teste = getenv("RDA_PONTEIRO_TESTE") || getenv("RDA_PONTEIRO") || getenv("RDA_CLIQUE");
    if (!g_cursor_escondido && !teste) return;
    POINT pt;
    RECT cr;
    if (!GetCursorPos(&pt) || !ScreenToClient(g_wnd, &pt) ||
        !GetClientRect(g_wnd, &cr) || cr.right <= 0 || cr.bottom <= 0) return;
    const char* fixed_pos = getenv("RDA_PONTEIRO_TESTE");
    if (fixed_pos) sscanf(fixed_pos, "%ld,%ld", &pt.x, &pt.y);
    if (pt.x < 0 || pt.y < 0 || pt.x >= cr.right || pt.y >= cr.bottom) return;

    glViewport(0, 0, W, H); glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    pUseProgram(g_prog_pointer);
    hud_quad(W, H, (float)pt.x * W / cr.right, (float)pt.y * H / cr.bottom,
        fmaxf(1.0f, H / 900.0f), -2, -2, 25, 31);
    pUseProgram(0);
    glDisable(GL_BLEND);
}

static void laser_segment(float x0, float y0, float x1, float y1, const float start[4], const float end[4])
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float length = hypotf(dx, dy);
    if (length < 0.01f) return;
    const float nx = -dy / length, ny = dx / length;
    const float offsets[] = { -1.0f, -0.25f, 0.25f, 1.0f };
    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i < 4; i++) {
        const float covered = (i == 1 || i == 2) ? 1.0f : 0.0f;
        const float ox = nx * offsets[i], oy = ny * offsets[i];
        glColor4f(start[0], start[1], start[2], start[3] * covered); glVertex2f(x0 + ox, y0 + oy);
        glColor4f(end[0], end[1], end[2], end[3] * covered); glVertex2f(x1 + ox, y1 + oy);
    }
    glEnd();
}

static void desenha_laser(int ox, int y0, int w, int h)
{
    extern uint32_t mod_laser_point(void);
    if (g_menu || w <= 0 || h <= 0) return;
    extern uint64_t mod_shoulder_laser(void);
    const uint64_t world = mod_shoulder_laser();
    if (world >> 63) {
        // shoulder camera: the Laser sight option counts here too (a player: "it doesn't turn off, whatever the F1 setting")
        if (!g_aim_laser) return;
        float x[2], y[2];
        for (int i = 0; i < 2; ++i) {
            x[i] = ((int)((world >> (22*i)) & 2047)-580)*w/640.0f;
            y[i] = ((int)((world >> (22*i+11)) & 2047)-580)*h/480.0f;
        }
        glViewport(ox, y0, w, h);
        glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, w, h, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        glDisable(GL_TEXTURE_2D); glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        const float start[4] = {1, 0.05f, 0.025f, 0.40f}, end[4] = {1, 0.14f, 0.04f, 0.82f};
        laser_segment(x[0], y[0], x[1], y[1], start, end);
        if ((world >> 62) & 1) {
            glEnable(GL_POINT_SMOOTH);
            glPointSize(3.0f);
            glBegin(GL_POINTS); glColor4f(1,0.16f,0.08f,0.92f); glVertex2f(x[1],y[1]); glEnd();
            glPointSize(1.0f);
            glDisable(GL_POINT_SMOOTH);
        }
        glDisable(GL_BLEND);
        return;
    }
    extern int g_shoulder_aim;
    if (g_shoulder_aim || !g_aim_laser) return;
    uint32_t point = mod_laser_point();
    if (!(point >> 31)) return;
    float x = ((point & 1023) + 0.5f) * w / 640.0f;
    float y = (((point >> 10) & 511) + 0.5f) * h / 480.0f;
    float sx = w * 0.68f, sy = h * 0.91f, radius = fmaxf(1.5f, h / 550.0f);
    glViewport(ox, y0, w, h);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, w, h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_TEXTURE_2D); glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    const float start[4] = {1, 0.10f, 0.08f, 0.06f}, end[4] = {1, 0.16f, 0.10f, 0.67f};
    laser_segment(sx, sy, x, y, start, end);
    glBegin(GL_TRIANGLE_FAN);
    glColor4f(1.0f, 0.23f, 0.14f, 0.95f); glVertex2f(x, y);
    glColor4f(1.0f, 0.06f, 0.02f, 0.12f);
    for (int i = 0; i <= 12; i++) {
        float angle = i * (6.2831853f / 12);
        glVertex2f(x + radius * cosf(angle), y + radius * sinf(angle));
    }
    glEnd();
    glDisable(GL_BLEND);
}

static void draw_crosshair(int ox, int y0, int w, int h)
{
    uint32_t point = g_crosshair[g_lendo];
    int style = __atomic_load_n(&g_crosshair_style, __ATOMIC_RELAXED);
    if (g_lightgun)
    {
        if (__atomic_load_n(&g_gun_style, __ATOMIC_RELAXED) != 0) return;
        point = 0;
        style = CROSSHAIR_CROSS;
        POINT pt; const char* fixo = getenv("RDA_PONTEIRO_TESTE");   // (tests: a fixed client position)
        const int iw = g_img_w, ih = g_img_h;
        if (g_gun_mira && !ponteiro_proprio() && iw > 0 && ih > 0 &&
            (fixo ? sscanf(fixo, "%ld,%ld", &pt.x, &pt.y) == 2 : g_cursor_escondido && GetCursorPos(&pt) && ScreenToClient(g_wnd, &pt)))
        {
            const int px = gun_axis(pt.x - g_img_x, iw, gun_cal.left, gun_cal.right);
            const int py = gun_axis(pt.y - g_img_y, ih, gun_cal.top, gun_cal.bottom);
            if (px >= 0 && py >= 0 && px < iw && py < ih)
                point = (1u << 31) | (uint32_t)(px * 640 / iw) | ((uint32_t)(py * 480 / ih) << 10) | (24u << 19);
        }
    }
    if (g_menu || !(point >> 31) || style >= CROSSHAIR_ORIGINAL) return;
    if (g_sh < 0) sh_inicia();
    if (!g_prog_reticle) return;
    static const float palette[CROSSHAIR_COLORS][3] = {
        {0.27f, 1.0f, 0.40f}, {1, 1, 1}, {1, 0.28f, 0.32f},
        {0.25f, 0.85f, 1}, {1, 0.80f, 0.22f}, {1, 0.43f, 0.86f}
    };
    const float* rgb = palette[g_lightgun ? 0 : g_crosshair_color];
    const float scale = h * g_crosshair_size / 108000.0f;
    const float x = ((point & 1023) + 0.5f) * w / 640.0f;
    const float y = (((point >> 10) & 511) + 0.5f) * h / 480.0f;
    const float focus = fminf(1.0f, ((point >> 19) & 31) / 24.0f);
    const int dot = style == CROSSHAIR_DOT;
    const float radius = fmaxf(0.8f, (dot ? 2.2f : 1.4f) * scale);
    const float gap = fmaxf(radius + 2.4f, (style == CROSSHAIR_FOCUS ? 6 + 8 * (1 - focus) : 6) * scale);
    const float end = dot ? 0 : gap + 7.5f * scale;
    const float extent = end + radius + 2;
    glViewport(ox, y0, w, h);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    pUseProgram(g_prog_reticle);
    pUniform2f(pGetUniformLocation(g_prog_reticle, "arms"), gap, end);
    pUniform1f(pGetUniformLocation(g_prog_reticle, "radius"), radius);
    glColor3fv(rgb);
    hud_quad(w, h, x, y, 1, -extent, -extent, extent, extent);
    pUseProgram(0);
    glColor3f(1, 1, 1);
    glDisable(GL_BLEND);
}

static GLuint g_hud_fbo, g_hud_tex;
static int g_hud_width, g_hud_height, g_capture_layers, g_capture_final;
static PortHud g_hud_cached;

static void draw_port_hud(int ox, int y0, int w, int h)
{
    const PortHud hud = g_hud_frames[g_lendo];
    if (!g_port_hud || !(hud.flags & HUD_VISIBLE) || g_menu) return;
    const int resized = w != g_hud_width || h != g_hud_height;
    if (!g_hud_fbo) { pGenFramebuffers(1,&g_hud_fbo); glGenTextures(1,&g_hud_tex); }
    if (resized) {
        tex_rgba(g_hud_tex, GL_RGBA8, w, h, GL_UNSIGNED_BYTE, NULL, GL_LINEAR);
        pBindFramebuffer(0x8D40, g_hud_fbo);
        pFramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, g_hud_tex, 0);
        if (pCheckFramebufferStatus(0x8D40) != 0x8CD5) {
            pBindFramebuffer(0x8D40, g_output_fbo);
            __atomic_store_n(&g_port_hud,0,__ATOMIC_RELAXED);
            fprintf(stderr,"[hud] framebuffer incomplete, restoring game HUD\n");
            return;
        }
        g_hud_width=w;
        g_hud_height=h;
    }
    {   // redrawn every frame: the HUD animates (ECG, fade-in, low-ammo pulse)
        pBindFramebuffer(0x8D40, g_hud_fbo);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0,0,w,h);
        glClearColor(0,0,0,0);
        glClear(GL_COLOR_BUFFER_BIT);
        imgui_draw_hud(&hud,w,h);
        g_hud_cached=hud;
        pBindFramebuffer(0x8D40, g_output_fbo);
    }
    glViewport(ox,y0,w,h);
    glMatrixMode(GL_PROJECTION); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D,g_hud_tex);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1,1,1,1);
    glBegin(GL_QUADS);
    glTexCoord2f(0,0); glVertex2f(-1,-1);
    glTexCoord2f(1,0); glVertex2f(1,-1);
    glTexCoord2f(1,1); glVertex2f(1,1);
    glTexCoord2f(0,1); glVertex2f(-1,1);
    glEnd();
    glDisable(GL_BLEND);
}

static void capture_layer(int x, int y, int w, int h, int ui)
{
    static SYSTEMTIME stamp;
    if (!ui) GetLocalTime(&stamp);
    const size_t pixels=(size_t)w*h;
    unsigned char* data=malloc(pixels*4);
    if (!data) return;
    glPixelStorei(GL_PACK_ALIGNMENT,4);
    glPixelStorei(0x0D02 /* GL_PACK_ROW_LENGTH */,0);
    if (ui) {
        glBindTexture(GL_TEXTURE_2D,g_hud_tex);
        glGetTexImage(GL_TEXTURE_2D,0,GL_BGRA_EXT,GL_UNSIGNED_BYTE,data);
        // The cached GPU layer is premultiplied. TGA stores straight alpha.
        for (size_t p=0;p<pixels*4;p+=4) {
            unsigned alpha=data[p+3];
            if (alpha && alpha!=255)
                for (int c=0;c<3;++c) data[p+c]=(unsigned char)fminf(255,(data[p+c]*255u+alpha/2)/alpha);
        }
    } else {
        glReadPixels(x,y,w,h,GL_BGRA_EXT,GL_UNSIGNED_BYTE,data);
        for (size_t p=3;p<pixels*4;p+=4) data[p]=255;
    }
    char path[MAX_PATH*2];
    snprintf(path,sizeof path,"%s\\logs\\%s-%04u%02u%02u-%02u%02u%02u-%03u.%s",g_root,ui?"hud":"scene",
        stamp.wYear,stamp.wMonth,stamp.wDay,stamp.wHour,stamp.wMinute,stamp.wSecond,stamp.wMilliseconds,ui?"tga":"bmp");
    FILE* file=fopen(path,"wb");
    if (file) {
        if (ui) {
            const unsigned char tga[18]={0,0,2,0,0,0,0,0,0,0,0,0,w & 255,w >> 8,h & 255,h >> 8,32,8};
            fwrite(tga,1,sizeof tga,file);
        } else {
            unsigned char bmp[54]={'B','M'};
            uint32_t total=(uint32_t)(sizeof bmp+pixels*4);
            memcpy(bmp+2,&total,4); bmp[10]=54; bmp[14]=40;
            memcpy(bmp+18,&w,4); memcpy(bmp+22,&h,4); bmp[26]=1; bmp[28]=32;
            fwrite(bmp,1,sizeof bmp,file);
        }
        fwrite(data,4,pixels,file);
        fclose(file);
        fprintf(stderr,"[F8] %s\n",path);
    }
    free(data);
}

static void gl_scale_scene(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint src)
{
    g_fw = fw; g_fh = fh;
    GLuint base = src ? src : g_tex;   // src: imagem já na placa (tamanho exato fw x fh)
    // GL_CLAMP_TO_EDGE and mipmaps must use the last pixel of the frame, not unused texture storage.
    if (!src && (fw != g_texw || fh != g_texh))
    {
        g_texw = fw; g_texh = fh; g_gl_filtro_ap = -1;
        glBindTexture(GL_TEXTURE_2D, g_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_texw, g_texh, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, 0);
    }
    // imagem maior que a área na tela (resolução interna alta): reduz direto, sem os filtros de ampliação
    int reduz = g_fw > dw + dw / 8 || g_fh > dh + dh / 8;
    glViewport(ox, H - oy - dh, dw, dh);
    glBindTexture(GL_TEXTURE_2D, base); glEnable(GL_TEXTURE_2D);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (src) g_gl_filtro_ap = -1;   // textura de fora: o filtro é posto de novo a cada quadro
    {   // filtro da textura: suave = bilinear; nítida e os modos com shader leem os pixels exatos
        int quer = g_escala == 0 ? 0 : 1;
        if (g_gl_filtro_ap != quer)
        {
            GLint fl = quer ? GL_NEAREST : GL_LINEAR;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, fl); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, fl); g_gl_filtro_ap = quer;
        }
    }
    if (!src) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g_fw, g_fh, GL_BGRA_EXT, GL_UNSIGNED_BYTE, frame);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glColor3f(1, 1, 1);
    if (reduz)
    {   // redução de qualidade: média de 2x2 texels por amostra (filtro bilinear no meio de cada bloco) + desenho simples
        glBindTexture(GL_TEXTURE_2D, base);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); g_gl_filtro_ap = -1;
        reduz_desenha(ox, oy, dw, dh, H, 1, 1);
        g_scaling_active = "Downsampling";
    }
    else if (g_escala == 5 && fsr_desenha(W, H, ox, oy, dw, dh, frame, g_fw, g_fh, src))
        g_scaling_active = "AMD FSR 1.0";
    else if (g_escala >= 4 && nis_desenha(W, H, ox, oy, dw, dh, frame, g_fw, g_fh, src))
        g_scaling_active = "NVIDIA NIS";
    else if (g_escala >= 2 && sh_desenha(W, H, ox, oy, dw, dh, fw, fh, base, fw, fh))
        g_scaling_active = g_escala == 2 ? "Lanczos" : "Lanczos + sharpen";
    else
    {   // escala simples (suave/nítida, ou se a placa não aceitou os shaders)
        glBindTexture(GL_TEXTURE_2D, base); glViewport(ox, H - oy - dh, dw, dh);
        if (g_escala >= 2 && g_gl_filtro_ap != 0) { glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); g_gl_filtro_ap = 0; }
        glBegin(GL_QUADS);
        glTexCoord2f(0, 1); glVertex2f(-1, -1); glTexCoord2f(1, 1); glVertex2f(1, -1);
        glTexCoord2f(1, 0); glVertex2f(1, 1);  glTexCoord2f(0, 0); glVertex2f(-1, 1);
        glEnd();
        glBindTexture(GL_TEXTURE_2D, g_tex);
        g_scaling_active = g_escala == 1 ? "Sharp pixels" : "Bilinear";
    }
}

static void gl_compose(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint src)
{
    const int keybinds = g_keybind_menu && g_imgui_ok;
    if (dw != W || dh != H) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    if (aa_prepara(dw, dh)) {
        const GLuint output = g_output_fbo;
        g_output_fbo = g_aa_fbo;
        pBindFramebuffer(0x8D40, g_aa_fbo);
        gl_scale_scene(dw, dh, 0, 0, dw, dh, frame, fw, fh, src);
        g_output_fbo = output;
        pBindFramebuffer(0x8D40, output);
        aa_desenha(ox, H - oy - dh, dw, dh);
    } else {
        gl_scale_scene(W, H, ox, oy, dw, dh, frame, fw, fh, src);
    }

    if (g_capture_layers) capture_layer(ox,H-oy-dh,dw,dh,0);
    if (!keybinds) draw_port_hud(ox,H-oy-dh,dw,dh);
    if (g_capture_layers) {
        if (g_port_hud && (g_hud_frames[g_lendo].flags & HUD_VISIBLE) && !g_menu && g_hud_tex)
            capture_layer(0,0,g_hud_width,g_hud_height,1);
        g_capture_layers=0;
    }
    desenha_laser(ox, H - oy - dh, dw, dh);
    draw_crosshair(ox, H - oy - dh, dw, dh);
    if (g_fps_on && g_font && g_fps_txt[0] && !g_menu)   // (the settings screen shows the frame rate itself)
    {   // contador de fps: fonte pequena (Segoe UI), texto claro numa faixa escura translúcida, no canto superior esquerdo
        glViewport(0, 0, W, H); glDisable(GL_TEXTURE_2D);
        glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        int n = (int)strlen(g_fps_txt), tw = g_fps_largura(g_fps_txt), x = 10, y = 10, pad = 6, alt = g_font_alt;
        glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.04f, 0.04f, 0.05f, 0.62f);
        glBegin(GL_QUADS); glVertex2i(x, y); glVertex2i(x + tw + 2 * pad, y); glVertex2i(x + tw + 2 * pad, y + alt + pad); glVertex2i(x, y + alt + pad); glEnd();
        glColor4f(g_fps_cor[0], g_fps_cor[1], g_fps_cor[2], 0.95f);
        glBegin(GL_QUADS); glVertex2i(x, y); glVertex2i(x + 2, y); glVertex2i(x + 2, y + alt + pad); glVertex2i(x, y + alt + pad); glEnd();   // barra de cor: verde/amarelo/vermelho
        glDisable(GL_BLEND);
        glListBase(g_font);
        glColor3f(0.93f, 0.94f, 0.96f); glRasterPos2i(x + pad + 1, y + pad / 2 + g_font_base); glCallLists(n, GL_UNSIGNED_BYTE, g_fps_txt);
        glColor3f(1, 1, 1);
    }
    {   // a movie: the first new press only asks for a second one (filme_protege_pulo)
        const DWORD ate = g_aviso_pular_ate;
        const LONG left=(LONG)(ate-GetTickCount());
        if(ate && left>0 && !g_menu && g_imgui_ok)
            imgui_skip(W,H,ox+dw<W?ox+dw:W,oy+dh<H?oy+dh:H,left/3000.f);
        else if (ate && left > 0 && g_font && !g_menu)
        {
            static const char txt[] = "PRESS AGAIN TO SKIP";
            const int n = (int)sizeof txt - 1, tw = g_fps_largura(txt), pad = 8, alt = g_font_alt;
            const int r = ox + dw < W ? ox + dw : W, b = oy + dh < H ? oy + dh : H;   // (a fullscreen movie reaches outside the window)
            const int x = r - tw - 2 * pad - 24, y = b - alt - pad - 24;
            glViewport(0, 0, W, H); glDisable(GL_TEXTURE_2D);
            glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
            glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glColor4f(0.04f, 0.04f, 0.05f, 0.62f);
            glBegin(GL_QUADS); glVertex2i(x, y); glVertex2i(x + tw + 2 * pad, y); glVertex2i(x + tw + 2 * pad, y + alt + pad); glVertex2i(x, y + alt + pad); glEnd();
            glDisable(GL_BLEND);
            glListBase(g_font);
            glColor3f(0.93f, 0.94f, 0.96f); glRasterPos2i(x + pad, y + pad / 2 + g_font_base); glCallLists(n, GL_UNSIGNED_BYTE, txt);
            glColor3f(1, 1, 1);
        }
    }
    if (keybinds)
    {
        // Only this ImGui frame owns input while Keybinds is open.
        glViewport(0, 0, W, H);
        imgui_keybinds(W, H);
    }
    else if (!g_menu && g_imgui_ok && titulo_nativo())
    {   // the title's menus (the game's text is hidden in gs_gl.c), over the game image
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            imgui_titulo(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    else if (!g_menu && g_imgui_ok && (mv_visivel() || fv_visivel()))
    {   // the detailed floor map / the file reader: headings, arrows, BACK, page count (gs_gl.c draws the frame)
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            imgui_vista(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    else if (!g_menu && g_imgui_ok && pega_visivel() && __atomic_load_n(&g_port_hud, __ATOMIC_RELAXED))
    {   // GET ITEM: headings, Menu Select, LIMIT, the YES / NO frame (gs_gl.c draws the panels)
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            imgui_pega(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    else if (!g_menu && g_imgui_ok && inv_visivel())
    {   // the inventory's ITEM page: headings, Menu Select, cursor (gs_gl.c draws the panels)
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            imgui_inv(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    else if (!g_menu && g_imgui_ok && (opt_nativa() || opt_saindo()))
    {   // OPTION: the whole list (gs_gl.c draws the backdrop only)
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            if (g_opt_tela >= 0) imgui_opt(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    else if (!g_menu && g_imgui_ok && cartao_nativo())
    {   // the memory card check at boot: heading, box, YES / NO (the game's screen is hidden in gs_gl.c)
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            imgui_cartao(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    else if (!g_menu && g_imgui_ok && (carga_nativa() || carga_ocupada()))
    {   // Load Games: heading, message, YES / NO, footer (the panel is drawn with the game's frame, gs_gl.c)
        RECT cr;
        if (GetClientRect(g_wnd, &cr) && cr.right > 0 && cr.bottom > 0 && g_img_w > 0 && g_img_h > 0)
        {
            const float kx = (float)W / cr.right, ky = (float)H / cr.bottom;
            glViewport(0, 0, W, H);
            imgui_carga(W, H, g_img_x * kx, g_img_y * ky, g_img_w * kx, g_img_h * ky);
        }
    }
    if (!keybinds && !g_menu && g_imgui_ok) { extern void imgui_dev_overlay(int, int); glViewport(0, 0, W, H); imgui_dev_overlay(W, H); }   // dev mode overlay (menu_dev.inc)
    if (g_menu) { if (g_imgui_ok) { glViewport(0, 0, W, H); menu_imgui(W, H); } else if (g_font) menu_desenha_gl(W, H); }
    if(g_imgui_ok) journal_frame(W,H,g_menu || keybinds || inv_nativo() || mv_visivel() || fv_visivel() || opt_nativa() || carga_nativa() || titulo_nativo());
    if (ponteiro_proprio()) desenha_ponteiro(W, H);
    if (g_imgui_ok) imgui_f1_overlay(W, H, g_menu || keybinds);
    if (g_capture_final) { g_capture_final = 0; capture_layer(0, 0, W, H, 0); }   // teste: imagem final com HUD, mira e menu
}

// VSync interval: the game shows 60 frames a second. On a 120/180/240 Hz display each frame is held
// exactly refresh/60 vblanks (interval 1 let a frame stay 3, 4 or 5 vblanks at 240 Hz: 12.5/16.7/20.8 ms, a
// stutter and a jumpy frame-time counter). Other rates (144, 165 Hz) keep interval 1.
static int intervalo_vsync(void)
{
    if (g_dx_output == 12 && g_vsync == 2) return 1;
    static DWORD quando; static int n = 1;
    if (!g_vsync) return 0;
    {   // quadros intermediários ligados: uma imagem a cada atualização da tela (240 Hz = 240 imagens), o jogo segue a 60
        extern volatile int g_interp_cfg;
        if (g_interp_cfg && g_interp_cfg!=3) { static int avisou; if (!avisou) { avisou = 1; fprintf(stderr, "[vsync] quadros intermediários: uma imagem por atualização da tela\n"); } return 1; }
    }
    if (!quando || GetTickCount() - quando > 2000) {   // (the window may move to another display)
        quando = GetTickCount();
        MONITORINFOEXA mi; mi.cbSize = sizeof mi; DEVMODEA dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
        int hz = 0;
        if (GetMonitorInfoA(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO*)&mi) && EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) hz = (int)dm.dmDisplayFrequency;
        int k = (hz + 30) / 60, novo = 1;
        if (k >= 2 && k <= 4 && abs(hz - 60 * k) <= 2) novo = k;
        static int ult_hz = -1; if (novo != n || hz != ult_hz) fprintf(stderr, "[vsync] tela de %d Hz: cada quadro do jogo fica %d atualizações da tela\n", hz, novo);
        n = novo; ult_hz = hz;
    }
    return n;
}
// RDA_GPU_QUADROS=1: logs/apresenta.csv, one line per window image: QPC at the start, ms composing it (GL, the
// interop lock included), ms in Present, the result (1 shown, -1 still drawing, 0 failed)
static FILE* g_apresenta_csv; static int g_apresenta_on = -1;
static void gl_present_real(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint src);
static LARGE_INTEGER g_ap_t1; static int g_ap_res;
static void gl_present(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint src)
{
    if (g_apresenta_on < 0) { g_apresenta_on = getenv("RDA_GPU_QUADROS") != NULL;
        if (g_apresenta_on) { char p[MAX_PATH * 2]; snprintf(p, sizeof p, "%s\\logs\\apresenta.csv", g_root); g_apresenta_csv = fopen(p, "w"); if (g_apresenta_csv) fprintf(g_apresenta_csv, "qpc,compor_ms,present_ms,resultado\n"); else g_apresenta_on = 0; } }
    if (!g_apresenta_on) { gl_present_real(W, H, ox, oy, dw, dh, frame, fw, fh, src); return; }
    LARGE_INTEGER t0, t2, f; QueryPerformanceCounter(&t0); g_ap_t1 = t0; g_ap_res = 9;
    gl_present_real(W, H, ox, oy, dw, dh, frame, fw, fh, src);
    QueryPerformanceCounter(&t2); QueryPerformanceFrequency(&f);
    fprintf(g_apresenta_csv, "%lld,%.3f,%.3f,%d\n", (long long)t0.QuadPart, (g_ap_t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, (t2.QuadPart - g_ap_t1.QuadPart) * 1000.0 / f.QuadPart, g_ap_res);
    { static int n; if ((++n & 63) == 0) fflush(g_apresenta_csv); }
}
static void gl_present_real(int W, int H, int ox, int oy, int dw, int dh, const uint32_t* frame, int fw, int fh, GLuint src)
{
    g_img_x = ox; g_img_y = oy; g_img_w = dw; g_img_h = dh;
    // Direct3D's post-process works on the part of the image inside the window (a fullscreen movie reaches outside)
    const int vx = ox < 0 ? 0 : ox, vy = oy < 0 ? 0 : oy;
    const int vw = (ox + dw > W ? W : ox + dw) - vx, vh = (oy + dh > H ? H : oy + dh) - vy;
    if (g_dx_output == 12) {
        const int high = g_vsync == 2;
        const int effects = g_menu ? 0 : (g_dx_sharpen && !(g_escala >= 3 && g_nitidez > 0) ? 1 : 0) | (g_modern_look ? 2 : 0);
        const int ready = dx12_refresh_mode(high);
        const int repeated = ready && high && refresh_active && refresh_repeat && !g_menu
            ? dx12_repeat(W, H, vx, vy, vw, vh, effects) : 0;
        if (repeated > 0) {
            ++refresh_count;
            g_dx_redraw = g_ap_res = 1;
            return;
        }
        if (ready && !repeated && dx12_begin(W, H, &g_output_fbo)) {
            gl_compose(W, H, ox, oy, dw, dh, frame, fw, fh, src);
            extern unsigned long g_vsync_count;
            extern int dx12_dlss_active(void);
            extern void dx12_dlss_frame(int);
            extern GLuint gsgl_pt_depth[3];
            extern int gsgl_depth_ok[3];
            extern volatile int g_interp_cfg;
            int k=g_lendo, valid=0;
            if(dx12_dlss_active() && src && k>=0 && k<3 && gsgl_depth_ok[k] && !g_menu && (!g_interp_cfg || g_interp_cfg==3) &&
               !refresh_repeat && g_pc_em_jogo_vs && g_vsync_count-g_pc_em_jogo_vs<4 && W>=2 && H>=2) {
                static GLuint pack;
                if(!pack) pack=sh_programa("#version 120\nvarying vec2 tc; uniform sampler2D dep;"
                    "void main(){float z=clamp(texture2D(dep,tc).r,0.,.99999994);"
                    "vec3 e=fract(z*vec3(1.,255.,65025.));e.xy-=e.yz/255.;gl_FragColor=vec4(e,1.);}");
                if(pack) {
                    pBindFramebuffer(0x8D40,g_output_fbo);
                    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_DITHER);
                    glEnable(GL_SCISSOR_TEST); glScissor(W,0,W/2,H/2);
                    glClearColor(0,0,0,0); glClear(GL_COLOR_BUFFER_BIT);
                    glViewport(W+ox/2,(H-oy-dh)/2,dw/2,dh/2);
                    pUseProgram(pack); glBindTexture(GL_TEXTURE_2D,gsgl_pt_depth[k]);
                    pUniform1i(pGetUniformLocation(pack,"dep"),0);
                    glBegin(GL_QUADS);
                    glTexCoord2f(0,1); glVertex2f(-1,-1); glTexCoord2f(1,1); glVertex2f(1,-1);
                    glTexCoord2f(1,0); glVertex2f(1,1); glTexCoord2f(0,0); glVertex2f(-1,1);
                    glEnd();
                    glDisable(GL_SCISSOR_TEST); pUseProgram(0); glBindTexture(GL_TEXTURE_2D,0);
                    glViewport(0,0,W,H); pBindFramebuffer(0x8D40,0);
                    valid=1;
                }
            }
            dx12_dlss_frame(valid);
            g_output_fbo = 0;
            if (g_apresenta_on > 0) QueryPerformanceCounter(&g_ap_t1);
            g_ap_res = dx12_present(vx, vy, vw, vh, intervalo_vsync(), effects);
            if (g_ap_res) {
                ++refresh_count;
                refresh_active = high && !g_menu;
                if (refresh_active) g_dx_redraw = 1;
                return;
            }
        }
        fprintf(stderr, "[dx12] output failed; switching to Direct3D 11 for this session\n");
        dx12_shutdown();
        g_dx_output = dx11_init(g_wnd_saida ? g_wnd_saida : g_wnd) ? 11 : 0;
    }
    if (g_dx_output == 11 && dx11_begin(W, H, &g_output_fbo)) {
        gl_compose(W, H, ox, oy, dw, dh, frame, fw, fh, src);
        g_output_fbo = 0;
        if (g_apresenta_on > 0) QueryPerformanceCounter(&g_ap_t1);
        const int result = dx11_present(vx, vy, vw, vh, intervalo_vsync(), g_menu ? 0 : (g_dx_sharpen && !(g_escala >= 3 && g_nitidez > 0) ? 1 : 0) | (g_modern_look ? 2 : 0));
        if (result < 0) g_dx_redraw = 1;
        g_ap_res = result;
        if (result) return;
    }
    if (g_dx_output == 11) {
        dx11_shutdown();
        g_dx_output = 0;
    }
    fprintf(stderr, "[gpu] Direct3D presentation failed\n");
    PostQuitMessage(1);
}

// Some drivers (seen on an AMD Radeon) refuse a DXGI swap chain on a window that already has an
// OpenGL pixel format. The fallback presents on a child window that covers the client area, has no
// pixel format and lets every mouse message through to the main window (g_wnd_saida).
static LRESULT CALLBACK saida_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) { ValidateRect(h, 0); InvalidateRect(GetParent(h), 0, FALSE); return 0; }
    return DefWindowProcA(h, m, wp, lp);
}
static int saida_inicia(HWND alvo)
{
    // AMD's OpenGL driver advertises the D3D12 interop extensions, but players report the D3D12 output
    // closing the game: on AMD the output is Direct3D 11 (RDA_DX12_AMD=1 tries D3D12 anyway).
    const char* fab = (const char*)glGetString(GL_VENDOR);
    const int amd = fab && (strstr(fab, "ATI") || strstr(fab, "AMD") || strstr(fab, "Advanced Micro"));
    if (g_use_dx12 && amd && !getenv("RDA_DX12_AMD")) {
        static int avisou; if (!avisou++) fprintf(stderr, "[dx12] AMD graphics: using Direct3D 11 output\n");
    } else if (g_use_dx12) {
        if (dx12_init(alvo)) return 12;
        fprintf(stderr, "[dx12] initialization failed; using Direct3D 11\n");
    }
    return dx11_init(alvo) ? 11 : 0;
}
static int saida_inicia_filha(HINSTANCE inst)
{
    WNDCLASSA wc = { 0 }; wc.lpfnWndProc = saida_proc; wc.hInstance = inst; wc.lpszClassName = "rda_saida";
    RegisterClassA(&wc);
    RECT c; GetClientRect(g_wnd, &c);
    g_wnd_saida = CreateWindowExA(WS_EX_NOPARENTNOTIFY, "rda_saida", "", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                  0, 0, c.right > 0 ? c.right : 1, c.bottom > 0 ? c.bottom : 1, g_wnd, 0, inst, 0);
    if (!g_wnd_saida) { fprintf(stderr, "[gpu] could not create the output child window (error %lu)\n", (unsigned long)GetLastError()); return 0; }
    SetWindowLongPtrA(g_wnd, GWL_STYLE, GetWindowLongPtrA(g_wnd, GWL_STYLE) | WS_CLIPCHILDREN);
    const int r = saida_inicia(g_wnd_saida);
    if (r) fprintf(stderr, "[gpu] Direct3D presents on a child window (the driver refused the OpenGL window)\n");
    else { DestroyWindow(g_wnd_saida); g_wnd_saida = 0; }
    return r;
}

static int output_ready(void)
{
    // A failed DX12 readiness check enters gl_present, which switches the presenter to DX11.
    return g_dx_output == 12 ? dx12_ready() != DX12_FRAME_WAITING : g_dx_output == 11 && dx11_ready();
}

// ------------------------------------------------------------------ janela
// ------------------------------------------------------------------ menu de configurações (F1)
// Setas para cima/baixo escolhem, esquerda/direita (ou Enter) mudam, F1 ou Esc fecham. Tudo vale na hora,
// menos o que diz "(reinicie)", e é salvo em config\rda.ini (as outras linhas do arquivo ficam como estão).
enum { M_SENS, M_INV, M_MOUSE, M_BESQ, M_BDIR, M_VOL, M_FPS, M_TELA, M_FS, M_FILTRO, M_NITIDEZ, M_AA, M_VSYNC, M_THREADS, M_VU1, M_N };
static void tela_cheia(HWND h, int on);
static void menu_linha(int i, char* o, size_t n)
{
    switch (i)
    {
    case M_SENS:    snprintf(o, n, "Sensibilidade do mouse      < %.1f >", g_mouse_sens); break;
    case M_INV:     snprintf(o, n, "Inverter eixo vertical      < %s >", g_mouse_inv ? "Sim" : "Não"); break;
    case M_MOUSE:   snprintf(o, n, "Mira pelo mouse             < %s >", g_mouse_on ? "Ligada" : "Desligada"); break;
    case M_BESQ:    snprintf(o, n, "Botão esquerdo do mouse     < %s >", g_bot_nome[bot_idx(g_bind_esq)]); break;
    case M_BDIR:    snprintf(o, n, "Botão direito do mouse      < %s >", g_bot_nome[bot_idx(g_bind_dir)]); break;
    case M_VOL:     snprintf(o, n, "Volume                      < %d%% >", g_volume); break;
    case M_FPS:     snprintf(o, n, "Mostrar FPS                 < %s >", g_fps_on ? "Sim" : "Não"); break;
    case M_TELA:    snprintf(o, n, "Proporção da tela           < %s >", g_ws ? "16:9 (amplia a visão)" : "4:3 (original)"); break;
    case M_FS:      snprintf(o, n, "Tela cheia                  < %s >", g_fs ? "Sim" : "Não"); break;
    case M_FILTRO:  { static const char* const e[] = { "Suave (simples)", "Nítida (pixels)", "Lanczos", "Alta qualidade (Lanczos + nitidez)", "NVIDIA Image Scaling (NIS)", "AMD FidelityFX FSR 1.0" };
                      snprintf(o, n, "Escala da imagem            < %s >%s", e[g_escala % 6], g_escala == 4 && g_nis == 0 ? "  (indisponível: usando Alta qualidade)" : ""); break; }
    case M_NITIDEZ: snprintf(o, n, "Nitidez                     < %d%% >%s", g_nitidez, g_escala >= 3 ? "" : "  (só em Alta qualidade / NIS)"); break;
    case M_AA:      snprintf(o, n, "Anti-serrilhado (bordas)    < %s >%s", g_aa ? "Ligado" : "Desligado", g_aa && g_sh == 1 && !g_prog_aa ? "  (indisponível)" : ""); break;
    case M_VSYNC:   snprintf(o, n, "VSync (sem cortes na tela)  < %s >", g_vsync ? "Ligado" : "Desligado"); break;
    case M_THREADS: if (g_threads_cfg > 0) snprintf(o, n, "Threads de desenho          < %d >  (reinicie)", g_threads_cfg);
                    else snprintf(o, n, "Threads de desenho          < Automático >  (reinicie)"); break;
    case M_VU1:     snprintf(o, n, "VU1 em paralelo             < %s >  (reinicie)", g_vu1par_cfg < 0 ? "Automático" : g_vu1par_cfg ? "Ligado" : "Desligado"); break;
    }
}
static void salva_config(void)
{
    char path[MAX_PATH * 2]; snprintf(path, sizeof path, "%s\\config\\rda.ini", g_root);
    static const char* const chaves[] = { "mouse_sens=", "mouse_inverter_y=", "mouse=", "mouse_esquerdo=", "mouse_direito=", "volume=", "fps=", "widescreen=",
                                          "tela_cheia=", "filtro=", "vsync=", "threads_desenho=", "vu1_paralelo=", "entrelacado=", "nitidez=", "antisserrilhado=",
                                          "resolucao_interna=", "aa_renderizador=", "dithering=", "brilho=", "contraste=", "gama=", "texturas_hd=",
                                          "mouse_tiro_separado=", "aim_mode=", "aim_style=", "mira_sens=", "mouse_girar=", "aim_laser=",
                                          "crosshair_style=", "crosshair_color=", "crosshair_size=", "modern_look=", "dx11_sharpen=", "cfg_rev=", "interpolacao=",
                                          "camera_ombro=", "ui_sons=", "camera_fov=", "camera_moveis=", "stick_sens=", "stick_inverter_y=", "stick_camera=", "volume_musica=", "volume_efeitos=",
                                          "modo_classico=", "stick_mira=", "mouse_nativo=", "filmes_tela_cheia=", "resolucao_dinamica=", "lightgun_style=", "lightgun_cal=", "dlss=", "camera_120=" };
    const int nk = (int)(sizeof chaves / sizeof chaves[0]);
    char val[sizeof chaves / sizeof chaves[0]][64];   // uma por chave
    snprintf(val[28], 64, "%d", g_aim_laser);
    snprintf(val[29], 64, "%d", __atomic_load_n(&g_crosshair_style, __ATOMIC_RELAXED));
    snprintf(val[30], 64, "%d", g_crosshair_color);
    snprintf(val[31], 64, "%d", g_crosshair_size);
    snprintf(val[32], 64, "%d", g_modern_look); snprintf(val[33], 64, "%d", g_dx_sharpen); snprintf(val[34], 64, "2"); snprintf(val[35], 64, "0");
    snprintf(val[22], 64, "%d", g_texturas_hd);
    { extern int g_shoulder_aim; snprintf(val[36], 64, "%d", g_ombro_cfg < 0 ? g_shoulder_aim : g_ombro_cfg); }
    { extern int g_stick_mira; snprintf(val[45], 64, "%d", g_classico_cfg); snprintf(val[46], 64, "%d", g_stick_mira); }
    { extern int g_mouse_nativo; snprintf(val[47], 64, "%d", g_mouse_nativo); }
    snprintf(val[48], 64, "%d", g_filmes_cheios);
    snprintf(val[52],64,"%d",dlss_cfg);
    snprintf(val[53],64,"%d",live_cfg);
    snprintf(val[50], 64, "%d", __atomic_load_n(&g_gun_style, __ATOMIC_RELAXED));
    snprintf(val[51], 64, "%d,%d,%d,%d", gun_cal.left,gun_cal.top,gun_cal.right,gun_cal.bottom);
    snprintf(val[49], 64, "%d", g_rdin);
    snprintf(val[37], 64, "%d", g_ui_sons); snprintf(val[43], 64, "%d", g_vol_musica); snprintf(val[44], 64, "%d", g_vol_efeitos);
    { extern float g_stick_sens; extern int g_stick_inv, g_stick_camera; snprintf(val[40], 64, "%.2f", g_stick_sens); snprintf(val[41], 64, "%d", g_stick_inv); snprintf(val[42], 64, "%d", g_stick_camera); }
    { extern int g_cam_fov, g_cam_moveis; snprintf(val[38], 64, "%d", g_cam_fov); snprintf(val[39], 64, "%d", g_cam_moveis); }
    { extern int g_mouse_separado, g_mira_moderna; extern float g_mira_sens;
      snprintf(val[23], 64, "%d", g_mouse_separado); snprintf(val[24], 64, "Segurar");
      snprintf(val[25], 64, "%s", g_mira_moderna ? "Moderna" : "Cl\xC3\xA1ssica"); snprintf(val[26], 64, "%.2f", g_mira_sens);
      extern int g_mouse_girar; snprintf(val[27], 64, "%d", g_mouse_girar); }
    if (g_ri > 0) snprintf(val[16], 64, "%d", g_ri); else snprintf(val[16], 64, "auto");
    snprintf(val[17], 64, "%d", g_raa); snprintf(val[18], 64, "%d", g_rdith); snprintf(val[19], 64, "%d", g_rbri); snprintf(val[20], 64, "%d", g_rcon); snprintf(val[21], 64, "%d", g_rgam);
    snprintf(val[0], 64, "%.1f", g_mouse_sens); snprintf(val[1], 64, "%d", g_mouse_inv); snprintf(val[2], 64, "%d", g_mouse_on);
    snprintf(val[3], 64, "%s", g_bot_ini[bot_idx(g_bind_esq)]); snprintf(val[4], 64, "%s", g_bot_ini[bot_idx(g_bind_dir)]);
    snprintf(val[5], 64, "%d", g_volume); snprintf(val[6], 64, "%d", g_fps_on); snprintf(val[7], 64, "%d", g_ws); snprintf(val[8], 64, "%d", g_fs);
    { static const char* const e[] = { "suave", "nitido", "lanczos", "alta", "nvidia", "fsr" }; snprintf(val[9], 64, "%s", e[g_escala % 6]); } snprintf(val[10], 64, "%d", g_vsync); snprintf(val[14], 64, "%d", g_nitidez); snprintf(val[15], 64, "%d", g_aa);
    if (g_threads_cfg > 0) snprintf(val[11], 64, "%d", g_threads_cfg); else snprintf(val[11], 64, "auto");
    snprintf(val[12], 64, "%s", g_vu1par_cfg < 0 ? "auto" : g_vu1par_cfg ? "1" : "0"); snprintf(val[13], 64, "%d", g_entrelacado);
    if (g_classico)
    {   // the classic mode's forced values are not the player's: theirs stay saved
        snprintf(val[28], 64, "%d", g_classico_guarda.laser); snprintf(val[29], 64, "%d", g_classico_guarda.crosshair);
        snprintf(val[32], 64, "%d", g_classico_guarda.modern); snprintf(val[25], 64, "%s", g_classico_guarda.mira_moderna ? "Moderna" : "Cl\xC3\xA1ssica");
    }
    // lê o arquivo inteiro e troca só as nossas linhas (disc= e o que o launcher grava continuam iguais)
    static char buf[65536];
    if (!config_read_for_update(path, buf, sizeof buf)) return;
    const char* eol = strstr(buf, "\r\n") ? "\r\n" : "\n";
    static char out[70000]; size_t on = 0; int feita[sizeof chaves / sizeof chaves[0]] = { 0 };
    char* p = buf;
    while (*p)
    {
        char* fim = strchr(p, '\n'); size_t l = fim ? (size_t)(fim - p + 1) : strlen(p);
        int k = -1; for (int j = 0; j < nk; j++) if (!strncmp(p, chaves[j], strlen(chaves[j]))) { k = j; break; }
        if (k >= 0) { if (!feita[k]) { on += snprintf(out + on, sizeof out - on, "%s%s%s", chaves[k], val[k], eol); feita[k] = 1; } }
        else { if (on + l < sizeof out) { memcpy(out + on, p, l); on += l; } }
        p += l;
    }
    if (on && out[on - 1] != '\n') on += snprintf(out + on, sizeof out - on, "%s", eol);
    for (int j = 0; j < nk; j++) if (!feita[j]) on += snprintf(out + on, sizeof out - on, "%s%s%s", chaves[j], val[j], eol);
    config_write_atomic(path, out, (DWORD)on);
}
static void menu_muda(int i, int d)
{
    switch (i)
    {
    case M_SENS: g_mouse_sens += 0.1f * d; if (g_mouse_sens < 0.1f) g_mouse_sens = 0.1f; if (g_mouse_sens > 10.f) g_mouse_sens = 10.f; g_mouse_sens = (float)((int)(g_mouse_sens * 10 + 0.5f)) / 10; break;
    case M_INV: g_mouse_inv = !g_mouse_inv; break;
    case M_MOUSE: g_mouse_on = !g_mouse_on; break;
    case M_BESQ: g_bind_esq = g_bot_bit[(bot_idx(g_bind_esq) + 8 + d) % 8]; break;
    case M_BDIR: g_bind_dir = g_bot_bit[(bot_idx(g_bind_dir) + 8 + d) % 8]; break;
    case M_VOL: g_volume += 10 * d; if (g_volume < 0) g_volume = 0; if (g_volume > 100) g_volume = 100; sync_volume(); break;
    case M_FPS: g_fps_on = !g_fps_on; break;
    case M_TELA: g_ws = !g_ws; g_ws_atual = gsgl_cfg_wide = g_ws; break;
    case M_FS: tela_cheia(g_wnd, !g_fs); break;
    case M_FILTRO: g_escala = (g_escala + 6 + d) % 6; break;
    case M_AA: g_aa = !g_aa; break;
    case M_NITIDEZ: g_nitidez += 10 * d; if (g_nitidez < 0) g_nitidez = 0; if (g_nitidez > 100) g_nitidez = 100; break;
    case M_VSYNC: g_vsync = !g_vsync; break;
    case M_THREADS: { static const int op[] = { 0, 2, 4, 6, 8, 10, 12, 14 }; int k = 0; for (int j = 0; j < 8; j++) if (op[j] == g_threads_cfg) k = j; k = (k + 8 + d) % 8; g_threads_cfg = op[k]; break; }
    case M_VU1: g_vu1par_cfg = g_vu1par_cfg < 0 ? (d > 0 ? 1 : 0) : g_vu1par_cfg == 1 ? (d > 0 ? 0 : -1) : (d > 0 ? -1 : 1); break;
    }
    salva_config();
}
// texto em UTF-8 -> código de página 1252 (a fonte bitmap do OpenGL usa esse)
static void txt_1252(const char* in, char* out, int n)
{
    wchar_t w[512]; MultiByteToWideChar(CP_UTF8, 0, in, -1, w, 512);
    WideCharToMultiByte(1252, 0, w, -1, out, n, "?", 0);
}
static void menu_abre(int on)
{
    if (!on) {
        journal_close();
        gun_step = gun_from_options = 0;
        g_menu_toques_ant=g_mb_esq_toques;
        g_mouse_trava=g_mb_esq || g_mb_dir || g_mb_meio || g_mb_lado;
        title_extra=0;
    }
    g_menu = on;
    if (g_lightgun && on) poll_lightgun(0);
    if (on) { g_menu_sel = g_menu_sel < 0 || g_menu_sel >= M_N ? 0 : g_menu_sel; prende_mouse(0); }
    else { g_menu_fechou = GetTickCount(); if (GetForegroundWindow() == g_wnd) { if (g_menu_cursor) cursor_os(0); else prende_mouse(1); } else cursor_os(1); }
    InvalidateRect(g_wnd, 0, FALSE);
}

static void keybinds_abre(void)
{
    if (!g_imgui_ok || g_menu || g_keybind_menu) return;
    g_keybind_menu = 1;
    memset(g_pc_keys, 0, sizeof g_pc_keys);
    memset(g_pc_key_taps, 0, sizeof g_pc_key_taps);
    imgui_keybinds_reinicia();
    prende_mouse(0);
    InvalidateRect(g_wnd, 0, FALSE);
}

void menu_keybinds_fecha(void)
{
    g_keybind_menu = 0;
    g_menu_cursor = 1;
    // Consume the overlay's click before returning control to the underlying Options list.
    g_menu_toques_ant = g_mb_esq_toques;
    g_mouse_trava = g_mb_esq || g_mb_dir || g_mb_meio || g_mb_lado;
    g_confirmou_t = 0;
    prende_mouse(0);
    imgui_keybinds_reinicia();
    InvalidateRect(g_wnd, 0, FALSE);
}
// desenha o menu por cima da imagem (OpenGL)
static void menu_desenha_gl(int W, int H)
{
    const int lh = 28, ph = 110 + M_N * lh; int pw = 920; if (pw > W) pw = W;
    int x0 = (W - pw) / 2, y0 = (H - ph) / 2; if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    glViewport(0, 0, W, H); glDisable(GL_TEXTURE_2D);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0, 0, 0, 0.82f); glBegin(GL_QUADS); glVertex2i(x0, y0); glVertex2i(x0 + pw, y0); glVertex2i(x0 + pw, y0 + ph); glVertex2i(x0, y0 + ph); glEnd();
    glColor4f(0.75f, 0.1f, 0.1f, 0.9f); glBegin(GL_QUADS); glVertex2i(x0, y0); glVertex2i(x0 + pw, y0); glVertex2i(x0 + pw, y0 + 4); glVertex2i(x0, y0 + 4); glEnd();
    glColor4f(1, 1, 1, 0.10f); glBegin(GL_QUADS);
    int ys = y0 + 60 + g_menu_sel * lh; glVertex2i(x0 + 10, ys - 20); glVertex2i(x0 + pw - 10, ys - 20); glVertex2i(x0 + pw - 10, ys + 7); glVertex2i(x0 + 10, ys + 7); glEnd();
    glDisable(GL_BLEND);
    glListBase(g_font);
    char t[256], c[256];
    #define ESCREVE(X, Y, S) do { txt_1252(S, c, sizeof c); glRasterPos2i(X, Y); glCallLists((GLsizei)strlen(c), GL_UNSIGNED_BYTE, c); } while (0)
    glColor3f(1, 1, 1); ESCREVE(x0 + 20, y0 + 32, "CONFIGURAÇÕES  —  Resident Evil: Dead Aim (port nativo por haaisexyz)");
    for (int i = 0; i < M_N; i++)
    {
        menu_linha(i, t, sizeof t);
        if (i == g_menu_sel) glColor3f(1, 0.85f, 0.2f); else glColor3f(0.85f, 0.85f, 0.85f);
        ESCREVE(x0 + 30, y0 + 60 + i * lh, t);
    }
    glColor3f(0.6f, 0.6f, 0.6f);
    ESCREVE(x0 + 20, y0 + ph - 18, "Setas: escolher e mudar   |   F1 ou Esc: fechar   |   salvo em config\\rda.ini");
    #undef ESCREVE
    glColor3f(1, 1, 1);
}
// mesma coisa sem OpenGL (GDI)
static void menu_desenha_gdi(HDC dc, int W, int H)
{
    const int lh = 26, ph = 100 + M_N * lh; int pw = 920; if (pw > W) pw = W;
    int x0 = (W - pw) / 2, y0 = (H - ph) / 2; if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    RECT r = { x0, y0, x0 + pw, y0 + ph }; HBRUSH br = CreateSolidBrush(RGB(10, 10, 10)); FillRect(dc, &r, br); DeleteObject(br);
    SetBkMode(dc, TRANSPARENT); char t[256], c[256];
    SetTextColor(dc, RGB(255, 255, 255)); txt_1252("CONFIGURAÇÕES — Resident Evil: Dead Aim (port nativo por haaisexyz)", c, sizeof c); TextOutA(dc, x0 + 20, y0 + 14, c, (int)strlen(c));
    for (int i = 0; i < M_N; i++) { menu_linha(i, t, sizeof t); txt_1252(t, c, sizeof c); SetTextColor(dc, i == g_menu_sel ? RGB(255, 215, 50) : RGB(215, 215, 215)); TextOutA(dc, x0 + 30, y0 + 50 + i * lh, c, (int)strlen(c)); }
    SetTextColor(dc, RGB(150, 150, 150)); txt_1252("Setas: escolher e mudar | F1 ou Esc: fechar | salvo em config\\rda.ini", c, sizeof c); TextOutA(dc, x0 + 20, y0 + ph - 30, c, (int)strlen(c));
}

// Fullscreen movies: the game's movies are 640x352 pictures on GS lines 24..376 of the 448-line display, with
// black bars above and below (measured on the logo and the opening). The 4:3 frame is placed so the picture
// (with the bar under it when MOVIE CAPTION is on, where the captions go) fills the window: whole (1) or
// covering it and cropping the edges (2). The rectangle may reach outside the window.
static void filme_cheio(int W, int H, int fw, int fh, int* ox, int* oy, int* dw, int* dh)
{
    const double linhas = (double)fh * 640.0 / fw;   // GS lines in the frame (448 while a movie plays)
    const double topo = linhas * 24.0 / 448.0;
    const int captions = __atomic_load_n(&g_legendas_filme, __ATOMIC_RELAXED);
    const double base = captions ? linhas : linhas * 376.0 / 448.0;
    const double faixa = base - topo;
    const double a = 4.0 * linhas / (3.0 * faixa);   // the picture's shape on screen (640x352: 1.70)
    double bw, bh;   // the picture, in window pixels
    // Zoom can crop both the ends and the bottom of the caption line.
    const int zoom = g_filmes_cheios == 2 && !captions;
    if (((double)W > H * a) != zoom) { bh = H; bw = H * a; }
    else { bw = W; bh = W / a; }
    *dw = (int)(bw + 0.5);
    *dh = (int)(bh * linhas / faixa + 0.5);
    *ox = (int)floor((W - bw) / 2);
    *oy = (int)floor((H - bh) / 2 - topo * *dh / linhas);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_MENU_APLICA)
    {
        if (wp==4 && g_imgui_ok) { journal_open(); menu_abre(1); }
        if (wp == 3) { imgui_pede_sair(1); menu_abre(1); }   // QUIT GAME in a game menu: the F1 menu with the quit box
        if (wp == 1) { tela_cheia(h, (int)lp); salva_config(); }
        else if (wp == 2) menu_abre(0);
        InvalidateRect(h, 0, FALSE);
        return 0;
    }
    const int tecla_down = m == WM_KEYDOWN || m == WM_SYSKEYDOWN;
    const int tecla_up = m == WM_KEYUP || m == WM_SYSKEYUP;
    if (m == WM_KILLFOCUS)
    {
        memset(g_pc_keys, 0, sizeof g_pc_keys);
        memset(g_pc_key_taps, 0, sizeof g_pc_key_taps);
    }
    if (tecla_up && wp < 256) g_pc_keys[wp] = 0;
    if (g_keybind_menu)
    {
        if (tecla_down && !(lp & (1L << 30)))
        {
            if (imgui_keybinds_tecla((unsigned)wp)) return 0;
            if (wp == VK_ESCAPE) { menu_keybinds_fecha(); return 0; }
        }
        if (tecla_down || tecla_up || m == WM_CHAR || m == WM_KILLFOCUS || m == WM_SETFOCUS || m == WM_MOUSELEAVE ||
            (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST))
        {
            imgui_keybinds_wndproc(h, m, (unsigned long long)wp, (long long)lp);
            InvalidateRect(h, 0, FALSE);
            if (m != WM_KILLFOCUS && m != WM_SETFOCUS) return 0;
        }
    }
    if (m == WM_KEYDOWN)
    {
        const int atalho = g_imgui_ok ? imgui_f1_usa_tecla((unsigned)wp, g_menu) :
                           ((int)wp == g_vk_menu_port || wp == VK_F1);
        if (atalho)
        {
            if (!(lp & (1L << 30))) menu_abre(!g_menu);
            return 0;
        }
    }
    if (g_menu && gun_step && ((m == WM_KEYDOWN && wp == VK_ESCAPE) || m == WM_RBUTTONDOWN || m == WM_LBUTTONDOWN))
    {
        if (m == WM_LBUTTONDOWN) {
            int x = (short)LOWORD(lp) - g_img_x, y = (short)HIWORD(lp) - g_img_y;
            if (x < 0 || y < 0 || x >= g_img_w || y >= g_img_h) return 0;
            x = (int)(x * 10000.0 / g_img_w + .5);
            y = (int)(y * 10000.0 / g_img_h + .5);
            if (gun_step != 2) {
                gun_pending = gun_identity;
                gun_pending.left = x; gun_pending.top = y;
                gun_step = gun_valid(gun_pending) ? 2 : -1;
                return 0;
            }
            gun_pending.right = x; gun_pending.bottom = y;
            if (!gun_valid(gun_pending)) { gun_step = -1; return 0; }
            gun_cal = gun_pending;
            salva_config();
        }
        gun_step = 0;
        if (gun_from_options) menu_abre(0);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    if (g_menu && g_imgui_ok)
    {   // menu aberto: teclado e mouse vão para o menu (o jogo não recebe nada)
        if (m == WM_KEYDOWN && wp == VK_ESCAPE) { if (!(lp & (1L<<30)) && !journal_back()) menu_abre(0); InvalidateRect(h, 0, FALSE); return 0; }
        if (m == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) { SetCursor(NULL); return TRUE; }   // the menu draws its own pointer
        int usou = imgui_wndproc(h, m, (unsigned long long)wp, (long long)lp);
        if ((m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || m == WM_KEYDOWN || m == WM_KEYUP || m == WM_CHAR) { InvalidateRect(h, 0, FALSE); if (m != WM_KEYDOWN || wp != VK_F11) return 0; }
        if (usou) return 1;
    }
    if (!g_menu && tecla_down && !(lp & (1L << 30)))
    {
        if (wp=='J' && g_imgui_ok && titulo_nativo() && g_titulo_estado==20) {journal_open();menu_abre(1);return 0;}
        if (m==WM_KEYDOWN && (wp<VK_F1 || wp>VK_F24) && wp!=VK_LWIN && wp!=VK_RWIN &&
            titulo_nativo() && g_titulo_estado==17 && g_titulo_pronto)
        {
            __atomic_store_n(&g_titulo_cmd,(TITULO_DECIDE<<8)|255,__ATOMIC_RELEASE);
            return 0;
        }
        if (wp == VK_TAB && opt_nativa() && g_titulo_estado == 26 && g_opt_tela == 0)
        {
            keybinds_abre();
            return 0;
        }
    }
    if (tecla_down && wp < 256 && !g_menu)
    {
        if (!g_pc_keys[wp] && !(lp & (1L << 30))) g_pc_key_taps[wp] = 1;
        g_pc_keys[wp] = 1;
    }
    switch (m)
    {
    case WM_APP+18:
        if(g_new && !IsIconic(h)) RedrawWindow(h,NULL,NULL,RDW_INVALIDATE|RDW_UPDATENOW);
        return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        if (g_dx_output && g_pronto>=0 && !output_ready()) {
            g_dx_redraw=1;
            EndPaint(h, &ps);
            return 0;
        }
        g_dx_redraw=0;
        RECT r; GetClientRect(h, &r);
        EnterCriticalSection(&g_lock);
        if (g_pronto >= 0) g_lendo = g_pronto;   // pega o quadro mais novo; o desenho não mexe nele enquanto é mostrado
        refresh_repeat = !g_new && g_lendo >= 0;
        g_new = 0;
        int kq = g_lendo;
        LeaveCriticalSection(&g_lock);
        { extern void gs_acorda(void); gs_acorda(); }   // quadros intermediários: a thread do desenho já pode fazer a próxima
        if (kq < 0) { EndPaint(h, &ps); return 0; }
        const uint32_t* frame = g_bufq[kq]; int fw = g_bw[kq], fh = g_bh[kq];
        BITMAPINFO bi = { 0 };
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = fw; bi.bmiHeader.biHeight = -fh;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        // Menus and gameplay use one viewport. Only source movies retain their recorded aspect.
        int movie = 0;
        if (g_ws || g_filmes_cheios)
        {
            extern unsigned long g_vsync_count, g_ipu_csc_mb;
            static unsigned long last_csc, movie_at;
            if (g_ipu_csc_mb != last_csc) { last_csc = g_ipu_csc_mb; movie_at = g_vsync_count; }
            movie = movie_at && g_vsync_count - movie_at < 12;
        }
        const int ws_tela = g_ws && !movie;
        int an = ws_tela ? 16 : 4, ad = ws_tela ? 9 : 3;
        int W = r.right, H = r.bottom, dw = W, dh = H;
        // Round to the nearest output pixel so a fractional remainder does not leave a dark row.
        if ((int64_t)W * ad < (int64_t)H * an) dh = (int)(((int64_t)W * ad + an / 2) / an);
        else dw = (int)(((int64_t)H * an + ad / 2) / ad);
        if (dw < 1 || dh < 1) { EndPaint(h, &ps); return 0; }
        int ox = (W - dw) / 2, oy = (H - dh) / 2;
        { extern int gsgl_janela_w, gsgl_janela_h; gsgl_janela_w = dw; gsgl_janela_h = dh; }   // resolução interna automática
        if (movie && g_filmes_cheios && fw > 0 && fh > 0)
            filme_cheio(W, H, fw, fh, &ox, &oy, &dw, &dh);   // after the line above: the internal resolution stays put
        if (g_gl_ok)
        {
            GLuint bt = g_btex[kq];
            if (bt) cerca_espera(kq);   // a imagem na placa ficou pronta (thread do desenho)
            gl_present(W, H, ox, oy, dw, dh, frame, fw, fh, bt);
            if (bt) cerca_usado(kq);    // a thread do desenho só escreve de novo nela depois disto
        }
        else
        {
            SetStretchBltMode(dc, HALFTONE);
            PatBlt(dc, 0, 0, W, oy, BLACKNESS); PatBlt(dc, 0, oy + dh, W, H - oy - dh, BLACKNESS);
            PatBlt(dc, 0, 0, ox, H, BLACKNESS); PatBlt(dc, ox + dw, 0, W - ox - dw, H, BLACKNESS);
            StretchDIBits(dc, ox, oy, dw, dh, 0, 0, fw, fh, frame, &bi, DIB_RGB_COLORS, SRCCOPY);
            if (g_menu) menu_desenha_gdi(dc, W, H);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_INPUT:
    {
        RAWINPUT ri; UINT sz = sizeof ri;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE)
        {
            if (!(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
                mouse_relativo(ri.data.mouse.lLastX,ri.data.mouse.lLastY);
            else
            {   // absolute pointers (pen tablets, some touchpads, remote desktop and streaming apps): they cannot turn
                // the camera, but moving one over a game menu shows the menu pointer like a mouse does. Before, the
                // pointer never came up with them and a click went to the game as X on whatever was highlighted.
                static LONG ax = LONG_MIN, ay;
                const LONG x = ri.data.mouse.lLastX, y = ri.data.mouse.lLastY;
                if (ax != LONG_MIN && (x != ax || y != ay) && g_mouse_preso && !g_menu && em_menu_firme()) g_menu_mouse_moveu = 1;
                ax = x; ay = y;
            }
            if (ri.data.mouse.usButtonFlags) mouse_botoes(ri.data.mouse.usButtonFlags);
            if ((ri.data.mouse.usButtonFlags & RI_MOUSE_WHEEL) && !g_menu && !g_keybind_menu)   // the wheel in the game's menus: up/down
                InterlockedAdd(&g_roda, (SHORT)ri.data.mouse.usButtonData > 0 ? 1 : -1);
        }
        break;
    }
    case WM_ACTIVATE:
    {   // back in the window: the mouse is captured again, unless the pointer is up (F1 or a game menu)
        const int ativa = LOWORD(wp) != WA_INACTIVE && !HIWORD(wp);
        if(mute_background) audio_volume(ativa?g_volume/100.f:0.f);
        g_menu_toques_ant=g_mb_esq_toques;
        title_extra=0;
        prende_mouse(ativa && !ponteiro_proprio());
        if (ativa && ponteiro_proprio()) cursor_os(0);
        break;
    }
    case WM_KILLFOCUS:
        g_menu_toques_ant=g_mb_esq_toques;
        title_extra=0;g_confirmou_t=0;
        g_pad_needs_release = 1;
        if (g_lightgun) poll_lightgun(0);
        prende_mouse(0); cursor_os(1); g_mb_esq = g_mb_dir = g_mb_meio = g_mb_lado = 0;
        break;
    case WM_LBUTTONDOWN: if (!g_mouse_preso && !ponteiro_proprio()) prende_mouse(1); break;   // (a click with the pointer up is a menu click)
    case WM_MOUSEMOVE: if (g_menu_cursor) InvalidateRect(h, 0, FALSE); break;   // the pointer follows the mouse between game frames
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) { SetCursor(cursor_some() ? NULL : LoadCursor(0, IDC_ARROW)); return TRUE; } break;
    case WM_SIZE: case WM_MOVE:
        g_menu_toques_ant=g_mb_esq_toques;
        title_extra=0;
        g_confirmou_t=0;
        if (m == WM_SIZE && g_wnd_saida && LOWORD(lp) && HIWORD(lp)) SetWindowPos(g_wnd_saida, 0, 0, 0, LOWORD(lp), HIWORD(lp), SWP_NOZORDER | SWP_NOACTIVATE);
        if (g_mouse_preso) { prende_mouse(0); prende_mouse(1); }
        break;
    case WM_KEYDOWN:
        if (wp == VK_F10) { prende_mouse(!g_mouse_preso); return 0; }
        if (wp == VK_F8 && !(lp & (1L << 30))) { g_capture_layers=1; InvalidateRect(h,0,FALSE); return 0; }
        if (wp == VK_F9)
        {   // F9 diagnostica o ritmo. Shift+F9 também grava a captura completa.
            if (lp & (1L << 30)) return 0;   // uma captura por toque
            LARGE_INTEGER frequency;
            QueryPerformanceFrequency(&frequency);
            LONG last = InterlockedCompareExchange(&g_n_present, 0, 0);
            LONGLONG longest = 0;
            unsigned slow = 0;
            for (LONG i = last - 1, limit = last > 120 ? last - 120 : 1; i > limit; i--)
            {
                LONGLONG newer = InterlockedCompareExchange64(&g_recent_present[(unsigned)i & 127], 0, 0);
                LONGLONG older = InterlockedCompareExchange64(&g_recent_present[(unsigned)(i - 1) & 127], 0, 0);
                if (!older || newer <= older) continue;
                LONGLONG gap = newer - older;
                if (gap > longest) longest = gap;
                if (gap * 50 > frequency.QuadPart) slow++;
            }
            extern unsigned long audio_device_underruns(void);
            extern void audio_f9_record(const char*);
            fprintf(stderr, "[F9] previous frames: max %.2f ms, %u over 20 ms; audio device queue empty %lu times\n",
                    1000.0 * longest / frequency.QuadPart, slow, audio_device_underruns());
            // Keep the measurement across restarts (rda_jogo.log is truncated at boot).
            char history[MAX_PATH * 2];
            snprintf(history, sizeof history, "%s\\logs\\f9.log", g_root);
            FILE* fp = fopen(history, "a");
            if (fp) {
                SYSTEMTIME now; GetLocalTime(&now);
                fprintf(fp, "%04u-%02u-%02u %02u:%02u:%02u frames=%ld max_ms=%.2f over_20ms=%u audio_underruns=%lu\n",
                    now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                    last > 120 ? 119L : last > 0 ? last - 1 : 0L,
                    1000.0 * longest / frequency.QuadPart, slow, audio_device_underruns());
                fclose(fp);
            }
            // Normal F9 measures the recent frames without forcing a synchronous GPU readback.
            if (!(GetKeyState(VK_SHIFT) & 0x8000)) return 0;
            extern char g_dump_req_path[512]; extern void gs_dump_pedir(int); SYSTEMTIME t; GetLocalTime(&t);
            snprintf(g_dump_req_path, sizeof g_dump_req_path, "%s\\logs\\glitch_%02d%02d%02d.gsd", g_root, t.wHour, t.wMinute, t.wSecond);
            audio_f9_record(g_dump_req_path);
            gs_dump_pedir(8); fprintf(stderr, "[gsdump] F9: gravando 8 quadros em %s\n", g_dump_req_path); return 0;
        }
        if (g_menu)
        {   // teclas do menu (o jogo não recebe nada enquanto ele está aberto)
            if (wp == VK_ESCAPE) menu_abre(0);
            else if (wp == VK_UP) g_menu_sel = (g_menu_sel + M_N - 1) % M_N;
            else if (wp == VK_DOWN) g_menu_sel = (g_menu_sel + 1) % M_N;
            else if (wp == VK_LEFT) menu_muda(g_menu_sel, -1);
            else if (wp == VK_RIGHT || wp == VK_RETURN) menu_muda(g_menu_sel, +1);
            InvalidateRect(h, 0, FALSE);
            return 0;
        }
        if (wp == VK_F11 || (wp == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000))) { tela_cheia(h, !g_fs); salva_config(); }
        return 0;
    case WM_SYSKEYDOWN: if (wp == VK_RETURN) { SendMessage(h, WM_KEYDOWN, VK_F11, 0); return 0; } break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProc(h, m, wp, lp);
}

static void tela_cheia(HWND h, int on)
{   // tela cheia sem borda (rápida de entrar/sair, sem trocar a resolução do monitor)
    static WINDOWPLACEMENT wpc = { sizeof wpc };
    if (on == g_fs) return;
    if (on) { GetWindowPlacement(h, &wpc); SetWindowLong(h, GWL_STYLE, WS_POPUP | WS_VISIBLE); MONITORINFO mi = { sizeof mi }; GetMonitorInfo(MonitorFromWindow(h, 0), &mi);
              SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED); }
    else { SetWindowLong(h, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE); SetWindowPlacement(h, &wpc); SetWindowPos(h, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED); }
    g_fs = on;
    if (g_mouse_preso) { prende_mouse(0); prende_mouse(1); }
}

static char g_iso[MAX_PATH * 2];
// Paths with letters outside the Windows code page (Cyrillic, Japanese... and any name the ANSI functions
// cannot hold) turn into '?' in the char-based file functions the runtime uses. Such a path is replaced by
// its 8.3 short form, which is always plain ASCII. Returns 0 if neither form works.
static int caminho_seguro(const wchar_t* w, char* out, size_t n)
{
    BOOL perdeu = FALSE;
    if (WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w, -1, out, (int)n, 0, &perdeu) && !perdeu) return 1;
    wchar_t curto[MAX_PATH * 2];
    DWORD k = GetShortPathNameW(w, curto, MAX_PATH * 2);
    if (k && k < MAX_PATH * 2)
    {
        perdeu = FALSE;
        if (WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, curto, -1, out, (int)n, 0, &perdeu) && !perdeu) return 1;
    }
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, (int)n, 0, 0);
    return 0;
}
static DWORD WINAPI game_thread(LPVOID p)
{
    (void)p;
    char* argv[] = { "rda_jogo", "@iso", "0", 0 };
    int r = ee_main(3, argv);
    fprintf(stderr, "[win] o jogo terminou (código %d)\n", r);
    fflush(stderr);
    return 0;
}

// ------------------------------------------------------------------ se o jogo cair: grava onde (e a próxima abertura usa o modo seguro)
static char g_crash_marker[MAX_PATH * 2];
static LONG WINAPI ao_cair(EXCEPTION_POINTERS* ep)
{
    HANDLE marker = CreateFileA(g_crash_marker, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
    HMODULE base = GetModuleHandleA(0);
    uintptr_t a = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    fprintf(stderr, "\n[falha] exceção %08lX no endereço %p (exe+0x%llX), thread %lu\n", ep->ExceptionRecord->ExceptionCode, (void*)a,
            (unsigned long long)(a - (uintptr_t)base), GetCurrentThreadId());
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        fprintf(stderr, "[falha] acesso %s em %p\n", ep->ExceptionRecord->ExceptionInformation[0] ? "de escrita" : "de leitura", (void*)ep->ExceptionRecord->ExceptionInformation[1]);
    {   // endereços de retorno dentro do exe na pilha de quem falhou (o rastro do Windows para no tratador)
        uintptr_t* sp = (uintptr_t*)ep->ContextRecord->Rsp; uintptr_t b = (uintptr_t)base; int k = 0;
        fprintf(stderr, "[falha] rip=exe+0x%llX, pilha do código:", (unsigned long long)(ep->ContextRecord->Rip - b));
        for (int i = 0; i < 512 && k < 16; i++) { uintptr_t v = sp[i]; if (v > b && v < b + 0x4000000) { fprintf(stderr, " exe+0x%llX", (unsigned long long)(v - b)); k++; } }
        fprintf(stderr, "\n");
    }
    void* pilha[48]; USHORT n = RtlCaptureStackBackTrace(0, 48, pilha, 0);
    fprintf(stderr, "[falha] pilha:"); for (USHORT i = 0; i < n; i++) fprintf(stderr, " exe+0x%llX", (unsigned long long)((uintptr_t)pilha[i] - (uintptr_t)base)); fprintf(stderr, "\n");
    fflush(stderr);
    MessageBoxA(0, "O jogo encontrou um erro e vai fechar.\nNa próxima vez ele abre no modo seguro.\nMande o arquivo logs\\rda_jogo.log.", "Resident Evil: Dead Aim", MB_ICONERROR);
    ExitProcess(3);
    return EXCEPTION_EXECUTE_HANDLER;
}

// teste: foto do quadro mais novo em logs\<nome>.bmp
static void tira_foto(const char* nome)
{
    if (g_pronto < 0) return;
    int k = g_pronto, w = g_bw[k], h = g_bh[k]; char fn[MAX_PATH * 2];
    if ((size_t)w * h > BUFQ_PX) return;
    if (g_btex[k])
    {   // imagem na placa: lida só para a foto
        glFinish(); glBindTexture(GL_TEXTURE_2D, g_btex[k]); glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, g_bufq[k]); glBindTexture(GL_TEXTURE_2D, g_tex);
    }
    snprintf(fn, sizeof fn, "%s\\logs\\%s.bmp", g_root, nome);
    FILE* fb = fopen(fn, "wb");
    if (fb)
    {
        uint32_t tam = 54 + (uint32_t)w * h * 4; uint8_t hd[54] = { 'B', 'M' }; memcpy(hd + 2, &tam, 4); hd[10] = 54; hd[14] = 40;
        int32_t ww = w, hh = -h; memcpy(hd + 18, &ww, 4); memcpy(hd + 22, &hh, 4); hd[26] = 1; hd[28] = 32;
        fwrite(hd, 1, 54, fb); fwrite(g_bufq[k], 4, (size_t)w * h, fb); fclose(fb);
        fprintf(stderr, "[teste] foto %s\n", fn);
    }
}
static unsigned long g_fotos_v[64]; static int g_nfotos_v;   // teste_fotos_vsync=v1,v2,...: fotos em VSyncs exatos
static void read_config(void)
{
    int gun_style_set = 0;
    char path[MAX_PATH * 2]; snprintf(path, sizeof path, "%s\\config\\rda.ini", g_root);
    dlss_cfg=getenv("RDA_DLSS") && atoi(getenv("RDA_DLSS"))==1;
    live_cfg=getenv("RDA_LIVE_VIEW") && atoi(getenv("RDA_LIVE_VIEW"))==1;
    FILE* f = fopen(path, "rb"); char line[1024];
    while (f && fgets(line, sizeof line, f))
    {
        if (!strncmp(line, "widescreen=", 11)) g_ws = atoi(line + 11) != 0;
        if (!strncmp(line, "filmes_tela_cheia=", 18)) { int v = atoi(line + 18); g_filmes_cheios = v >= 0 && v <= 2 ? v : 0; }
        if (!strncmp(line, "entrelacado=1", 13)) g_entrelacado = 1;
        if (!strncmp(line, "progressivo=", 12)) g_progressivo = atoi(line + 12) != 0;
        if (!strncmp(line, "tela_cheia=", 11)) g_fs = atoi(line + 11) != 0 ? 2 : 0;
        if (!strncmp(line, "filtro=", 7)) { const char* v = line + 7; g_escala = !strncmp(v, "suave", 5) ? 0 : !strncmp(v, "nitido", 6) ? 1 : !strncmp(v, "lanczos", 7) ? 2 : !strncmp(v, "alta", 4) ? 3 : !strncmp(v, "fsr", 3) ? 5 : 4; }
        if (!strncmp(line, "antisserrilhado=", 16)) g_aa = atoi(line + 16) != 0;
        if (!strncmp(line, "resolucao_interna=", 18)) { int v = atoi(line + 18); g_ri = v >= 1 && v <= 4 ? v : 0; }   // "auto" = 0
        if (!strncmp(line, "aa_renderizador=", 16)) { int v = atoi(line + 16); if (v >= 0 && v <= 2) g_raa = v; }
        if (!strncmp(line, "resolucao_dinamica=", 19)) g_rdin = atoi(line + 19) != 0;   // gs_gl.c port_drs_fim (gsgl_opcoes)
        // estilo da mira (mods.c). A chave antiga "mira=" era de quando a moderna estava em teste e não vale mais:
        // a moderna é o padrão; o estilo vem do launcher (aim_style) ou do menu F1
        if (!strncmp(line, "mouse_girar=", 12)) { extern int g_mouse_girar; g_mouse_girar = atoi(line + 12) != 0; }
        if (!strncmp(line, "mouse_nativo=", 13)) { extern int g_mouse_nativo; g_mouse_nativo = atoi(line + 13) != 0; }
        if (!strncmp(line, "camera_ombro=", 13)) { extern int g_shoulder_aim; g_shoulder_aim = atoi(line + 13) != 0; g_ombro_cfg = g_shoulder_aim; }
        if (!strncmp(line, "ui_sons=", 8)) g_ui_sons = atoi(line + 8) != 0;
        if (!strncmp(line, "camera_fov=", 11)) { extern int g_cam_fov; int v = atoi(line + 11); g_cam_fov = v >= 40 && v <= 110 ? v : 0; }
        if (!strncmp(line, "camera_moveis=", 14)) { extern int g_cam_moveis; g_cam_moveis = atoi(line + 14) != 0; }
        if (!strncmp(line, "aim_laser=", 10)) g_aim_laser = atoi(line + 10) != 0;
        if (!strncmp(line, "crosshair_style=", 16)) { int v = atoi(line + 16); if (v >= 0 && v < CROSSHAIR_STYLES) g_crosshair_style = v; }
        if (!strncmp(line, "crosshair_color=", 16)) { int v = atoi(line + 16); if (v >= 0 && v < CROSSHAIR_COLORS) g_crosshair_color = v; }
        if (!strncmp(line, "crosshair_size=", 15)) { int v = atoi(line + 15); if (v >= 50 && v <= 200) g_crosshair_size = v; }
        // opções do launcher (página Mira e Controles): o launcher é quem escreve estas chaves
        if (!strncmp(line, "aim_style=", 10)) { extern int g_mira_moderna; g_mira_moderna = !strncmp(line + 10, "Moderna", 7); }
        if (!strncmp(line, "mouse_invert_y=", 15)) g_mouse_inv = atoi(line + 15) != 0;
        if (!strncmp(line, "mouse_smooth=", 13)) { extern int g_mouse_suave; g_mouse_suave = !strncmp(line + 13, "Leve", 4) ? 1 : !strncmp(line + 13, "Forte", 5) ? 2 : 0; }
        if (!strncmp(line, "key_", 4) && line[4] >= '0' && line[4] <= '9')
        {
            int k = atoi(line + 4); const char* eq = strchr(line, '=');
            if (k >= 0 && k < 12 && eq) { snprintf(g_tecla_nome[k], sizeof g_tecla_nome[k], "%s", eq + 1); size_t n = strlen(g_tecla_nome[k]); while (n && (g_tecla_nome[k][n - 1] == '\r' || g_tecla_nome[k][n - 1] == '\n' || g_tecla_nome[k][n - 1] == ' ')) g_tecla_nome[k][--n] = 0; }
        }
        if (!strncmp(line, "stick_sens=", 11)) { extern float g_stick_sens; float v = (float)atof(line + 11); if (v > 0.05f && v < 5.f) g_stick_sens = v; }
        if (!strncmp(line, "stick_inverter_y=", 17)) { extern int g_stick_inv; g_stick_inv = atoi(line + 17) != 0; }
        if (!strncmp(line, "stick_camera=", 13)) { extern int g_stick_camera; g_stick_camera = atoi(line + 13) != 0; }
        if (!strncmp(line, "modo_classico=", 14)) g_classico = g_classico_cfg = atoi(line + 14) != 0;
        if (!strncmp(line, "stick_mira=", 11)) { extern int g_stick_mira; g_stick_mira = atoi(line + 11) != 0; }
        if (!strncmp(line, "mira_sens=", 10)) { extern float g_mira_sens; float v = (float)atof(line + 10); if (v > 0.05f && v < 10.f) g_mira_sens = v; }
        if (!strncmp(line, "mouse_tiro_separado=", 20)) { extern int g_mouse_separado; g_mouse_separado = atoi(line + 20) != 0; }
        if (!strncmp(line, "texturas_hd=", 12)) g_texturas_hd = atoi(line + 12) != 0;
        if (!strncmp(line, "graphics_api=", 13)) g_use_dx12 = strncmp(line + 13, "d3d11", 5) != 0;
        if (!strncmp(line, "dx11_sharpen=", 13)) g_dx_sharpen = atoi(line + 13) != 0;
        if (!strncmp(line, "modern_look=", 12)) g_modern_look = atoi(line + 12) != 0;
        if (!strncmp(line, "cfg_rev=", 8)) g_cfg_rev = atoi(line + 8);
        if (!strncmp(line, "dithering=", 10)) { int v = atoi(line + 10); if (v >= 0 && v <= 2) g_rdith = v; }
        if (!strncmp(line, "brilho=", 7)) { int v = atoi(line + 7); if (v >= -50 && v <= 50) g_rbri = v; }
        if (!strncmp(line, "contraste=", 10)) { int v = atoi(line + 10); if (v >= 50 && v <= 150) g_rcon = v; }
        if (!strncmp(line, "gama=", 5)) { int v = atoi(line + 5); if (v >= 5 && v <= 20) g_rgam = v; }
        if (!strncmp(line, "nitidez=", 8)) { int v = atoi(line + 8); if (v >= 0 && v <= 100) g_nitidez = v; }
        if (!strncmp(line,"dlss=",5)) dlss_cfg=atoi(line+5)==1;
        if (!strncmp(line,"camera_120=",11)) live_cfg=atoi(line+11)==1;
        if (!strncmp(line, "vsync=", 6)) { int v = atoi(line + 6); g_vsync = v == 2 ? 2 : v != 0; }
        if (!strncmp(line, "volume=", 7)) { int v = atoi(line + 7); if (v >= 0 && v <= 100) g_volume = v; }
        if (!strncmp(line, "volume_musica=", 14)) { int v = atoi(line + 14); if (v >= 0 && v <= 100) g_vol_musica = v; }
        if (!strncmp(line, "volume_efeitos=", 15)) { int v = atoi(line + 15); if (v >= 0 && v <= 100) g_vol_efeitos = v; }
        if (!strncmp(line, "mouse_sens=", 11)) { float v = (float)atof(line + 11); if (v > 0.01f && v < 20.f) g_mouse_sens = v; }
        if (!strncmp(line, "mouse_inverter_y=1", 18)) g_mouse_inv = 1;
        if (!strncmp(line, "mouse=0", 7)) g_mouse_on = 0;
        if (!strncmp(line, "lightgun_style=", 15)) { int v = atoi(line+15); if (v >= 0 && v <= 2) { g_gun_style = v; gun_style_set = 1; } }
        if (!strncmp(line, "lightgun_cal=", 13)) {
            GunCalibration a;
            if (sscanf(line+13,"%d,%d,%d,%d",&a.left,&a.top,&a.right,&a.bottom)==4 && gun_valid(a)) gun_cal = a;
        }
        if (!strncmp(line, "lightgun=", 9)) g_lightgun = atoi(line + 9) != 0;
        if (!strncmp(line, "guncon_usb=", 11)) { extern int g_guncon_usb; g_guncon_usb = atoi(line + 11) != 0; }
        if (!strncmp(line, "dev_cheats=", 11)) { extern int g_dev_cheats; g_dev_cheats = atoi(line + 11) != 0; }
        if (!strncmp(line, "fps=0", 5)) g_fps_on = 0;
        if (!strncmp(line, "threads_desenho=", 16) && atoi(line + 16) > 0) { static char tb[40]; g_threads_cfg = atoi(line + 16); snprintf(tb, sizeof tb, "RDA_THREADS_GS=%d", g_threads_cfg); _putenv(tb); }   // "auto" = automático
        if (!strncmp(line, "mouse_esquerdo=", 15) || !strncmp(line, "mouse_direito=", 14))
        {   // botões do PS2: X, O, Q (quadrado), T (triângulo), R1, R2, L1, L2
            const char* v = strchr(line, '=') + 1; uint32_t bit = 0;
            if (!strncmp(v, "R1", 2)) bit = 0x0800; else if (!strncmp(v, "R2", 2)) bit = 0x0200; else if (!strncmp(v, "L1", 2)) bit = 0x0400; else if (!strncmp(v, "L2", 2)) bit = 0x0100;
            else if (*v == 'X') bit = 0x4000; else if (*v == 'O') bit = 0x2000; else if (*v == 'Q') bit = 0x8000; else if (*v == 'T') bit = 0x1000;
            if (bit) { if (line[6] == 'e') g_bind_esq = bit; else g_bind_dir = bit; }
        }
        if (!strncmp(line, "vu1_paralelo=1", 14)) { _putenv("RDA_MTVU=1"); g_vu1par_cfg = 1; }
        if (!strncmp(line, "vu1_paralelo=0", 14)) { _putenv("RDA_MTVU=0"); g_vu1par_cfg = 0; }
        if (!strncmp(line, "teste_segundos=", 15)) g_teste_s = atoi(line + 15);   // teste automático: grava FPS e fotos e fecha sozinho
        if (!strncmp(line, "teste_teclas=", 13)) { static char tb[600]; char* e = line + 13; size_t l = strcspn(e, "\r\n"); snprintf(tb, sizeof tb, "RDA_TECLAS=%.*s", (int)l, e); _putenv(tb); }
        if (!strncmp(line, "teste_fotos_vsync=", 18)) { char* e = line + 18; while (*e && g_nfotos_v < 64) { g_fotos_v[g_nfotos_v++] = strtoul(e, &e, 10); if (*e != ',') break; e++; } }
        if (!strncmp(line, "teste_env=", 10)) { static char eb[8][600]; static int ne; if (ne < 8) { char* e = line + 10; size_t l = strcspn(e, "\r\n"); snprintf(eb[ne], sizeof eb[ne], "%.*s", (int)l, e); _putenv(eb[ne]); ne++; } }   // diagnóstico: VAR=valor
        if (!strncmp(line, "latencia=", 9)) { static char lb[40]; snprintf(lb, sizeof lb, "RDA_LATENCIA=%d", atoi(line + 9)); _putenv(lb); }
        if (!strncmp(line, "disc=", 5))
        {
            char* v = line + 5; size_t n = strlen(v); while (n && (v[n - 1] == '\n' || v[n - 1] == '\r')) v[--n] = 0;
            // o launcher grava em UTF-8: converte para o código de página do Windows (ou para o nome curto 8.3)
            wchar_t wv[MAX_PATH * 2]; MultiByteToWideChar(CP_UTF8, 0, v, -1, wv, MAX_PATH * 2);
            caminho_seguro(wv, g_iso, sizeof g_iso);
        }
    }
    if (f) fclose(f);
    if (!gun_style_set && g_lightgun && g_crosshair_style == CROSSHAIR_OFF) g_gun_style = 2;
    if (getenv("RDA_CLASSICO")) g_classico = g_classico_cfg = atoi(getenv("RDA_CLASSICO")) != 0;
    if (g_classico)
    {
        extern int g_shoulder_aim, g_mira_moderna;
        g_classico_guarda.crosshair = g_crosshair_style; g_classico_guarda.laser = g_aim_laser;
        g_classico_guarda.modern = g_modern_look; g_classico_guarda.mira_moderna = g_mira_moderna;
        g_shoulder_aim = 0;                           // (g_ombro_cfg keeps the player's choice)
        g_crosshair_style = CROSSHAIR_ORIGINAL; g_aim_laser = 0; g_modern_look = 0; g_mira_moderna = 0;
        fprintf(stderr, "[config] modo clássico: menus, HUD, mira e câmeras originais\n");
    }
    if (getenv("RDA_STICK_MIRA")) { extern int g_stick_mira; g_stick_mira = atoi(getenv("RDA_STICK_MIRA")) != 0; }
    if (getenv("RDA_PROGRESSIVO")) g_progressivo = atoi(getenv("RDA_PROGRESSIVO")) != 0;
#ifdef RDA_TESTE_HZ   // build de teste: quadros intermediários ligados de saída (RDA_INTERP=0 desliga)
    { extern volatile int g_interp_cfg; g_interp_cfg = 1; g_vsync = 1; fprintf(stderr, "[config] build de teste: imagens na taxa da tela, VSync ligado\n"); }
#endif
    if (getenv("RDA_POSE_120") && atoi(getenv("RDA_POSE_120"))) { extern volatile int g_interp_cfg; g_interp_cfg = 2; g_vsync = 1; }
    dlss_started=dlss_cfg;
    live_started=live_cfg;
    _putenv_s("RDA_DLSS",dlss_cfg ? "1" : "");
    _putenv_s("RDA_LIVE_VIEW",live_cfg ? "1" : "");
    _putenv_s("RDA_LIVE_SCALE2",live_cfg ? "1" : "");
    fprintf(stderr,"[display] dlss=%d camera_120=%d\n",dlss_cfg,live_cfg);
    if (live_cfg) { extern volatile int g_interp_cfg; g_interp_cfg=3; g_vsync=0; }
    else if (getenv("RDA_UNCAPPED") && atoi(getenv("RDA_UNCAPPED"))) {
        extern volatile int g_interp_cfg;
        g_interp_cfg=0; g_vsync=0;
    } else if (getenv("RDA_INTERP")) { extern volatile int g_interp_cfg; g_interp_cfg = atoi(getenv("RDA_INTERP")) != 0; }
    if (f && g_cfg_rev < 2) {
        // configs from before 0.0.18: the output post-process and maximum sharpening stacked on top of
        // each other (haloed edges, a filtered look). Start them from clean values once.
        g_modern_look = 0; g_dx_sharpen = 0;
        if (g_nitidez > 30) g_nitidez = 30;
        fprintf(stderr, "[config] old settings: modern look and detail sharpening off, sharpness %d%%\n", g_nitidez);
        salva_config();
    }
    teclas_do_launcher();
}

// ---- ISO do jogo sem launcher ----
static int iso_em(const char* pasta)
{   // a primeira .iso de uma pasta
    char pat[MAX_PATH * 2]; WIN32_FIND_DATAA fd; snprintf(pat, sizeof pat, "%s\\*.iso", pasta);
    HANDLE h = FindFirstFileA(pat, &fd); if (h == INVALID_HANDLE_VALUE) return 0;
    snprintf(g_iso, sizeof g_iso, "%s\\%s", pasta, fd.cFileName); FindClose(h); return 1;
}
static int acha_iso(void)
{   // na pasta do jogo e nas subpastas dela (ex.: "Resident Evil - Dead Aim (USA)")
    if (iso_em(g_root)) return 1;
    char pat[MAX_PATH * 2]; WIN32_FIND_DATAA fd; snprintf(pat, sizeof pat, "%s\\*", g_root);
    HANDLE h = FindFirstFileA(pat, &fd); if (h == INVALID_HANDLE_VALUE) return 0;
    int ok = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        char sub[MAX_PATH * 2]; snprintf(sub, sizeof sub, "%s\\%s", g_root, fd.cFileName);
        if (iso_em(sub)) { ok = 1; break; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (ok) fprintf(stderr, "[win] ISO encontrada: %s\n", g_iso);
    return ok;
}
static int escolhe_iso(void)
{
    MessageBoxA(0, "Escolha a ISO do Resident Evil: Dead Aim (USA, SLUS-20669).\nEla fica gravada em config\\rda.ini.", "Resident Evil: Dead Aim", MB_ICONINFORMATION);
    OPENFILENAMEW o; wchar_t f[MAX_PATH * 2] = L""; memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o; o.lpstrFilter = L"Imagem do disco (*.iso)\0*.iso\0Todos os arquivos\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH * 2;
    o.lpstrTitle = L"ISO do Resident Evil: Dead Aim"; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&o)) return 0;
    caminho_seguro(f, g_iso, sizeof g_iso); return 1;
}
static void grava_disc(void)
{   // troca (ou acrescenta) a linha disc= do config\rda.ini, em UTF-8 como as outras
    char path[MAX_PATH * 2]; snprintf(path, sizeof path, "%s\\config\\rda.ini", g_root);
    { char d[MAX_PATH * 2]; snprintf(d, sizeof d, "%s\\config", g_root); CreateDirectoryA(d, 0); }
    static char buf[65536], out[70000]; size_t on = 0;
    if (!config_read_for_update(path, buf, sizeof buf)) return;
    wchar_t w[MAX_PATH * 2]; char u8[MAX_PATH * 4];
    if (!MultiByteToWideChar(CP_ACP, 0, g_iso, -1, w, MAX_PATH * 2) ||
        !WideCharToMultiByte(CP_UTF8, 0, w, -1, u8, sizeof u8, 0, 0)) return;
    int feita = 0; char* p = buf;
    while (*p)
    {
        char* fim = strchr(p, '\n'); size_t l = fim ? (size_t)(fim - p + 1) : strlen(p);
        if (!strncmp(p, "disc=", 5)) { if (!feita) on += snprintf(out + on, sizeof out - on, "disc=%s\r\n", u8); feita = 1; }
        else if (on + l < sizeof out) { memcpy(out + on, p, l); on += l; }
        p += l;
    }
    if (!feita) { if (on && out[on - 1] != '\n') on += snprintf(out + on, sizeof out - on, "\r\n"); on += snprintf(out + on, sizeof out - on, "disc=%s\r\n", u8); }
    config_write_atomic(path, out, (DWORD)on);
}

// ---- RDA_AMOSTRA=1: sampling profiler (diagnostics). Every ~0.5 ms it reads the instruction pointer of the
// game thread (and of the VU1 / GS threads that register themselves) and, every 10 s of gameplay, writes the
// histogram to logs\amostras_<thread>.txt (module base first; tools resolve the addresses with nm).
enum { AMOSTRA_MAX = 4, AMOSTRA_SLOTS = 1 << 16 };
static struct { HANDLE h; const char* nome; uint64_t* rip; uint32_t* n; unsigned long total; } g_amostra[AMOSTRA_MAX];
static volatile LONG g_amostra_n, g_amostra_iniciou;
static void amostra_grava(void)
{
    for (int t = 0; t < g_amostra_n; t++)
    {
        char p[MAX_PATH * 2]; snprintf(p, sizeof p, "%s\\logs\\amostras_%s.txt", g_root, g_amostra[t].nome);
        FILE* f = fopen(p, "w"); if (!f) continue;
        fprintf(f, "base %llx total %lu\n", (unsigned long long)(uintptr_t)GetModuleHandleA(NULL), g_amostra[t].total);
        for (unsigned k = 0; k < AMOSTRA_SLOTS; k++) if (g_amostra[t].n[k]) fprintf(f, "%llx %u\n", (unsigned long long)g_amostra[t].rip[k], g_amostra[t].n[k]);
        fclose(f);
    }
}
static DWORD WINAPI amostra_thread(LPVOID p)
{
    (void)p; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    DWORD ultimo = GetTickCount();
    extern unsigned long g_vsync_count; const unsigned long inicio = strtoul(getenv("RDA_AMOSTRA"), 0, 10);   // RDA_AMOSTRA=<first VSync>
    for (;;)
    {
        static unsigned long fim_v = 1; if (fim_v == 1) { const char* e = getenv("RDA_AMOSTRA_FIM"); fim_v = e ? strtoul(e, 0, 10) : ~0ul; }
        for (int t = 0; t < g_amostra_n && g_vsync_count >= inicio && g_vsync_count < fim_v; t++)
        {
            if (SuspendThread(g_amostra[t].h) == (DWORD)-1) continue;
            CONTEXT ctx; ctx.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(g_amostra[t].h, &ctx))
            {
                uint64_t rip = ctx.Rip;
                {   // outside the exe (Windows, driver): unwind to the first frame inside it and tag it (bit 63)
                    static uint64_t ini, fim;
                    if (!ini) { HMODULE m = GetModuleHandleA(NULL); IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)((char*)m + ((IMAGE_DOS_HEADER*)m)->e_lfanew); ini = (uint64_t)(uintptr_t)m; fim = ini + nt->OptionalHeader.SizeOfImage; }
                    for (int k = 0; k < 24 && (ctx.Rip < ini || ctx.Rip >= fim); k++)
                    {
                        DWORD64 imgbase; RUNTIME_FUNCTION* fe = RtlLookupFunctionEntry(ctx.Rip, &imgbase, NULL);
                        if (!fe) { ctx.Rip = *(DWORD64*)ctx.Rsp; ctx.Rsp += 8; }
                        else { void* hd; DWORD64 ef; RtlVirtualUnwind(0, imgbase, ctx.Rip, fe, &ctx, &hd, &ef, NULL); }
                        if (!ctx.Rip) break;
                    }
                    if (ctx.Rip >= ini && ctx.Rip < fim && (rip < ini || rip >= fim)) rip = ctx.Rip | (1ull << 63);
                } unsigned k = (unsigned)((rip * 0x9E3779B97F4A7C15ull) >> 48) & (AMOSTRA_SLOTS - 1);
                for (int s = 0; s < 64; s++, k = (k + 1) & (AMOSTRA_SLOTS - 1))
                    if (g_amostra[t].rip[k] == rip || !g_amostra[t].n[k]) { g_amostra[t].rip[k] = rip; g_amostra[t].n[k]++; g_amostra[t].total++; break; }
            }
            ResumeThread(g_amostra[t].h);
        }
        Sleep(0); { LARGE_INTEGER d; d.QuadPart = -5000; static HANDLE tm; if (!tm) tm = CreateWaitableTimerExW(0, 0, 2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS); if (!tm) tm = CreateWaitableTimerW(0, TRUE, 0); SetWaitableTimer(tm, &d, 0, 0, 0, 0); WaitForSingleObject(tm, 2); }
        if (GetTickCount() - ultimo >= 10000) { ultimo = GetTickCount(); amostra_grava(); }
    }
    return 0;
}
void amostra_registra(const char* nome)
{   // called from inside a thread (VU1, GS) to have it sampled too
    if (!getenv("RDA_AMOSTRA")) return;
    LONG i = InterlockedIncrement(&g_amostra_n) - 1; if (i >= AMOSTRA_MAX) return;
    HANDLE h; DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_amostra[i].rip = (uint64_t*)calloc(AMOSTRA_SLOTS, 8); g_amostra[i].n = (uint32_t*)calloc(AMOSTRA_SLOTS, 4); g_amostra[i].nome = nome;
    MemoryBarrier(); g_amostra[i].h = h;
    if (!InterlockedExchange(&g_amostra_iniciou, 1)) CloseHandle(CreateThread(0, 0, amostra_thread, 0, 0, 0));
}
static void amostra_inicia(HANDLE th, const char* nome)
{
    LONG i = InterlockedIncrement(&g_amostra_n) - 1; if (i >= AMOSTRA_MAX) return;
    g_amostra[i].rip = (uint64_t*)calloc(AMOSTRA_SLOTS, 8); g_amostra[i].n = (uint32_t*)calloc(AMOSTRA_SLOTS, 4); g_amostra[i].nome = nome;
    MemoryBarrier(); g_amostra[i].h = th;
    if (!InterlockedExchange(&g_amostra_iniciou, 1)) CloseHandle(CreateThread(0, 0, amostra_thread, 0, 0, 0));
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)prev; (void)cmd;
    {   // pasta do jogo (a do exe, ou a de cima se ele estiver em bin\), segura para as funções de arquivo
        wchar_t w[MAX_PATH * 2]; GetModuleFileNameW(0, w, MAX_PATH * 2);
        wchar_t* ws = wcsrchr(w, L'\\'); if (ws) *ws = 0;
        ws = wcsrchr(w, L'\\'); if (ws && !_wcsicmp(ws, L"\\bin")) *ws = 0;
        if (!caminho_seguro(w, g_root, sizeof g_root))
            MessageBoxW(0, L"The game folder name has letters Windows cannot pass to the game here. Move the folder to a path with Latin letters only (for example C:\\Games\\DeadAim).", L"Resident Evil: Dead Aim", MB_ICONWARNING);
    }
    char logp[MAX_PATH * 2]; snprintf(logp, sizeof logp, "%s\\logs", g_root); CreateDirectoryA(logp, 0);
    strcat(logp, "\\rda_jogo.log"); freopen(logp, "w", stderr); setvbuf(stderr, 0, _IONBF, 0);   // sem buffer: o log nunca fica cortado
    if (getenv("RDA_BENCH"))
    {
        char path[MAX_PATH * 2];
        snprintf(path, sizeof path, "%s\\logs\\frames.csv", g_root);
        g_bench_frames = fopen(path, "w");
        if (g_bench_frames)
        {
            LARGE_INTEGER freq;
            QueryPerformanceFrequency(&freq);
            fprintf(g_bench_frames, "frequency,%lld\n", (long long)freq.QuadPart);
            setvbuf(g_bench_frames, NULL, _IOLBF, 0);
        }
    }
    snprintf(g_crash_marker, sizeof g_crash_marker, "%s\\logs\\falha.marca", g_root);
    SetUnhandledExceptionFilter(ao_cair);
    read_config(); gsgl_opcoes();
    g_ws_atual = gsgl_cfg_wide = g_ws;
    _putenv(g_ws ? "RDA_WIDESCREEN=1" : "RDA_WIDESCREEN=0");
    { extern char g_dump_req_path[512]; snprintf(g_dump_req_path, sizeof g_dump_req_path, "%s\\logs\\abre_mira.gsd", g_root); }   // diagnóstico (mods.c)
    extern void ui_audio_config(int*,int*);
    ui_audio_config(&g_ui_sons,&g_volume);
    journal_init(g_root);
    { extern char g_mc_dir[512]; snprintf(g_mc_dir, sizeof g_mc_dir, "%s\\saves\\cartao_slot1", g_root); }   // memory card do slot 1 (mc_hle.c)
    { extern char g_aim_pose_path[512]; snprintf(g_aim_pose_path, sizeof g_aim_pose_path, "%s\\config\\aim_pose.bin", g_root); }   // pose de mira guardada (shoulder.inc)
    { extern void (*gsgl_ao_ler_misturado)(void); if (getenv("RDA_AUTO_GSDUMP")) gsgl_ao_ler_misturado = grava_glitch_auto; }   // diagnóstico do glitch (gsgl)
    {   // pacotes de texturas HD no formato do PCSX2 (como no recvx-enhanced-port): pasta mods\textures
        extern void gsgl_cfg_texturas(const char* pasta, const char* pasta_cache, int ligado);
        char hd[MAX_PATH * 2], cache[MAX_PATH * 2], u8a[MAX_PATH * 4], u8b[MAX_PATH * 4]; wchar_t w[MAX_PATH * 2];
        snprintf(hd, sizeof hd, "%s\\mods\\textures", g_root); snprintf(cache, sizeof cache, "%s\\config", g_root);
        // os caminhos do jogo estão no código de página do Windows; o carregador usa UTF-8
        MultiByteToWideChar(CP_ACP, 0, hd, -1, w, MAX_PATH * 2); WideCharToMultiByte(CP_UTF8, 0, w, -1, u8a, sizeof u8a, 0, 0);
        MultiByteToWideChar(CP_ACP, 0, cache, -1, w, MAX_PATH * 2); WideCharToMultiByte(CP_UTF8, 0, w, -1, u8b, sizeof u8b, 0, 0);
        gsgl_cfg_texturas(u8a, u8b, g_texturas_hd);
        if (g_texturas_hd) snprintf(g_aquece_hd, sizeof g_aquece_hd, "%s", hd);
        if (getenv("RDA_EXPORT_TEXTURES")) {
            extern void hdpack_set_export_dir(const char*);
            char dir[MAX_PATH * 2];
            snprintf(dir, sizeof dir, "%s\\texture-source", g_root);
            if (CreateDirectoryA(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) {
                if (MultiByteToWideChar(CP_ACP, 0, dir, -1, w, MAX_PATH * 2) &&
                    WideCharToMultiByte(CP_UTF8, 0, w, -1, u8a, sizeof u8a, 0, 0)) {
                    hdpack_set_export_dir(u8a);
                    fprintf(stderr, "[texturas] exportação local em %s\n", dir);
                }
            } else fprintf(stderr, "[texturas] não foi possível criar %s\n", dir);
        }
    }
    // O tratador de exceções pede uma única sessão de recuperação.
    if (DeleteFileA(g_crash_marker))
    {
        fprintf(stderr, "[win] falha na última execução: modo seguro nesta sessão (VU1 interpretado, sem VU1 paralelo, 6 threads de desenho)\n");
        _putenv("RDA_MTVU=0"); _putenv("RDA_VU1_INTERP=1"); _putenv("RDA_THREADS_GS=6");
    }
    if (!g_iso[0] || GetFileAttributesA(g_iso) == INVALID_FILE_ATTRIBUTES)
    {   // sem launcher (como no port do Code Veronica): o próprio jogo acha a ISO ou pede para escolher, e grava em config\rda.ini
        if (!acha_iso() && !escolhe_iso()) return 1;
        grava_disc();
    }
    char env[MAX_PATH * 2 + 8]; snprintf(env, sizeof env, "RDA_ISO=%s", g_iso); _putenv(env);
    snprintf(g_aquece_iso, sizeof g_aquece_iso, "%s", g_iso);
    {   // microprogramas do VU1 ainda sem tradução nativa são guardados aqui (para a próxima compilação)
        static char ce[MAX_PATH * 2 + 32]; char d[MAX_PATH * 2]; snprintf(d, sizeof d, "%s\\disco", g_root); CreateDirectoryA(d, 0);
        strcat(d, "\\vu1"); CreateDirectoryA(d, 0); snprintf(ce, sizeof ce, "RDA_VU1_COLETA=%s", d); if (!getenv("RDA_VU1_COLETA")) _putenv(ce);
        static char ce0[MAX_PATH * 2 + 32]; char d0[MAX_PATH * 2]; snprintf(d0, sizeof d0, "%s\\disco\\vu0", g_root); CreateDirectoryA(d0, 0); snprintf(ce0, sizeof ce0, "RDA_VU0_COLETA=%s", d0); if (!getenv("RDA_VU0_COLETA")) _putenv(ce0);
    }
    fprintf(stderr, "[win] ISO: %s\n", g_iso);
    { extern int g_dev_cheats; const char* e = getenv("RDA_DEV"); if (e) g_dev_cheats = atoi(e) != 0;
      if (g_dev_cheats) fprintf(stderr, "[dev] developer mode on (dev_cheats=1): F1 has a Dev tab\n"); }
    const char* lightgun_env = getenv("RDA_LIGHTGUN");
    if (lightgun_env) g_lightgun = atoi(lightgun_env) != 0;
    if (g_lightgun)
    {
        // The game's GunCon uses the original camera projection.
        if (g_ombro_cfg < 0) g_ombro_cfg = g_shoulder_aim;
        g_shoulder_aim = 0;
        fprintf(stderr, "[gun] absolute pointer enabled\n");
    }
    {   // a real GunCon 2 over WinUSB (guncon_usb.c; off by default, not validated with a real gun)
        extern int g_guncon_usb; extern void guncon_usb_inicia(void); const char* e = getenv("RDA_GUNCON_USB");
        if (e) g_guncon_usb = atoi(e) != 0;
        if (g_guncon_usb) { if (g_ombro_cfg < 0) g_ombro_cfg = g_shoulder_aim; g_shoulder_aim = 0; fprintf(stderr, "[guncon-usb] ligada: procurando a GunCon 2 por WinUSB\n"); guncon_usb_inicia(); }
    }
    HMODULE xi = carrega_xinput();

    InitializeCriticalSection(&g_lock);
    g_frame = (uint32_t*)calloc(1024 * 1024, 4);
    for (int k = 0; k < 3; k++) g_bufq[k] = (uint32_t*)calloc(BUFQ_PX, 4);
    WNDCLASSEXA wc = { 0 };
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = "rda_jogo";
    // The cursor is set per WM_SETCURSOR. The shell and title bar use the two icon sizes below.
    wc.hIcon = LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON,
                         GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED);
    wc.hIconSm = LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON,
                           GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    RegisterClassExA(&wc);
    RECT r = { 0, 0, 1280, g_ws ? 720 : 960 }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    // RDA_TESTE_FUNDO=1 (scripted tests): the window opens off screen and never takes the focus,
    // so a test can run while the game is being played
    const int teste_fundo = getenv("RDA_TESTE_FUNDO") != NULL;
    if (teste_fundo) g_fs = 0;
    g_wnd = CreateWindowExA(teste_fundo ? WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW : 0, "rda_jogo", "Resident Evil: Dead Aim",
                            WS_OVERLAPPEDWINDOW | (teste_fundo ? 0 : WS_VISIBLE), teste_fundo ? -20000 : CW_USEDEFAULT, teste_fundo ? -20000 : CW_USEDEFAULT,
                            r.right - r.left, r.bottom - r.top, 0, 0, inst, 0);
    if (teste_fundo) ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
    { RAWINPUTDEVICE rid = { 1, 2, 0, g_wnd }; RegisterRawInputDevices(&rid, 1, sizeof rid); }   // mouse bruto (sem aceleração do Windows)
    if (GetForegroundWindow() == g_wnd) prende_mouse(1);
    sync_volume(); audio_volumes_grupos(g_vol_musica / 100.f, g_vol_efeitos / 100.f);
    if (g_fs == 2) { g_fs = 0; tela_cheia(g_wnd, 1); }   // tela_cheia=1 no rda.ini
    gl_init(g_wnd);
    if (g_imgui_ok) imgui_f1_inicia_prefs(g_root, g_vk_menu_port, g_tecla_nome[11]);
    pc_bind_carrega();
    g_port_hud = g_gl_ok && gl_load_framebuffers() && g_imgui_ok && !g_classico;   // (classic: the game's HUD and menus)
    if (g_gl_ok) {
        // RDA_TESTE_JANELA_FILHA=1 skips the main window to exercise the fallback
        if (!getenv("RDA_TESTE_JANELA_FILHA")) g_dx_output = saida_inicia(g_wnd);
        if (!g_dx_output && !getenv("RDA_SEM_JANELA_FILHA")) g_dx_output = saida_inicia_filha(inst);
    } else fprintf(stderr, "[gpu] no OpenGL context, so no Direct3D output\n");
    if (!g_dx_output) {
        MessageBoxW(g_wnd, L"Could not initialize Direct3D output. Check logs\\rda_jogo.log.", L"Resident Evil: Dead Aim", MB_ICONERROR);
        return 1;
    }
    g_present = present;
    {   // RDA_AFINIDADE=<hex mask> (test aid): run on those logical CPUs only, e.g. FF = 4 cores with SMT on a Ryzen
        const char* e = getenv("RDA_AFINIDADE");
        if (e) { const DWORD_PTR m = (DWORD_PTR)strtoull(e, 0, 16); fprintf(stderr, "[teste] afinidade %llX: %s\n", (unsigned long long)m, SetProcessAffinityMask(GetCurrentProcess(), m) ? "ok" : "falhou"); }
    }
    timeBeginPeriod(1);
    aquece_inicia();   // disc image and HD pack into memory, in the background
    HANDLE th = CreateThread(0, 64 << 20, game_thread, 0, 0, 0);   // pilha grande: o código traduzido é recursivo
    SetThreadPriority(th, THREAD_PRIORITY_ABOVE_NORMAL);              // a lógica do jogo vem primeiro
    if (getenv("RDA_AMOSTRA")) amostra_inicia(th, "jogo");
    MSG m;
    int exit_code = 1;
    for (;;)
    {
        while (PeekMessage(&m, 0, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) { exit_code = (int)m.wParam; goto out; } TranslateMessage(&m); DispatchMessage(&m); }
        if (__atomic_exchange_n(&g_gun_request, 0, __ATOMIC_ACQ_REL) && g_imgui_ok && !g_menu) {
            menu_abre(1);
            gun_step = gun_from_options = 1;
        }
        if (__atomic_exchange_n(&g_opt_keybinds_pedido, 0, __ATOMIC_ACQ_REL)) keybinds_abre();
        poll_input();
        cursor_garante();
        if (g_dx_redraw && g_dx_output && !IsIconic(g_wnd) && output_ready()) {
            g_dx_redraw=0;
            InvalidateRect(g_wnd, 0, FALSE);
        }
        if (g_nfotos_v)
        {   // teste: fotos em VSyncs marcados
            extern unsigned long g_vsync_count; static int prox;
            {   // teste: RDA_MENU_TESTE=v abre o menu F1 nesse VSync (RDA_MENU_SECAO escolhe a categoria)
                static long abre = -2; if (abre == -2) { const char* e = getenv("RDA_MENU_TESTE"); abre = e ? atol(e) : -1; }
                if (abre >= 0 && g_vsync_count >= (unsigned long)abre) { abre = -1; menu_abre(1); }
            }
            {   // teste: RDA_SAIR_TESTE=v1[,v2] — em v1 o clique em QUIT GAME de um menu do jogo; em v2 o "Quit" da caixa
                static long v1 = -2, v2 = -1; if (v1 == -2) { const char* e = getenv("RDA_SAIR_TESTE"); v1 = -1; if (e) sscanf(e, "%ld,%ld", &v1, &v2); }
                if (v1 >= 0 && g_vsync_count >= (unsigned long)v1) { v1 = -1; PostMessage(g_wnd, WM_MENU_APLICA, 3, 0); }
                if (v2 >= 0 && g_vsync_count >= (unsigned long)v2) { v2 = -1; fprintf(stderr, "[teste] sair pela caixa\n"); PostMessage(g_wnd, WM_CLOSE, 0, 0); }
            }
            while (prox < g_nfotos_v && g_vsync_count >= g_fotos_v[prox]) { char nm[32]; snprintf(nm, sizeof nm, "v%05lu", g_fotos_v[prox]); tira_foto(nm); if (getenv("RDA_FOTO_FINAL")) g_capture_final = 1; prox++; }
        }
        {   // fps: quadros mostrados por segundo (imagem) e quadros que o jogo terminou (lógica)
            // FPS pelo instante real das entregas: (quadros entregues) / (tempo entre a última entrega da janela
            // anterior e a última desta). Antes era quadros / 0,5 s medidos com o GetTickCount (passos de ~16 ms):
            // o contador oscilava 58/62 com o jogo estável a 60, conforme um quadro caía antes ou depois da borda.
            static DWORD t0; static LONG np0; static unsigned long nf0; static LONGLONG tp0; static LARGE_INTEGER qf;
            DWORD agora = GetTickCount();
            if (agora - t0 >= 500)
            {
                if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
                LONG np = g_n_present; LONGLONG tp = g_t_present; unsigned long nf = g_flip_count;
                double dt = (agora - t0) / 1000.0;
                if (tp0 && tp > tp0 && np > np0) dt = (double)(tp - tp0) / (double)qf.QuadPart;
                tp0 = tp;
                if (t0)
                {
                    {   double fps = (np - np0) / dt, jogo = (nf - nf0) / dt;
                        snprintf(g_fps_txt, sizeof g_fps_txt, "%.0f FPS   %.1f ms", fps, fps > 0.5 ? 1000.0 / fps : 0.0);
                        if (g_dx_output == 12 && g_vsync == 2) {
                            static unsigned long long prev;
                            if (prev && refresh_count - prev < 1000) {
                                double rate = (refresh_count - prev) * 1000.0 / (agora - t0);
                                snprintf(g_fps_txt, sizeof g_fps_txt, "%.0f FPS | %.0f presents/s", fps, rate);
                                if (g_teste_s) fprintf(stderr, "[refresh] %.1f presents/s\n", rate);
                            }
                            prev = refresh_count;
                        }
                        float c[3] = { 0.30f, 0.85f, 0.45f }; if (jogo < 57) { c[0] = 0.95f; c[1] = 0.75f; c[2] = 0.20f; } if (jogo < 45) { c[0] = 0.95f; c[1] = 0.30f; c[2] = 0.25f; }
                        memcpy(g_fps_cor, c, sizeof c); g_fps_val = (float)fps; }
                    if (g_teste_s > 0)
                    {   // teste automático: FPS no log, uma foto da tela a cada 10 s e fecha no fim
                        static DWORD ini; static int fotos; if (!ini) ini = agora;
                        int seg = (int)((agora - ini) / 1000);
                        fprintf(stderr, "[teste] %3d s: tela %.1f FPS | jogo %.1f quadros/s\n", seg, (np - np0) / dt, (nf - nf0) / dt);
                        if (seg >= 10 * (fotos + 1) && g_pronto >= 0 && !getenv("RDA_NO_PERIODIC_BMP")) { char nm[32]; snprintf(nm, sizeof nm, "teste_%02d", ++fotos); tira_foto(nm); }
                        if (seg >= g_teste_s) { fprintf(stderr, "[teste] fim\n"); fflush(stderr); PostQuitMessage(0); }
                    }
                }
                t0 = agora; np0 = np; nf0 = nf;
            }
        }
        HANDLE waits[] = {th, g_dx_output == 12 && g_dx_redraw && !IsIconic(g_wnd) ? dx12_wait_handle() : NULL};
        const DWORD count = waits[1] ? 2 : 1;
        const DWORD wake = MsgWaitForMultipleObjectsEx(count, waits, g_dx_redraw && !IsIconic(g_wnd) && g_dx_output==12 ? 1 : 4, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (count == 2 && wake == WAIT_OBJECT_0 + 1) dx12_wake();
        if (wake == WAIT_OBJECT_0) {
            MessageBoxA(g_wnd, "O jogo parou. Veja logs\\rda_jogo.log.", "Resident Evil: Dead Aim", MB_ICONINFORMATION);
            break;
        }
    }
out:
    journal_finish();
    if (xi) FreeLibrary(xi);
    if (g_dx_output == 12) dx12_shutdown();
    if (g_dx_output == 11) dx11_shutdown();
    fflush(stderr);
    if (g_bench_frames) fflush(g_bench_frames);
    ExitProcess((UINT)exit_code);
}
