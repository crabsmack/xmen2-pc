/* diag.h - what a played run's log says about the machine and the run (diag.cpp; NOTES "Diagnostics").
   Played runs only (host_open): headless and harness runs print and count nothing new. */
#ifndef XMEN2_DIAG_H
#define XMEN2_DIAG_H

#include <stdint.h>
#include <string>

bool diag_log_to_file(const std::string &path);   /* stderr to PATH from here on (the last one's kept as .prev),
                                                     or to the user's app-data folder when PATH can't be written */
void diag_open(void *sdl_window, void *sdl_renderer, int audio_ok);   /* host_open: the header lines */
bool diag_active(void);
void diag_event(const char *fmt, ...);        /* "[event] T s, frame F: ..." (capped) */
void diag_frame_begin(uint64_t frame);        /* plat_frame_end, before the picture: the frame's logic is done */
void diag_frame_end(void);                    /* ... after it was shown and paced */
void diag_draw_us(double us);                 /* host_sdl draw(): drawing and SDL_RenderPresent */
void diag_skipped(void);                       /* a picture left out: drawing holds the game back */
void diag_wait_over_us(double us);            /* a pacing wait that woke late, by how much */
void diag_hold_us(double us);                 /* netplay, Continue's countdown: a held frame (not the machine's lateness) */
void diag_hold_all(void);                     /* the frame in progress is a wait (netplay's wait screen) */
void diag_sdl_event(const void *sdl_event);   /* host_sdl's event loops: window, device and display events */
void diag_window(const char *why);            /* the window's size, mode and display, as an event */
std::string diag_counters_json(void);         /* the counters line's "host" */
void diag_crash_note(void);                   /* crash_report.cpp: the log's last line after a crash's stack */
std::string diag_played(void);                /* "123.4 s, frame 7380, screen SiberiaB1" */
std::string diag_build(void);                 /* build.txt's line ("v1.7.0 <sha>"), or "dev build (no build.txt)" */
std::string diag_os(void);                    /* "Windows 10.0.26100", "Ubuntu 24.04.1 LTS, Linux 6.8 x86_64" */

#endif
