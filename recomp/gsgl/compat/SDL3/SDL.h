/* Compatibilidade mínima: as poucas funções da SDL3 que o renderizador do recvx-enhanced-port usa,
   ligadas à biblioteca C / Win32 (o port do Dead Aim não usa SDL). */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <stdbool.h>
typedef struct SDL_Window SDL_Window;
typedef struct { volatile int value; } SDL_AtomicInt;
typedef struct { int w, h, pitch; void* pixels; } SDL_Surface;
#define SDL_PIXELFORMAT_ABGR8888 0
#define SDL_FLIP_VERTICAL 2
#define SDL_getenv getenv
#define SDL_atoi atoi
#define SDL_atof atof
#define SDL_snprintf snprintf
#define SDL_strchr strchr
#define SDL_powf powf
static inline int SDL_SetAtomicInt(SDL_AtomicInt* a, int v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
static inline int SDL_GetAtomicInt(SDL_AtomicInt* a) { return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST); }
uint64_t SDL_GetTicksNS(void);
void SDL_DelayPrecise(uint64_t ns);
void* SDL_GL_GetProcAddress(const char* name);
bool SDL_GetWindowSizeInPixels(SDL_Window* w, int* ww, int* wh);
bool SDL_GL_SwapWindow(SDL_Window* w);
/* imagens de diagnóstico (RECVX_DUMP_*): não usadas no port */
static inline SDL_Surface* SDL_CreateSurfaceFrom(int w, int h, int f, void* px, int pitch) { (void)w; (void)h; (void)f; (void)px; (void)pitch; return NULL; }
static inline SDL_Surface* SDL_CreateSurface(int w, int h, int f) { (void)w; (void)h; (void)f; return NULL; }
static inline bool SDL_SaveBMP(SDL_Surface* s, const char* p) { (void)s; (void)p; return false; }
void SDL_DestroySurface(SDL_Surface* s);   /* sdl_compat.c */
static inline bool SDL_FlipSurface(SDL_Surface* s, int f) { (void)s; (void)f; return false; }

#ifndef SDL_strstr
#define SDL_strstr strstr
#endif
#ifndef SDL_strlen
#define SDL_strlen strlen
#endif
#ifndef SDL_memcpy
#define SDL_memcpy memcpy
#endif

/* ---- o que o carregador de pacotes de texturas HD (hdpack.c) usa: implementado em sdl_compat.c ---- */
#define SDLCALL
#define SDL_sscanf sscanf
#define SDL_free free
#define SDL_fabs fabs
#define SDL_min(a, b) ((a) < (b) ? (a) : (b))
#define SDL_max(a, b) ((a) > (b) ? (a) : (b))
int SDL_strcasecmp(const char* a, const char* b);
size_t SDL_strlcpy(char* d, const char* s, size_t n);
uint64_t SDL_GetTicks(void);
typedef struct SDL_Mutex SDL_Mutex; typedef struct SDL_Condition SDL_Condition; typedef struct SDL_Thread SDL_Thread;
SDL_Mutex* SDL_CreateMutex(void); void SDL_LockMutex(SDL_Mutex* m); void SDL_UnlockMutex(SDL_Mutex* m);
SDL_Condition* SDL_CreateCondition(void); void SDL_WaitCondition(SDL_Condition* c, SDL_Mutex* m); void SDL_BroadcastCondition(SDL_Condition* c);
typedef int (*SDL_ThreadFunction)(void* data);
SDL_Thread* SDL_CreateThread(SDL_ThreadFunction fn, const char* name, void* data); void SDL_DetachThread(SDL_Thread* t);
typedef enum { SDL_PATHTYPE_NONE, SDL_PATHTYPE_FILE, SDL_PATHTYPE_DIRECTORY, SDL_PATHTYPE_OTHER } SDL_PathType;
typedef struct { SDL_PathType type; uint64_t size; } SDL_PathInfo;
bool SDL_GetPathInfo(const char* path, SDL_PathInfo* info);
typedef enum { SDL_ENUM_CONTINUE, SDL_ENUM_SUCCESS, SDL_ENUM_FAILURE } SDL_EnumerationResult;
typedef SDL_EnumerationResult (*SDL_EnumerateDirectoryCallback)(void* userdata, const char* dirname, const char* fname);
bool SDL_EnumerateDirectory(const char* path, SDL_EnumerateDirectoryCallback cb, void* userdata);
typedef struct SDL_IOStream SDL_IOStream;
SDL_IOStream* SDL_IOFromFile(const char* path, const char* mode); int64_t SDL_GetIOSize(SDL_IOStream* f);
size_t SDL_ReadIO(SDL_IOStream* f, void* p, size_t n); bool SDL_CloseIO(SDL_IOStream* f);
void* SDL_LoadFile(const char* path, size_t* n);
SDL_Surface* SDL_LoadPNG(const char* path);
SDL_Surface* SDL_ConvertSurface(SDL_Surface* s, int fmt);
bool pc_save_rgba_png(const char* path, const uint32_t* pixels, unsigned width, unsigned height);

typedef int64_t Sint64;
typedef uint64_t Uint64;
typedef uint32_t Uint32;
