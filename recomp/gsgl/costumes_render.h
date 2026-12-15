/* Character ZIM textures in the US disc, identified by decoded RGB (GS alpha
   varies with draw state). Work on the upload copy, never the disc or VRAM. */
unsigned rda_costumes;

static int costume_part(const uint32_t *px, unsigned size)
{
    uint32_t hash = 2166136261u;
    for (unsigned i=0; i<size; ++i) hash = (hash ^ (px[i] & 0xffffffu)) * 16777619u;
    switch (hash) {
    case 0xdbdded0cu: return 0;  /* Bruce: face, hands, jacket, sleeves, trousers */
    case 0x579eecf1u: return 1;
    case 0x42f23488u: return 3;
    case 0xd8319f89u: return 4;
    case 0xd540274du: return 14;
    case 0x0bc7e78eu: return 26; /* Fongling: face, neck, clothes and skin */
    case 0x00d45139u: return 27;
    case 0x7ce7788fu: return 30;
    case 0xd441a247u: return 31;
    case 0xd2eaeb81u: return 32;
    case 0x8477b8c4u: return 33;
    case 0x0d0f2333u: return 34;
    case 0x040536f7u: return 35;
    case 0xd781f35au: return 36;
    default: return -1;
    }
}

static unsigned costume_noise(unsigned x, unsigned y, unsigned seed)
{
    unsigned v = x*0x9e3779b9u + y*0x85ebca6bu + seed*0xc2b2ae35u;
    v ^= v >> 16; v *= 0x7feb352du;
    v ^= v >> 15; v *= 0x846ca68bu;
    return v ^ (v >> 16);
}

static int costume_clamp(int v) { return v<0 ? 0 : v>255 ? 255 : v; }

static void costume_blend(uint8_t *p, int r, int g, int b, int a)
{
    a = costume_clamp(a);
    p[0] = (p[0]*(255-a)+costume_clamp(r)*a)/255;
    p[1] = (p[1]*(255-a)+costume_clamp(g)*a)/255;
    p[2] = (p[2]*(255-a)+costume_clamp(b)*a)/255;
}

/* A deterministic spray of irregular spots, with longer runs below the larger drops. */
static void costume_spray(uint8_t *px, int w, int h, int part, int count)
{
    for (int k=0; k<count; ++k) {
        unsigned n = costume_noise(k,part,37);
        int cx = n%w, cy = (n>>12)%h;
        if (part==0 && (cy<62 || cx>78 || (cy<124 && cy>99))) continue;
        if (part==26 && (cy<108 || cy>196 || cx>68)) continue;
        int radius = k%29==0 ? 6+(n>>29) : 1+(n>>30);
        int run = (k%7==0) ? radius*3 : 0;
        for (int dy=-radius; dy<=radius+run; ++dy)
        for (int dx=-radius; dx<=radius; ++dx) {
            int x=cx+dx, y=cy+dy;
            if ((unsigned)x>=(unsigned)w || (unsigned)y>=(unsigned)h) continue;
            int d = dx*dx+dy*dy, rr=radius*radius;
            unsigned grain=costume_noise(x,y,part);
            int alpha=180-(d*175/rr)+(int)(grain&127)-45;
            if (dy>0 && dy<run && dx*dx<=rr/16) alpha=160-dy*90/run;
            if (alpha<=0) continue;
            uint8_t *p=px+4*(y*w+x);
            int light=(p[0]+p[1]+p[2])/6;
            costume_blend(p,60+light,5+light/9,10+light/10,alpha);
        }
    }
}

int costume_apply(uint32_t *rgba, unsigned w, unsigned h, unsigned selection)
{
    if (!selection || !((w==128 && (h==128 || h==256)) ||
        (w==256 && h==256) || (w==64 && h==64))) return 0;
    int part=costume_part(rgba,w*h);
    if (part<0 || !(selection & (part<24 ? 1u : 2u))) return 0;
    uint8_t *px=(uint8_t*)rgba;
    if (part>=24) {
        for (int y=0; y<(int)h; ++y) for (int x=0; x<(int)w; ++x) {
            uint8_t *p=px+4*(y*w+x);
            int l=(p[0]*3+p[1]*6+p[2])/10;
            int mottling=(int)(costume_noise(x/3,y/3,part)&15)-8;
            if (part==30 || part==31 || part==32 || part==36) {
                costume_blend(p,l*2/3,l*3/4,l*2/3,168);
            } else if (part!=27 || p[0]>p[2]) {
                costume_blend(p,l-15+mottling,l-4+mottling,l-18,214);
            }
            if (part==26) {
                int dx=x-42, dy=y-93;
                int orbit=dx*dx+dy*dy*2;
                costume_blend(p,53,24,42,205-orbit/4);
                if (dx*dx+dy*dy*2<52)
                    costume_blend(p,193+l/5,212+l/6,201+l/6,217);
                int mouth=x*x+4*(y-168)*(y-168);
                costume_blend(p,76,18,27,202-mouth/4);
            }
        }
    }
    int count=(int)(w*h)/(part<24 ? 115 : 430);
    costume_spray(px,w,h,part,count);
    return 1;
}
