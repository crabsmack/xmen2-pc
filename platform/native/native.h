/* native.h - inside the native runner (phase 5 P6): how its machine (machine.cpp), its host side
 * (main.cpp) and the game's memory layer (game/runtime/native_rt.cpp) talk. C linkage. */
#ifndef XMEN2_NATIVE_H
#define XMEN2_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#include "xmen2_options.h"

#ifdef __cplusplus
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
void        options_init(int *argc, char **argv);   /* options.cpp: --options, xmen2.ini */
void        options_toggle_high_fps(void);          /* played: F9 */
void        options_toggle_widescreen(void);        /* played: F10 (from the next screen) */
void        options_set_widescreen(int on);
std::string options_aspect_name(int margin);            /* ws_margin -> "16:9" */
int         options_auto_margin(int w, int h);          /* widescreen=auto's on a w x h display, 0 = 4:3 */
std::vector<std::string> options_shared(bool brief);    /* what the host's settings change for every player, in words */
void        options_settle_old_gameplay(bool wide);   /* an old file's widescreen_gameplay=1 with auto: the display is known */
std::string options_user_dir(void);               /* the user's app-data folder for this program, "" if none */
void        options_set_first_scene(int scene);     /* --scene N: a new game starts there */
int         options_first_scene(void);              /* -1: none */
std::string options_exe_dir(void);                  /* the runner's folder (xmen2.ini's) */
std::string options_shader_preset(void);            /* shader_preset as given ("" = none; shader.cpp) */
enum { SCALE_SHARP_BILINEAR, SCALE_INTEGER, SCALE_NEAREST };   /* scaling's values, in the table's order */
int         options_scaling(void);                  /* SCALE_* (host_sdl.cpp draw) */
void        options_toggle_scaling(void);           /* played: F4, the next of the three */
void        options_detect_display(int w, int h, int hz, bool aspect);   /* high_fps/widescreen auto (host_sdl.cpp) */
bool        options_high_fps_auto(void);            /* high_fps is auto (a display change looks again) */
void        options_set_played(void);               /* a played run: full_rate_2p=auto and unlimited_sprites=auto are on (main.cpp) */
std::string options_ini_rom(void);                  /* xmen2.ini's [rom] path ("" if none) */
bool        options_remember_rom(const std::string &path);   /* writes it there; false if it can't */
/* the launcher's view of the table and of xmen2.ini (launcher.cpp) */
int         options_count(void);
const char *options_name(int i);
const char *options_what(int i);
std::vector<std::string> options_values(int i);     /* the listed values, the default first */
std::string options_get(int i);
bool        options_set(int i, const std::string &v);   /* false: not one of its values (nothing changes) */
bool        options_presentation_only(int i);       /* picture or sound only: each seat's own online */
bool        options_save(void);                     /* xmen2.ini [options]: the values not at their defaults */
std::string options_ini_get(const char *section, const char *key, const std::string &def);
bool        options_ini_write(const char *section, const std::vector<std::pair<std::string, std::string>> &kv,
                              const char *comment);  /* replaces [section] (no kv: removes it) */
/* launcher.cpp: the start window (played, no ROM on the command line, or --launcher) */
struct LaunchPlan {
    std::string rom;                     /* the ROM to play (checked) */
    std::vector<std::string> netplay;    /* --netplay ... arguments, empty for a game on this PC */
    int slot = 0;                        /* Continue: the quick save slot to go on from, 0: a new game */
};
bool        launcher_run(const std::string &rom, LaunchPlan *plan);   /* false: the player quit */
/* the launcher's look for the Android app's in-game menu (host_sdl.cpp menu_open) */
struct SDL_Window;
struct SDL_Renderer;
union SDL_Event;
float       launcher_ui_scale(int w, int h);        /* the one size: about 600 lines of the layout high */
void        launcher_ui_begin(SDL_Window *win, SDL_Renderer *r, float scale);
void        launcher_ui_event(const SDL_Event &e);
void        launcher_ui_touch(void);                /* after NewFrame: a finger's drag scrolls */
void        launcher_ui_end(void);
int         rewind_slot(bool *used);                /* the quick save slot chosen now, 1-based, and whether it holds a save */
void        rewind_slot_next(void);                 /* the next one, at once */
std::string rom_check_path(const char *path, std::vector<uint8_t> *out = nullptr);   /* main.cpp: "" if PATH is the game (its bytes in *out), else why not */
std::string options_game_text(void);                /* netplay (R10): the game-changing options, k=v,... */
std::string options_replay_look(const std::string &game);   /* the picture's and sound's a replay takes, less those in `game` */
std::string capture_record_options(void);           /* capture.cpp: the game-changing options as the run began */
bool        capture_record_write(const std::string &path);   /* ... every frame's inputs so far to a file */
void        crash_report_install(bool played);      /* crash_report.cpp: what a stop leaves */
bool        options_adopt_game(const std::string &text);   /* a guest takes the host's */
/* netplay.cpp (phase 7 R1): rollback netplay of the release runner */
bool        netplay_arg(int argc, char **argv, int *i);      /* --netplay ... options; true when it took one */
bool        netplay_enabled(void);
void        netplay_run(uint64_t frames);           /* never returns: the netplay loop (frames: 0 = played) */
void        netplay_print_json(void);               /* --netplay --json */
int         ws_wanted(void);                        /* widescreen.cpp: the view now, or asked for from the next screen */
int         ws_request_toggle(void);                /* widescreen.cpp: the view it goes to, 1 = the wide one */
int         ws_canvas_width(void);                  /* widescreen.cpp: the wide picture's width in px */
void        ws_checks(int on);                      /* widescreen.cpp: the terrain and sprite checks (off when played) */
void        present_reset(void);                    /* present.cpp: high_fps turned on again */
void        present_jump(uint64_t from, uint64_t to);   /* present.cpp: a played run loaded frame `to`'s state at `from` */
/* rewind.cpp: quick saves and rewind in a played run (F5-F7, Backspace) */
void        rewind_init(bool played);               /* after the sections are registered; on in a played run */
bool        rewind_on(void);
void        rewind_at_sync(void);                   /* main.cpp plat_at_sync */
bool        rewind_pads(uint16_t pads[4]);          /* a rewind's replayed frame: its own pads (true) */
bool        rewind_replaying(void);                 /* the frame running is a rewind step's (shown again) */
enum { REWIND_AUDIO_FORWARD, REWIND_AUDIO_SILENT, REWIND_AUDIO_REVERSED };
int         rewind_audio(void);                     /* host_audio: the frame's sound as played, silent, or backwards */
void        rewind_key_save(void);
void        rewind_key_load(void);
void        rewind_key_slot(void);
void        rewind_key_held(bool held);
void        rewind_disk_init(void);                 /* the slots' files (diskstate.cpp); after machine_start, before the first frame */
void        rewind_continue(int slot);              /* the launcher's Continue, --continue: that slot (0: the newest) loaded at the start */
std::string rewind_counters_json(void);
int         rewind_selftest(void);                  /* XMEN2_REWIND_SELFTEST: the encoding; 0 = pass */
void        main_frame_pads(uint16_t pads[4]);      /* main.cpp: the pads the last frame ran with */
void        main_hold_picture(void);                /* main.cpp: the picture again for a frame, the game waiting */
void        present_repeat(void);                   /* present.cpp: a played frame-tick V-int's period */
std::string options_effective_json(void);           /* {"opt": "value", ...} */
std::string ws_counters_json(void);                 /* widescreen.cpp: the `ws` counters */
const char *ws_screen_now(void);                    /* widescreen.cpp: the running screen's name */
/* present.cpp (phase 6 R4): the present clock and log, high_fps's in-between frames */
void        present_init(const char *log_path);
bool        present_logging(void);
void        present_scan(FILE *f, uint64_t flip);   /* --flip-scan: a flipped pass's rows (null: the log's) */
void        present_scan_first(uint64_t len);       /* --flip-scan-first: stop at the first flip that shows */
FILE       *present_log_file(FILE *f);              /* --branch-plan: swap the present log (the old one returned) */
void        present_branch_save(void);              /* --branch-plan: this file's frame-to-frame state, kept */
void        present_branch_restore(void);           /* ... and put back when the branch ends */
void        ws_branch(int save);                    /* --branch-plan: widescreen.cpp's counter strings, kept (1) / put back (0) */
uint64_t    present_scan_found(void);               /* that flip's frame, or 0 */
bool        present_whole(uint64_t k, const uint32_t *fb, int stride, int w, int h, bool interactive);
void        present_after_render(uint64_t k, bool interactive, int stride);
void        present_sat_selftest(void);   /* --sat-selftest: the frames in between skip the sprite table copy */
std::string present_counters_json(void);
void        present_render_us_write(const char *path);   /* XMEN2_RENDER_US: the render times, uint32 each */
#include <vector>
/* --state-at / --state-load (main.cpp "State files"): host state outside the savestate, as bytes */
void        present_state_save(std::vector<uint8_t> &out);       /* present_branch_save's, for another process */
bool        present_state_load(const uint8_t *p, size_t n);
void        ws_strings(std::string s[3], int get);                /* widescreen.cpp's counter strings, got (1) / set (0) */
void        capture_state_save(std::vector<uint8_t> &out);       /* capture.cpp: the songs' classes so far */
bool        capture_state_load(const uint8_t *p, size_t n);
/* diskstate.cpp, rewind.cpp: the same for a quick save, with what the music filter remembers of each channel; the
   recording of the inputs as it stands, or its first frames; and one put in its place */
void        capture_songs_save(std::vector<uint8_t> &out);
bool        capture_songs_load(const uint8_t *p, size_t n);
void        capture_timeline_save(std::vector<uint8_t> &out, uint64_t frames);
void        capture_timeline_load(const std::vector<uint8_t> &in, const char *why_not);   /* why_not: it can't be replayed from power-on */
std::string capture_record_gap(void);                            /* why this run's inputs can't be replayed, "" when they can */
struct WsView { int on, margin; };
WsView      ws_view_wanted(void);                                /* widescreen.cpp: the view the player has, or asked for */
void        ws_view_from_save(const WsView &mine);               /* an earlier run's save loaded: its view to the screen's end, then `mine` */
int         ws_state_check(const uint8_t *src);                  /* their part of a saved "platform" section */
int         players_state_check(const uint8_t *src);
void        players_video_sync(void);                            /* g_opt.players as a state or a load set it */
void        options_from_state(void);                            /* options.cpp: the table's text as a loaded state has g_opt */
void        ws_digest_fields(std::vector<uint8_t> *out);   /* widescreen.cpp: its part of the canonical digest */
/* players.cpp (phase 7: four players on the platform side, the mp counters) */
void        players_spr_owner(const void *owner, int idx);
void        players_spr_dropped(int n);
void        players_sync_row(void);
void        players_state_init(void);
int         players_p34_running(void);
bool        players_p34_tables_shown(void);   /* players 3-4's sprite tables are drawn this frame */
void        present_p34_enter(int k);         /* present.cpp: a player 3-4's code starts (k) or ends (0) */
std::string players_counters_json(void);
bool        players_vram_write(uint16_t a, uint16_t w);   /* a player 3-4's VRAM port write, into its tiles */
void        players_video_init(void);
void        players_frame_setup(void);   /* before a frame is rendered: VRAM's sprite chain ended at 80 */
void        players_frame_restore(void);
void        players_frame_setup_copy(struct GVDP *v);   /* the same on a copy of the VDP (present.cpp's workers) */
void        players_render_tables(const uint8_t *tables);   /* this thread draws the region's sprite tables from this
                                                               copy of [P34_TABLES_LO, P34_TABLES_HI) (null: the region) */
#define P34_TABLES_LO 0x0400u   /* players 3-4's tables, then the main table's 160 slots (present.cpp rg_off) */
#define P34_TABLES_HI 0x1804u   /* ... and the batches that place them among it (g_P34SprBatch) */
/* sound2.cpp (phase 7 R9: the second sound machine, players 3-4's music parts; music_voices' two) */
void        snd2_digest_fields(std::vector<uint8_t> *out);
std::string snd2_counters_json(void);
std::string sound_counters_json(void);     /* every machine's key-ons and stolen voices by song */
extern "C" {
#endif

extern uint8_t g_rom[0x400000];   /* the user's ROM, read at start (main.cpp; R2) */

/* the game's memory (native_rt.cpp) */
void     xm_native_mem_init(void);
uint8_t  xm_ram_peek8(uint32_t off);     /* the work-RAM byte at $FF0000 + off as the 68000 sees it */
void     xm_ram_image(uint8_t *out);     /* all 64 KB as the 68000 sees them (the export) */
uint32_t xm_frame_mark(void);            /* the stack region's mark (xmen2_mem.h xm::frame_*) */
void     xm_frame_set(uint32_t mark);
uint32_t xm_d0_get(void);                /* d0 of stored-pointer calls (bridge.py call_native) */
void     xm_d0_set(uint32_t v);

/* the game (main.cpp, over the bridge's C-visible names) */
void xm_entry_point(void);               /* EntryPoint: the reset vector; never returns */
void xm_vint_handler(void);              /* Irq_VBlankVector: the level-6 vector */

/* the machine (machine.cpp) */
void     machine_power_on(void);         /* power-on, then runner frame 1 begins */
void     machine_run(void);              /* the game on its fiber, the host between its sync points; never returns */
void     machine_start(void);            /* the game's fiber, made (netplay runs the ticks itself) */
void     machine_loop(void);             /* tick after tick from where the game is (machine_run's loop); never returns */
void     machine_set_render(int on);     /* 0: ticks render no frame (a rollback's replay) */
void     machine_render_off(void);       /* --no-render: no tick renders a frame (traces without a picture) */
void     machine_pixels_off(void);       /* --no-pixels: the run as asked, its pictures not drawn (a state producer) */
int      machine_pixels(void);           /* 0 with --no-pixels: every picture hash is 0 */
uint16_t machine_peek16(uint32_t a);     /* a word of the 68000 bus (ROM, work RAM, players 3-4's region) */
void     machine_tick(void);             /* the host: one more runner frame, to the game's next sync point */
void     machine_state_init(void);       /* register the snapshot's sections (state.cpp) */
int      machine_frame_loop(void);       /* the game is at the end of a stage's frame (diskstate.cpp) */
uint32_t machine_stack_mark(void);       /* the 68000's stack pointer there */
int      chip_events_scrub(uint8_t *p, size_t left, size_t *used);   /* a saved event list's padding zeroed; 0: not one */
uint64_t machine_digest(void);           /* the canonical digest of the state now (P7 "Definitions") */
void     machine_mask_picture(uint8_t *ram, uint8_t *vram);   /* zero what only the picture depends on (R8, P7 R12) */
void     machine_digest_parts(uint64_t out[3]);   /* the last digest's partitions: work RAM, the VDP, the rest */
uint64_t machine_stack_peak(void);       /* the game fiber's deepest stack use, bytes */
int      machine_fiber_range(uintptr_t *lo, uintptr_t *top);   /* the game fiber's stack (state files' layout) */
void     machine_stack_repaint(uint64_t peak);   /* --branch-plan: the paint below that depth put back */
void     machine_stack_set_peak(uint64_t peak);  /* --state-load: the paint as a run's whose deepest was that */
void     machine_set_session(uint64_t seed);   /* the session machine (P7 "Definitions") */
int      machine_session(void);
uint64_t machine_session_seed(void);
void     machine_audio_init(void);        /* the sound chips' mixer (the session machine runs them) */
void     xm_mem_state_init(void);        /* native_rt.cpp: the "arena" section */
void     ws_state_init(void);            /* widescreen.cpp: its statics in "platform" */
void     xm_sha1(const uint8_t *data, size_t len, uint8_t out[20]);   /* main.cpp */
uint64_t machine_frame_no(void);
int      machine_screen_width(void);
int      machine_screen_height(void);
uint64_t machine_frame_tick_waits(void); /* V-ints taken by IRQ_WAIT (plat_wait_vint), outside a sync point */
void     snd2_ring_write(const uint8_t *ram, uint32_t off, uint8_t v);   /* sound2.cpp: the game wrote Z80 RAM */
void     snd2_frame(void);                /* ... the first machine's Z80 frame is done: the others' */
void     sound_mix(int16_t *fm, size_t fm_n, int16_t *psg, size_t psg_n, int mute);   /* host_audio */
void     snd2_state_init(void);
bool     sound_music_voices(void);        /* music_voices: the music machines play (the first's music is dropped) */
void     snd_m1_ram_write(const uint8_t *ram, uint32_t off, uint8_t v);   /* machine.cpp: the first's driver, for the counters */
void     snd_m1_audio_write(const uint8_t *ram, int port, uint8_t v, uint32_t stamp);
bool     sound_song_controls(uint8_t s);  /* the song does more than its own tracks' notes (start, stop, tempo, variables) */

/* capture.cpp: recording the port for showing it (inputs, a lossless picture, music/SFX stems) */
void capture_sound_command(uint8_t c, const uint8_t *a);   /* sound2.cpp's ring parser: a command */
void capture_ring_write(uint8_t *ram, uint32_t off, uint8_t v);   /* machine.cpp: XMEN2_BED's filter */
void capture_slot_written(uint8_t *ram, uint32_t addr);           /* machine.cpp: XMEN2_SOLO's mutes */
bool capture_audio_write(int port, uint8_t *v);            /* plat_audio_write: the stem and music_voices filter */
bool capture_mute_snd2(void);                              /* host_audio: the other machines silent */
bool capture_song_effect(uint8_t id);                      /* sound2.cpp: a song the game started as a sound effect */
bool capture_solo_keeps(uint8_t song);                     /* sound2.cpp: XMEN2_SOLO keeps the song's tracks */
void capture_record_start(const char *path);               /* --record-inputs */
void capture_record_pads(uint64_t frame, const uint16_t pad[4]);
void capture_record_truncate(uint64_t frames);              /* netplay.cpp: only frames 1..n are final */
void capture_record_playtest(void);                        /* main.cpp: a played run of a playtest build records by itself */
bool capture_recording(void);
void capture_record_row(uint64_t sync, uint64_t frame, uint64_t digest);   /* plat_sync_row: every REC_ROW_EVERY-th */
void capture_record_f10(void);                             /* F10 with the wide game: the replay presses it too */
void capture_record_save(void);                            /* the file as of now (diag.cpp: a crash) */
void capture_record_memory(void);                          /* crash_report.cpp: the inputs kept, in memory only */
uint64_t capture_record_frames(void);                      /* ... the frames kept */
int  capture_record_scene(void);                           /* the scene the run started at, -1 the game's own */
/* a stop: native_rt.cpp calls the hook with the reason, once (its fatal, machine.cpp's, state.cpp's) */
void xm_stopping(const char *why);
void xm_set_stop_hook(void (*hook)(const char *why));
#define REC_ROW_EVERY 60
void capture_video_frame(const uint32_t *fb, int stride, int w, int h);   /* XMEN2_CAPTURE */
void capture_video_repeat(void);                           /* plat_frame_repeat: the same picture again */

/* the host side (main.cpp), called by the machine */
#define PLAT_AUDIO_PSG 4                 /* audio/event_queue.h AUDIO_PORT_PSG; 0-3 the YM2612's ports */
void plat_audio_write(uint32_t stamp, int port, uint8_t v);
void plat_scanline(int row, const uint32_t *argb, int width);
void plat_frame_begin(uint64_t frame);   /* runner frame `frame` begins: its pads */
void plat_frame_audio(uint64_t frame);   /* the Z80 has run its frame: the sound of it */
void plat_frame_end(uint64_t frame);     /* it ends (at its sync point): its picture, the benchmark */
int  plat_realtime(void);                /* a played run (a window, paced): nothing is traced */
void plat_frame_repeat(void);            /* played: one more display period of the same picture */
void plat_sync_row(uint64_t sync, uint64_t frame);   /* a sync point: its row, from the export */
void plat_at_sync(uint64_t sync);        /* the host loop at a sync point, before the next frame (the probe) */

/* widescreen.cpp (phase 6): the renderer's margins before a frame is rendered, the checks after */
void ws_frame_setup(void);
void ws_frame_check(void);
void ws_mask_line(int row, uint32_t *argb, int width);   /* the bars (R6) on one rendered row */
int  ws_render_shift(void);   /* R8: px the render camera moves the frame being rendered (sprites drawn by the host follow) */

/* present.cpp / main.cpp / machine.cpp (phase 6 R4) */
uint64_t machine_sat_mismatch(void);        /* renders whose sprite table copy disagreed with VRAM (sat_check) */
uint64_t machine_sat_checks(void);          /* renders sat_check looked at */
void sprite_check_init(void);               /* XMEN2_SPRITE_CHECK=1: what the per-line limits left out (sprite_check.cpp) */
struct GVDP;
void machine_render_copy(struct GVDP *v, uint32_t *fb, int stride, int rows);   /* a copy of it, on any thread */
void plat_after_render(void);               /* the frame begun is rendered: high_fps's frames */
void present_note_render(double us);        /* a displayed frame's render time */

#ifdef __cplusplus
}
#endif

#endif /* XMEN2_NATIVE_H */
