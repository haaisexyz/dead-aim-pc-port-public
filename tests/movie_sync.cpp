// g++ -O2 -Irecomp tests/movie_sync.cpp -o .build/movie_sync.exe
#include "../src/nativo/movie_sync.cpp"
#include <cassert>

unsigned long g_vsync_count;
uint32_t g_nat_bypass;
void nativo_registra(uint32_t, const char*, NativoRetorno, NativoFn) {}
void f_00107EB0(Ctx* c)
{
    assert(g_nat_bypass == sync_v);
    g_nat_bypass = 0;
    rda::ret_int(c, ++g_vsync_count & 1);
}

int main()
{
    Ctx c{};
    auto wait_even = [&](uint32_t caller) {
        c.r[31].uw = caller;
        do { movie_sync(&c); } while (c.r[2].uw);
        assert(!g_nat_bypass);
    };
    wait_even(movie_start);
    assert(g_vsync_count == 2);
    for (unsigned frame = 1; frame <= 900; ++frame) {
        g_vsync_count += frame % 3;
        wait_even(movie_frame);
        assert(g_vsync_count == 2 + frame * 2);
    }
    g_vsync_count += 2;
    wait_even(0x186CA0);
    assert(g_vsync_count == 1806);
    wait_even(movie_start);
    assert(g_vsync_count == 1808);
}
