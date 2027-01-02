/* launcher_look.cpp -- the launcher in the game's own art: see launcher_look.h and docs/NOTES.md
 * "The launcher's look". The Cerebro console, the title's logo and the lettering, unpacked from the player's ROM. */
#include "launcher_look.h"

#include <algorithm>
#include <cmath>

namespace {

/* ---- the ROM's pictures ------------------------------------------------------------------------- */

struct Pic {
    int w = 0, h = 0;
    std::vector<uint32_t> px;        /* 0xAARRGGBB */
    SDL_Texture *tex = nullptr;
    void size(int W, int H) { w = W; h = H; px.assign((size_t)W * H, 0); }
    uint32_t &at(int x, int y) { return px[(size_t)y * w + x]; }
    uint32_t at(int x, int y) const { return px[(size_t)y * w + x]; }
};

/* bytes, big-endian; a read past the end is 0 and remembered: the picture is then not used */
struct Bytes {
    const std::vector<uint8_t> &b;
    bool bad = false;
    explicit Bytes(const std::vector<uint8_t> &v) : b(v) {}
    uint32_t u8(size_t o) { if (o >= b.size()) { bad = true; return 0; } return b[o]; }
    uint32_t u16(size_t o) { return u8(o) << 8 | u8(o + 1); }
    uint32_t u32(size_t o) { return u16(o) << 16 | u16(o + 2); }
};

/* tiles of 4 bits a pixel, ROWS rows of 8 in all: run lengths under a code table (Art_Decompress) */
bool unpack_tiles(Bytes &d, size_t src, int rows, std::vector<uint8_t> &px)
{
    struct Code { int bits; uint32_t run; } table[256] = {};
    for (int n = 0; d.u8(src) != 0xFF; src += 2) {
        int bits = (int)d.u8(src);
        if (d.bad || bits < 1 || bits > 8 || n + (1 << (8 - bits)) > 256) return false;
        for (int k = 1 << (8 - bits); k--;) table[n++] = {bits, d.u8(src + 1)};
    }
    size_t at = (src + 1) * 8;
    auto peek = [&](int k) {
        uint32_t v = d.u16(at >> 3) << 8 | d.u8((at >> 3) + 2);
        return v >> (24 - (int)(at & 7) - k) & ((1u << k) - 1);
    };
    px.clear();
    while (!d.bad && px.size() < (size_t)rows * 8) {
        uint32_t c = peek(8), run;
        if (c >= 0xFC) { at += 6; run = peek(8); at += 8; }
        else if (table[c].bits) { at += table[c].bits; run = table[c].run; }
        else return false;
        px.insert(px.end(), (run >> 4 & 15) + 1, (uint8_t)(run & 15));
    }
    px.resize((size_t)rows * 8);
    return !d.bad;
}

/* a tile map's words (Map_Decompress) */
bool unpack_map(Bytes &d, size_t src, std::vector<uint32_t> &out)
{
    const int width = (int)d.u8(src);
    uint32_t inc = d.u16(src + 2), common = d.u16(src + 4), flags = 0;
    size_t at = (src + 6) * 8;
    auto take = [&](int k) {
        uint32_t v = 0;
        for (; k--; at++) v = v << 1 | (d.u8(at >> 3) >> (7 - (at & 7)) & 1);
        return v;
    };
    while (!d.bad && out.size() < 0x4000) {
        if (!take(1)) {
            bool same = take(1) != 0;
            for (uint32_t n = take(4) + 1; n--;) {
                out.push_back(same ? common : inc);
                if (!same) inc = (inc + 1) & 0xFFFF;
            }
            continue;
        }
        uint32_t op = take(2), n = take(4);
        if (op < 3) {
            uint32_t v = take(width) + flags;
            for (uint32_t k = 0; k <= n; k++) out.push_back((v + (op == 1 ? k : op == 2 ? 0u - k : 0u)) & 0xFFFF);
        } else if (n == 15) return true;
        else if (n == 14) {
            flags = take(5) << 11;
            inc = (inc & 0x7FF) + flags;
            common = (common & 0x7FF) + flags;
        } else for (uint32_t k = 0; k <= n; k++) out.push_back((take(width) + flags) & 0xFFFF);
    }
    return false;
}

/* a colour word (0000BBB0GGG0RRR0) as the console's eight steps show it */
uint32_t colour(uint32_t c)
{
    static const uint8_t step[] = {0, 49, 87, 119, 146, 174, 206, 255};
    return 0xFF000000u | (uint32_t)step[c >> 1 & 7] << 16 | (uint32_t)step[c >> 5 & 7] << 8 | step[c >> 9 & 7];
}

/* one tile of a map word (its flips; colour 0 stays clear), its 8x8 indices in PX */
void put_tile(Pic &p, int x0, int y0, const std::vector<uint8_t> &px, uint32_t word, const uint32_t *col)
{
    size_t n = (size_t)(word & 0x7FF) * 64;
    if (n + 64 > px.size()) return;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            uint8_t v = px[n + (word & 0x1000 ? 7 - y : y) * 8 + (word & 0x800 ? 7 - x : x)];
            if (v) p.at(x0 + x, y0 + y) = col[v];
        }
}

/* the Cerebro console (Lvl_CerebroFg): a level's map of 4x4-tile blocks, 320x224, its screen clear */
bool console_picture(Bytes &d, Pic &p)
{
    const size_t a = 0x5F4F4;
    const int cols = (int)d.u16(a + 2), rows = (int)d.u16(a + 4);
    if (cols != 40 || rows != 28) return false;
    std::vector<uint32_t> lay, defs;
    std::vector<uint8_t> px;
    const size_t t = a + d.u16(a + 14), pal = a + d.u16(a + 16);
    if (!unpack_map(d, a + d.u16(a + 10), lay) || !unpack_map(d, a + d.u16(a + 12), defs) || !unpack_tiles(d, t + 2, (int)d.u16(t), px)) return false;
    uint32_t col[16];
    for (int i = 0; i < 16; i++) col[i] = colour(d.u16(pal + 2 * i));
    if (lay.size() < (size_t)(cols / 4 * (rows / 4))) return false;
    p.size(320, 224);
    for (int i = 0; i < cols / 4 * (rows / 4); i++) {
        const uint32_t c = lay[i];
        for (int k = 0; k < 16; k++) {
            int bx = c & 0x200 ? 3 - k % 4 : k % 4, by = c & 0x400 ? 3 - k / 4 : k / 4;   /* the block's own flips */
            size_t n = (size_t)(c & 0x1FF) * 16 + by * 4 + bx;
            if (n >= defs.size()) return false;
            put_tile(p, (i % (cols / 4) * 4 + k % 4) * 8, (i / (cols / 4) * 4 + k / 4) * 8, px, defs[n] ^ (c & 0x600) << 2, col);
        }
    }
    return !d.bad;
}

/* the title's logo: the 2 (a picture of 11x14 tiles) and X-MEN in front of it (a sprite), where the title has them */
bool logo_picture(Bytes &d, Pic &p)
{
    Pic all;
    all.size(320, 224);
    uint32_t col[16];
    std::vector<uint8_t> px;
    if (!unpack_tiles(d, 0x62EAE + 4, (int)d.u16(0x62EAE + 2), px)) return false;
    for (int i = 0; i < 16; i++) col[i] = colour(d.u16(0x68298 + 2 * i));
    for (int i = 0; i < 11 * 14; i++) put_tile(all, 216 + i % 11 * 8, 24 + i / 11 * 8, px, d.u16(0x62D7A + 2 * i), col);
    for (int i = 0; i < 16; i++) col[i] = colour(d.u16(0x68378 + 2 * i));
    const size_t a = 0x618DE, f = a + 0x24;   /* the first frame: how many pieces, and where */
    const int pieces = (int)d.u8(f + 16);
    size_t q = a + d.u16(f + 18);
    Pic xmen;
    xmen.size(256, 256);
    int x0 = 256, y0 = 256;
    for (int i = 0; i < pieces && !d.bad; i++, q += 8) {
        int x = (int16_t)d.u16(q) + 128, y = (int16_t)d.u16(q + 2) + 128;
        uint32_t attr = d.u16(q + 4), at = d.u16(q + 6);
        int w = ((int)(attr >> 2 & 3) + 1) * 8, h = ((int)(attr & 3) + 1) * 8;
        for (int j = 0; j < h; j++)
            for (int k = 0; k < w; k++) {
                int sx = attr & 0x800 ? w - 1 - k : k, sy = attr & 0x1000 ? h - 1 - j : j;
                uint32_t v = d.u8(a + at + (size_t)(sx / 8 * h + sy) * 4 + sx % 8 / 2);
                v = sx & 1 ? v & 15 : v >> 4;
                int X = x + k, Y = y + j;
                if (!v || X < 0 || Y < 0 || X >= 256 || Y >= 256 || xmen.at(X, Y)) continue;   /* the first piece is in front */
                xmen.at(X, Y) = col[v];
                x0 = std::min(x0, X); y0 = std::min(y0, Y);
            }
    }
    if (d.bad || x0 == 256) return false;
    for (int y = y0; y < 256 && y - y0 + 64 < 224; y++)
        for (int x = x0; x < 256 && x - x0 + 100 < 320; x++)
            if (xmen.at(x, y)) all.at(x - x0 + 100, y - y0 + 64) = xmen.at(x, y);
    int l = 320, r = -1, t = 224, b = -1;
    for (int y = 0; y < 224; y++)
        for (int x = 0; x < 320; x++)
            if (all.at(x, y)) { l = std::min(l, x); r = std::max(r, x); t = std::min(t, y); b = std::max(b, y); }
    p.size(r - l + 1, b - t + 1);
    for (int y = t; y <= b; y++)
        for (int x = l; x <= r; x++) p.at(x - l, y - t) = all.at(x, y);
    return true;
}

const int GLYPHS = 64;              /* $20-$5F */
bool g_glyph[GLYPHS];

/* the letters of the game's menus and briefings, white with their own shading: the launcher tints them */
bool font_picture(Bytes &d, Pic &p)
{
    std::vector<uint8_t> px;
    if (!unpack_tiles(d, 0x63D7C + 4, GLYPHS * 8, px)) return false;
    p.size(GLYPHS * 8, 8);
    for (int k = 0; k < GLYPHS; k++) {
        g_glyph[k] = false;
        for (int i = 0; i < 64; i++) {
            uint8_t v = px[(size_t)k * 64 + i];
            if (!v) continue;
            p.at(k * 8 + i % 8, i / 8) = v == 15 ? 0xFFFFFFFFu : 0xFF999999u;
            g_glyph[k] = true;
        }
    }
    return g_glyph['P' - 32] && g_glyph['0' - 32];
}

/* ---- the textures ------------------------------------------------------------------------------- */

SDL_Renderer *g_r;
bool g_on;
Pic g_console, g_logo, g_font;
Pic g_window;                       /* the console as large as the window */
int g_ex = -1, g_ey = -1;           /* the columns and rows it has more */
Pic *const k_pics[] = {&g_console, &g_logo, &g_font};

ImTextureID texture(Pic &p)
{
    if (!p.tex) {
        p.tex = SDL_CreateTexture(g_r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, p.w, p.h);
        if (!p.tex) return (ImTextureID)0;
        SDL_UpdateTexture(p.tex, nullptr, p.px.data(), p.w * 4);
        SDL_SetTextureBlendMode(p.tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(p.tex, SDL_ScaleModeNearest);
    }
    return (ImTextureID)(intptr_t)p.tex;
}

/* SIZE in the layout's units as a whole number of screen pixels: the game's pixels stay square and even */
float whole(float size, float scale) { return std::max(1.0f, floorf(size * scale + 0.01f)); }

}   // namespace

bool look_on(void) { return g_on; }

void look_lost(void)
{
    for (Pic *p : k_pics) p->tex = nullptr;   /* gone with the device */
    g_window.tex = nullptr;
}

void look_off(void)
{
    for (Pic *p : {k_pics[0], k_pics[1], k_pics[2], &g_window}) {
        if (p->tex) SDL_DestroyTexture(p->tex);
        *p = Pic();
    }
    g_ex = g_ey = -1;
    g_on = false;
}

bool look_load(SDL_Renderer *r, const std::vector<uint8_t> &rom)
{
    look_off();
    g_r = r;
    Bytes d(rom);
    if (!console_picture(d, g_console) || !logo_picture(d, g_logo) || !font_picture(d, g_font)) { look_off(); return false; }
    return g_on = true;
}

uint32_t look_crc(void)
{
    uint32_t c = 0xFFFFFFFFu;
    for (const Pic *p : k_pics)
        for (uint32_t v : p->px)
            for (int i = 0; i < 4; i++) {
                c ^= v >> (8 * i) & 255;
                for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
            }
    return ~c;
}

/* the console EX columns and EY rows larger: columns and rows of its own plain metal again, so that its corners, its
   name and its small screens stay as they are */
static void console_for(int ex, int ey)
{
    if (ex == g_ex && ey == g_ey) return;
    if (g_window.tex) SDL_DestroyTexture(g_window.tex);
    g_window = Pic();
    g_ex = ex; g_ey = ey;
    g_window.size(320 + ex, 224 + ey);
    const int n = ex / 2;
    for (int y = 0; y < 224 + ey; y++) {
        const int sy = y < 165 ? y : y < 165 + ey ? 165 : y - ey;
        const int a = sy < 22 ? 60 : 146, b = sy < 22 ? 260 : 232;
        for (int x = 0; x < 320 + ex; x++)
            g_window.at(x, y) = g_console.at(x < a ? x : x < a + n ? a : x < b + n ? x - n : x < b + ex ? b : x - ex, sy);
    }
}

LookPlace look_backdrop(float scale, ImVec2 size, bool, float tabs_w)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    auto px = [&](float v) { return v * scale; };
    const float w = size.x / scale, h = size.y / scale;
    /* its screen is all of it but 73 columns and 60 rows: as large as leaves that 740x440, and past twice its size only
       where the Play page still fits without scrolling (560, with the small screens' share of the bezel) */
    const float s = whole(std::min({4.0f, w / 320, h / 224, (w - 740) / 73, (h - 440) / 60, std::max(2.0f, (h - 560) / 66)}), scale);
    const int ex = std::max(0, (int)ceilf(size.x / s) - 320), ey = std::max(0, (int)ceilf(size.y / s) - 224);
    console_for(ex, ey);
    dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 255));
    if (ImTextureID t = texture(g_window)) dl->AddImage(t, ImVec2(0, 0), ImVec2(g_window.w * s, g_window.h * s));

    LookPlace o = {};
    const float x0 = 37 * s, x1 = (284 + ex) * s, y0 = 22 * s, y1 = (186 + ey) * s;   /* its screen */
    o.tab_h = floorf(px(33));
    o.tabs = ImVec2(floorf(x0 + px(9)), floorf(y0 + px(6)));
    o.foot_l = floorf(x0 + px(9)); o.foot_r = floorf(x1 - px(10)); o.foot_h = px(38); o.foot_y = floorf(y1 - px(50));
    o.page = ImVec2(floorf(x0 + px(21)), floorf(y0 + px(58)));
    o.page_size = ImVec2(x1 - px(20) - o.page.x, o.foot_y - px(8) - o.page.y);
    o.left = ImVec2(55 * s + px(2), (197 + ey) * s + px(1));
    o.right = ImVec2((190 + ex / 2) * s, o.left.y);
    o.small = std::min(2.0f, floorf(1.5f * s) / scale);   /* those screens are 12 of the console's pixels high, a letter is 8 */
    const float lw = px(86), lh = lw * g_logo.h / g_logo.w, lx = floorf(x1 - px(12) - lw), ly = floorf(y0 + px(3));
    if (o.tabs.x + tabs_w + px(6) < lx)
        if (ImTextureID t = texture(g_logo)) {
            SDL_SetTextureScaleMode(g_logo.tex, SDL_ScaleModeLinear);   /* about half its size */
            dl->AddImage(t, ImVec2(lx, ly), ImVec2(lx + lw, ly + lh));
        }
    return o;
}

float look_text_w(const char *t, float size, float scale)
{
    size_t n = 0;
    while (t[n]) n++;
    return (float)n * 8 * whole(size, scale);
}

float look_text_h(float size, float scale) { return 8 * whole(size, scale); }

void look_text(ImDrawList *dl, ImVec2 at, const char *t, float size, float scale, ImU32 col)
{
    ImTextureID tex = texture(g_font);
    if (!tex) return;
    float s = whole(size, scale), x = floorf(at.x), y = floorf(at.y);
    for (; *t; t++, x += 8 * s) {
        int k = (*t >= 'a' && *t <= 'z' ? *t - 32 : *t) - 32;
        if (k <= 0 || k >= GLYPHS || !g_glyph[k]) continue;
        dl->AddImage(tex, ImVec2(x, y), ImVec2(x + 8 * s, y + 8 * s), ImVec2((float)k / GLYPHS, 0), ImVec2((float)(k + 1) / GLYPHS, 1), col);
    }
}
