/* sprite_check.cpp - what the VDP's per-line sprite limits left out of the picture (the option
 * unlimited_sprites; docs/NOTES.md "unlimited_sprites"). A diagnostic, off unless XMEN2_SPRITE_CHECK=1,
 * and only with one or two players (three or more use the renderer's sprite callback themselves).
 *
 * After each row's sprites are drawn, the renderer's sprite layer (which sprite, by link position,
 * owns each pixel) is compared with the row worked out here from the attribute table and the tiles
 * with no limit: the first opaque sprite in link order wins, and an x = 0 sprite after another one
 * masks the sprites that follow. It reads what was drawn, not whether the limits were on:
 *   over    rows the table puts over 20 sprites (16 in the 256-px mode) or over the screen's width in
 *           sprite pixels: the same with the option on or off
 *   lost    rows on which a pixel is not its sprite's; pieces (a sprite on a row) with such a pixel; the pixels
 *   stray   pixels drawn that no sprite in the table owns: 0, or this reading of the table is wrong
 *   masked  rows on which an x = 0 sprite masked another
 * stderr: "[sprites] frame N over O lost L pieces P pixels X stray S masked M" for each runner frame
 * with any, and the process's totals at its exit. tools/spritecheck.py adds them up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "video/genesis_vdp.h"
#include "video/genesis_machine.h"
}

#include "native.h"

namespace {

struct Count { uint64_t rows, over, lost, pieces, pixels, stray, masked; };
Count s_all, s_frame;
uint64_t s_frame_at, s_frames;

void frame_out(void)
{
    const Count &c = s_frame;
    if (c.over || c.lost || c.stray || c.masked)
        fprintf(stderr, "[sprites] frame %llu over %llu lost %llu pieces %llu pixels %llu stray %llu masked %llu\n",
                (unsigned long long)s_frame_at, (unsigned long long)c.over, (unsigned long long)c.lost,
                (unsigned long long)c.pieces, (unsigned long long)c.pixels, (unsigned long long)c.stray,
                (unsigned long long)c.masked);
    s_all.rows += c.rows; s_all.over += c.over; s_all.lost += c.lost; s_all.pieces += c.pieces;
    s_all.pixels += c.pixels; s_all.stray += c.stray; s_all.masked += c.masked;
    s_frame = Count();
}

void at_exit(void)
{
    frame_out();
    fprintf(stderr, "[sprites] total frames %llu rows %llu over %llu lost %llu pieces %llu pixels %llu stray %llu masked %llu\n",
            (unsigned long long)s_frames, (unsigned long long)s_all.rows, (unsigned long long)s_all.over,
            (unsigned long long)s_all.lost, (unsigned long long)s_all.pieces, (unsigned long long)s_all.pixels,
            (unsigned long long)s_all.stray, (unsigned long long)s_all.masked);
}

void check_row(void *, const GVDP *v, const GVDPSpriteLayer *l)
{
    if (v != &g_machine.vdp) return;   /* present.cpp's frames in between are copies, on other threads */
    if (machine_frame_no() != s_frame_at || !s_frames) {
        frame_out();
        s_frame_at = machine_frame_no();
        s_frames++;
    }
    s_frame.rows++;
    bool h40 = gvdp_screen_width(v) == 320, im2 = gvdp_interlace_double(v) != 0;
    bool shadow = (v->reg[12] & 0x08) != 0, wide_x = gvdp_signed_sprite_x() != 0;
    int slots = h40 ? 80 : 64, cell_h = im2 ? 16 : 8, tile_bytes = im2 ? 64 : 32;
    uint16_t base = (uint16_t)((v->reg[5] << 9) & (h40 ? 0xFC00 : 0xFE00));
    static uint8_t owner[GVDP_MAX_WIDTH], index[GVDP_MAX_WIDTH];   /* owner: 1 + link position, 0 none */
    memset(owner, 0, (size_t)l->total);
    int on_row = 0, width_sum = 0, idx = 0;
    bool real_x = false, mask = false, any_masked = false;
    for (int n = 0; n < slots; n++) {
        const uint8_t *c = &v->sat[idx * 8];   /* y, size and link: the VDP's own copy (machine.cpp sat_check) */
        int y = ((c[0] << 8 | c[1]) & (im2 ? 0x3FF : 0x1FF)) - (im2 ? 256 : 128);
        int w = ((c[2] >> 2) & 3) + 1, h = (c[2] & 3) + 1, dy = l->line - y;
        if (dy >= 0 && dy < h * cell_h) {
            const uint8_t *e = &v->vram[(uint16_t)(base + idx * 8)];
            int attr = e[4] << 8 | e[5], xw = e[6] << 8 | e[7];
            on_row++;
            width_sum += w * 8;
            bool x0 = wide_x ? xw == (int)GVDP_SPRITE_X_MASK : (xw & 0x1FF) == 0;
            if (!x0) real_x = true;
            else if (real_x) mask = true;
            if (mask) any_masked = true;
            int x = (wide_x ? (int)(int16_t)xw : (xw & 0x3FF)) - 128 + l->offset;
            int iy = attr & 0x1000 ? h * cell_h - 1 - dy : dy;
            for (int px = 0; px < w * 8 && !mask; px++) {
                int sx = x + px;
                if (sx < 0 || sx >= l->total || owner[sx]) continue;
                int ix = attr & 0x0800 ? w * 8 - 1 - px : px;
                int tile = ((attr & 0x7FF) + (ix >> 3) * h + iy / cell_h) & 0x7FF;
                uint8_t b = v->vram[(uint16_t)(tile * tile_bytes + (iy % cell_h) * 4 + ((ix & 7) >> 1))];
                int pen = ix & 1 ? b & 15 : b >> 4, pal = (attr >> 13) & 3;
                if (!pen || (shadow && pal == 3 && pen >= 14)) continue;   /* shadow/highlight operators own nothing */
                owner[sx] = (uint8_t)(n + 1);
                index[sx] = (uint8_t)(pal * 16 + pen);
            }
        }
        int link = c[3] & 0x7F;
        if (!link || link >= slots) break;
        idx = link;
    }
    if (on_row > (h40 ? 20 : 16) || width_sum > (h40 ? 320 : 256)) s_frame.over++;
    if (any_masked) s_frame.masked++;
    bool hit[81] = {};
    uint64_t lost = 0;
    for (int x = 0; x < l->total; x++) {
        bool right = owner[x] ? l->opaque[x] && l->order[x] == owner[x] - 1 && l->index[x] == index[x] : !l->opaque[x];
        if (right) continue;
        if (!owner[x]) { s_frame.stray++; continue; }
        lost++;
        if (!hit[owner[x]]) { hit[owner[x]] = true; s_frame.pieces++; }
    }
    s_frame.pixels += lost;
    if (lost) s_frame.lost++;
}

}   /* namespace */

void sprite_check_init(void)
{
    const char *e = getenv("XMEN2_SPRITE_CHECK");
    if (!e || strcmp(e, "1")) return;
    gvdp_set_host_sprites(check_row, nullptr);
    atexit(at_exit);
}
