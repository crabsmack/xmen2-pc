/* launcher_look.h -- the launcher in the game's own art (docs/NOTES.md "The launcher's look").
 *
 * The pictures are unpacked from the player's ROM while the launcher runs: nothing of the game is in the
 * program or its package. Without a verified ROM (or if anything in it fails to unpack) the launcher keeps
 * its plain theme. */
#ifndef LAUNCHER_LOOK_H
#define LAUNCHER_LOOK_H

#include <cstdint>
#include <string>
#include <vector>

#include <SDL.h>

#include "imgui.h"

/* the look on, from a verified ROM's bytes; false (and off) when a picture can't be unpacked */
bool look_load(SDL_Renderer *r, const std::vector<uint8_t> &rom);
void look_off(void);
bool look_on(void);
void look_lost(void);       /* the renderer lost its textures (Android): made again at the next frame */
uint32_t look_crc(void);    /* of every unpacked picture: what tools/launcher_check.py compares */

/* where the page's parts go this frame, in the window's own pixels */
struct LookPlace {
    ImVec2 tabs;            /* the first tab's top left */
    float tab_h;
    ImVec2 page, page_size;
    float foot_l, foot_r, foot_y, foot_h;   /* the check box's left, PLAY's right, the buttons' top and height */
    ImVec2 left, right;     /* the text on the console's two small screens */
    float small;            /* and its size (look_text's) */
};

/* the backdrop, drawn into the current window before anything else; `scale` is the display's */
LookPlace look_backdrop(float scale, ImVec2 size, bool play_page, float tabs_w);

/* the game's lettering (capitals, digits and some signs; anything else is a gap), SIZE times its 8x8, in whole
   screen pixels */
float look_text_w(const char *t, float size, float scale);
float look_text_h(float size, float scale);
void look_text(ImDrawList *dl, ImVec2 at, const char *t, float size, float scale, ImU32 colour);

#endif
