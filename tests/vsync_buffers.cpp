// g++ -std=gnu++17 -O2 -fno-strict-aliasing -Irecomp -Isrc/nativo tests/vsync_buffers.cpp -o .build/vsync_buffers.exe
#include "../src/nativo/vsync.cpp"
#include <cassert>
#include <cstdlib>
#include <cstring>

static uint8_t memory[32 * 1024 * 1024];
uint8_t* ram = memory;
uint8_t spr[16384], g_vu0_code[4096], g_vu0_mem[4096], g_vu1_code[16384], g_vu1_mem[16384];
void vu1_sync() { std::abort(); }
uint32_t io_read32(uint32_t) { std::abort(); }
void io_write32(uint32_t, uint32_t) { std::abort(); }
void nativo_registra(uint32_t, const char*, NativoRetorno, NativoFn) {}

int main()
{
    Ctx c{};
    constexpr unsigned self = 0x180000, packets = 0x287070;
    c.r[4].uw = self;
    for (unsigned bank = 0; bank < 2; ++bank) {
        c.r[5].uw = 0x400000 + 0x20000 * bank;
        c.r[6].uw = c.r[5].uw + 0x10000;
        c.r[7].uw = 0x1000 + bank;
        c.r[8].uw = bank;
        set_buffer(&c);
    }
    std::memset(memory + packets - 4, 0x55, 232);
    for (unsigned step = 0; step < 1000; ++step) {
        const unsigned bank = (step / 2) % 2;
        const unsigned side = 1 - (step % 2);
        const unsigned base = 0x400000 + 0x20000 * bank + 0x10000 * side;
        wr32(self + 312, bank);
        swap_buffer(&c);
        assert(rd32(self + 304) == side && rd32(self + 308) == bank);
        assert(rd32(self + 332 + bank*4) == 0x1000 + bank);
        assert(rd32(packets) == base && rd32(packets+4) == base + 864);
        for (unsigned i=0; i<54; ++i)
            assert(rd32(packets+8+i*4) == base+i*16);
        assert(rd32(packets-4)==0x55555555 && rd32(packets+224)==0x55555555);
    }
}
