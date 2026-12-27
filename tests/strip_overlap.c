/* gcc -std=gnu11 -fpermissive -O2 -flto -Irecomp/gsgl/compat -Irecomp/gsgl
   -Irecomp/gsgl/terceiros tests/strip_overlap.c -o .build/strip_overlap.exe
   LTO discards the unused GL backend. No game data or GL context required. */
#include "../recomp/gsgl/gs_gl.c"
#include <assert.h>

/* Compare against actual point coverage with a half-open edge rule.
   All test vertices and sample positions are exactly representable. */
static int covers(const GlVertex* t, float x, float y)
{
    const float area = (t[1].x-t[0].x)*(t[2].y-t[0].y) -
                       (t[1].y-t[0].y)*(t[2].x-t[0].x);
    if (!area) return 0;
    for (int i = 0; i < 3; ++i) {
        const GlVertex *p = t+i, *q = t+(i+1)%3;
        float dx = q->x-p->x, dy = q->y-p->y;
        if (area < 0) { dx = -dx; dy = -dy; }
        float d = dx*(y-p->y) - dy*(x-p->x);
        if (d < 0 || (!d && (dy < 0 || (!dy && dx < 0)))) return 0;
    }
    return 1;
}

int main(void)
{
    GlVertex* reflected = strips[1].vertices;
    const GlVertex square[] = {
        {.x=0,.y=0}, {.x=4,.y=0}, {.x=0,.y=4},
        {.x=4,.y=4}, {.x=4,.y=0}, {.x=0,.y=4}
    };
    memcpy(vbuf, square, sizeof square);
    memcpy(reflected, square, sizeof square);
    vcount = 3;
    nreflections = 2;
    reflection_start[0] = 0;
    reflection_start[1] = 3;
    strips[1].count = 6;
    assert(strip_overlap(0));       /* identical */
    assert(!strip_overlap(1));      /* shared diagonal, opposite winding */
    vcount = 6;
    assert(strip_overlap(1));       /* second triangle overlaps */
    vcount = 3;
    vbuf[0].x = vbuf[0].y = 2.0625f;
    assert(strip_overlap(1));       /* thin intersection */
    vcount = 603;
    for (int k = 0; k < vcount; k += 3) {
        memcpy(vbuf+k, square, 3*sizeof(*vbuf));
        for (int j = 0; j < 3; ++j) vbuf[k+j].x += k%2 ? 8 : -8;
    }
    assert(!strip_overlap(1));      /* aggregate bounds cross, all faces clear */
    memcpy(vbuf+600, square+3, 3*sizeof(*vbuf));
    assert(strip_overlap(1));       /* last face collides */
    for (int k = 0; k < vcount; k += 3) memcpy(vbuf+k, square, 3*sizeof(*vbuf));
    assert(strip_overlap(1));       /* shared edges exhaust the exact-test budget */

    vcount = 3;
    srand(20);
    int separated = 0;
    for (int k = 0; k < 50000; ++k) {
        for (int i = 0; i < 3; ++i) {
            vbuf[i].x = (rand()%65)/16.f;
            vbuf[i].y = (rand()%65)/16.f;
            reflected[i].x = (rand()%65)/16.f;
            reflected[i].y = (rand()%65)/16.f;
        }
        if (strip_overlap(0)) continue;
        separated++;
        for (int y = 0; y <= 16; ++y)
            for (int x = 0; x <= 16; ++x)
                assert(!covers(vbuf,x/4.f,y/4.f) || !covers(reflected,x/4.f,y/4.f));
    }
    assert(separated > 1000);
    printf("%d separated pairs, no shared samples\n",separated);
    return 0;
}
