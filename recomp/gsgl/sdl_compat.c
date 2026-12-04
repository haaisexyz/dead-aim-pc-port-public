// sdl_compat.c — as funções da SDL3 que o carregador de texturas HD do recvx-enhanced-port (hdpack.c)
// usa, feitas com a biblioteca C e o Win32 (o port do Dead Aim não usa a SDL). Também: a leitura dos
// cabeçalhos DDS/PNG (pc_dds_parse, pc_dds_level, pc_png_size: do pc/src/host/parse.c do recvx-enhanced-port,
// MIT, (c) 2026 aikatore and contributors). PNG pelo stb_image (domínio público / MIT, terceiros/stb_image.h).
// Port nativo do Dead Aim por haaisexyz.
#include <SDL3/SDL.h>
#include "pc_parse.h"
#include <sys/stat.h>
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#else
#include <pthread.h>
#include <dirent.h>
#include <strings.h>
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "terceiros/stb_image.h"

int SDL_strcasecmp(const char* a, const char* b)
{
    for (;; a++, b++)
    {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y || !x) return x - y;
    }
}
size_t SDL_strlcpy(char* d, const char* s, size_t n) { size_t l = strlen(s); if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; } return l; }
uint64_t SDL_GetTicks(void) { return SDL_GetTicksNS() / 1000000ull; }

#ifdef _WIN32
struct SDL_Mutex { SRWLOCK l; };
struct SDL_Condition { CONDITION_VARIABLE c; };
SDL_Mutex* SDL_CreateMutex(void) { SDL_Mutex* m = (SDL_Mutex*)calloc(1, sizeof *m); if (m) InitializeSRWLock(&m->l); return m; }
void SDL_LockMutex(SDL_Mutex* m) { AcquireSRWLockExclusive(&m->l); }
void SDL_UnlockMutex(SDL_Mutex* m) { ReleaseSRWLockExclusive(&m->l); }
SDL_Condition* SDL_CreateCondition(void) { SDL_Condition* c = (SDL_Condition*)calloc(1, sizeof *c); if (c) InitializeConditionVariable(&c->c); return c; }
void SDL_WaitCondition(SDL_Condition* c, SDL_Mutex* m) { SleepConditionVariableSRW(&c->c, &m->l, INFINITE, 0); }
void SDL_BroadcastCondition(SDL_Condition* c) { WakeAllConditionVariable(&c->c); }
typedef struct { SDL_ThreadFunction fn; void* data; } Ini;
static DWORD WINAPI th_ini(LPVOID p) { Ini i = *(Ini*)p; free(p); return (DWORD)i.fn(i.data); }
SDL_Thread* SDL_CreateThread(SDL_ThreadFunction fn, const char* name, void* data)
{
    (void)name; Ini* i = (Ini*)malloc(sizeof *i); if (!i) return NULL; i->fn = fn; i->data = data;
    HANDLE h = CreateThread(0, 0, th_ini, i, 0, 0); if (!h) { free(i); return NULL; }
    SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);   // leitura das texturas: abaixo do jogo
    return (SDL_Thread*)h;
}
void SDL_DetachThread(SDL_Thread* t) { if (t) CloseHandle((HANDLE)t); }
static wchar_t* larga(const char* s) { int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, 0, 0); wchar_t* w = (wchar_t*)malloc(sizeof(wchar_t) * (n > 0 ? n : 1)); if (w) { if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n); else w[0] = 0; } return w; }
FILE* pc_fopen(const char* p, const char* mode) { wchar_t* w = larga(p); wchar_t* m = larga(mode); FILE* f = (w && m) ? _wfopen(w, m) : NULL; free(w); free(m); return f; }

bool pc_save_rgba_png(const char* path, const uint32_t* pixels, unsigned width, unsigned height)
{
    wchar_t* name = larga(path);
    if (!name) return false;
    size_t length = wcslen(name) + 32;
    wchar_t* temp = calloc(length, sizeof *temp);
    if (!temp) { free(name); return false; }
    swprintf(temp, length, L"%ls.%lu.part", name, (unsigned long)GetCurrentProcessId());
    HRESULT initialized = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = NULL;
    IWICStream* stream = NULL;
    IWICBitmapEncoder* encoder = NULL;
    IWICBitmapFrameEncode* frame = NULL;
    uint32_t* bgra = NULL;
    bool ok = false;
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) goto end;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void**)&factory)) ||
        FAILED(IWICImagingFactory_CreateStream(factory, &stream)) ||
        FAILED(IWICStream_InitializeFromFilename(stream, temp, GENERIC_WRITE)) ||
        FAILED(IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder)) ||
        FAILED(IWICBitmapEncoder_Initialize(encoder, (IStream*)stream, WICBitmapEncoderNoCache)) ||
        FAILED(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL)) ||
        FAILED(IWICBitmapFrameEncode_Initialize(frame, NULL)) ||
        FAILED(IWICBitmapFrameEncode_SetSize(frame, width, height))) goto end;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(IWICBitmapFrameEncode_SetPixelFormat(frame, &format)) ||
        memcmp(&format, &GUID_WICPixelFormat32bppBGRA, sizeof format)) goto end;
    size_t count = (size_t)width * height;
    bgra = malloc(count * sizeof *bgra);
    if (!bgra) goto end;
    for (size_t i = 0; i < count; i++) {
        uint32_t color = pixels[i];
        bgra[i] = (color & 0xFF00FF00u) | ((color & 255) << 16) | ((color >> 16) & 255);
    }
    ok = SUCCEEDED(IWICBitmapFrameEncode_WritePixels(frame, height, width * 4, (UINT)(count * 4), (BYTE*)bgra)) &&
         SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) && SUCCEEDED(IWICBitmapEncoder_Commit(encoder));
end:
    free(bgra);
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (ok) ok = MoveFileExW(temp, name, 0) || GetFileAttributesW(name) != INVALID_FILE_ATTRIBUTES;
    DeleteFileW(temp);
    free(temp);
    free(name);
    return ok;
}
bool SDL_GetPathInfo(const char* path, SDL_PathInfo* info)
{
    wchar_t* w = larga(path); WIN32_FILE_ATTRIBUTE_DATA a; BOOL ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &a); free(w);
    if (!ok) return false;
    if (info) { info->type = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_FILE; info->size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow; }
    return true;
}
bool SDL_EnumerateDirectory(const char* path, SDL_EnumerateDirectoryCallback cb, void* ud)
{
    char pat[2200]; snprintf(pat, sizeof pat, "%s\\*", path);
    wchar_t* w = larga(pat); WIN32_FIND_DATAW d; HANDLE h = w ? FindFirstFileW(w, &d) : INVALID_HANDLE_VALUE; free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    char dir[2200]; snprintf(dir, sizeof dir, "%s\\", path);
    do {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
        char nome[1100]; WideCharToMultiByte(CP_UTF8, 0, d.cFileName, -1, nome, sizeof nome, 0, 0);
        SDL_EnumerationResult r = cb(ud, dir, nome);
        if (r != SDL_ENUM_CONTINUE) { FindClose(h); return r == SDL_ENUM_SUCCESS; }
    } while (FindNextFileW(h, &d));
    FindClose(h);
    return true;
}
#else
struct SDL_Mutex { pthread_mutex_t l; };
struct SDL_Condition { pthread_cond_t c; };
SDL_Mutex* SDL_CreateMutex(void) { SDL_Mutex* m = (SDL_Mutex*)calloc(1, sizeof *m); if (m) pthread_mutex_init(&m->l, 0); return m; }
void SDL_LockMutex(SDL_Mutex* m) { pthread_mutex_lock(&m->l); }
void SDL_UnlockMutex(SDL_Mutex* m) { pthread_mutex_unlock(&m->l); }
SDL_Condition* SDL_CreateCondition(void) { SDL_Condition* c = (SDL_Condition*)calloc(1, sizeof *c); if (c) pthread_cond_init(&c->c, 0); return c; }
void SDL_WaitCondition(SDL_Condition* c, SDL_Mutex* m) { pthread_cond_wait(&c->c, &m->l); }
void SDL_BroadcastCondition(SDL_Condition* c) { pthread_cond_broadcast(&c->c); }
typedef struct { SDL_ThreadFunction fn; void* data; } Ini;
static void* th_ini(void* p) { Ini i = *(Ini*)p; free(p); i.fn(i.data); return 0; }
SDL_Thread* SDL_CreateThread(SDL_ThreadFunction fn, const char* name, void* data)
{
    (void)name; pthread_t t; Ini* i = (Ini*)malloc(sizeof *i); if (!i) return NULL; i->fn = fn; i->data = data;
    if (pthread_create(&t, 0, th_ini, i)) { free(i); return NULL; }
    pthread_detach(t); return (SDL_Thread*)1;
}
void SDL_DetachThread(SDL_Thread* t) { (void)t; }
FILE* pc_fopen(const char* p, const char* mode) { return fopen(p, mode); }
bool pc_save_rgba_png(const char* path, const uint32_t* pixels, unsigned width, unsigned height)
{ (void)path; (void)pixels; (void)width; (void)height; return false; }
bool SDL_GetPathInfo(const char* path, SDL_PathInfo* info)
{
    struct stat st; if (stat(path, &st)) return false;
    if (info) { info->type = S_ISDIR(st.st_mode) ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_FILE; info->size = (uint64_t)st.st_size; }
    return true;
}
bool SDL_EnumerateDirectory(const char* path, SDL_EnumerateDirectoryCallback cb, void* ud)
{
    DIR* d = opendir(path); if (!d) return false;
    char dir[2200]; snprintf(dir, sizeof dir, "%s/", path);
    struct dirent* e;
    while ((e = readdir(d)))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        SDL_EnumerationResult r = cb(ud, dir, e->d_name);
        if (r != SDL_ENUM_CONTINUE) { closedir(d); return r == SDL_ENUM_SUCCESS; }
    }
    closedir(d);
    return true;
}
#endif

struct SDL_IOStream { FILE* f; };
SDL_IOStream* SDL_IOFromFile(const char* path, const char* mode) { FILE* f = pc_fopen(path, mode); SDL_IOStream* s; if (!f) return NULL; s = (SDL_IOStream*)malloc(sizeof *s); if (!s) { fclose(f); return NULL; } s->f = f; return s; }
int64_t SDL_GetIOSize(SDL_IOStream* s)
{
#ifdef _WIN32
    long long at = _ftelli64(s->f), n;
    if (_fseeki64(s->f, 0, SEEK_END)) return -1;
    n = _ftelli64(s->f); _fseeki64(s->f, at, SEEK_SET);
#else
    off_t at = ftello(s->f), n;
    if (fseeko(s->f, 0, SEEK_END)) return -1;
    n = ftello(s->f); fseeko(s->f, at, SEEK_SET);
#endif
    return (int64_t)n;
}
size_t SDL_ReadIO(SDL_IOStream* s, void* p, size_t n) { return fread(p, 1, n, s->f); }
bool SDL_CloseIO(SDL_IOStream* s) { if (!s) return false; fclose(s->f); free(s); return true; }
void* SDL_LoadFile(const char* path, size_t* n)
{
    SDL_IOStream* s = SDL_IOFromFile(path, "rb"); int64_t t; uint8_t* d;
    if (!s) return NULL;
    t = SDL_GetIOSize(s);
    if (t < 0 || (uint64_t)t > PC_HD_MAX_BYTES + 4096) { SDL_CloseIO(s); return NULL; }
    d = (uint8_t*)malloc((size_t)t + 1);
    if (d && SDL_ReadIO(s, d, (size_t)t) != (size_t)t) { free(d); d = NULL; }
    SDL_CloseIO(s);
    if (d) { d[t] = 0; if (n) *n = (size_t)t; }
    return d;
}
// superfícies: só RGBA de 8 bits por canal (SDL_PIXELFORMAT_ABGR8888 = bytes R, G, B, A na memória)
void SDL_DestroySurface(SDL_Surface* s) { if (s) { free(s->pixels); free(s); } }
SDL_Surface* SDL_LoadPNG(const char* path)
{
    size_t n = 0; uint8_t* d = (uint8_t*)SDL_LoadFile(path, &n); int w, h, k; uint8_t* px; SDL_Surface* s;
    if (!d) return NULL;
    px = stbi_load_from_memory(d, (int)n, &w, &h, &k, 4); free(d);
    if (!px) return NULL;
    s = (SDL_Surface*)malloc(sizeof *s); if (!s) { stbi_image_free(px); return NULL; }
    s->w = w; s->h = h; s->pitch = w * 4; s->pixels = px;   // (stbi usa malloc/free)
    return s;
}
SDL_Surface* SDL_ConvertSurface(SDL_Surface* s, int fmt)
{
    SDL_Surface* c; (void)fmt;
    if (!s) return NULL;
    c = (SDL_Surface*)malloc(sizeof *c); if (!c) return NULL;
    *c = *s; c->pixels = malloc((size_t)s->pitch * s->h);
    if (!c->pixels) { free(c); return NULL; }
    memcpy(c->pixels, s->pixels, (size_t)s->pitch * s->h);
    return c;
}

// ---- cabeçalhos DDS / PNG (do pc/src/host/parse.c do recvx-enhanced-port, MIT)
int pc_dds_parse(const uint8_t* d, size_t avail, uint64_t n, PcDds* x)
{
    uint32_t fourcc, flags, legal = 1;
    memset(x, 0, sizeof(*x));
    if (avail < 128 || n < 128 || memcmp(d, "DDS ", 4)) return 0;
    memcpy(&x->h, d + 12, 4); memcpy(&x->w, d + 16, 4); memcpy(&x->mips, d + 28, 4); memcpy(&flags, d + 80, 4); memcpy(&fourcc, d + 84, 4);
    if (!x->mips) x->mips = 1;
    x->off = 128;
    if ((flags & 4) && !memcmp(&fourcc, "DX10", 4)) { if (avail < 148 || n < 148) return 0; memcpy(&x->dxgi, d + 128, 4); x->off = 148; }
    else if (flags & 4) x->dxgi = !memcmp(&fourcc, "DXT1", 4) ? 71 : !memcmp(&fourcc, "DXT3", 4) ? 74 : !memcmp(&fourcc, "DXT5", 4) ? 77 : 0;
    else if (flags & 0x40) { uint32_t bpp, rmask; memcpy(&bpp, d + 88, 4); memcpy(&rmask, d + 92, 4); if (bpp == 32) x->dxgi = rmask == 0xFF ? 28 : 87; }
    switch (x->dxgi) {
    case 71: case 72: x->block = 8; break;
    case 74: case 75: case 77: case 78: case 98: case 99: x->block = 16; break;
    case 28: case 29: break;
    case 87: case 88: case 91: x->bgra = 1; break;
    default: return 0;
    }
    if (!x->w || !x->h || x->w > PC_HD_MAX_DIM || x->h > PC_HD_MAX_DIM) return 0;
    while ((x->w | x->h) >> legal) legal++;
    return x->mips <= legal && pc_range_ok(x->off, pc_dds_level(x, 0), n);
}
uint64_t pc_dds_level(const PcDds* x, uint32_t k)
{
    uint64_t w = k < 32 && x->w >> k ? x->w >> k : 1, h = k < 32 && x->h >> k ? x->h >> k : 1;
    return x->block ? ((w + 3) / 4) * ((h + 3) / 4) * x->block : w * h * 4;
}
int pc_png_size(const uint8_t* d, size_t n, uint32_t* w, uint32_t* h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (n < 24 || memcmp(d, sig, 8) || memcmp(d + 12, "IHDR", 4)) return 0;
    *w = (uint32_t)d[16] << 24 | d[17] << 16 | d[18] << 8 | d[19];
    *h = (uint32_t)d[20] << 24 | d[21] << 16 | d[22] << 8 | d[23];
    return 1;
}
