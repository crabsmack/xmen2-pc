/* capture.cpp - recording the port, to look at it frame by frame or to show it (docs/NOTES.md
 * "Capture"): development and capture features, nothing the game sees.
 *
 *   --record-inputs F   (played, netplay too) every runner frame's four pads, written at exit as an
 *                       input script with a header that replays it: the session seed, the start
 *                       scene and the game options (`tools/capture.py` reads it). A frame run again
 *                       (a rollback, a savestate load) replaces what followed it, so the file is the
 *                       timeline that was shown.
 *                       A playtest build (no build.txt beside the program: a dev build; or a package made with
 *                       `package --playtest`: playtest.txt) records every played run by itself, to
 *                       recordings/xmen2-<UTC time>.input beside the program (the user's app-data folder when
 *                       that can't be written), the newest 20 kept; a release package doesn't. XMEN2_RECORD=0
 *                       or 1 decides it for any build. These are saved once a minute and by a crash too, and
 *                       every 60th sync point's digest goes in (`# row SYNC FRAME DIGEST`), so
 *                       `tools/capture.py check` can say whether a replay is the same game.
 *   XMEN2_CAPTURE=F     every display period's picture (a frame shown twice, as two players at the
 *                       original 30 Hz are, is written twice: the video is in the sound's time),
 *                       lossless (FFV1 in Matroska), through an ffmpeg on PATH, on
 *                       a fixed canvas (XMEN2_CAPTURE_W, default 400 with widescreen, else 320, x 224):
 *                       narrower screens (the 4:3 Cerebro screens in 16:9) centred on black.
 *   XMEN2_CAPTURE_NOTICES=1  RetroAchievements' notices drawn into the pictures as the window shows them
 *                       (achievements.cpp; a run against XMEN2_RA_FAKE's test server), timed in frames.
 *   XMEN2_STEM=music|sfx  the sound of only the music or only the sound effects: the chips' key-ons
 *                       (FM), DAC samples and PSG volumes of the other kind's voices are dropped on
 *                       their way to the synthesis. The driver, its RAM and the YM2612's timers run as
 *                       always, so the game and its picture are those of a run without it. (With
 *                       music_voices on, the first machine's music is dropped the same way and the
 *                       music machines are the music, sound2.cpp.)
 *   XMEN2_SND_LOG=F     every play/stop command with the class it got, and a per-song summary at exit.
 *
 * Music or sound effect: GEMS plays both as songs. A song the game starts in the same frame as a
 * stop-all (Music_Play, Music_PlayStage, the Cerebro screens, the stage scripts that change the music)
 * is music, and so is every song a survey found that way (the list in capture_sound_command); every
 * other song the game starts is a sound effect. A song the game never started is one the driver
 * started from inside a song (the stage songs' player parts): music.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <vector>

#include "host_sdl.h"
#include "native.h"

extern "C" {
#include "video/genesis_machine.h"
}

std::string options_game_text(void);
int options_first_scene(void);
uint64_t netplay_record_final(void);   /* netplay.cpp: the last frame no rollback can change, ~0 offline */

/* ---- sound: the class of each song, the stem filter ------------------------------------------------- */

enum { CLS_NONE = 0, CLS_MUSIC = 1, CLS_SFX = 2 };
extern "C" void capture_report(void);
static uint8_t  s_cls[256];
static uint64_t s_plays[256], s_first[256];
static uint64_t s_stopall_frame = ~0ull;
static int      s_stem = -1;   /* -1 off, CLS_MUSIC, CLS_SFX: the kind that sounds */
static FILE    *s_snd_log;

#define SLOTS      0x1B80u   /* the driver's 16 track slots, $20 bytes: +$0E song (sound2.cpp) */
#define FM_POOL    0x1772u   /* the voice pools, 7 bytes an entry: +0 channel (bit 7 free), +3 owner track */
#define PSG_POOL   0x179Du
#define NOISE_POOL 0x17B3u

static void snd_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    const char *s = getenv("XMEN2_STEM");
    if (s && !strcmp(s, "music")) s_stem = CLS_MUSIC;
    else if (s && !strcmp(s, "sfx")) s_stem = CLS_SFX;
    else if (s && *s) { fprintf(stderr, "[capture] XMEN2_STEM=%s: music or sfx\n", s); exit(2); }
    const char *l = getenv("XMEN2_SND_LOG");
    if (l && *l && !(s_snd_log = fopen(l, "w"))) { fprintf(stderr, "[capture] cannot write %s\n", l); exit(2); }
    if (s_snd_log) {
        fprintf(s_snd_log, "frame,command,song,class\n");
        atexit(capture_report);
    }
}

static const char *cls_name(int c) { return c == CLS_MUSIC ? "music" : c == CLS_SFX ? "sfx" : "driver"; }

/* a song the game starts in frame f: music? */
static bool is_music(uint8_t id, uint64_t f)
{
    /* the songs the rule below found to be music in a survey of every stage, the title and the
       attract demos (6,000 frames each, 2026-10-23); some of them also start without a stop-all
       (the Brood's theme $30, Avalon's $00), so the list decides for them. $42, SavageA4's music,
       starts the frame after its stop-all (found by music_voices' sweep of the stage inputs,
       2026-10-24). */
    static const uint8_t music[] = { 0x00, 0x01, 0x02, 0x04, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x1F, 0x23, 0x25, 0x27,
                                     0x30, 0x3E, 0x40, 0x42, 0x44, 0x47, 0x48, 0x51, 0x5C, 0x5E, 0x5F, 0x6F, 0x70 };
    return memchr(music, id, sizeof music) != nullptr || f == s_stopall_frame;
}

/* sound2.cpp's ring parser: one complete command the game sent the first machine */
extern "C" void capture_sound_command(uint8_t c, const uint8_t *a)
{
    snd_init();
    uint64_t f = machine_frame_no();
    if (c == 0x16) s_stopall_frame = f;
    if (c == 0x10) {
        uint8_t id = a[0];
        s_cls[id] = is_music(id, f) ? CLS_MUSIC : CLS_SFX;
        if (!s_plays[id]++) s_first[id] = f;
    }
    if (s_snd_log && (c == 0x10 || c == 0x12 || c == 0x16))
        fprintf(s_snd_log, "%llu,%02X,%02X,%s\n", (unsigned long long)f, c, c == 0x16 ? 0 : a[0],
                c == 0x10 ? cls_name(s_cls[a[0]]) : "");
}

/* XMEN2_BED=1 (a music bed, not a take): the sound effects never reach the driver, so none of them
   takes a voice from the music (the driver steals by priority, and a stolen note is lost in the
   music stem too). A play command of an effect, `$FF $10 id` in the ring, is made `$FF $12 id` (a
   stop of what isn't playing) as its id byte arrives: the game holds the Z80's bus through
   Snd_Play, so the driver reads none of it before. The bytes are followed in the order the game
   writes them (Snd_PutByte publishes the index after each one). An effect that does more than play
   notes (sound_song_controls: it starts or stops songs, sets the tempo, a variable, the master volume)
   still plays, as on the music machines; with XMEN2_SOLO not naming it, its tracks are muted. So the
   bed with a solo of the part songs (or of the music) is the first machine's reference for the music
   machines (tools/soundcheck.py). The game may differ from the take's from then on (soundcheck.py
   compares the digests): for the music alone. machine.cpp's plat_z80_ram_write8 calls this for each byte. */
#define RING 0x1B40u   /* the command ring (Snd_PutByte), its write index at $36 (sound2.cpp) */
static bool is_music(uint8_t id, uint64_t frame);
extern "C" void capture_ring_write(uint8_t *ram, uint32_t off, uint8_t v)
{
    static const bool bed = [] { const char *b = getenv("XMEN2_BED"); return b && *b == '1'; }();
    static int state;              /* 0: before a $FF, 1: the command byte next, 2: a play's id next */
    static uint32_t cmd_off;
    static uint64_t stopall = ~0ull;
    if (!bed || off < RING || off >= RING + 0x40) return;
    if (state == 0) { if (v == 0xFF) state = 1; return; }
    if (state == 1) {
        if (v == 0x16) stopall = machine_frame_no();
        cmd_off = off;
        state = v == 0x10 ? 2 : 0;   /* other commands' arguments are never $FF-led here: resync on the next $FF */
        return;
    }
    uint64_t f = machine_frame_no();
    if (f != stopall && !is_music(v, f) && !sound_song_controls(v)) ram[cmd_off] = 0x12;
    state = 0;
}

/* XMEN2_SOLO=27,2B (a multitrack music render): only those songs' tracks play. Every other track
   slot is kept muted in the driver (+6 bit 1, as the second sound machine mutes base tracks), so its
   note-ons are skipped and take no voice: a song alone is never short of voices (the stage songs
   with two player parts need more FM voices than the chip has, and the driver drops the
   lowest-priority notes). Render each layer with the same input and mix them. The game never reads
   the slots (Snd_ReadDriverByte reads the variables), so every pass is the same game.
   machine.cpp's z80_bus_write calls this when the driver writes a slot. */
static uint8_t s_solo[256];
static int s_solo_on = -1;
static void solo_init(void)
{
    if (s_solo_on >= 0) return;
    s_solo_on = 0;
    const char *s = getenv("XMEN2_SOLO");
    for (const char *p = s; p && *p; ) {
        char *e;
        unsigned long id = strtoul(p, &e, 16);
        if (e == p) { fprintf(stderr, "[capture] XMEN2_SOLO=%s: hex song ids, comma-separated\n", s); exit(2); }
        s_solo[id & 0xFF] = 1;
        s_solo_on = 1;
        p = *e ? e + 1 : e;
    }
}

/* the music machines (music_voices, sound2.cpp) mute the same songs in their own slots */
extern "C" bool capture_solo_keeps(uint8_t song)
{
    solo_init();
    return !s_solo_on || s_solo[song];
}

extern "C" void capture_slot_written(uint8_t *ram, uint32_t addr)
{
    solo_init();
    if (!s_solo_on || addr < SLOTS || addr >= SLOTS + 16 * 0x20) return;
    static uint8_t forced[16];   /* slots this muted: a slot reused for a solo song is unmuted (as sound2.cpp) */
    unsigned t = (addr - SLOTS) >> 5;
    uint8_t *slot = &ram[SLOTS + 0x20 * t];
    if (!s_solo[slot[0x0E]]) {
        slot[6] |= 0x02;
        forced[t] = 1;
    } else if (forced[t]) {
        slot[6] &= (uint8_t)~0x02;
        forced[t] = 0;
    }
}

/* the class of the song whose track holds the voice on channel ch of a pool (CLS_NONE: no owner,
   which both stems keep) */
static int s_song = -1;            /* the song voice_class found (-1: none) */
static uint64_t s_keyons[256];     /* FM key-ons that sounded, per song (XMEN2_SND_LOG's summary) */
static int voice_class(uint16_t pool, int entries, int ch)
{
    const uint8_t *ram = g_machine.bus.z80_ram;
    s_song = -1;
    for (int i = 0; i < entries; i++) {
        const uint8_t *e = &ram[pool + 7 * i];
        if (e[0] == 0xFF) break;
        if ((e[0] & 0x80) || (e[0] & 0x07) != ch) continue;
        uint8_t song = ram[SLOTS + 0x20 * (e[3] & 0x0F) + 0x0E];
        s_song = song;
        return s_cls[song] == CLS_SFX ? CLS_SFX : CLS_MUSIC;
    }
    return CLS_NONE;
}
/* a voice of this class is dropped: the other stem's, and with music_voices the music (the music
   machines play it, sound2.cpp); CLS_NONE, no owner, sounds */
static bool s_drop_music;
static bool other_kind(int k) { return k != CLS_NONE && ((s_stem >= 0 && k != s_stem) || (s_drop_music && k == CLS_MUSIC)); }

/* --state-at / --state-load (main.cpp "State files"): the songs' classes as seen so far, as bytes */
void capture_state_save(std::vector<uint8_t> &out)
{
    const uint8_t *parts[4] = { s_cls, (const uint8_t *)s_plays, (const uint8_t *)s_first, (const uint8_t *)&s_stopall_frame };
    const size_t sizes[4] = { sizeof s_cls, sizeof s_plays, sizeof s_first, sizeof s_stopall_frame };
    for (int i = 0; i < 4; i++) out.insert(out.end(), parts[i], parts[i] + sizes[i]);
}

bool capture_state_load(const uint8_t *p, size_t n)
{
    uint8_t *parts[4] = { s_cls, (uint8_t *)s_plays, (uint8_t *)s_first, (uint8_t *)&s_stopall_frame };
    const size_t sizes[4] = { sizeof s_cls, sizeof s_plays, sizeof s_first, sizeof s_stopall_frame };
    if (n != sizes[0] + sizes[1] + sizes[2] + sizes[3]) return false;
    for (int i = 0; i < 4; i++) { memcpy(parts[i], p, sizes[i]); p += sizes[i]; }
    return true;
}

/* sound2.cpp: the music machine mutes the effects' tracks (a song the game never started, which the
   driver starts from inside another, is music) */
extern "C" bool capture_song_effect(uint8_t id) { return s_cls[id] == CLS_SFX; }

/* XMEN2_STEM_DEBUG: what the filter saw, by chip event and class (none, music, sfx), at exit */
static uint64_t s_dbg[3][3];   /* [key-on, DAC, PSG volume][class] */
static void stem_debug_report(void)
{
    static const char *ev[3] = { "fm key-on", "dac sample", "psg volume" };
    for (int e = 0; e < 3; e++)
        fprintf(stderr, "[capture] stem %s: none %llu music %llu sfx %llu\n", ev[e], (unsigned long long)s_dbg[e][0],
                (unsigned long long)s_dbg[e][1], (unsigned long long)s_dbg[e][2]);
}
static int counted(int e, int k)
{
    static const bool on = getenv("XMEN2_STEM_DEBUG") != nullptr;
    static bool reg;
    if (on && !reg) { reg = true; atexit(stem_debug_report); }
    if (on) s_dbg[e][k]++;
    return k;
}

/* A channel written after the driver freed its voice (a PSG note's release: the driver keeps writing
   its volume) belongs to the song that last held it. [FM, PSG][channel] */
static int s_last[2][8];
static int owner_or_last(int chip, int ch, int k)
{
    if (k != CLS_NONE) s_last[chip][ch & 7] = k;
    return k != CLS_NONE ? k : s_last[chip][ch & 7];
}

static uint8_t s_sel[2];   /* the FM address selected, per part */

/* A quick save's (rewind.cpp, diskstate.cpp): the songs' classes, and what the filter below remembers of each
   channel. Fixed widths: a file on one platform is the same on another. */
void capture_songs_save(std::vector<uint8_t> &out)
{
    out.clear();
    capture_state_save(out);
    out.insert(out.end(), s_sel, s_sel + 2);
    for (const auto &chip : s_last) for (int k : chip) out.push_back((uint8_t)(k + 1));
}

bool capture_songs_load(const uint8_t *p, size_t n)
{
    const size_t own = 2 + 16, songs = sizeof s_cls + sizeof s_plays + sizeof s_first + sizeof s_stopall_frame;
    if (n != songs + own) return false;
    for (size_t i = 0; i < sizeof s_cls; i++) if (p[i] > CLS_SFX) return false;
    for (size_t i = 0; i < 16; i++) if ((int)p[songs + 2 + i] - 1 > CLS_SFX) return false;
    capture_state_load(p, songs);
    p += songs;
    memcpy(s_sel, p, 2);
    for (int i = 0; i < 16; i++) s_last[i >> 3][i & 7] = (int)p[2 + i] - 1;
    return true;
}

/* main.cpp's plat_audio_write: false = drop the write; *v may be changed. With music_voices on, the
   first machine sounds only its effects: its music is the music machines'. */
extern "C" bool capture_audio_write(int port, uint8_t *v)
{
    snd_init();
    uint8_t *sel = s_sel;
    if (port >= 0 && port <= 3 && !(port & 1)) { sel[port >> 1] = *v; return true; }
    s_drop_music = sound_music_voices();
    if (s_stem < 0 && !s_drop_music) return true;
    if (port >= 0 && port <= 3) {
        if (port == 1 && sel[0] == 0x28 && (*v & 0xF0)) {   /* key-on */
            int ch = *v & 7;
            if (other_kind(owner_or_last(0, ch, counted(0, voice_class(FM_POOL, 6, ch))))) *v &= 0x0F;   /* keys off instead */
            else if (s_song >= 0) s_keyons[s_song]++;
        } else if (port == 1 && sel[0] == 0x2A) {           /* a DAC sample: FM channel 6 */
            if (other_kind(owner_or_last(0, 6, counted(1, voice_class(FM_POOL, 6, 6))))) *v = 0x80;
        }
        return true;
    }
    if ((*v & 0x90) == 0x90) {   /* a PSG volume */
        int ch = *v >> 5 & 3;
        int k = counted(2, ch == 3 ? voice_class(NOISE_POOL, 1, 3) : voice_class(PSG_POOL, 3, ch));
        if (other_kind(owner_or_last(1, ch, k))) *v |= 0x0F;
    }
    return true;
}

/* host_audio: the other sound machines are music (players 3-4's parts; music_voices' music) */
extern "C" bool capture_mute_snd2(void) { snd_init(); return s_stem == CLS_SFX; }

/* ---- the inputs ---------------------------------------------------------------------------------- */

struct RecRow { uint64_t sync, frame, digest; };
static std::string s_rec_path;
static bool s_rec_auto;                       /* a playtest build's own: saved as it goes, its name only in the log */
static std::vector<std::array<uint16_t, 4>> *s_rec;
static std::vector<RecRow> s_rec_rows;        /* [k]: sync point k * REC_ROW_EVERY */
static std::vector<uint64_t> s_rec_f10;       /* the frames F10 changed the wide game's view in */
static int s_rec_f10_now;                     /* pressed since the last frame's pads */
static std::string s_rec_options;             /* as the run began: F10 changes them, and is replayed */

static int s_rec_scene = -2;                  /* a loaded save's timeline: the scene that run started at (-2: this run's own) */
static std::string s_rec_gap;                 /* why a replay from power-on isn't this game ("" when it is) */

extern "C" int capture_record_scene(void)
{
    if (s_rec_scene != -2) return s_rec_scene;
    const char *e = getenv("XMEN2_DEBUG_SCENE");
    return options_first_scene() >= 0 ? options_first_scene() : e && *e ? atoi(e) : -1;
}

std::string capture_record_options(void) { return s_rec_options.empty() ? options_game_text() : s_rec_options; }

/* The recording's first `frames` frames to a file: through a second file, so a kill while it is written
   leaves the last one. */
static bool rec_write_to(const std::string &path, size_t frames)
{
    std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f) return false;
    fprintf(f, "# xmen2 input recording: %zu runner frames\n", frames);
    fprintf(f, "# session %llu\n", (unsigned long long)machine_session_seed());
    fprintf(f, "# scene %d\n", capture_record_scene());
    fprintf(f, "# options %s\n", capture_record_options().c_str());
    if (!s_rec_gap.empty()) fprintf(f, "# no-replay %s\n", s_rec_gap.c_str());
    size_t n = 0, k = 0;
    for (size_t i = 1; i <= frames; i++) {
        const auto &p = (*s_rec)[i];
        bool last = i == frames;
        n++;
        for (; k < s_rec_f10.size() && s_rec_f10[k] <= i; k++)
            if (s_rec_f10[k] == i) {   /* F10 before frame i: the frames up to it, then the key */
                if (n > 1) fprintf(f, "PADS %X %X %X %X\nWAIT %zu\n", p[0], p[1], p[2], p[3], n - 1);
                fprintf(f, "F10\n");
                n = 1;
            }
        if (last || (*s_rec)[i + 1] != p) {
            fprintf(f, "PADS %X %X %X %X\nWAIT %zu\n", p[0], p[1], p[2], p[3], n);
            n = 0;
        }
    }
    for (const RecRow &r : s_rec_rows)
        if (r.sync && r.frame <= frames)
            fprintf(f, "# row %llu %llu %016llx\n", (unsigned long long)r.sync, (unsigned long long)r.frame, (unsigned long long)r.digest);
    bool ok = !ferror(f);
    ok = fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, path, ec);   /* replaces it */
    return ok && !ec;
}

static size_t rec_all(void) { return s_rec && s_rec->size() > 1 ? s_rec->size() - 1 : 0; }

static size_t rec_frames(void)   /* while the run goes on: what no rollback can change any more */
{
    size_t n = rec_all();
    uint64_t final = netplay_record_final();
    return final < n ? (size_t)final : n;
}

static void rec_write(void)   /* at exit: netplay.cpp has cut it to the final frames (capture_record_truncate) */
{
    if (s_rec_path.empty() || !s_rec) return;
    size_t n = rec_all(), sep = s_rec_path.find_last_of("/\\");
    if (s_rec_auto && !n) return;   /* closed before a frame */
    const std::string shown = s_rec_auto && sep != std::string::npos ? "recordings/" + s_rec_path.substr(sep + 1) : s_rec_path;
    if (rec_write_to(s_rec_path, n)) fprintf(stderr, "[capture] wrote %s (%zu frames)\n", shown.c_str(), n);
    else fprintf(stderr, "[capture] cannot write %s\n", shown.c_str());
}

extern "C" bool capture_recording(void) { return s_rec != nullptr; }

/* diag.cpp's crash note: what was played up to here, which is what the report is about */
extern "C" void capture_record_save(void)
{
    if (s_rec_auto && rec_frames()) rec_write_to(s_rec_path, rec_frames());
}

/* crash_report.cpp: every played run's inputs, in memory only unless one of the recordings above asked
   for a file; and all of them to a file at a stop, the frames a rollback could still change included */
extern "C" void capture_record_memory(void)
{
    if (s_rec) return;
    s_rec = new std::vector<std::array<uint16_t, 4>>(1);
    s_rec_rows.reserve(4096);
}

extern "C" uint64_t capture_record_frames(void) { return rec_all(); }

std::string capture_record_gap(void) { return s_rec_gap; }

/* A quick save's part (rewind.cpp): the recording's first `frames` frames, so a run that loads the save, this one
   or a later one, goes on with the inputs of the game it is. Version 1, little-endian: the start (scene, options,
   the gap), the pads as runs, the F10s, the rows. */
namespace {
struct Out {
    std::vector<uint8_t> &o;
    void u(uint64_t v, int w) { for (int i = 0; i < w; i++) o.push_back((uint8_t)(v >> (8 * i))); }
    void s(const std::string &t) { u(t.size(), 4); o.insert(o.end(), t.begin(), t.end()); }
};
struct In {
    const uint8_t *p, *end;
    bool ok = true;
    uint64_t u(int w)
    {
        if (end - p < w) { ok = false; return 0; }
        uint64_t v = 0;
        for (int i = 0; i < w; i++) v |= (uint64_t)p[i] << (8 * i);
        p += w;
        return v;
    }
    std::string s(void)
    {
        size_t n = (size_t)u(4);
        if (!ok || (size_t)(end - p) < n || n > 4096) { ok = false; return ""; }
        std::string t((const char *)p, n);
        p += n;
        for (char c : t) if ((unsigned char)c < 0x20) ok = false;
        return t;
    }
};
}

void capture_timeline_save(std::vector<uint8_t> &out, uint64_t frames)
{
    out.clear();
    if (!s_rec) return;
    Out o{ out };
    const size_t n = std::min<uint64_t>(rec_all(), frames);
    o.u(1, 4);
    o.u((uint32_t)capture_record_scene(), 4);
    o.s(capture_record_options());
    o.s(s_rec_gap);
    o.u(n, 4);
    for (size_t i = 1; i <= n;) {
        size_t k = i;
        while (k <= n && (*s_rec)[k] == (*s_rec)[i]) k++;
        for (uint16_t p : (*s_rec)[i]) o.u(p, 2);
        o.u(k - i, 4);
        i = k;
    }
    uint32_t f10 = 0, rows = 0;
    for (uint64_t f : s_rec_f10) f10 += f <= n;
    o.u(f10, 4);
    for (uint64_t f : s_rec_f10) if (f <= n) o.u(f, 4);
    for (const RecRow &r : s_rec_rows) rows += r.sync && r.frame <= n;
    o.u(rows, 4);
    for (const RecRow &r : s_rec_rows) if (r.sync && r.frame <= n) { o.u(r.sync, 4); o.u(r.frame, 4); o.u(r.digest, 8); }
}

/* the same options but for the view (widescreen: a -gameplay one comes from the save, and F10 is recorded) */
static bool same_game_options(const std::string &a, const std::string &b)
{
    auto less = [](const std::string &t) {
        std::string o;
        for (size_t p = 0; p < t.size();) {
            size_t c = t.find(',', p);
            if (c == std::string::npos) c = t.size();
            const std::string kv = t.substr(p, c - p);
            if (kv.rfind("widescreen=", 0) != 0) o += kv + ",";
            p = c + 1;
        }
        return o;
    };
    return less(a) == less(b);
}

void capture_timeline_load(const std::vector<uint8_t> &in, const char *why_not)
{
    if (!s_rec) return;
    std::vector<std::array<uint16_t, 4>> pads(1);
    std::vector<uint64_t> f10;
    std::vector<RecRow> rows;
    In i{ in.data(), in.data() + in.size() };
    const uint64_t now = machine_frame_no();
    bool ok = !why_not && i.u(4) == 1;
    const int scene = (int)(int32_t)i.u(4);
    const std::string options = i.s(), gap = i.s();
    const uint64_t n = i.u(4);
    ok = ok && i.ok && n == now;
    while (ok && pads.size() <= n) {
        std::array<uint16_t, 4> p;
        for (uint16_t &x : p) x = (uint16_t)i.u(2);
        const uint64_t k = i.u(4);
        ok = i.ok && k && k <= n - (pads.size() - 1);
        if (ok) pads.insert(pads.end(), (size_t)k, p);
    }
    for (uint64_t k = ok ? i.u(4) : 0; ok && k; k--) { f10.push_back(i.u(4)); ok = i.ok && f10.back() <= n; }
    for (uint64_t k = ok ? i.u(4) : 0; ok && k; k--) {
        RecRow r;
        r.sync = i.u(4); r.frame = i.u(4); r.digest = i.u(8);
        const size_t at = (size_t)(r.sync / REC_ROW_EVERY);
        ok = i.ok && r.sync <= n && r.frame <= n && at >= rows.size();
        if (ok) { rows.resize(at); rows.push_back(r); }
    }
    ok = ok && i.p == i.end;
    if (ok) {
        s_rec->swap(pads);
        s_rec_f10.swap(f10);
        s_rec_rows.swap(rows);
        s_rec_scene = scene;
        s_rec_options = options;
        s_rec_gap = gap;
        if (s_rec_gap.empty() && !same_game_options(options, options_game_text()))
            s_rec_gap = "a saved game went on with other options (" + options_game_text() + ") at frame " + std::to_string(now);
    } else {   /* the frames before this one are not known: kept as nothing pressed, and said so */
        s_rec->assign((size_t)now + 1, {});
        s_rec_f10.clear();
        s_rec_rows.clear();
        s_rec_options = options_game_text();
        s_rec_scene = -2;
        s_rec_gap = why_not ? why_not : "a saved game without its inputs was loaded";
    }
    s_rec_f10_now = 0;
}

bool capture_record_write(const std::string &path) { return rec_all() && rec_write_to(path, rec_all()); }

extern "C" void capture_record_row(uint64_t sync, uint64_t frame, uint64_t digest)
{
    if (!s_rec) return;
    size_t k = (size_t)(sync / REC_ROW_EVERY);
    s_rec_rows.resize(k);   /* run again (a rollback, a rewind): what followed is gone */
    s_rec_rows.push_back({ sync, frame, digest });
}

extern "C" void capture_record_f10(void)
{
    if (s_rec) s_rec_f10_now++;   /* the frame whose pads come next */
}

/* A played run's start (main.cpp): a playtest build's recording begins. A folder that can't be written
   gives the user's own; none of either, the game plays on without one. */
extern "C" void capture_record_playtest(void)
{
    namespace fs = std::filesystem;
    if (s_rec) return;   /* --record-inputs */
    std::error_code ec;
    const std::string exe = options_exe_dir();
    const char *e = getenv("XMEN2_RECORD");
    bool on = e && *e ? strcmp(e, "0") != 0 : !fs::exists(exe + "/build.txt", ec) || fs::exists(exe + "/playtest.txt", ec);
    if (!on) return;
    char name[64];
    time_t t = time(nullptr);
    struct tm *g = gmtime(&t);
    if (!g || !strftime(name, sizeof name, "xmen2-%Y%m%d-%H%M%S", g)) return;
    for (const std::string &base : { exe, options_user_dir() }) {
        if (base.empty()) continue;
        fs::path dir = fs::path(base) / "recordings";
        fs::create_directories(dir, ec);
        std::string p = (dir / (std::string(name) + ".input")).string();
        for (int i = 2; fs::exists(p, ec) && i < 100; i++)   /* two started in the same second (seats side by side) */
            p = (dir / (std::string(name) + "-" + std::to_string(i) + ".input")).string();
        FILE *f = fopen(p.c_str(), "w");   /* taken now: the next one in this second sees it */
        if (!f) continue;
        fclose(f);
        std::vector<fs::path> old;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::string n = it->path().filename().string();
            if (n.rfind("xmen2-", 0) == 0 && it->path().extension() == ".input") old.push_back(it->path());
        }
        std::sort(old.begin(), old.end());   /* by their names: oldest first */
        for (size_t i = 0; i + 20 < old.size(); i++) fs::remove(old[i], ec);
        capture_record_start(p.c_str());
        s_rec_auto = true;
        fprintf(stderr, "[capture] playtest build: this run's inputs go to recordings/%s%s\n",
                fs::path(p).filename().string().c_str(), base == exe ? "" : " in the user's app-data folder (xmen2-pc)");
        return;
    }
    fprintf(stderr, "[capture] playtest build: nowhere to write this run's inputs\n");
}

extern "C" void capture_record_start(const char *path)
{
    s_rec_path = path;
    s_rec = new std::vector<std::array<uint16_t, 4>>(1);
    s_rec_rows.reserve(4096);
    atexit(rec_write);
}

/* netplay.cpp: only frames 1..frames are final (the rest ran on predicted inputs) */
extern "C" void capture_record_truncate(uint64_t frames)
{
    if (s_rec && s_rec->size() > frames + 1) s_rec->resize(frames + 1);
}

/* main.cpp's plat_frame_begin: the pads runner frame `frame` runs with (frames count from 1) */
extern "C" void capture_record_pads(uint64_t frame, const uint16_t pad[4])
{
    if (!s_rec || !frame) return;
    if (s_rec_options.empty()) s_rec_options = options_game_text();   /* the first frame: a guest has the host's */
    if (s_rec->size() > frame) s_rec->resize(frame);   /* run again: what followed is gone */
    /* the view is in the savestate: a press at a frame run again is undone, unless pressed again now */
    while (!s_rec_f10.empty() && s_rec_f10.back() >= frame) s_rec_f10.pop_back();
    for (; s_rec_f10_now; s_rec_f10_now--) s_rec_f10.push_back(frame);
    if (s_rec_auto && frame % 3600 == 0 && s_rec->size() == frame) rec_write_to(s_rec_path, rec_frames());   /* once a minute: a kill keeps the rest */
    while (s_rec->size() < frame) s_rec->push_back(s_rec->back());
    s_rec->push_back({ pad[0], pad[1], pad[2], pad[3] });
}

/* ---- the picture --------------------------------------------------------------------------------- */

static FILE *s_cap;
static int   s_cap_w, s_cap_h = 224;
static std::vector<uint32_t> s_canvas;

static void cap_close(void)
{
    if (!s_cap) return;
#ifdef _WIN32
    _pclose(s_cap);
#else
    pclose(s_cap);
#endif
    s_cap = nullptr;
}

/* main.cpp's plat_frame_end: a frame that is shown (fb is ARGB8888, `stride` pixels a row) */
extern "C" void capture_video_frame(const uint32_t *fb, int stride, int w, int h)
{
    static bool tried;
    if (!tried) {
        tried = true;
        const char *path = getenv("XMEN2_CAPTURE");
        if (!path || !*path) return;
        const char *cw = getenv("XMEN2_CAPTURE_W");
        s_cap_w = cw && *cw ? atoi(cw) : (g_opt.widescreen ? ws_canvas_width() : 320);
        s_canvas.assign((size_t)s_cap_w * s_cap_h, 0xFF000000u);
        char cmd[1200];
        snprintf(cmd, sizeof cmd,
                 "ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt bgra -video_size %dx%d "
                 "-framerate 53693175/896040 -i - -c:v ffv1 -level 3 -g 1 -pix_fmt bgr0 \"%s\"",
                 s_cap_w, s_cap_h, path);
#ifdef _WIN32
        s_cap = _popen(cmd, "wb");
#else
        s_cap = popen(cmd, "w");
#endif
        if (!s_cap) { fprintf(stderr, "[capture] cannot start ffmpeg for %s\n", path); exit(2); }
        atexit(cap_close);
    }
    if (!s_cap) return;
    std::fill(s_canvas.begin(), s_canvas.end(), 0xFF000000u);
    int cw = w < s_cap_w ? w : s_cap_w, ch = h < s_cap_h ? h : s_cap_h;
    int x0 = (s_cap_w - cw) / 2, y0 = (s_cap_h - ch) / 2, sx = (w - cw) / 2;
    for (int y = 0; y < ch; y++)
        memcpy(&s_canvas[(size_t)(y0 + y) * s_cap_w + x0], fb + (size_t)y * stride + sx, (size_t)cw * 4);
    static const int notices = [] {   /* XMEN2_CAPTURE_NOTICES=1: achievements' notices drawn in (achievements.cpp) */
        const char *e = getenv("XMEN2_CAPTURE_NOTICES");
        return e && *e && strcmp(e, "0") ? 1 : 0;
    }();
    if (notices) host_notice_into(s_canvas.data(), s_cap_w, s_cap_w, s_cap_h);
    fwrite(s_canvas.data(), 4, s_canvas.size(), s_cap);
}

/* main.cpp's plat_frame_repeat: one more display period of the same picture (two players at the
   original 30 Hz show each frame twice), so the video keeps the sound's time */
extern "C" void capture_video_repeat(void)
{
    if (s_cap) fwrite(s_canvas.data(), 4, s_canvas.size(), s_cap);
}

/* ---- the summary ------------------------------------------------------------------------------- */

extern "C" void capture_report(void)
{
    if (!s_snd_log) return;
    fprintf(s_snd_log, "# song,class,plays,first_frame\n");
    for (int i = 0; i < 256; i++)
        if (s_plays[i])
            fprintf(s_snd_log, "# %02X,%s,%llu,%llu\n", i, cls_name(s_cls[i]), (unsigned long long)s_plays[i],
                    (unsigned long long)s_first[i]);
    fprintf(s_snd_log, "# keyons song,fm_keyons_heard (with XMEN2_STEM)\n");
    for (int i = 0; i < 256; i++)
        if (s_keyons[i]) fprintf(s_snd_log, "# keyons %02X,%llu\n", i, (unsigned long long)s_keyons[i]);
    fclose(s_snd_log);
    s_snd_log = nullptr;
}
