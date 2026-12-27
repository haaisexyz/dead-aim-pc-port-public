// Native packet setup for CTaskVSync. Addresses and stride from SLUS_206.69.
#include "arena.h"

namespace {
using namespace rda;

struct PacketTable {
    uint32_t base, next;
    uint32_t packet[54];
};
static_assert(sizeof(PacketTable) == 224);
constexpr Global<PacketTable> table{0x287070};

// 0x188444. The two buffer pairs start at offset 316, sizes at 332.
void set_buffer(Ctx* c)
{
    const uint32_t self = arg_uint(c, 0), index = arg_uint(c, 4);
    wr32(self + 316 + index * 8, arg_uint(c, 1));
    wr32(self + 320 + index * 8, arg_uint(c, 2));
    wr32(self + 332 + index * 4, arg_uint(c, 3));
}

// 0x18846c. Called by Execute, once for the selected buffer.
// This only rotates packet storage. It never advances the simulation.
void swap_buffer(Ctx* c)
{
    const uint32_t self = arg_uint(c, 0);
    const uint32_t bank = rd32(self + 312);
    const uint32_t side = 1u - rd32(self + 304);
    wr32(self + 304, side);
    wr32(self + 308, bank);
    const uint32_t base = rd32(self + 316 + bank * 8 + side * 4);
    PacketTable& out = *table;
    out.base = base;
    for (uint32_t i = 0; i < 54; ++i)
        out.packet[i] = base + i * 16;
    out.next = base + 54 * 16;
    ret_int(c, static_cast<int32_t>(out.next));
}

RDA_NATIVO(0x00188444, "CTaskVSync::SetBuffer", NAT_VOID, set_buffer);
RDA_NATIVO(0x0018846C, "CTaskVSync::SwapBuffer", NAT_VOID, swap_buffer);
}
