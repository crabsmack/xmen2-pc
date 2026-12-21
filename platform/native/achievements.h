/* achievements.h - RetroAchievements in casual mode (achievements.cpp; NOTES "Achievements") */
#ifndef XMEN2_ACHIEVEMENTS_H
#define XMEN2_ACHIEVEMENTS_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

/* main.cpp load_rom: the cartridge, for its RetroAchievements hash (MD5 of the file) */
void achievements_rom(const uint8_t *rom, size_t n);
/* main.cpp, played runs: signs in with xmen2.ini's [achievements] and loads the game's set. Off when
   not signed in or `enabled = 0`; headless runs only with XMEN2_RA_FAKE (the test server) */
void achievements_init(bool played);
bool achievements_on(void);
/* plat_frame_end, every frame shown (not a rollback's replay): the conditions read this frame's RAM.
   Online, the frame's RAM is kept under its tick and read once every seat has confirmed that tick */
void achievements_frame(uint64_t frame);
/* Online (netplay.cpp; nothing unless signed in). The conditions see only the timeline every seat has
   confirmed: begin, once the session is up; replay_frame, plat_frame_end of a rollback's replayed frame
   (kept like a shown one); net_tick, before each run of a tick (live or replayed), with the pads it runs
   with: a later run of a tick replaces what was kept from it on; net_confirmed, when every tick before
   `through` is confirmed: their frames are read, in order; net_end, at exit: the summary line */
void achievements_net_begin(void);
void achievements_replay_frame(uint64_t frame);
void achievements_net_tick(uint32_t tick, const uint16_t rows[4]);
void achievements_net_confirmed(uint32_t through);
void achievements_net_end(void);
/* rewind.cpp: the conditions' progress with a quick save or a rewind frame, and back (empty: none) */
void achievements_progress(std::vector<uint8_t> &out);
void achievements_restore(const std::vector<uint8_t> &in);
std::string achievements_counters_json(void);   /* the counters line's "achievements" (when on) */

/* The launcher's Achievements tab: signs in with a password (blocking, a request to RetroAchievements:
   run it off the UI thread); the name and token to keep, or false and why. Writes nothing */
struct AchSignIn { std::string user, display_name, token, error; };
bool achievements_sign_in(const std::string &user, const std::string &password, AchSignIn *out);
/* ... then (the UI thread) [achievements] keeps the name and the token, never the password */
bool achievements_remember(const AchSignIn &in);
void achievements_sign_out(void);
/* xmen2.ini's [achievements]: the name signed in ("" if none), and whether they are on */
std::string achievements_signed_in_user(void);
bool achievements_enabled_ini(void);
void achievements_set_enabled_ini(bool on);
std::string achievements_user_agent(void);   /* "xmen2-pc/1.7.0 (Windows 11) rcheevos/12.5" */
/* XMEN2_HTTP_SELFTEST=URL: one GET through this system's HTTPS (http.cpp) with our User-Agent; 0 if answered */
int achievements_http_selftest(const char *url);

#endif
