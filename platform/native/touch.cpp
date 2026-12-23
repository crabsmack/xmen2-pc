/* touch.cpp - the on-screen game buttons (touch.h).
 *
 * Built on every system so the self-test (XMEN2_TOUCH_SELFTEST, host_sdl.cpp) runs on a PC, but only Android has
 * a touchscreen here (XMEN2_TOUCH=1: testing, as if there were one).
 *
 * Sizes are in millimetres where the screen says how large it is: a thumb is as big on a tablet as on a phone.
 * A screen under 68 mm high (every phone on its side) shrinks them to fit.
 */
#include "touch.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <vector>

#include "controls.h"
#include "host_game.h"
#include "native.h"
#include "osd_font.h"
#ifdef __ANDROID__
#include "android_host.h"
#endif

TouchSettings g_touch;

namespace {

bool s_loaded, s_have, s_keys, s_was_shown, s_menu;
uint16_t s_tapped;   /* pressed and let go between two polls */

/* ---- the layout --------------------------------------------------------------------------------- */

struct Spot { float x, y, rx, ry; };
Spot s_spot[TS_COUNT];
int s_w, s_h, s_size;      /* what the layout is for */
float s_dpi;
float s_mm;                /* a scaled millimetre, in pixels (the D-pad and A B C) */
const float PAD_REACH = 23, PAD_DEAD = 3, ABC_REACH = 8.6f, SMALL_REACH = 2;   /* mm: from a centre; past an edge */

bool near_spot(int s, float x, float y, float more)
{
    const Spot &p = s_spot[s];
    return fabsf(x - p.x) <= p.rx + more && fabsf(y - p.y) <= p.ry + more;
}

/* ---- the fingers -------------------------------------------------------------------------------- */

enum Role { R_NONE, R_PAD, R_ABC, R_START, R_REWIND };
struct Finger {
    SDL_TouchID dev;
    SDL_FingerID id;
    Role role;
    float x, y;
    bool seen;   /* a poll has read it */
};
std::vector<Finger> s_fingers;

/* the pad bits a finger presses where it is now: one of 8 directions from the D-pad's centre; A B C by
   reach, both of two neighbours in between, so one thumb can hold one and roll onto the next */
uint16_t bits(const Finger &f)
{
    if (f.role == R_START) return ctl_button_bit(CB_START);
    if (f.role == R_PAD) {
        float dx = f.x - s_spot[TS_PAD].x, dy = f.y - s_spot[TS_PAD].y;
        if (dx * dx + dy * dy < PAD_DEAD * PAD_DEAD * s_mm * s_mm) return 0;
        static const int dirs[8][2] = {{CB_RIGHT, -1}, {CB_RIGHT, CB_DOWN}, {CB_DOWN, -1}, {CB_LEFT, CB_DOWN},
                                       {CB_LEFT, -1}, {CB_LEFT, CB_UP}, {CB_UP, -1}, {CB_RIGHT, CB_UP}};
        int o = ((int)lroundf(atan2f(dy, dx) / 0.78539816f) + 8) % 8;
        return (uint16_t)(ctl_button_bit(dirs[o][0]) | (dirs[o][1] < 0 ? 0 : ctl_button_bit(dirs[o][1])));
    }
    uint16_t m = 0;
    if (f.role == R_ABC)
        for (int s = TS_A; s <= TS_C; s++) {
            float dx = f.x - s_spot[s].x, dy = f.y - s_spot[s].y, r = ABC_REACH * s_mm;
            if (dx * dx + dy * dy <= r * r) m |= ctl_button_bit(CB_A + (s - TS_A));
        }
    return m;
}

uint16_t held(void)
{
    uint16_t m = 0;
    for (const Finger &f : s_fingers) m |= bits(f);
    return m;
}

Role role_at(float x, float y)
{
    float more = SMALL_REACH * s_h / 68;
    if (near_spot(TS_START, x, y, more)) return R_START;
    if (rewind_on() && near_spot(TS_REWIND, x, y, more)) return R_REWIND;
    float dx = x - s_spot[TS_PAD].x, dy = y - s_spot[TS_PAD].y;
    if (dx * dx + dy * dy <= PAD_REACH * PAD_REACH * s_mm * s_mm) return R_PAD;
    return x > s_w / 2.0f ? R_ABC : R_NONE;   /* a thumb that lands beside A B C can slide onto them */
}

/* ---- the pictures ------------------------------------------------------------------------------- */

/* white shapes on a dark ground that reaches a little past them: seen on a bright and on a dark picture */
struct Px {
    float l = 0, a = 0;
    void over(float lum, float al)
    {
        float o = al + a * (1 - al);
        if (o > 0) l = (lum * al + l * a * (1 - al)) / o;
        a = o;
    }
};
float cover(float d) { return d <= -0.5f ? 1.0f : d >= 0.5f ? 0.0f : 0.5f - d; }   /* of a pixel at distance d from an edge */

struct Tex { SDL_Texture *t = nullptr; int w = 0, h = 0; };
enum { T_PAD, T_ARROW, T_A, T_B, T_C, T_START, T_REWIND, T_MENU, T_COUNT };
Tex s_tex[T_COUNT][2];     /* [1]: pressed */
SDL_Renderer *s_tex_ren;

Tex bake(SDL_Renderer *r, float hw, float hh, const std::function<Px(float, float)> &at)
{
    Tex t;
    t.w = 2 * (int)ceilf(hw + 3);
    t.h = 2 * (int)ceilf(hh + 3);
    std::vector<uint32_t> px((size_t)t.w * t.h);
    for (int y = 0; y < t.h; y++)
        for (int x = 0; x < t.w; x++) {
            Px p = at(x + 0.5f - t.w / 2.0f, y + 0.5f - t.h / 2.0f);
            uint32_t l = (uint32_t)lroundf(p.l * 255), a = (uint32_t)lroundf(p.a * 255);
            px[(size_t)y * t.w + x] = a << 24 | l << 16 | l << 8 | l;
        }
    t.t = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, t.w, t.h);
    if (!t.t) { fprintf(stderr, "[touch] texture: %s\n", SDL_GetError()); return t; }
    SDL_UpdateTexture(t.t, nullptr, px.data(), t.w * 4);
    SDL_SetTextureBlendMode(t.t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t.t, SDL_ScaleModeLinear);
    return t;
}

/* a triangle pointing up, w and h its half sizes: the distance from its edge */
float tri(float x, float y, float w, float h)
{
    float side = (fabsf(x) * 2 * h - (y + h) * w) / sqrtf(4 * h * h + w * w);
    return std::max(y - h, side);
}

bool dot(const char *text, int cx, int cy)   /* TEXT in the messages' 8x8 font: capitals, 7 rows high */
{
    return k_osd_font[(unsigned char)text[cx / 8] - 0x20][cy] >> (cx % 8) & 1;
}

/* ... k pixels a dot, centred by its ink (the letters stand at the left of their 8 columns) */
float text_cover(const char *text, int k, float x, float y)
{
    const int n = (int)strlen(text) * 8;
    int lo = n, hi = 0;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < 8; j++)
            if (dot(text, i, j)) { lo = std::min(lo, i); hi = std::max(hi, i + 1); }
    int cx = (int)floorf(x / k + (lo + hi) / 2.0f), cy = (int)floorf(y / k + 3.5f);
    return cx >= 0 && cy >= 0 && cx < n && cy < 8 && dot(text, cx, cy) ? 1.0f : 0.0f;
}

/* a button: a ring (hw = hh a circle, else a pill), its ground, its sign; pressed: lit, the sign dark */
Tex button(SDL_Renderer *r, float hw, float hh, bool on, const std::function<float(float, float)> &sign)
{
    const float ring = std::max(2.0f, s_h / 68.0f * 0.5f);
    return bake(r, hw, hh, [=](float x, float y) {
        float ax = std::max(0.0f, fabsf(x) - (hw - hh)), d = sqrtf(ax * ax + y * y) - hh;
        Px p;
        p.over(0, cover(d - 2) * 0.5f);
        if (on) p.over(1, cover(d) * 0.75f);
        p.over(1, cover(fabsf(d + ring / 2) - ring / 2));
        p.over(on ? 0.0f : 1.0f, sign(x, y));
        return p;
    });
}

void textures(SDL_Renderer *r)
{
    touch_draw_reset();
    s_tex_ren = r;
    auto letter = [](const char *t, float r_, float part) {
        int k = std::max(1, (int)lroundf(r_ * 2 * part / 8));
        return [t, k](float x, float y) { return text_cover(t, k, x, y); };
    };
    const float pr = s_spot[TS_PAD].rx;
    s_tex[T_PAD][0] = button(r, pr, pr, false, [](float, float) { return 0.0f; });
    const float aw = pr * 0.2f, ah = pr * 0.13f;
    for (int on = 0; on < 2; on++) {
        s_tex[T_ARROW][on] = bake(r, aw, aw, [=](float x, float y) {
            Px p;
            p.over(0, cover(tri(x, y, aw, ah) - 2) * 0.5f);
            p.over(1, cover(tri(x, y, aw, ah)));
            return p;
        });
        static const char *const abc[] = {"A", "B", "C"};
        for (int i = 0; i < 3; i++) {
            float br = s_spot[TS_A + i].rx;
            s_tex[T_A + i][on] = button(r, br, br, on != 0, letter(abc[i], br, 0.5f));
        }
        const Spot &st = s_spot[TS_START];
        s_tex[T_START][on] = button(r, st.rx, st.ry, on != 0, letter("START", st.rx, 0.15f));
        const float sr = s_spot[TS_REWIND].rx;
        s_tex[T_REWIND][on] = button(r, sr, sr, on != 0, [sr](float x, float y) {
            float w = sr * 0.34f, h = sr * 0.2f;   /* two triangles pointing left */
            return cover(std::min(tri(y, x + h * 1.1f, w, h), tri(y, x - h * 0.9f, w, h)));
        });
        const float mr = s_spot[TS_MENU].rx;
        s_tex[T_MENU][on] = button(r, mr, mr, on != 0, [mr](float x, float y) {
            float d = 1e9f;
            for (int i = -1; i <= 1; i++) d = std::min(d, fabsf(y - i * mr * 0.32f) - mr * 0.07f);
            return cover(std::max(d, fabsf(x) - mr * 0.42f));
        });
    }
}

void put(SDL_Renderer *r, const Tex &t, float x, float y, double angle, float opacity)
{
    if (!t.t) return;
    SDL_FRect at = {x - t.w / 2.0f, y - t.h / 2.0f, (float)t.w, (float)t.h};
    SDL_SetTextureAlphaMod(t.t, (Uint8)lroundf(std::min(1.0f, opacity) * 255));
    SDL_RenderCopyExF(r, t.t, nullptr, &at, angle, nullptr, SDL_FLIP_NONE);
}

const char *const k_show[] = {"auto", "on", "off"};

}   // namespace

/* ---- settings ----------------------------------------------------------------------------------- */

void touch_load(void)
{
    if (s_loaded) return;
    s_loaded = true;
#ifdef __ANDROID__
    s_have = android_has_touch();
#endif
    if (const char *t = getenv("XMEN2_TOUCH")) s_have = *t == '1';
    std::string v = options_ini_get("touch", "show", "auto");
    g_touch.show = v == "on" ? TOUCH_ON : v == "off" ? TOUCH_OFF : TOUCH_AUTO;
    auto num = [](const char *k, int def, int lo, int hi) {
        int n = atoi(options_ini_get("touch", k, std::to_string(def)).c_str());
        return n < lo ? lo : n > hi ? hi : n;
    };
    TouchSettings d;
    g_touch.size = num("size", d.size, TOUCH_SIZE_MIN, TOUCH_SIZE_MAX);
    g_touch.opacity = num("opacity", d.opacity, TOUCH_OPACITY_MIN, TOUCH_OPACITY_MAX);
}

bool touch_save(void)
{
    if (!s_have) return true;   /* nothing of it to keep, and a PC's ini file stays as it was */
    return options_ini_write("touch", {{"show", k_show[g_touch.show]}, {"size", std::to_string(g_touch.size)},
                                       {"opacity", std::to_string(g_touch.opacity)}},
                             "the on-screen buttons; show = auto: while player 1 has no controller; or on, off");
}

bool touch_available(void) { return s_have; }

bool touch_shown(void)
{
    if (!s_have || g_touch.show == TOUCH_OFF) return false;
    return g_touch.show == TOUCH_ON || (!controls_player_pad(0) && !s_keys);
}

std::string touch_state(void)
{
    if (!s_have) return "no touchscreen";
    if (g_touch.show != TOUCH_AUTO) return touch_shown() ? "shown" : "hidden";
    if (controls_player_pad(0)) return "hidden: " + controls_device_label(0);
    return s_keys ? "hidden: keyboard" : "shown: no controller";
}

/* ---- input -------------------------------------------------------------------------------------- */

void touch_layout(int w, int h, float dpi)
{
    if (w <= 0 || h <= 0 || (w == s_w && h == s_h && dpi == s_dpi && g_touch.size == s_size)) return;
    s_w = w;
    s_h = h;
    s_dpi = dpi;
    s_size = g_touch.size;
    float mm = h / 68.0f;
    if (dpi > 0) mm = std::min(mm, dpi / 25.4f);
    /* the D-pad and A B C grow with `size`, as far as a narrow screen lets them; the small ones stay */
    const float k = std::min(g_touch.size / 100.0f, (w / mm - 3) / 83), u = mm * k;
    s_mm = u;
    /* above the game's display in that corner, as far as the menu's button lets it */
    float pad_y = std::min(h - 21 * u, std::max(h * (1 - HOST_HUD_LEFT) - 15 * u, 14.5f * mm + 15 * u));
    s_spot[TS_PAD] = {21 * u, pad_y, 15 * u, 15 * u};
    s_spot[TS_A] = {w - 40.5f * u, h - 11.5f * u, 6.5f * u, 6.5f * u};
    s_spot[TS_B] = {w - 26 * u, h - 16.5f * u, 6.5f * u, 6.5f * u};
    s_spot[TS_C] = {w - 11.5f * u, h - 22 * u, 6.5f * u, 6.5f * u};
    s_spot[TS_START] = {w - 9.5f * mm, 8 * mm, 7 * mm, 3.6f * mm};
    s_spot[TS_REWIND] = {w - 8.5f * mm, 19 * mm, 5 * mm, 5 * mm};
    s_spot[TS_MENU] = {8.5f * mm, 9 * mm, 5 * mm, 5 * mm};
    touch_release();
    s_tex_ren = nullptr;   /* drawn anew at this size */
}

void touch_spot(int spot, float *x, float *y, float *rx, float *ry)
{
    const Spot &p = s_spot[spot];
    *x = p.x; *y = p.y; *rx = p.rx; *ry = p.ry;
}

void touch_event(const SDL_Event &e)
{
    if (!s_have) return;
    if (e.type == SDL_KEYDOWN) {   /* auto: a keyboard played with hides them, the next touch brings them back */
        for (int b = 0; b < CB_COUNT; b++)
            for (int s = 0; s < CTL_SLOTS; s++)
                if (g_controls[0].key[b][s] && g_controls[0].key[b][s] == e.key.keysym.scancode) s_keys = true;
        return;
    }
    if (e.type != SDL_FINGERDOWN && e.type != SDL_FINGERMOTION && e.type != SDL_FINGERUP) return;
    if (e.type == SDL_FINGERDOWN && s_keys) { s_keys = false; return; }
    if (!touch_shown() || !s_w) return;
    float x = e.tfinger.x * s_w, y = e.tfinger.y * s_h;
    auto it = std::find_if(s_fingers.begin(), s_fingers.end(),
                           [&](const Finger &f) { return f.dev == e.tfinger.touchId && f.id == e.tfinger.fingerId; });
    if (e.type == SDL_FINGERDOWN) {
        if (it != s_fingers.end()) s_fingers.erase(it);
        if (near_spot(TS_MENU, x, y, SMALL_REACH * s_h / 68)) { s_menu = true; return; }
        Role role = role_at(x, y);
        if (role == R_PAD)   /* one thumb steers: the newest */
            for (Finger &f : s_fingers)
                if (f.role == R_PAD) f.role = R_NONE;
        s_fingers.push_back({e.tfinger.touchId, e.tfinger.fingerId, role, x, y, false});
    } else if (it != s_fingers.end()) {
        if (e.type == SDL_FINGERMOTION) { it->x = x; it->y = y; return; }
        if (!it->seen) s_tapped |= bits(*it);
        s_fingers.erase(it);
    }
}

void touch_update(void)
{
    bool now = touch_shown();
    if (now == s_was_shown) return;
    s_was_shown = now;
    touch_release();
    fprintf(stderr, "[touch] buttons %s\n", touch_state().c_str());
#ifdef __ANDROID__
    android_touch_edges(now);
#endif
}

uint16_t touch_mask(void)
{
    uint16_t now = held(), m = now | s_tapped;
    s_tapped = 0;
    for (Finger &f : s_fingers) f.seen = true;
    /* never both ways at once, which no pad can do */
    for (auto ax : {std::make_pair(CB_LEFT, CB_RIGHT), std::make_pair(CB_UP, CB_DOWN)}) {
        uint16_t both = ctl_button_bit(ax.first) | ctl_button_bit(ax.second);
        if ((m & both) == both) m = (uint16_t)((m & ~both) | (now & both));
    }
    return m;
}

bool touch_rewind_held(void)
{
    for (const Finger &f : s_fingers)
        if (f.role == R_REWIND) return true;
    return false;
}

bool touch_take_menu(void)
{
    bool m = s_menu;
    s_menu = false;
    return m;
}

void touch_release(void)
{
    s_fingers.clear();
    s_tapped = 0;
    s_menu = false;
}

/* ---- drawing ------------------------------------------------------------------------------------ */

void touch_draw_reset(void)
{
    for (auto &pair : s_tex)
        for (Tex &t : pair) {
            if (t.t) SDL_DestroyTexture(t.t);
            t = Tex();
        }
    s_tex_ren = nullptr;
}

void touch_draw(SDL_Renderer *r, bool preview)
{
    if (!s_have || !(preview || touch_shown())) return;
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(r, &w, &h) != 0 || w <= 0 || h <= 0) return;
    static float dpi = -1;
    if (dpi < 0 && SDL_GetDisplayDPI(0, &dpi, nullptr, nullptr) != 0) dpi = 0;
    touch_layout(w, h, dpi);
    if (s_tex_ren != r) textures(r);
    const float op = g_touch.opacity / 100.0f, lit = std::min(1.0f, op + 0.35f);
    const uint16_t m = held();
    auto on = [&](int b) { return (m & ctl_button_bit(b)) != 0; };
    const Spot &p = s_spot[TS_PAD];
    put(r, s_tex[T_PAD][0], p.x, p.y, 0, op);
    static const struct { int b; float x, y; double angle; } arrows[] = {
        {CB_UP, 0, -1, 0}, {CB_RIGHT, 1, 0, 90}, {CB_DOWN, 0, 1, 180}, {CB_LEFT, -1, 0, 270}};
    for (const auto &a : arrows)
        put(r, s_tex[T_ARROW][on(a.b)], p.x + a.x * p.rx * 0.68f, p.y + a.y * p.rx * 0.68f, a.angle, on(a.b) ? 1.0f : op);
    for (int i = 0; i < 3; i++)
        put(r, s_tex[T_A + i][on(CB_A + i)], s_spot[TS_A + i].x, s_spot[TS_A + i].y, 0, on(CB_A + i) ? lit : op);
    put(r, s_tex[T_START][on(CB_START)], s_spot[TS_START].x, s_spot[TS_START].y, 0, on(CB_START) ? lit : op);
    if (preview || rewind_on()) {
        bool rw = touch_rewind_held();
        put(r, s_tex[T_REWIND][rw], s_spot[TS_REWIND].x, s_spot[TS_REWIND].y, 0, rw ? lit : op);
    }
    put(r, s_tex[T_MENU][0], s_spot[TS_MENU].x, s_spot[TS_MENU].y, 0, op);
}
