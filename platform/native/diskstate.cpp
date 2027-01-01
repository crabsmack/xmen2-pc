/* diskstate.cpp - quick saves kept on disk, loaded by another run of the program (NOTES "Quick saves on
 * disk").
 *
 * A quick save (state.cpp) holds the game fiber's raw stack: host addresses, good in one process only.
 * The file has everything but that stack. A load makes the stack again: the machine goes back to power-on
 * (a snapshot kept from the start), the new game it begins with is the saved one (disk_game.cpp: its scene,
 * its players), played unseen up to the end of the scene's first frame, and then every other section is put in
 * from the file.
 *
 * Why that is the whole state: every stage's frame ends at one place, Level_FrameLoop's wait for the V-blank,
 * under the same callers (Level_Run, the stage's RunScene, Game_SceneLoop). None of them keeps anything in a
 * local variable over that wait but the stack region's mark, which is the same each time (DiskPlace.sp is
 * compared). What one kept anywhere else would be lost: tools/diskstatecheck.py compares a loaded game with
 * the one that went on, in every stage.
 *
 * The other way in, for what the first can't do (the game was between two stages, or the file is of a version
 * whose state chunks are not this one's): the `start` chunk. It names the scene and the players' own records
 * (character, lives, health) by numbers that no version of this port changes. The same unseen start goes to the
 * scene, and the player begins it from its opening.
 *
 * The file, little-endian: "X2SAVE01", then chunks (a 16-byte name, a 32-bit version, a 32-bit length,
 * the bytes), then the CRC-32 of all before it. No host address and no code is in it, and it is the same on
 * Windows, Linux and Android (state_section_disk, state_section_range_disk). The state chunks are the structs
 * as this build has them: one of another version (k_versions) or shape is not converted, the `start` chunk is
 * used.
 *
 * XMEN2_DISK_SKIP=SECTION leaves a section out of a load (the check's negative control). XMEN2_DISK_LOG=1:
 * where the unseen play goes.
 */
#include <chrono>
#include <filesystem>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crc32_fast.h"
#include "disk_game.h"
#include "diskstate.h"
#include "native.h"

namespace {

const char MAGIC[8] = { 'X', '2', 'S', 'A', 'V', 'E', '0', '1' };
const uint32_t VERSION = 1;              /* of the chunks that are not a state section: these never change */
/* A state section's version. +1 for one whose bytes change their meaning, their order or their size:
   tools/diskstatecheck.py --format compares them with docs/savefile.json and says when. Players' files of
   the version before then start at their stage's opening instead of where they were saved. */
struct { const char *name; uint32_t version; } const k_versions[] = {
    { "arena", 1 }, { "players34", 1 }, { "machine", 1 }, { "platform", 1 }, { "sound", 1 }, { "snd2", 1 }, { "snd_music", 1 },
    { "snd_parts", 1 }, { "snd_parts34", 1 }, { "p34video", 1 },
};
/* these hold queues, so their length changes from frame to frame; their own loaders check it, part by part */
const char *const k_varying[] = { "sound", "snd2", "snd_music", "snd_parts", "snd_parts34" };
const size_t MAX_FILE = 64u << 20;
const int BOOT_FRAMES = 3600;            /* the unseen play gives up after a minute of game time */

/* The scenes, in Scene_RegisterAll's order (game/c/0054C6.c), and what the launcher calls them. */
enum Kind { K_NONE, K_STAGE, K_BRIEFING, K_SELECT };
struct { Kind kind; const char *label; } const k_scenes[] = {
    { K_STAGE, "Siberia" },
    { K_BRIEFING, "Sentinels (its briefing)" }, { K_STAGE, "Sentinels D1" }, { K_SELECT, "Sentinels B1 (player select)" },
    { K_STAGE, "Sentinels B1" }, { K_SELECT, "Sentinels A1 (player select)" }, { K_STAGE, "Sentinels A1" }, { K_STAGE, "Sentinels B2" },
    { K_BRIEFING, "Avalon (its briefing)" }, { K_STAGE, "Avalon B1" }, { K_SELECT, "Avalon B2 (player select)" }, { K_STAGE, "Avalon B2" },
    { K_SELECT, "Avalon A2 (player select)" }, { K_STAGE, "Avalon A2" }, { K_SELECT, "Avalon A3 (player select)" }, { K_STAGE, "Avalon A3" },
    { K_SELECT, "Avalon A4 (player select)" }, { K_STAGE, "Avalon A4 (Magneto)" },
    { K_BRIEFING, "Bani Maza (its briefing)" }, { K_STAGE, "Bani Maza B2" }, { K_SELECT, "Bani Maza A1 (player select)" },
    { K_STAGE, "Bani Maza A1" }, { K_SELECT, "Bani Maza A2 (player select)" }, { K_STAGE, "Bani Maza A2 (Apocalypse)" },
    { K_BRIEFING, "Savage Land (its briefing)" }, { K_STAGE, "Savage Land C1" }, { K_SELECT, "Savage Land B1 (player select)" },
    { K_STAGE, "Savage Land B1" }, { K_SELECT, "Savage Land A2 (player select)" }, { K_STAGE, "Savage Land A2" },
    { K_SELECT, "Savage Land A3 (player select)" }, { K_STAGE, "Savage Land A3" }, { K_SELECT, "Savage Land A4 (player select)" },
    { K_STAGE, "Savage Land A4" },
    { K_BRIEFING, "Space (its briefing)" }, { K_STAGE, "Space B1" }, { K_SELECT, "Space A1 (player select)" }, { K_STAGE, "Space A1" },
    { K_BRIEFING, "Clone factory (its briefing)" }, { K_STAGE, "Clone factory A1" }, { K_SELECT, "Clone factory A2 (player select)" },
    { K_STAGE, "Clone factory A2" }, { K_SELECT, "Clone factory A5 (player select)" }, { K_STAGE, "Clone factory A5 (last stage)" },
};
const int SCENES = (int)(sizeof k_scenes / sizeof k_scenes[0]);
const int SCN_SENTINELS_B2 = 7;
const int SCN_SELECT = 47;   /* g_ScnPlayerSelect: after a death, back to g_ResumeSceneIndex */

Kind kind_of(int scene) { return scene == SCN_SELECT ? K_SELECT : scene >= 0 && scene < SCENES ? k_scenes[scene].kind : K_NONE; }

/* the `start` chunk: (number, value) pairs, so a list that grows or shrinks reads an older file's */
enum { V_SCENE = 1, V_RESUME = 2, V_PROGRESS = 3, V_PLAYERS = 4, V_WHO = 0x10, V_HEALTH = 0x20, V_LIVES = 0x30 };   /* ... + the player, 0-3 */
const int CHARACTERS = 7;
const int FULL_HEALTH = 0x700;   /* Players_PlaceAtStart's least */

Snapshot s_power_on;
bool s_have_power_on, s_booting;
uint64_t c_writes, c_reads, c_starts, c_refused, c_boot_frames;
double c_boot_ms;

uint32_t crc(const uint8_t *p, size_t n) { return crc32_fast_update(0xFFFFFFFFu, p, n) ^ 0xFFFFFFFFu; }

uint32_t section_version(const std::string &name)
{
    for (const auto &k : k_versions) if (name == k.name) return k.version;
    return 0;
}

bool varying(const std::string &name)
{
    for (const char *v : k_varying) if (name == v) return true;
    return false;
}

void put32(std::vector<uint8_t> &o, uint32_t v)
{
    for (int i = 0; i < 4; i++) o.push_back((uint8_t)(v >> (8 * i)));
}

uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void chunk(std::vector<uint8_t> &o, const std::string &name, const std::vector<uint8_t> &v, uint32_t version = VERSION)
{
    char b[16] = {};
    memcpy(b, name.data(), name.size() < 15 ? name.size() : 15);
    o.insert(o.end(), b, b + 16);
    put32(o, version);
    put32(o, (uint32_t)v.size());
    o.insert(o.end(), v.begin(), v.end());
}

struct Chunk { std::string name; uint32_t version; const uint8_t *p; size_t n; };

bool parse(const std::vector<uint8_t> &f, std::vector<Chunk> &out, std::string *why)
{
    if (f.size() < sizeof MAGIC + 4 || memcmp(f.data(), MAGIC, sizeof MAGIC)) { *why = "not a saved game"; return false; }
    size_t end = f.size() - 4;
    if (crc(f.data(), end) != get32(f.data() + end)) { *why = "the file is damaged"; return false; }
    for (size_t at = sizeof MAGIC; at < end;) {
        if (end - at < 24) { *why = "the file is cut short"; return false; }
        const char *nm = (const char *)f.data() + at;
        size_t len = 0;
        while (len < 16 && nm[len]) len++;
        Chunk c{ std::string(nm, len), get32(f.data() + at + 16), nullptr, get32(f.data() + at + 20) };
        at += 24;
        if (c.n > end - at) { *why = "the file is cut short"; return false; }
        c.p = f.data() + at;
        at += c.n;
        out.push_back(c);
    }
    return true;
}

const Chunk *find(const std::vector<Chunk> &v, const std::string &name)
{
    for (const Chunk &c : v) if (c.name == name) return &c;
    return nullptr;
}

void start_put(std::vector<uint8_t> &o)
{
    DiskGame g;
    disk_game_get(&g);
    auto one = [&](int k, int v) { put32(o, (uint32_t)k); put32(o, (uint32_t)v); };
    one(V_SCENE, g.scene);
    one(V_RESUME, g.resume);
    one(V_PROGRESS, g.progress);
    one(V_PLAYERS, g_opt.players);
    for (int p = 0; p < 4; p++) {
        one(V_WHO + p, g.who[p]);
        one(V_HEALTH + p, g.health[p]);
        one(V_LIVES + p, g.lives[p]);
    }
}

/* a file's `start` chunk; the values made ones the game has (a file may say anything) */
bool start_get(const std::vector<Chunk> &ch, DiskGame &g, int *players)
{
    const Chunk *c = find(ch, "start");
    if (!c || c->version != VERSION || c->n % 8 || c->n > 4096) return false;
    std::map<uint32_t, int32_t> v;
    for (size_t at = 0; at < c->n; at += 8) v[get32(c->p + at)] = (int32_t)get32(c->p + at + 4);
    auto get = [&](int k, int def, int lo, int hi) {
        auto it = v.find((uint32_t)k);
        return it == v.end() ? def : it->second < lo ? lo : it->second > hi ? hi : (int)it->second;
    };
    g.scene = get(V_SCENE, -1, -1, 0x7FFF);
    g.resume = get(V_RESUME, -1, -1, 0x7FFF);
    *players = get(V_PLAYERS, 2, 2, 4);
    if (kind_of(g.scene) == K_NONE) return false;
    if (kind_of(g.resume) != K_STAGE) g.resume = -1;
    if (g.scene == SCN_SELECT && g.resume < 0) return false;
    /* a death's player select runs as the stage's own: back to it, then the stage */
    if (kind_of(g.scene) == K_STAGE && g.resume >= 0) { g.resume = g.scene; g.scene = SCN_SELECT; }
    g.progress = (get(V_PROGRESS, 0, 0, 0xFFFF) & ~(1 | 0x4000)) | 2;   /* a game going on: not the title's, not the ending's */
    if (g.scene == SCN_SENTINELS_B2) g.progress |= 0x8000;   /* the music it otherwise has from the stage before: started by it */
    bool any = false;
    for (int p = 0; p < 4; p++) {
        const bool in = p < *players;
        g.who[p] = in ? get(V_WHO + p, -1, -1, CHARACTERS - 1) : -1;
        g.lives[p] = get(V_LIVES + p, 0, 0, 99);
        g.health[p] = g.who[p] < 0 ? 0 : get(V_HEALTH + p, FULL_HEALTH, 0, 0x900);
        if (g.who[p] >= 0 && !g.health[p]) g.health[p] = FULL_HEALTH;   /* saved in the game's first stage, or while losing a life */
        any = any || g.who[p] >= 0;
    }
    if (!any && kind_of(g.scene) == K_STAGE && g.scene) return false;   /* nobody to play it */
    return true;
}

/* the game from power-on to the first frame's end of g's scene, unseen, with no button pressed. exact: parked where
   a stage's frame ends with the stack pointer at `sp`; else anywhere the scene has begun */
bool boot_to(const DiskGame &g, int players, const uint32_t *sp, std::string *why)
{
    static const bool log = getenv("XMEN2_DISK_LOG") != nullptr;
    auto t0 = std::chrono::steady_clock::now();
    s_booting = true;
    std::vector<uint8_t> songs;
    capture_songs_save(songs);
    state_load(s_power_on, nullptr);
    g_opt.players = players;
    players_video_sync();
    disk_game_next_new(&g);
    machine_set_render(0);
    bool there = false;
    int f = 0;
    for (; f < BOOT_FRAMES && !there; f++) {
        machine_tick();
        DiskPlace p;
        const bool parked = diskstate_place(p);
        if (log && (f % 60 == 0 || parked))
            fprintf(stderr, "[disk] %s %d: scene %d stack %06X\n", parked ? "frame" : "between", f, diskstate_scene(), (unsigned)machine_stack_mark());
        there = sp ? parked && p.scene == g.scene && p.sp == *sp
                   : !disk_game_waiting() && (kind_of(g.scene) != K_STAGE || (parked && p.scene == g.scene));
        if (sp && parked && !there) break;   /* every frame of the stage parks here: a later one is no nearer */
    }
    machine_set_render(1);
    disk_game_next_new(nullptr);
    capture_songs_load(songs.data(), songs.size());
    s_booting = false;
    c_boot_frames += (uint64_t)f;
    c_boot_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!there) *why = "the game did not come back to where it was saved";
    return there;
}

bool read_file(const std::string &path, std::vector<uint8_t> &file, std::string *why)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) { *why = "its file cannot be read"; return false; }
    uint8_t b[65536];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0 && file.size() <= MAX_FILE;) file.insert(file.end(), b, b + n);
    fclose(f);
    if (file.size() > MAX_FILE) { *why = "not a saved game"; return false; }
    return true;
}

/* the state as it was saved. false: *why, and the machine is as it was */
bool read_exact(const std::vector<Chunk> &ch, Snapshot &snap, std::string *why)
{
    const Chunk *pl = find(ch, "place");
    if (!pl || pl->version != VERSION || pl->n != 16) { *why = "it has no exact place"; return false; }
    DiskGame g = {};
    const uint32_t sp = get32(pl->p + 4);
    g.scene = (int)get32(pl->p);
    g.resume = -1;
    g.progress = 2;
    const int players = (int)get32(pl->p + 8);
    if (kind_of(g.scene) != K_STAGE || players < 2 || players > 4) { *why = "the file is damaged"; return false; }
    for (int p = 0; p < 4; p++) {   /* the unseen play needs a player; who and how many comes from the file */
        g.who[p] = p ? -1 : 0;
        g.health[p] = p ? 0 : FULL_HEALTH;
        g.lives[p] = 9;
    }

    /* every section there, with this build's version and shape, before anything is touched */
    std::vector<std::string> names = state_section_names();
    std::vector<std::vector<uint8_t>> from(names.size());
    for (size_t i = 0; i < names.size(); i++) {
        if (names[i] == "fiber") continue;
        const Chunk *c = find(ch, "s." + names[i]);
        if (!c || c->version != section_version(names[i])) { *why = "saved by another version (" + names[i] + ")"; return false; }
        from[i].assign(c->p, c->p + c->n);
        if (!state_section_convert(names[i].c_str(), from[i], false) || !state_section_ok(names[i].c_str(), from[i].data(), from[i].size())) {
            *why = "saved by another version, or damaged (" + names[i] + ")";
            return false;
        }
    }

    Snapshot was, live;
    state_save(was);
    bool ok = boot_to(g, players, &sp, why);
    if (ok) {
        state_save(live);
        const char *skip = getenv("XMEN2_DISK_SKIP");
        snap.bytes.clear();
        snap.spans.clear();
        snap.counters = was.counters;
        for (size_t i = 0; i < names.size() && ok; i++) {
            const uint8_t *lp = live.bytes.data() + live.spans[i].first;
            const size_t ln = live.spans[i].second;
            const bool keep = names[i] == "fiber" || (skip && names[i] == skip);
            std::vector<uint8_t> v = keep ? std::vector<uint8_t>(lp, lp + ln) : from[i];
            if (!varying(names[i]) && v.size() != ln) { *why = "saved by another version (" + names[i] + ")"; ok = false; }
            else if (varying(names[i]) && !keep && !state_section_try(names[i].c_str(), v.data(), v.size())) {
                *why = "the file is damaged (" + names[i] + ")";   /* tried here: `was` is loaded over it below */
                ok = false;
            }
            snap.spans.push_back({ snap.bytes.size(), v.size() });
            snap.bytes.insert(snap.bytes.end(), v.begin(), v.end());
        }
    }
    state_load(was, nullptr);
    return ok;
}

}  // namespace

bool diskstate_booting(void) { return s_booting; }

void diskstate_init(void)
{
    state_save(s_power_on);
    s_have_power_on = true;
}

int diskstate_scene(void)
{
    DiskGame g;
    disk_game_get(&g);
    return g.scene;
}

bool diskstate_place(DiskPlace &p)
{
    if (!machine_frame_loop() || disk_game_flags()) return false;
    p.scene = diskstate_scene();
    p.sp = machine_stack_mark();
    p.players = g_opt.players;
    p.frame = machine_frame_no();
    return kind_of(p.scene) == K_STAGE;
}

bool diskstate_in_game(void)
{
    return !disk_game_flags() && !disk_game_waiting() && kind_of(diskstate_scene()) != K_NONE;
}

std::string diskstate_scene_label(int scene) { return scene >= 0 && scene < SCENES ? k_scenes[scene].label : ""; }

/* XMEN2_SAVE_DIR (tests), else saves/ beside the program, else (that folder can't be written) in the user's own. The
   folder itself is made with the first save (diskstate_write) */
std::string diskstate_dir(void)
{
    const char *t = getenv("XMEN2_SAVE_DIR");
    std::error_code ec;
    if (t && *t) return t;
    for (int user = 0; user < 2; user++) {
        const std::string base = user ? options_user_dir() : options_exe_dir();
        if (base.empty()) continue;
        const std::string d = base + "/saves", probe = (std::filesystem::is_directory(d, ec) ? d : base) + "/saves.tmp";
        if (FILE *f = fopen(probe.c_str(), "wb")) {
            fclose(f);
            std::filesystem::remove(probe, ec);
            return d;
        }
    }
    return options_exe_dir() + "/saves";   /* neither: a save then says so */
}

std::string diskstate_slot_path(const std::string &dir, int slot) { return dir + "/slot" + std::to_string(slot + 1) + ".x2save"; }

bool diskstate_peek(const std::string &path, DiskInfo &info)
{
    std::vector<uint8_t> file;
    std::vector<Chunk> ch;
    std::string why;
    DiskGame g;
    int players;
    if (!read_file(path, file, &why) || !parse(file, ch, &why) || !start_get(ch, g, &players)) return false;
    info = DiskInfo();
    info.scene = g.scene == SCN_SELECT ? g.resume : g.scene;
    for (int p = 0; p < 4; p++) { info.who[p] = g.who[p]; info.lives[p] = g.lives[p]; }
    std::error_code ec;
    auto t = std::filesystem::last_write_time(path, ec);
    if (!ec) info.saved = (int64_t)std::chrono::duration_cast<std::chrono::seconds>(
        (t - std::filesystem::file_time_type::clock::now()) + std::chrono::system_clock::now().time_since_epoch()).count();
    return true;
}

bool diskstate_write(const std::string &path, const Snapshot *snap, const DiskPlace &p, const DiskMore &more, std::string *why)
{
    std::vector<uint8_t> o(MAGIC, MAGIC + sizeof MAGIC), place, start;
    start_put(start);
    chunk(o, "start", start);
    if (snap) {
        put32(place, (uint32_t)p.scene);
        put32(place, p.sp);
        put32(place, (uint32_t)p.players);
        put32(place, (uint32_t)p.frame);
        chunk(o, "place", place);
        std::vector<std::string> names = state_section_names();
        for (size_t i = 0; i < names.size() && i < snap->spans.size(); i++) {
            if (names[i] == "fiber") continue;
            std::vector<uint8_t> b(snap->bytes.begin() + (long)snap->spans[i].first,
                                   snap->bytes.begin() + (long)(snap->spans[i].first + snap->spans[i].second));
            if (!state_section_convert(names[i].c_str(), b, true)) { *why = "section " + names[i] + " has no file form"; return false; }
            chunk(o, "s." + names[i], b, section_version(names[i]));
        }
        chunk(o, "songs", more.songs);
        chunk(o, "timeline", more.timeline);
        chunk(o, "achievements", more.ach);
    }
    put32(o, crc(o.data(), o.size()));
    const std::string tmp = path + ".part";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) { *why = "its file cannot be written"; return false; }
    bool ok = fwrite(o.data(), 1, o.size(), f) == o.size();
    ok = fclose(f) == 0 && ok;
    if (ok) std::filesystem::rename(tmp, path, ec);   /* over an older one, at once */
    if (!ok || ec) {
        *why = "its file cannot be written";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    c_writes++;
    return true;
}

DiskKind diskstate_read(const std::string &path, Snapshot &snap, DiskMore &more, std::string *why)
{
    std::vector<uint8_t> file;
    std::vector<Chunk> ch;
    more = DiskMore();
    why->clear();
    if (!s_have_power_on) *why = "saved games are off here";
    if (!why->empty() || !read_file(path, file, why) || !parse(file, ch, why)) { c_refused++; return DISK_NONE; }
    if (find(ch, "place") && read_exact(ch, snap, why)) {
        auto take = [&](const char *name, std::vector<uint8_t> &to) {
            if (const Chunk *c = find(ch, name); c && c->version == VERSION) to.assign(c->p, c->p + c->n);
        };
        take("songs", more.songs);
        take("timeline", more.timeline);
        take("achievements", more.ach);
        c_reads++;
        return DISK_EXACT;
    }
    DiskGame g;
    int players;
    if (!start_get(ch, g, &players)) { if (why->empty()) *why = "the file is damaged"; c_refused++; return DISK_NONE; }
    Snapshot was;
    std::string more_why;
    state_save(was);
    bool ok = boot_to(g, players, nullptr, &more_why);
    if (ok) { state_save(snap); snap.counters = was.counters; }
    state_load(was, nullptr);
    if (!ok) { *why = more_why; c_refused++; return DISK_NONE; }
    c_starts++;
    return DISK_START;   /* *why: what kept it from the exact place ("" when the file has none) */
}

std::string diskstate_json(void)
{
    char b[256];
    snprintf(b, sizeof b, "{\"writes\": %llu, \"reads\": %llu, \"starts\": %llu, \"refused\": %llu, \"boot_frames\": %llu, \"boot_ms\": %.1f}",
             (unsigned long long)c_writes, (unsigned long long)c_reads, (unsigned long long)c_starts, (unsigned long long)c_refused,
             (unsigned long long)c_boot_frames, c_boot_ms);
    return b;
}
