/* filme_hd.inc — pacote HD dos filmes (incluído no fim de cdvd_hle.c).
   Port nativo do Dead Aim por haaisexyz.

   Os 30 filmes do jogo são fluxos MPEG-2 640x352 (um 640x480) nos MOVIE*.BIN, lidos por StStart a partir do
   setor de início. Com mods/movies/<setor>.mp4 (o mesmo filme ampliado por IA, quadro a quadro, mesmo número
   de quadros), o renderizador desenha o quadro HD por cima do vídeo (gs_gl.c, filme_hd_sobre). O quadro certo
   vem da contagem de macroblocos convertidos pela IPU desde o StStart: cada quadro do filme são 40 x (altura/16)
   macroblocos, então o índice acompanha o tocador do jogo (pausa, travada, pulo) sem relógio próprio.
   A decodificação é a do Windows (Media Foundation, carregada na hora: sem pacote, nada é carregado).
   Chaves: RDA_FILME_HD=0 desliga; RDA_FILME_HD_ATRASO (quadros, padrão 1); RDA_FILME_HD_INVERTE=1 vira as linhas. */
#define COBJMACROS
#include <windows.h>
#include <wchar.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

static const GUID fh_MAJOR = {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
static const GUID fh_SUBTYPE = {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
static const GUID fh_VIDEO = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const GUID fh_RGB32 = {0x00000016, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const GUID fh_VIDPROC = {0xfb394f3d, 0xccf1, 0x42ee, {0xbb, 0xb3, 0xf9, 0xb8, 0x45, 0xd5, 0x68, 0x1d}};
static const GUID fh_FSIZE = {0x1652c33d, 0xd6b2, 0x4012, {0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d}};
#define FH_VIDEO_STREAM 0xFFFFFFFCu   /* MF_SOURCE_READER_FIRST_VIDEO_STREAM */

static volatile unsigned fh_lbn, fh_gen;
static volatile unsigned long fh_csc0;

/* chamado no StStart (thread do jogo) */
void filme_hd_inicio(unsigned lbn)
{
    extern unsigned long g_ipu_csc_mb;
    fh_csc0 = g_ipu_csc_mb; fh_lbn = lbn; fh_gen++;
}

static HRESULT (WINAPI* fh_Startup)(ULONG, DWORD);
static HRESULT (WINAPI* fh_CreateAttributes)(IMFAttributes**, UINT32);
static HRESULT (WINAPI* fh_CreateMediaType)(IMFMediaType**);
static HRESULT (WINAPI* fh_FromURL)(LPCWSTR, IMFAttributes*, IMFSourceReader**);
static IMFSourceReader* fh_rd;
static unsigned char* fh_px;
static int fh_w, fh_h, fh_mb, fh_atraso = 1, fh_inverte, fh_estado;   /* estado: 0 nada tentado, 1 pronto, -1 sem pacote/MF */
static long fh_idx;
static unsigned fh_visto;
static unsigned long fh_base;
static wchar_t fh_dir[MAX_PATH];

static int fh_prepara(void)
{
    if (fh_estado) return fh_estado > 0;
    fh_estado = -1;
    const char* e = getenv("RDA_FILME_HD");
    if (e && *e == '0') return 0;
    GetModuleFileNameW(NULL, fh_dir, MAX_PATH);
    wchar_t* b = wcsrchr(fh_dir, L'\\'); if (b) *b = 0;            /* ...\bin */
    b = wcsrchr(fh_dir, L'\\'); if (b) *b = 0;                     /* raiz do jogo */
    wcscat(fh_dir, L"\\mods\\movies");
    if (GetFileAttributesW(fh_dir) == INVALID_FILE_ATTRIBUTES) return 0;
    HMODULE p = LoadLibraryA("mfplat.dll"), r = LoadLibraryA("mfreadwrite.dll");
    if (!p || !r) return 0;
    fh_Startup = (void*)GetProcAddress(p, "MFStartup");
    fh_CreateAttributes = (void*)GetProcAddress(p, "MFCreateAttributes");
    fh_CreateMediaType = (void*)GetProcAddress(p, "MFCreateMediaType");
    fh_FromURL = (void*)GetProcAddress(r, "MFCreateSourceReaderFromURL");
    if (!fh_Startup || !fh_CreateAttributes || !fh_CreateMediaType || !fh_FromURL) return 0;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);   /* já iniciado em outro modo: tudo bem */
    if (FAILED(fh_Startup(MF_VERSION, 0))) return 0;
    if ((e = getenv("RDA_FILME_HD_ATRASO"))) fh_atraso = atoi(e);
    fh_inverte = getenv("RDA_FILME_HD_INVERTE") != NULL;
    fh_estado = 1;
    LOG("[filme_hd] pacote em %ls\n", fh_dir);
    return 1;
}

static void fh_fecha(void)
{
    if (fh_rd) { IMFSourceReader_Release(fh_rd); fh_rd = NULL; }
}

static void fh_abre(unsigned lbn)
{
    wchar_t nome[MAX_PATH + 32];
    for (int d = 0; d <= 8; d++)            /* o StStart pode cair alguns setores antes/depois do cabeçalho do fluxo */
        for (int s = -1; s <= 1; s += 2) {
            swprintf(nome, MAX_PATH + 32, L"%ls\\%u.mp4", fh_dir, lbn + s * d);
            if (GetFileAttributesW(nome) == INVALID_FILE_ATTRIBUTES) continue;
            IMFAttributes* at = NULL; IMFSourceReader* rd = NULL; IMFMediaType* mt = NULL;
            if (FAILED(fh_CreateAttributes(&at, 1))) return;
            IMFAttributes_SetUINT32(at, &fh_VIDPROC, TRUE);
            HRESULT hr = fh_FromURL(nome, at, &rd);
            IMFAttributes_Release(at);
            if (FAILED(hr)) { LOG("[filme_hd] não abriu %ls (%08lx)\n", nome, hr); return; }
            if (FAILED(fh_CreateMediaType(&mt))) { IMFSourceReader_Release(rd); return; }
            IMFMediaType_SetGUID(mt, &fh_MAJOR, &fh_VIDEO);
            IMFMediaType_SetGUID(mt, &fh_SUBTYPE, &fh_RGB32);
            hr = IMFSourceReader_SetCurrentMediaType(rd, FH_VIDEO_STREAM, NULL, mt);
            IMFMediaType_Release(mt);
            UINT64 fs = 0;
            if (SUCCEEDED(hr) && SUCCEEDED(IMFSourceReader_GetCurrentMediaType(rd, FH_VIDEO_STREAM, &mt))) {
                IMFMediaType_GetUINT64(mt, &fh_FSIZE, &fs); IMFMediaType_Release(mt);
            }
            int w = (int)(fs >> 32), h = (int)(UINT32)fs;
            if (FAILED(hr) || w <= 0 || h <= 0 || w > 16384 || h > 16384 || (long long)640 * h + w / 2 < w) { LOG("[filme_hd] formato recusado %ls\n", nome); IMFSourceReader_Release(rd); return; }
            if (!fh_px || w != fh_w || h != fh_h) {
                unsigned char* pixels = (unsigned char*)realloc(fh_px, (size_t)w * h * 4);
                if (!pixels) { IMFSourceReader_Release(rd); return; }
                fh_px = pixels;
            }
            fh_w = w; fh_h = h; fh_rd = rd; fh_idx = -1;
            /* Full HD usa 12 linhas de margem acima e abaixo do vídeo 3x. */
            int altura_original = w == 1920 && h == 1080 ? 352 : (640 * h + w / 2) / w;
            fh_mb = 40 * ((altura_original + 15) / 16);
            LOG("[filme_hd] setor %u -> %ls (%dx%d)\n", lbn, nome, w, h);
            return;
        }
}

/* renderizador: pixels BGRA do quadro HD do filme que está tocando (NULL sem pacote); *novo = mudou */
const unsigned char* filme_hd_quadro(int* w, int* h, int* novo)
{
    extern unsigned long g_ipu_csc_mb;
    *novo = 0;
    if (!fh_prepara()) return NULL;
    if (fh_visto != fh_gen) {
        unsigned lbn = fh_lbn; fh_visto = fh_gen;
        if (lbn < 158000) return fh_rd && fh_idx >= 0 ? (*w = fh_w, *h = fh_h, fh_px) : NULL;   /* não é filme */
        fh_fecha(); fh_base = fh_csc0; fh_abre(lbn);
    }
    if (!fh_rd) return NULL;
    long want = (long)((g_ipu_csc_mb - fh_base) / (unsigned long)fh_mb) - fh_atraso;
    while (fh_idx < want) {
        DWORD fl = 0; IMFSample* sm = NULL;
        if (FAILED(IMFSourceReader_ReadSample(fh_rd, FH_VIDEO_STREAM, 0, NULL, &fl, NULL, &sm)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM) || !sm) {
            if (sm) IMFSample_Release(sm);
            // A short or unreadable replacement must not freeze over the original.
            fh_fecha();
            return NULL;
        }
        fh_idx++;
        if (fh_idx >= want) {
            IMFMediaBuffer* mb = NULL; BYTE* p = NULL; DWORD n = 0;
            if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sm, &mb)) && SUCCEEDED(IMFMediaBuffer_Lock(mb, &p, NULL, &n))) {
                size_t lin = (size_t)fh_w * 4;
                if (n >= lin * fh_h) {
                    if (!fh_inverte) memcpy(fh_px, p, lin * fh_h);
                    else for (int y = 0; y < fh_h; y++) memcpy(fh_px + lin * y, p + lin * (fh_h - 1 - y), lin);
                    *novo = 1;
                }
                IMFMediaBuffer_Unlock(mb);
            }
            if (mb) IMFMediaBuffer_Release(mb);
        }
        IMFSample_Release(sm);
        if (fh_idx >= want && !*novo) { fh_fecha(); return NULL; }
    }
    if (fh_idx < 0) return NULL;
    *w = fh_w; *h = fh_h;
    return fh_px;
}
