// SLUS_206.69 MPEG presentation loop, issue #25.
#include "arena.h"

extern "C" void f_00107EB0(Ctx*);
extern "C" unsigned long g_vsync_count;

namespace {
constexpr uint32_t sync_v = 0x107EB0;
constexpr uint32_t movie_start = 0x16213C;
constexpr uint32_t movie_frame = 0x16247C;

void movie_sync(Ctx* c)
{
    static unsigned long last_even;
    static bool active;
    const uint32_t caller = c->r[31].uw;
    const unsigned long field = g_vsync_count;

    // sceGsSyncV clears the pending interrupt before waiting. If decoding
    // crossed both fields, waiting again would turn 2 fields into 4.
    // Consume the current even field once, only in the MPEG frame loop.
    if (caller == movie_frame && active && !(field & 1) && field != last_even)
    {
        last_even = field;
        rda::ret_int(c, 0);
        return;
    }

    g_nat_bypass = sync_v;
    f_00107EB0(c);
    if (caller == movie_start || caller == movie_frame)
    {
        if (caller == movie_start) active = false;
        if (c->r[2].uw == 0)
        {
            last_even = g_vsync_count;
            active = true;
        }
    }
    else active = false;
}

RDA_NATIVO(sync_v, "sceGsSyncV", NAT_INT, movie_sync);
}
