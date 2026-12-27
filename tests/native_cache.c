/* gcc -std=gnu11 -fpermissive -O2 -flto -Irecomp/gsgl/compat -Irecomp/gsgl
   -Irecomp/gsgl/terceiros tests/native_cache.c recomp/gsgl/gs_mem.c -lopengl32 -o .build/native_cache.exe */
#include "../recomp/gsgl/gs_gl.c"
#include <assert.h>

static void GLAPIENTRY unavailable(GLuint q, GLenum what, GLint* ready)
{
    assert(what == GL_QUERY_RESULT_AVAILABLE);
    *ready = 0;
}
static void GLAPIENTRY unexpected(GLuint q, GLenum what, uint64_t* result)
{
    abort();
}
int main(void)
{
    /* Two layers alias page 320. A newer depth-incompatible layer
       must not mask the older valid color attachment. */
    float ox, oy;
    int is16;
    rts[0]=(RenderTarget){.used=1,.fbp=310,.fbw=5,.vh=128,.psm=PSMCT32,.seq=1};
    rts[1]=(RenderTarget){.used=1,.fbp=320,.fbw=4,.vh=128,.psm=PSMCT16S,.seq=2};
    assert(rt_for_texture_tbw(10240,4,PSMCT32,&ox,&oy,&is16)==rts);
    assert(ox==0 && oy==64 && !is16);
    assert(rt_for_texture_tbw(10240,4,PSMCT16S,&ox,&oy,&is16)==rts+1);
    assert(!rt_for_texture_tbw(10241,4,PSMCT32,&ox,&oy,&is16));
    assert(!rt_for_texture_tbw(10240,4,PSMT8,&ox,&oy,&is16));
    rts[0].stale=1;
    assert(!rt_for_texture_tbw(10240,4,PSMCT32,&ox,&oy,&is16));
    rts[0].stale=0;
    rts[1].psm=PSMCT32;
    assert(rt_for_texture_tbw(10240,4,PSMCT32,&ox,&oy,&is16)==rts+1);
    assert(rt_for_texture_tbw(10240,5,PSMCT32,&ox,&oy,&is16)==rts);
    /* A stale alias must not flag a valid read, in either slot order. */
    for (int pass=0; pass<2; ++pass) {
        rts[pass]=(RenderTarget){.used=1,.fbp=180,.fbw=12,.vh=512,.psm=PSMCT32,.stale=1,.seq=4};
        rts[1-pass]=(RenderTarget){.used=1,.fbp=320,.fbw=4,.vh=128,.psm=PSMCT32,.seq=5};
        g_conflito_quadro=0;
        assert(rt_for_texture_tbw(10240,4,PSMCT32,&ox,&oy,&is16)==&rts[1-pass]);
        assert(!g_conflito_quadro);
        assert(!rt_for_texture_tbw(10240,12,PSMCT32,&ox,&oy,&is16));
        assert(g_conflito_quadro && g_conflito_fbp==180);
    }
    /* Force collisions, then evict head, middle and tail repeatedly. */
    for (unsigned i=0; i<MAX_TEX; ++i) tex_link(i, 0);
    for (unsigned k=0; k<10000; ++k) {
        unsigned i = (k*113) % MAX_TEX;
        tex_unlink(i);
        tex_link(i, k%13);
    }
    int seen[MAX_TEX] = {0};
    for (unsigned b=0; b<1024; ++b)
        for (unsigned id=tex_head[b]; id; id=tex_next[id-1]) {
            assert(id<=MAX_TEX && tex_bucket[id-1]==b);
            assert(!seen[id-1]++);
        }
    for (unsigned i=0; i<MAX_TEX; ++i) assert(seen[i]==1);
    TexEntry entry = {.used=1,.texa=1};
    assert(!tex_matches(&entry,0,0,0,PSMCT16S,2));
    assert(tex_matches(&entry,0,0,0,PSMCT16S,1));
    uint8_t state[GS_CLUT_STATE_SIZE] = {0};
    uint64_t fmt = ((uint64_t)PSMT8<<20) | ((uint64_t)PSMCT16<<51);
    gs_clut_state_restore(state);
    uint32_t old = clut_hash(fmt,1);
    assert(old == clut_hash(fmt,1));
    assert(old != clut_hash(fmt,2));
    state[0]=1;
    gs_clut_state_restore(state);
    assert(old != clut_hash(fmt,1));
    pd.ok=1; pd.geti=unavailable; pd.get64=unexpected;
    for(int i=0;i<16;i++) pd.used[i]=1;
    port_drs_inicio();
    assert(pd.slot==0 && pd.n==0);
    return 0;
}
