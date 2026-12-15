// US movie subtitles are 640x88 PSMT4 images. Keep the original palette,
// GIF tag and cue timing. Only replace the pixels of known English cues.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Only the top 72 rows are visible in the movie caption bar.
enum { SUB_W = 640, SUB_H = 88, SUB_SAFE = 66, SUB_BYTES = SUB_W * SUB_H / 2 };
static const struct { uint32_t hash; const char *text; } subtitles_en[] = {
#include "subtitles_en.inc"
};

static int subtitle_draw(uint8_t *dst, const char *text)
{
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = SUB_W;
    info.bmiHeader.biHeight = -SUB_H;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return 0;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    int ok = 0;
    if (!bm) goto done;
    HGDIOBJ old = SelectObject(dc, bm);
    if (!old) goto done;
    SetTextColor(dc, RGB(255,255,255));
    SetBkMode(dc, TRANSPARENT);
    char buf[256];
    if (strlen(text) >= sizeof buf) goto restore;
    strcpy(buf, text);
    for (char *s = buf; *s; ++s) if (*s == '|') *s = '\n';
    for (int size = 27; size >= 16; --size) {
        HFONT font = CreateFontA(-size,0,0,0,FW_BOLD,0,0,0,ANSI_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,
            DEFAULT_PITCH,"Times New Roman");
        if (!font) break;
        HGDIOBJ prev = SelectObject(dc, font);
        RECT r = {0};
        int h = prev ? DrawTextA(dc,buf,-1,&r,DT_CALCRECT|DT_NOPREFIX) : 0;
        if (h > 0 && h <= SUB_SAFE-4 && r.right <= SUB_W-24) {
            RECT box = {0,(SUB_SAFE-h)/2,SUB_W,SUB_H};
            memset(bits,0,SUB_W*SUB_H*4);
            ok = DrawTextA(dc,buf,-1,&box,DT_CENTER|DT_NOPREFIX) > 0;
            GdiFlush();
        }
        if (prev) SelectObject(dc, prev);
        DeleteObject(font);
        if (ok) break;
    }
    if (ok) {
        // CLUT entries 0..8 are dark with increasing alpha, 9..15 are gray.
        const uint32_t *px = bits;
        // A 5x5 maximum is separable. Keep exactly the same two-pixel outline.
        uint8_t horizontal[SUB_W*SUB_H];
        memset(dst,0,SUB_BYTES);
        for (int y=0; y<SUB_H; ++y) for (int x=2; x<SUB_W-2; ++x) {
            int i=y*SUB_W+x, peak=0;
            for (int dx=-2; dx<=2; ++dx) {
                int a=px[i+dx]&255;
                if (a>peak) peak=a;
            }
            horizontal[i]=(uint8_t)peak;
        }
        for (int y=2; y<SUB_H-2; ++y) for (int x=2; x<SUB_W-2; ++x) {
            int i=y*SUB_W+x, ink=px[i]&255, edge=0;
            for (int dy=-2; dy<=2; ++dy) {
                int a=horizontal[i+dy*SUB_W];
                if (a>edge) edge=a;
            }
            int index = ink ? 8+(ink*7+127)/255 : (edge*8+127)/255;
            dst[i/2] |= (uint8_t)(index << (4*(i&1)));
        }
    }
restore:
    SelectObject(dc,old);
done:
    if (bm) DeleteObject(bm);
    DeleteDC(dc);
    return ok;
}

// DMA feed copies the packet before returning. Cache the current cue only.
static const uint8_t *subtitle_packet(const uint8_t *p)
{
    static uint8_t packet[16+SUB_BYTES];
    static uint32_t last;
    if (p[0]!=0xe0 || (p[1]&127)!=6 || (p[7]&12)!=8) return p;
    uint32_t hash=2166136261u;
    for (int i=16; i<16+SUB_BYTES; ++i) hash=(hash^p[i])*16777619u;
    for (size_t j=0; j<sizeof subtitles_en/sizeof subtitles_en[0]; ++j) {
        if (subtitles_en[j].hash!=hash) continue;
        if (last!=hash && !subtitle_draw(packet+16,subtitles_en[j].text)) return p;
        last=hash;
        memcpy(packet,p,16);
        return packet;
    }
    return p;
}
