/* diskstate.h - quick saves kept on disk (diskstate.cpp; NOTES "Quick saves on disk"). */
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

#include "state.h"

/* Where the game is parked, without a host address: at the end of a frame of a stage's loop
   (Level_FrameLoop), in which scene, and the 68000's stack pointer there. */
struct DiskPlace {
    int      scene = -1;
    uint32_t sp = 0;
    int      players = 2;   /* the players option: the game's memory is laid out by it */
    uint64_t frame = 0;
};

/* after the sections are registered and machine_start, before the first frame: the machine as switched
   on is kept, and a load starts from it */
void diskstate_init(void);
/* where the game is now; false: it is not parked where a saved game can be picked up (a stage's opening or
   fade, a pause, a briefing, the player select) */
bool diskstate_place(DiskPlace &p);
/* a game is in progress: a stage (its opening, a pause and a fade too), a briefing or a player select; not the
   title, an attract demo, the ending or the failure screen */
bool diskstate_in_game(void);
int  diskstate_scene(void);   /* the scene a start goes to */
/* what goes with a state and is in no section: the recording of the inputs, RetroAchievements' progress, the
   songs' classes (capture.cpp) */
struct DiskMore {
    std::vector<uint8_t> timeline, ach, songs;
};
/* The game now into a file (written beside it, then renamed): the scene and the players' own records, and with
   snap (taken at place p, or null) and what goes with it, the exact place. */
bool diskstate_write(const std::string &path, const Snapshot *snap, const DiskPlace &p, const DiskMore &more, std::string *why);
/* a file into a Snapshot this process can load (state_load): the file is checked, the machine is started
   again and played, unseen, to the saved place, and the saved data goes over it. The machine is as it was
   before the call, whatever comes of it.
   DISK_EXACT: where it was saved. DISK_START: the opening of its scene, with the saved characters and lives;
   *why says what kept it from the exact place, "" when the file never had one (saved between two stages).
   DISK_NONE: nothing to load, *why. */
enum DiskKind { DISK_NONE, DISK_EXACT, DISK_START };
DiskKind diskstate_read(const std::string &path, Snapshot &snap, DiskMore &more, std::string *why);
/* what a file holds, for the launcher; false: not one that can be loaded */
struct DiskInfo {
    int     scene = 0;
    int     who[4] = { -1, -1, -1, -1 };   /* the players' characters, -1 not in the game */
    int     lives[4] = {};
    int64_t saved = 0;   /* the file's time, seconds since 1970 */
};
bool diskstate_peek(const std::string &path, DiskInfo &info);
std::string diskstate_scene_label(int scene);                       /* "Avalon A4 (Magneto)" */
std::string diskstate_dir(void);                                    /* where the slots' files go */
std::string diskstate_slot_path(const std::string &dir, int slot);  /* slot from 0 */
enum { DISK_SLOTS = 4 };
bool diskstate_booting(void);   /* that unseen play is running: no rows, no counters */
std::string diskstate_json(void);
