/* touch.h - the on-screen game buttons (touch.cpp): a D-pad, A B C, Start, Rewind and the menu's button, drawn
 * over the picture on a touchscreen. They make the pad bits a controller makes, so the game, recordings and
 * online play know nothing of them.
 *
 * xmen2.ini [touch]: show = auto | on | off, size (%), opacity (%). auto: shown while player 1 has no
 * controller, so a phone has them, a handheld with built-in controls doesn't, and a controller connected or
 * lost while playing hides or shows them.
 */
#pragma once

#include <SDL.h>
#include <stdint.h>
#include <string>

enum TouchShow { TOUCH_AUTO, TOUCH_ON, TOUCH_OFF };
enum { TOUCH_SIZE_MIN = 60, TOUCH_SIZE_MAX = 140, TOUCH_OPACITY_MIN = 15, TOUCH_OPACITY_MAX = 100 };
struct TouchSettings {
    int show = TOUCH_AUTO;
    int size = 100;     /* % of the usual size */
    int opacity = 55;   /* % */
};
extern TouchSettings g_touch;

void touch_load(void);            /* xmen2.ini's [touch], and whether there is a touchscreen (once) */
bool touch_save(void);
bool touch_available(void);       /* a touchscreen */
bool touch_shown(void);           /* the buttons are up now */
std::string touch_state(void);    /* "shown: no controller" / "hidden: Xbox Controller" */

void     touch_event(const SDL_Event &e);
void     touch_update(void);      /* once a poll, after its events: shown or hidden since the last one */
uint16_t touch_mask(void);        /* player 1's GPAD_* bits; a tap shorter than a poll counts for one */
bool     touch_rewind_held(void);
bool     touch_take_menu(void);   /* the menu's button was pressed since the last call */
void     touch_release(void);     /* every finger let go (the menu, the app hidden) */

void touch_draw(SDL_Renderer *r, bool preview);   /* over the picture; preview: the launcher's, shown or not */
void touch_draw_reset(void);      /* before the renderer goes: its textures */

/* the layout, for the self-test (host_sdl.cpp): a screen of w x h pixels at dpi (0: unknown) */
enum TouchSpot { TS_PAD, TS_A, TS_B, TS_C, TS_START, TS_REWIND, TS_MENU, TS_COUNT };
void touch_layout(int w, int h, float dpi);
void touch_spot(int spot, float *x, float *y, float *rx, float *ry);   /* its centre and half sizes, in pixels */
