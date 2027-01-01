/* host_sdl.h - the native runner's window, input and sound (host_sdl.cpp). */
#ifndef XMEN2_HOST_SDL_H
#define XMEN2_HOST_SDL_H

#include <stddef.h>
#include <string>
#include <stdint.h>

int  host_open(const char *title);           /* 0: no display */
void host_input(uint16_t pads[4]);           /* GPAD_* masks of players 1-4; quits on Esc / close */
void host_audio(uint64_t frame, bool mute, int how = 0);   /* the Z80 frame's sound, mixed, to the device (mute: not
                                                               heard; how: rewind_audio(), silence or backwards) */
void host_audio_silence(void);   /* rewind.cpp: one frame's length of silence to the device */
void host_audio_discard(void);   /* rewind.cpp: the sound queued for the device dropped (a load) */
void host_present_shift(double us);   /* rewind.cpp: the frame-numbered present clock moves by us (present_jump) */
void host_present(const uint32_t *fb, int stride, int w, int h);   /* the picture, then paced to NTSC */
void host_present_at(const uint32_t *fb, int stride, int w, int h, double t_us);   /* high_fps: the picture
                                                                                      at t_us on the present clock */
void host_slip(double us);   /* netplay: both present clocks move by us (the scheduler held a frame) */
/* pacing=display: the renderer presents on the display's refresh (vsync), each picture at a refresh
   of its own, the one nearest its time on the present clock (host_present_at's) */
bool host_vsync(void);       /* display pacing is on (a window, vsync, a known refresh period) */
int  host_refreshes(double t0_us, double t1_us, double *t_us, int max);   /* the refreshes in [t0, t1), on the
                                                                             present clock; how many */
double host_refresh_us(void);   /* the refresh period on the present clock (us) */
void host_present_refresh(const uint32_t *fb, int stride, int w, int h, double t_us);
void host_screenshot(const char *path, const uint32_t *fb, int stride, int w, int h);   /* BMP */
void screenshot_key(void);   /* screenshot.cpp: F12, the next frame's picture is kept */
void screenshot_frame(uint64_t frame, const uint32_t *fb, int stride, int w, int h);   /* ... that frame: a PNG, if F12 was pressed */
void        host_audio_hash_on(void);      /* --audio-hash: the mix hashed, FNV-1a 64 of its 16-bit samples as made */
std::string host_audio_hash_json(void);    /* , "audio": {...} for the counters line; "" when off */
int  host_touch_selftest(void);        /* XMEN2_TOUCH_SELFTEST: the on-screen buttons (touch.cpp); 0 = pass */
int  host_pad_selftest(void);   /* XMEN2_PAD_SELFTEST: the controllers' slots with virtual ones; 0 = pass */
void host_message(const char *text);   /* a message box (before or without the window) */
bool host_detach_lone_console(void);    /* played: close the console window a double-click opened (Windows);
                                           true when the log has nowhere to go (main.cpp: xmen2.log) */
void host_osd(const char *text);       /* a hotkey's message on the picture for 2 s (up to 47 characters) */
/* a notice of up to 3 lines at the bottom of the picture for ms (achievements.cpp's unlocks); queued
   behind the one showing. Lines too wide for the picture are cut; characters the font lacks show as ? */
void host_notice(const char *const *lines, int n, int ms);
void host_countdown(int seconds);      /* rewind.cpp: Continue's "Resuming in..." over the held picture (0: none) */
/* ... with an image at its left (ARGB, up to 64 x 64 game pixels): an achievement's badge */
void host_notice_image(const char *const *lines, int n, int ms, const uint32_t *argb, int iw, int ih);
/* XMEN2_CAPTURE_NOTICES (capture.cpp): the notices drawn into a headless run's capture (stride px), frame-timed */
void host_notice_into(uint32_t *buf, int stride, int w, int h);
void host_wait_screen(const char *const *lines, int n);   /* netplay, played: waiting for the others (one
                                                              frame; Esc or closing the window quits) */
bool host_pick_rom(char *path, size_t cap);   /* a file picker for the ROM; false: cancelled or none */
bool host_pick_shader(char *path, size_t cap);   /* ... for a shader preset (.slangp) */

#ifdef __ANDROID__
void host_perf_thread(void);   /* Android's performance hints: the calling thread works for the picture */
void host_perf_frame(void);    /* ... a frame was shown: how long its work took */
#endif

#endif /* XMEN2_HOST_SDL_H */
