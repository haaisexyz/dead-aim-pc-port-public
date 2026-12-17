// audio.c — som nativo do port. O PS2 toca som no SPU2 (chip de som) a partir da memória do IOP.
// Aqui guardamos uma cópia da memória do IOP (o jogo manda dados para lá por DMA da SIF) e um
// mixer em 48 kHz estéreo que lê dela:
//  - "BlockTrans": PCM direto (áudio dos filmes), 512 bytes do canal esquerdo + 512 do direito
//  - vozes ADPCM do SPU2 (efeitos e música) — ver spu.c
// No Windows a saída é pelo waveOut; no ambiente de teste, opcionalmente grava um .wav (RDA_WAV).
// Port nativo do Dead Aim por haaisexyz.
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif
#define LOG(...) fprintf(stderr, __VA_ARGS__)

uint8_t g_iop_ram[2u << 20];
void spu_mix(int32_t* lr, int frames);   // spu.c

// trava entre a thread do jogo (comandos de som, BlockTrans) e a thread do áudio (mixagem)
#ifdef _WIN32
static CRITICAL_SECTION g_trava; static volatile LONG g_trava_ok;
static void trava_inicia(void)
{   // 0 = nova, 2 = criando, 1 = pronta (outra thread espera a criação terminar)
    if (!InterlockedCompareExchange(&g_trava_ok, 2, 0)) { InitializeCriticalSection(&g_trava); InterlockedExchange(&g_trava_ok, 1); }
    else while (g_trava_ok != 1) Sleep(0);
}
void audio_trava(void) { if (g_trava_ok != 1) trava_inicia(); EnterCriticalSection(&g_trava); }
void audio_destrava(void) { LeaveCriticalSection(&g_trava); }
#else
#include <pthread.h>
static pthread_mutex_t g_trava = PTHREAD_MUTEX_INITIALIZER;
void audio_trava(void) { pthread_mutex_lock(&g_trava); }
void audio_destrava(void) { pthread_mutex_unlock(&g_trava); }
#endif
unsigned long g_som_paradas;             // diagnóstico: vezes que o filme ficou sem dados de som a tempo
unsigned long long g_bt_escritos, g_bt_tocados;   // diagnóstico: bytes de som do filme entregues pelo jogo / tocados

static void bt_marca_escrita(uint32_t dst, uint32_t n);
void iop_ram_write(uint32_t dst, const uint8_t* src, uint32_t n)
{
    dst &= 0x1FFFFF;
    audio_trava();
    if (n > sizeof g_iop_ram - dst) n = sizeof g_iop_ram - dst;
    memcpy(g_iop_ram + dst, src, n);
    bt_marca_escrita(dst, n);
    audio_destrava();
}

// ------------------------------------------------------------------ BlockTrans (PCM dos filmes)
static struct { volatile int on; uint32_t addr, size; volatile uint64_t frames; } bt;
static int g_dev_on;            // há um dispositivo de som consumindo as amostras?
static float g_vol_master = 1.0f;
static float title_gain=1.f;
static const int16_t* title_pcm;
static unsigned title_left;
void audio_title_confirm(void){
#ifdef _WIN32
    // Title bank pistol shot, mono signed PCM at the mixer's 48 kHz.
    HRSRC res=FindResourceW(NULL,MAKEINTRESOURCEW(101),MAKEINTRESOURCEW(10));
    if(!res)return;
    HGLOBAL data=LoadResource(NULL,res);
    const int16_t* samples=data?(const int16_t*)LockResource(data):NULL;
    if(!samples)return;
    audio_trava();
    title_pcm=samples;title_left=SizeofResource(NULL,res)/sizeof(*samples);
    audio_destrava();
#endif
}
#ifdef _WIN32
static int audio_bench;
static unsigned long audio_peak, audio_queue_empty;
unsigned long audio_device_underruns(void)
{
    return __atomic_load_n(&audio_queue_empty, __ATOMIC_RELAXED);
}
#endif
void audio_volume(float v) { if (v < 0) v = 0; if (v > 1) v = 1; audio_trava(); g_vol_master = v; audio_destrava(); }   // menu F1
void spu_volumes(float musica, float efeitos);   // spu.c
void audio_volumes_grupos(float musica, float efeitos) { audio_trava(); title_gain=efeitos; spu_volumes(musica, efeitos); audio_destrava(); }   // menu F1: música / efeitos

// controle de fluxo: cada bloco de 1 KB (256 amostras por canal) só toca de novo depois que o jogo o
// reescreveu. Se o jogo atrasar, o som espera (silêncio curto) em vez de repetir dados velhos — os
// "pipocos" nos filmes eram isso: o mixer passava por blocos que o jogo ainda não tinha preenchido.
#define BT_MAXBLK 512
static uint8_t g_blk_ok[BT_MAXBLK];
static int g_bt_parado, g_bt_pulando, g_bt_espera;
#define BT_ESPERA_MAX (48000 / 25)   // 40 ms holding the position for late data, then it moves on in silence
static void bt_marca_escrita(uint32_t dst, uint32_t n)
{
    if (!bt.on || !bt.size || !n) return;
    uint32_t ini = bt.addr, fim = bt.addr + bt.size;
    if (dst + n <= ini || dst >= fim) return;
    uint32_t a = dst < ini ? ini : dst, b = dst + n > fim ? fim : dst + n;
    g_bt_escritos += b - a;
    for (uint32_t k = (a - ini) / 1024; k <= (b - 1 - ini) / 1024 && k < BT_MAXBLK; k++) g_blk_ok[k] = 1;
}
static float bt_ul, bt_ur, bt_bl, bt_br; static int bt_rampa;   // última saída, base e rampa (sem degraus)
#define RAMPA 128
void audio_bt_start(uint32_t addr, uint32_t size)
{
    audio_trava();
    bt.addr = addr & 0x1FFFFF; bt.size = size ? size : 0x6000; bt.frames = 0;
    { static int k; if (k++ < 8) LOG("[som] filme: BlockTrans em %06X, %u bytes (%u ms)\n", bt.addr, bt.size, bt.size / 192); }
    memset(g_blk_ok, 1, sizeof g_blk_ok); g_bt_parado = g_bt_pulando = g_bt_espera = 0;   // o jogo já encheu o buffer antes de começar
    bt_rampa = RAMPA; bt_bl = bt_ul; bt_br = bt_ur;          // entra suave
    bt.on = 1;
    audio_destrava();
}
void audio_bt_stop(void) { audio_trava(); bt.on = 0; audio_destrava(); }
// posição atual da transferência (para BlockTransStatus): (metade << 24) | endereço
uint32_t audio_bt_status(void)
{
    audio_trava();
    uint32_t result = 0;
    if (bt.on && bt.size)
    {
        // Report the next block even when decoding is waiting for its data.
        // The producer uses the half bit to decide which half it can refill.
        uint32_t off = (uint32_t)(((bt.frames / 256) * 1024) % bt.size);
        result = ((off >= bt.size / 2 ? 1u : 0u) << 24) | ((bt.addr + off) & 0xFFFFFF);
    }
    audio_destrava();
    return result;
}

// Sem estalos: quando o filme fica sem dados (o jogo atrasou) ou para, o som desce em ~3 ms até o
// silêncio em vez de cair de uma vez para zero; quando os dados voltam, sobe em ~3 ms.
static void bt_mix(int32_t* lr, int frames)
{
    uint64_t f = bt.frames;
    for (int i = 0; i < frames; i++)
    {
        int tem = bt.on && bt.size;
        if (tem && f % 256 == 0)
        {   // entrando num bloco: precisa ter sido reescrito desde a última vez que tocou
            uint32_t k = (uint32_t)(((f / 256) * 1024) % bt.size) / 1024;
            if (k < BT_MAXBLK)
            {
                if (!g_blk_ok[k])
                {
                    if (!g_bt_parado) { g_som_paradas++; g_bt_espera = 0; g_bt_pulando = 0; }
                    g_bt_parado = 1; tem = 0;
                    if (g_bt_espera >= BT_ESPERA_MAX) g_bt_pulando = 1;   // waited long enough: go through it in silence
                }
                else
                {
                    g_blk_ok[k] = 0;
                    if (g_bt_parado) { g_bt_parado = g_bt_pulando = 0; bt_rampa = RAMPA; bt_bl = bt_ul; bt_br = bt_ur; }
                }
            }
        }
        else if (tem && g_bt_parado) tem = 0;    // ainda esperando o bloco
        // Issue #13 (movies ending ~1 s in): when the game falls more than half the buffer behind (a hitch of
        // ~100 ms on the game thread: a driver stall, a slow disc), the mixer used to hold its position at the
        // first block of the half the game had not refilled yet. The game refills the half the position is NOT
        // in, and it had already refilled the other one: each waited for the other, the movie's audio queue
        // filled up, the demuxer took nothing more and the player ended the movie (exit code 1). A PS2 never
        // stops the position, so after BT_ESPERA_MAX frames of waiting it goes on, silent, through the stale
        // blocks until it reaches one the game has written: the game sees the position move and refills.
        if (!tem && bt.on && bt.size && g_bt_parado)
        {
            if (g_bt_pulando) f++;
            else g_bt_espera++;
        }
        float l, r;
        if (tem)
        {
            uint32_t blk = (uint32_t)(((f / 256) * 1024) % bt.size), s = (uint32_t)(f % 256);
            int16_t a, b;
            memcpy(&a, g_iop_ram + ((bt.addr + blk + s * 2) & 0x1FFFFF), 2);
            memcpy(&b, g_iop_ram + ((bt.addr + blk + 512 + s * 2) & 0x1FFFFF), 2);
            l = a; r = b; f++; g_bt_tocados += 4;
            if (bt_rampa > 0) { float w = 1.f - bt_rampa / (float)RAMPA; bt_bl *= 0.96f; bt_br *= 0.96f; l = bt_bl + (l - bt_bl) * w; r = bt_br + (r - bt_br) * w; bt_rampa--; }
        }
        else
        {   // sem dados: desce até o silêncio
            if (bt_ul > -1.f && bt_ul < 1.f && bt_ur > -1.f && bt_ur < 1.f) { bt_ul = bt_ur = 0; if (!bt.on) break; continue; }
            l = bt_ul * 0.98f; r = bt_ur * 0.98f;
        }
        bt_ul = l; bt_ur = r;
        lr[i * 2] += (int32_t)l; lr[i * 2 + 1] += (int32_t)r;
    }
    bt.frames = f;
}

// mistura "frames" quadros estéreo em 16 bits
void audio_mix(int16_t* out, int frames)
{
    int32_t acc[800 * 2];
    while (frames > 0)
    {
        int n = frames > 800 ? 800 : frames;
        memset(acc, 0, sizeof(int32_t) * 2 * n);
        audio_trava();
        bt_mix(acc, n);
        spu_mix(acc, n);
        for(int i=0;i<n && title_left;i++,title_left--){
            int sample=(int)(*title_pcm++ * title_gain);
            acc[2*i]+=sample;acc[2*i+1]+=sample;
        }
        float volume = g_vol_master;
        audio_destrava();
        for (int i = 0; i < n * 2; i++)
        {
            int v = (int)(acc[i] * volume);
            // limitador suave: acima de ~75% comprime 4:1 em vez de cortar seco (corte seco = estalo)
            if (v > 24576) v = 24576 + (v - 24576) / 4; else if (v < -24576) v = -24576 + (v + 24576) / 4;
            out[i] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
        }
        out += n * 2; frames -= n;
    }
}

// ------------------------------------------------------------------ relógio do som
// No PS2 o SPU2 toca sozinho, no relógio dele, mesmo se o jogo engasgar. Aqui é igual: a thread do
// áudio mistura as amostras na hora em que a placa de som pede. Antes o som era gerado no ritmo do
// jogo e ia para uma fila; quando o jogo engasgava (carregamento, quadro pesado) a fila esvaziava e o
// som cortava — eram os "pipocos". Sem placa de som (ou no teste), a mistura anda a cada VSync.
static FILE* g_wav; static uint32_t g_wav_bytes;
void audio_vsync(void)
{
    if (__atomic_load_n(&g_dev_on, __ATOMIC_ACQUIRE))
    {
#ifdef _WIN32
        extern unsigned long g_vsync_count;
        if (audio_bench && !(g_vsync_count % 600))
            LOG("[audio-bench] vsync %lu peak %lu queue_empty %lu\n", g_vsync_count,
                __atomic_exchange_n(&audio_peak, 0, __ATOMIC_RELAXED),
                __atomic_load_n(&audio_queue_empty, __ATOMIC_RELAXED));
#endif
        return;
    }            // a placa de som é quem puxa
    int16_t buf[2 * 800];
    audio_mix(buf, 800);             // mantém o filme andando mesmo sem som
    if (g_wav) { int n = 800; fwrite(buf, 4, n, g_wav); g_wav_bytes += n * 4; if ((g_wav_bytes & 0xFFFF) < 4 * 900) { long p = ftell(g_wav); fseek(g_wav, 4, SEEK_SET); uint32_t v = 36 + g_wav_bytes; fwrite(&v, 4, 1, g_wav); fseek(g_wav, 40, SEEK_SET); fwrite(&g_wav_bytes, 4, 1, g_wav); fseek(g_wav, p, SEEK_SET); fflush(g_wav); } }
}

#ifdef _WIN32
// ------------------------------------------------------------------ saída no Windows (waveOut, 8 buffers de 10 ms = 80 ms)
#define NBUF 8
#define BUF_FRAMES 480
#define CAPTURE_BLOCKS 300
static HWAVEOUT g_wo; static WAVEHDR g_hdr[NBUF]; static int16_t g_buf[NBUF][BUF_FRAMES * 2];
static HANDLE g_ev;
static int16_t g_capture[CAPTURE_BLOCKS][BUF_FRAMES * 2];
static unsigned g_capture_next, g_capture_count;

static void audio_capture_block(const int16_t* samples)
{
    audio_trava();
    memcpy(g_capture[g_capture_next], samples, sizeof g_capture[0]);
    g_capture_next = (g_capture_next + 1) % CAPTURE_BLOCKS;
    if (g_capture_count < CAPTURE_BLOCKS) g_capture_count++;
    audio_destrava();
}

void audio_f9_record(const char* capture_path)
{
    char path[520];
    int length = snprintf(path, sizeof path, "%s.wav", capture_path);
    if (length < 0 || (size_t)length >= sizeof path) return;
    uint8_t* pcm = malloc(sizeof g_capture);
    if (!pcm) return;

    audio_trava();
    unsigned first = (g_capture_next + CAPTURE_BLOCKS - g_capture_count) % CAPTURE_BLOCKS;
    unsigned head = CAPTURE_BLOCKS - first;
    if (head > g_capture_count) head = g_capture_count;
    const size_t block_bytes = sizeof g_capture[0];
    uint32_t bytes = g_capture_count * block_bytes;
    memcpy(pcm, g_capture[first], head * block_bytes);
    memcpy(pcm + head * block_bytes, g_capture, bytes - head * block_bytes);
    audio_destrava();

    if (bytes) {
        FILE* f = fopen(path, "wb");
        if (f) {
            uint8_t header[44] = { 'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0,
                0x80,0xBB,0,0, 0,0xEE,2,0, 4,0,16,0, 'd','a','t','a',0,0,0,0 };
            uint32_t riff_size = 36 + bytes;
            memcpy(header + 4, &riff_size, sizeof riff_size);
            memcpy(header + 40, &bytes, sizeof bytes);
            int ok = fwrite(header, sizeof header, 1, f) == 1 && fwrite(pcm, bytes, 1, f) == 1;
            if (fclose(f) != 0 || !ok) remove(path);
            else LOG("[som] F9: PCM do jogo gravado em %s\n", path);
        }
    }
    free(pcm);
}

static DWORD WINAPI audio_thread(LPVOID p)
{
    (void)p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    unsigned next = 0;
    for (;;)
    {
        WaitForSingleObject(g_ev, 10);
        if ((g_hdr[(next + NBUF - 1) % NBUF].dwFlags & WHDR_DONE) && (g_hdr[next].dwFlags & WHDR_DONE))
            __atomic_add_fetch(&audio_queue_empty, 1, __ATOMIC_RELAXED);
        unsigned pending = 0;
        while (pending < NBUF && (g_hdr[next].dwFlags & WHDR_DONE))
        {
            audio_mix(g_buf[next], BUF_FRAMES);
            MMRESULT err = waveOutWrite(g_wo, &g_hdr[next], sizeof(WAVEHDR));
            if (err != MMSYSERR_NOERROR)
            {
                LOG("[som] falha na saída (waveOutWrite %u)\n", (unsigned)err);
                waveOutReset(g_wo);
                for (unsigned i = 0; i < NBUF; i++) waveOutUnprepareHeader(g_wo, &g_hdr[i], sizeof(WAVEHDR));
                waveOutClose(g_wo);
                CloseHandle(g_ev);
                __atomic_store_n(&g_dev_on, 0, __ATOMIC_RELEASE);
                return 0;
            }
            audio_capture_block(g_buf[next]);
            if (audio_bench)
            {
                unsigned long peak = 0;
                for (unsigned j = 0; j < BUF_FRAMES * 2; j++)
                {
                    unsigned long level = (unsigned long)abs(g_buf[next][j]);
                    if (level > peak) peak = level;
                }
                unsigned long previous = __atomic_load_n(&audio_peak, __ATOMIC_RELAXED);
                while (previous < peak && !__atomic_compare_exchange_n(&audio_peak, &previous, peak, 0,
                                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
            }
            next = (next + 1) % NBUF;
            pending++;
        }
    }
}
void audio_init(void)
{
    audio_bench = getenv("RDA_AUDIO_BENCH") != NULL;
    WAVEFORMATEX wf = { 0 };
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 48000; wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 48000 * 4;
    audio_trava(); audio_destrava();
    g_ev = CreateEventA(0, FALSE, FALSE, 0);
    if (!g_ev) { LOG("[som] não foi possível criar o evento de áudio\n"); return; }

    MMRESULT err = waveOutOpen(&g_wo, WAVE_MAPPER, &wf, (DWORD_PTR)g_ev, 0, CALLBACK_EVENT);
    if (err != MMSYSERR_NOERROR)
    {
        LOG("[som] não foi possível abrir a saída de áudio (%u)\n", (unsigned)err);
        CloseHandle(g_ev);
        return;
    }

    unsigned prepared = 0;
    for (unsigned i = 0; i < NBUF; i++)
    {
        g_hdr[i].lpData = (LPSTR)g_buf[i];
        g_hdr[i].dwBufferLength = sizeof g_buf[i];
        err = waveOutPrepareHeader(g_wo, &g_hdr[i], sizeof(WAVEHDR));
        if (err != MMSYSERR_NOERROR) break;
        prepared++;
        err = waveOutWrite(g_wo, &g_hdr[i], sizeof(WAVEHDR));
        if (err != MMSYSERR_NOERROR) break;
    }
    if (err == MMSYSERR_NOERROR)
    {
        __atomic_store_n(&g_dev_on, 1, __ATOMIC_RELEASE);
        HANDLE thread = CreateThread(0, 0, audio_thread, 0, 0, 0);
        if (thread)
        {
            CloseHandle(thread);
            LOG("[som] saída de áudio 48 kHz estéreo ligada\n");
            return;
        }
    }
    LOG("[som] não foi possível iniciar os buffers de áudio (%u)\n", (unsigned)err);
    __atomic_store_n(&g_dev_on, 0, __ATOMIC_RELEASE);
    waveOutReset(g_wo);
    for (unsigned i = 0; i < prepared; i++) waveOutUnprepareHeader(g_wo, &g_hdr[i], sizeof(WAVEHDR));
    waveOutClose(g_wo);
    CloseHandle(g_ev);
}
#else
void audio_init(void)
{
    const char* w = getenv("RDA_WAV");
    if (!w) return;
    g_wav = fopen(w, "wb");
    if (!g_wav) return;
    uint8_t h[44] = { 'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0, 0x80,0xBB,0,0, 0,0xEE,2,0, 4,0,16,0, 'd','a','t','a',0,0,0,0 };
    fwrite(h, 1, 44, g_wav);
}
#endif
