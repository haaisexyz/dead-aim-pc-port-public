// guncon_usb.c — a real GunCon 2 (Namco, USB VID 0x0B9A PID 0x016A) read directly over WinUSB, for the
// game's own light-gun path (USBGUN.IRX, RPC 0x76510600). Off by default: rda.ini guncon_usb=1 or
// RDA_GUNCON_USB=1. NOT validated with a real gun (none was available when this was written): see the notes
// at the end of the file and the CHANGELOG.
//
// How it works:
//  - The GunCon 2 is not a HID device. On Windows it needs the WinUSB driver (installed with Zadig, for
//    example). That install stores a device interface GUID under the device's registry key
//    ("DeviceInterfaceGUIDs" or "DeviceInterfaceGUID"); the device's path is found through it.
//  - Every report is 6 bytes on the interrupt IN pipe: buttons (2 bytes, active low, little endian), X and Y
//    (2 bytes each, little endian), raw gun counts. USBGUN.IRX hands the same bytes to the game in its poll
//    reply (byte 0 = new data, 1..2 buttons, 3..4 X, 5..6 Y), and the game calibrates X/Y itself (its Aim
//    Adjustment screen), exactly as on the console. Button bits seen by the game (word = byte1 << 8 | byte2):
//    trigger 0x20, A 0x800, B 0x400, C 0x200, start 0x80, select 0x40, d-pad 0x1000/0x2000/0x4000/0x8000.
//  - The game's RPC function 5 sends 6 configuration bytes (offsets and the video mode the gun syncs to);
//    they go to the gun as a class SET_REPORT (bmRequestType 0x21, bRequest 0x09, wValue 0x0200).
// setupapi.dll and winusb.dll are loaded at run time, so the port runs the same without them.
#include <windows.h>
#include <setupapi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void* WINUSB_INTERFACE_HANDLE;
typedef struct { UCHAR PipeType; UCHAR PipeId; USHORT MaximumPacketSize; UCHAR Interval; } WINUSB_PIPE_INFORMATION;
typedef struct { UCHAR bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints, bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol, iInterface; } USB_IFACE_DESC;
#pragma pack(push, 1)
typedef struct { UCHAR RequestType, Request; USHORT Value, Index, Length; } WINUSB_SETUP;
#pragma pack(pop)

static BOOL (WINAPI* wu_Initialize)(HANDLE, WINUSB_INTERFACE_HANDLE*);
static BOOL (WINAPI* wu_Free)(WINUSB_INTERFACE_HANDLE);
static BOOL (WINAPI* wu_QueryInterfaceSettings)(WINUSB_INTERFACE_HANDLE, UCHAR, USB_IFACE_DESC*);
static BOOL (WINAPI* wu_QueryPipe)(WINUSB_INTERFACE_HANDLE, UCHAR, UCHAR, WINUSB_PIPE_INFORMATION*);
static BOOL (WINAPI* wu_ReadPipe)(WINUSB_INTERFACE_HANDLE, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
static BOOL (WINAPI* wu_ControlTransfer)(WINUSB_INTERFACE_HANDLE, WINUSB_SETUP, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
static BOOL (WINAPI* wu_SetPipePolicy)(WINUSB_INTERFACE_HANDLE, UCHAR, ULONG, ULONG, PVOID);
static HDEVINFO (WINAPI* sa_GetClassDevsA)(const GUID*, PCSTR, HWND, DWORD);
static BOOL (WINAPI* sa_EnumDeviceInfo)(HDEVINFO, DWORD, PSP_DEVINFO_DATA);
static BOOL (WINAPI* sa_GetDeviceRegistryPropertyA)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, PDWORD, PBYTE, DWORD, PDWORD);
static HKEY (WINAPI* sa_OpenDevRegKey)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, DWORD, DWORD, REGSAM);
static BOOL (WINAPI* sa_EnumDeviceInterfaces)(HDEVINFO, PSP_DEVINFO_DATA, const GUID*, DWORD, PSP_DEVICE_INTERFACE_DATA);
static BOOL (WINAPI* sa_GetDeviceInterfaceDetailA)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA, PSP_DEVICE_INTERFACE_DETAIL_DATA_A, DWORD, PDWORD, PSP_DEVINFO_DATA);
static BOOL (WINAPI* sa_DestroyDeviceInfoList)(HDEVINFO);
static HRESULT (WINAPI* ole_CLSIDFromString)(LPCOLESTR, LPCLSID);

int g_guncon_usb;                                  // rda.ini guncon_usb=1 / RDA_GUNCON_USB=1 (read before the game starts)
static volatile LONG64 g_relato;                   // last report: bytes 0..5 = the gun's 6 bytes, bit 63 = new data
static volatile LONG g_conectada, g_cfg_pendente;  // the gun is open and reporting; configuration bytes waiting
static uint8_t g_cfg[6];
static CRITICAL_SECTION g_cfg_lock;
static char g_estado[160] = "GunCon 2 (USB): off";

static int carrega(void)
{
    HMODULE w = LoadLibraryA("winusb.dll"), s = LoadLibraryA("setupapi.dll"), o = LoadLibraryA("ole32.dll");
    if (!w || !s || !o) return 0;
#define P(m, v, n) *(FARPROC*)&v = GetProcAddress(m, n); if (!v) return 0
    P(w, wu_Initialize, "WinUsb_Initialize"); P(w, wu_Free, "WinUsb_Free"); P(w, wu_QueryInterfaceSettings, "WinUsb_QueryInterfaceSettings");
    P(w, wu_QueryPipe, "WinUsb_QueryPipe"); P(w, wu_ReadPipe, "WinUsb_ReadPipe"); P(w, wu_ControlTransfer, "WinUsb_ControlTransfer");
    P(w, wu_SetPipePolicy, "WinUsb_SetPipePolicy");
    P(s, sa_GetClassDevsA, "SetupDiGetClassDevsA"); P(s, sa_EnumDeviceInfo, "SetupDiEnumDeviceInfo");
    P(s, sa_GetDeviceRegistryPropertyA, "SetupDiGetDeviceRegistryPropertyA"); P(s, sa_OpenDevRegKey, "SetupDiOpenDevRegKey");
    P(s, sa_EnumDeviceInterfaces, "SetupDiEnumDeviceInterfaces"); P(s, sa_GetDeviceInterfaceDetailA, "SetupDiGetDeviceInterfaceDetailA");
    P(s, sa_DestroyDeviceInfoList, "SetupDiDestroyDeviceInfoList");
    P(o, ole_CLSIDFromString, "CLSIDFromString");
#undef P
    return 1;
}

// the WinUSB interface path of the first present GunCon 2, or 0
static int acha_caminho(char* caminho, size_t n)
{
    int achou = 0;
    HDEVINFO todos = sa_GetClassDevsA(NULL, "USB", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (todos == INVALID_HANDLE_VALUE) return 0;
    SP_DEVINFO_DATA dev; dev.cbSize = sizeof dev;
    for (DWORD i = 0; !achou && sa_EnumDeviceInfo(todos, i, &dev); i++)
    {
        char hw[1024] = { 0 };
        if (!sa_GetDeviceRegistryPropertyA(todos, &dev, SPDRP_HARDWAREID, NULL, (PBYTE)hw, sizeof hw - 2, NULL)) continue;
        _strupr(hw);
        if (!strstr(hw, "VID_0B9A&PID_016A")) continue;
        HKEY k = sa_OpenDevRegKey(todos, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (k == INVALID_HANDLE_VALUE) { snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): found, but it has no WinUSB driver (install it with Zadig)"); continue; }
        WCHAR guids[512] = { 0 }; DWORD tam = sizeof guids - 4, tipo = 0;
        LONG r = RegQueryValueExW(k, L"DeviceInterfaceGUIDs", NULL, &tipo, (BYTE*)guids, &tam);
        if (r != ERROR_SUCCESS) { tam = sizeof guids - 4; r = RegQueryValueExW(k, L"DeviceInterfaceGUID", NULL, &tipo, (BYTE*)guids, &tam); }
        RegCloseKey(k);
        GUID g;
        if (r != ERROR_SUCCESS || ole_CLSIDFromString(guids, &g) != S_OK) { snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): found, but it has no WinUSB driver (install it with Zadig)"); continue; }
        HDEVINFO lst = sa_GetClassDevsA(&g, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
        if (lst == INVALID_HANDLE_VALUE) continue;
        SP_DEVICE_INTERFACE_DATA itf; itf.cbSize = sizeof itf;
        if (sa_EnumDeviceInterfaces(lst, NULL, &g, 0, &itf))
        {
            union { SP_DEVICE_INTERFACE_DETAIL_DATA_A d; char b[1024]; } det; det.d.cbSize = sizeof det.d;
            if (sa_GetDeviceInterfaceDetailA(lst, &itf, &det.d, sizeof det, NULL, NULL)) { snprintf(caminho, n, "%s", det.d.DevicePath); achou = 1; }
        }
        sa_DestroyDeviceInfoList(lst);
    }
    sa_DestroyDeviceInfoList(todos);
    return achou;
}

static void envia_cfg(WINUSB_INTERFACE_HANDLE wu)
{
    uint8_t c[6];
    EnterCriticalSection(&g_cfg_lock); memcpy(c, g_cfg, 6); g_cfg_pendente = 0; LeaveCriticalSection(&g_cfg_lock);
    WINUSB_SETUP s = { 0x21, 0x09, 0x0200, 0, 6 }; ULONG feito = 0;
    const BOOL ok = wu_ControlTransfer(wu, s, c, 6, &feito, NULL);
    fprintf(stderr, "[guncon-usb] configuração %02X %02X %02X %02X %02X %02X enviada: %s\n", c[0], c[1], c[2], c[3], c[4], c[5], ok ? "ok" : "falhou");
}

static DWORD WINAPI leitura(LPVOID unused)
{
    (void)unused;
    if (!carrega()) { snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): winusb.dll / setupapi.dll not available"); fprintf(stderr, "[guncon-usb] %s\n", g_estado); return 0; }
    int avisou = 0;
    for (;;)
    {
        char caminho[1024];
        if (!acha_caminho(caminho, sizeof caminho))
        {
            if (!avisou++) { if (!strstr(g_estado, "Zadig")) snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): not found (VID 0B9A PID 016A)"); fprintf(stderr, "[guncon-usb] %s; procurando de novo a cada 2 s\n", g_estado); }
            Sleep(2000); continue;
        }
        HANDLE f = CreateFileA(caminho, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
        WINUSB_INTERFACE_HANDLE wu = NULL;
        if (f == INVALID_HANDLE_VALUE || !wu_Initialize(f, &wu))
        {
            snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): found but could not be opened (error %lu)", GetLastError());
            fprintf(stderr, "[guncon-usb] %s\n", g_estado);
            if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
            Sleep(2000); continue;
        }
        UCHAR pipe = 0; USB_IFACE_DESC d;
        if (wu_QueryInterfaceSettings(wu, 0, &d))
            for (UCHAR i = 0; i < d.bNumEndpoints; i++) { WINUSB_PIPE_INFORMATION p; if (wu_QueryPipe(wu, 0, i, &p) && (p.PipeId & 0x80) && p.PipeType == 3 /* interrupt */) { pipe = p.PipeId; break; } }
        if (!pipe) pipe = 0x81;
        { ULONG ms = 100; wu_SetPipePolicy(wu, pipe, 0x03 /* PIPE_TRANSFER_TIMEOUT */, sizeof ms, &ms); }
        snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): open (endpoint 0x%02X)", pipe);
        fprintf(stderr, "[guncon-usb] %s\n", g_estado);
        if (g_cfg_pendente) envia_cfg(wu);
        unsigned long erros = 0, lidos = 0;
        for (;;)
        {
            if (g_cfg_pendente) envia_cfg(wu);
            UCHAR b[16]; ULONG n = 0;
            if (wu_ReadPipe(wu, pipe, b, sizeof b, &n, NULL) && n >= 6)
            {
                LONG64 v = 0; for (int i = 0; i < 6; i++) v |= (LONG64)b[i] << (8 * i);
                InterlockedExchange64(&g_relato, v | ((LONG64)1 << 62) | ((LONG64)1 << 63));
                InterlockedExchange(&g_conectada, 1); erros = 0;
                if (lidos++ < 3 || getenv("RDA_GUNCON_USB_LOG")) fprintf(stderr, "[guncon-usb] relato %02X %02X | X %u Y %u\n", b[0], b[1], b[2] | b[3] << 8, b[4] | b[5] << 8);
            }
            else if (GetLastError() != ERROR_SEM_TIMEOUT && ++erros > 20) break;   // unplugged
        }
        InterlockedExchange(&g_conectada, 0); InterlockedExchange64(&g_relato, 0);
        wu_Free(wu); CloseHandle(f);
        snprintf(g_estado, sizeof g_estado, "GunCon 2 (USB): disconnected");
        fprintf(stderr, "[guncon-usb] %s\n", g_estado);
        avisou = 0;
    }
}

void guncon_usb_inicia(void)
{
    static int feito;
    if (feito++ || !g_guncon_usb) return;
    InitializeCriticalSection(&g_cfg_lock);
    HANDLE h = CreateThread(NULL, 0, leitura, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
const char* guncon_usb_estado(void) { return g_guncon_usb ? g_estado : "GunCon 2 (USB): off"; }
// RPC function 5 (the game's configuration bytes): sent to the gun as soon as it is open
void guncon_usb_config(const uint8_t c[6])
{
    if (!g_guncon_usb) return;
    EnterCriticalSection(&g_cfg_lock); memcpy(g_cfg, c, 6); g_cfg_pendente = 1; LeaveCriticalSection(&g_cfg_lock);
}
// RPC function 2 (the game's poll): the gun's last report in USBGUN.IRX's layout; 0 = no gun (the caller
// answers as before)
int guncon_usb_relato(uint8_t r[8])
{
    if (!g_guncon_usb || !g_conectada) return 0;
    const LONG64 v = InterlockedAnd64(&g_relato, ~((LONG64)1 << 63));
    if (!(v & ((LONG64)1 << 62))) return 0;
    r[0] = (uint8_t)((v >> 63) & 1);   // new data since the last poll
    for (int i = 0; i < 6; i++) r[1 + i] = (uint8_t)(v >> (8 * i));
    r[7] = 0;
    return 1;
}
// Not validated (no gun here): the byte order of the buttons inside the reply (taken from the Linux guncon2
// driver's bit layout matched against the game's button table 0x2A3940: trigger 0x2000 there is 0x20 here,
// so byte 0 of the report goes to reply byte 1), the SET_REPORT wValue, whether r[0] must be 1 on every poll
// or only on new data, and how the gun syncs to the PC display (it was made for a CRT's video signal: on an
// LCD a real GunCon 2 usually needs a CRT or a converter; the port cannot change that).
