/* xmen2_options.h - the native runner's enhancement options (xmen2disasm docs/phases/P6-enhance.md
 * R1): set by platform/native/options.cpp from the command line and xmen2.ini, read by the platform
 * and by the game's native-only branches (`#if defined(XMEN2_NATIVE)`). All 0 = the original
 * (players: 2); music_voices, sample_retime and sample_smooth, presentation only, are `full` (2), 1
 * and 1 by default. */
#ifndef XMEN2_OPTIONS_H
#define XMEN2_OPTIONS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XmOptions {
    int full_rate_2p;   /* R3: two players on the one-player stepping, no frame-tick wait */
    int high_fps;       /* R4: display rate in Hz (0 = off) */
    int widescreen;     /* R5-R7: 1 = the wide view */
    int ws_margin;      /* ... its px per side of the original 320: 16 = 16:10, 40 = 16:9, 80 = 19.5:9, 88 = 20:9
                           (platform/native/options.cpp); set while the view is off too: the shape F10 turns on */
    int lives;          /* cheat: lives at a new game (0 = the original's 9), -1 = never spent */
    int magneto;        /* cheat: Magneto selectable from the start (the original: from Bani Maza) */
    int start_char;     /* cheat: player 1's character at power-on, 1 + g_P1CharIndex (0: at random) */
    int magneto_flight; /* tweak: Magneto moves left/right at his walking speed while hovering */
    int players;        /* phase 7 R7: players at once, 2 (the original), 3 or 4 */
    int widescreen_gameplay;   /* R6/R8 (the option widescreen=W:H-gameplay): with widescreen, objects activate across the wide view and the
                                  camera keeps it inside the level (0: the wide view is presentation only) */
    int music_voices;   /* the music on sound machines of its own (platform/native/sound2.cpp), so no part
                           or effect takes its voices: 1, or 2 (`full`, the default) with each player's part
                           in full as one player hears it; 0 = the original's one machine */
    int select_idles;   /* tweak: on the player select each character plays its idle animation now and then,
                           as standing in a level does, and Magneto's pick is his standing shot with the
                           flux bomb's explosion sound; Gambit's idle, drawn in the game only as his
                           look-up (hold Up), never standing, is drawn standing (here and in play) half
                           as often as most others'; 0 = the original */
    int sample_retime;  /* the sound driver's DAC samples played at a steady rate, on every sound machine
                           (platform/native/sample_retime.cpp); presentation only, 1 by default; 0 = as written */
    int sample_smooth;  /* ... and a straight line between each value and the next at the chip's rate (the same
                           file); presentation only, 1 by default; 0 = each value held (the original) */
    int fm_chip;        /* every sound machine's FM chip: 1 the YM3438 (no DAC ladder distortion), 0 the
                           YM2612 (the original, the default); presentation only */
    int fm_filter;      /* every sound machine's FM output low-pass: 1 a lighter one, 0 the console's (the
                           original, the default); presentation only */
    int pacing;         /* 1: pictures on the display's refreshes (vsync, platform/native/host_sdl.cpp
                           host_present_refresh); 0: by the clock (the default); presentation only */
    int unlimited_sprites;   /* 1: no limit of 20 sprites or 320 px of them a line in the 4:3 picture with one or two
                           players (machine.cpp sprite_limits; the wide view and players 3-4 never have it); 0 the
                           VDP's (the original); on by default in played runs, presentation only */
    /* shader_preset (a path, presentation only) is the host side's alone, never the game's: not here but
       options_shader_preset() (platform/native/native.h, read by platform/native/shader.cpp) */
} XmOptions;

extern XmOptions g_opt;

/* widescreen (platform/native/widescreen.cpp), on the running screen (all 0 on a 4:3 screen, or
   with the option off): how far past the 320-px view the game keeps the planes drawn, per side
   (the streamer; R8's render camera can move the window by up to a margin, so presentation keeps
   two); the drawn window's margins left and right of the 320 px this frame (VIEW_L/VIEW_R, the
   HUD); and the gameplay margin of R6, for what activates and the camera's limits (0 under R8) */
int plat_ws_view(void);
int plat_ws_left(void);
int plat_ws_right(void);
int plat_ws_act(void);
int plat_ws_act_far(void);        /* what a view wider than 16:9 adds to its margin: ACT_FAR_L/R, VIEW_FAR_L/R */
int plat_ws_view_far(int right);
int plat_ws_hud(void);   /* the HUD's margin per side: the view's (at most 16:9's), whatever the render camera does */
void plat_ws_cerebro(int on);   /* Cerebro_Run: a Cerebro screen is running (4:3, R5) */

/* high frame rate (platform/native/present.cpp): the sprites written from now on are owner's (a
   draw-list node's object, a timer, a scene hook), for matching them between frames (R4) */
void plat_spr_owner(const void *owner);
/* ... and the pieces an emitter writes from now on are sprite instance spr's, drawn at (x, y) in
   hardware sprite coordinates: each instance moves by its anchor's step, whatever its frame of
   animation does to the pieces */
void plat_spr_anchor(const void *spr, long x, long y);

/* the first scene of a new game (Game_ResetPlayers; options.cpp): the start_stage option's, or for
   development tests --scene N or XMEN2_DEBUG_SCENE=n; without them, `scene` (the original) */
int plat_first_scene(int scene);

/* quick saves on disk (platform/native/diskstate.cpp): Game_ResetPlayers is done (a load's unseen start puts
   the saved players and scene over the new game's: game/runtime/disk_game.cpp); and Level_FrameLoop waits at
   its frame's end (1), or goes on (0) */
void plat_new_game(void);
void plat_frame_loop(int parked);

/* four players (phase 7, platform/native/players.cpp): player k's (3, 4) code runs from now on (0: no
   more), for its sprites' tiles and the VRAM it writes; and players 3-4's pads from the host */
void plat_p34_enter(int k);
unsigned short plat_pad34(int k);
/* ... a DMA (68000 source, VRAM destination, bytes) into player 2's VRAM areas while a player 3-4's code
   runs: copied into that player's own tiles now (1), else 0 (the VDP's); and the player's HUD tiles
   (its panel, its character's portrait, from the ROM's art; its health and meter strips as
   HUD_UpdateHealthBars draws them) */
int  plat_p34_dma(unsigned long src, unsigned short dest, unsigned short len);
void plat_spr_dropped(int n);   /* sprite pieces the stop (SPR_STOP) left out: the mp counters */
void plat_p34_hud(int k, short health, short charge, int hasMeter, unsigned short frame);
/* ... and with three or more players, player k's (1-4) character this frame (Player_CharIndexOf, -1 out
   of play): every player's HUD panel is its portrait */
void plat_hud_char(int k, int ch);

#ifdef __cplusplus
}
#endif

#endif /* XMEN2_OPTIONS_H */
