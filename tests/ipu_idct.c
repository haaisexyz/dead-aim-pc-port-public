/* gcc -O2 tests/ipu_idct.c -o .build/ipu_idct.exe */
#include "../recomp/ipu.c"

uint8_t* ram; uint8_t spr[16384];
static uint32_t regs[0x10000 / 4];
uint32_t* io_regs(void) { return regs; }
void dmac_raise(int ch) { (void)ch; }
uint32_t io_read32(uint32_t a) { (void)a; return 0; }
void io_write32(uint32_t a, uint32_t v) { (void)a; (void)v; }
void io_write64(uint32_t a, uint64_t v) { (void)a; (void)v; }
void io_write128(uint32_t a, const Reg128* v) { (void)a; (void)v; }

#include <time.h>

static void reference(const int *blk, int *out)
{
    float tmp[64];
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            float s = 0;
            for (int u = 0; u < 8; ++u) s += idct_c[x][u] * blk[y*8+u];
            tmp[y*8+x] = s;
        }
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            float s = 0;
            for (int v = 0; v < 8; ++v) s += idct_c[y][v] * tmp[v*8+x];
            out[y*8+x] = (int)lrintf(s);
        }
}

int main(void)
{
    static int blocks[4096][64];
    int actual[64], expected[64];
    uint32_t seed = 42;
    idct_init();
    for (int n = 0; n < 4096; ++n) {
        for (int i = 0; i <= n % 64; ++i) {
            seed = seed * 1664525u + 1013904223u;
            blocks[n][i] = (int)(seed >> 20) - 2048;
        }
        reference(blocks[n], expected);
        idct(blocks[n], actual);
        for (int i = 0; i < 64; ++i)
            if (actual[i] != expected[i]) {
                fprintf(stderr, "block %d pixel %d: %d != %d\n", n, i, actual[i], expected[i]);
                return 1;
            }
    }
    void (*transforms[])(const int*, int*) = {reference, idct};
    for (int k = 0; k < 2; ++k) {
        clock_t start = clock();
        unsigned sum = 0;
        for (int n = 0; n < 528000; ++n) {
            transforms[k](blocks[n % 4096], actual);
            sum += actual[n % 64];
        }
        printf("%s %.3f ms per 5280 blocks (%u)\n", k ? "IPU" : "scalar",
               (clock() - start) * 10.0 / CLOCKS_PER_SEC, sum);
    }
    return 0;
}
