/* disk_game.h - what goes from one stage to the next, as diskstate.cpp keeps it in a saved file (its `start`
   record), read from and put into the game's own memory (disk_game.cpp). Nobody: who -1. */
#ifndef DISK_GAME_H
#define DISK_GAME_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct DiskGame {
	int scene;	/* g_SceneIndex */
	int resume;	/* the stage after the player select, when it is a death's (g_ResumeSceneIndex), else -1 */
	int progress;	/* g_ProgressFlags: the pause menu's cheats, what has been seen */
	int who[4], health[4], lives[4];	/* players 1-4's character (g_P1CharIndex's order), health, lives */
} DiskGame;
void disk_game_get(DiskGame *g);
void disk_game_next_new(const DiskGame *g);	/* the next new game (Game_ResetPlayers) is this one; null: as always */
int  disk_game_waiting(void);			/* it hasn't begun yet */
int  disk_game_flags(void);			/* bit 0: an attract demo, or one just left */
#ifdef __cplusplus
}
#endif
#endif
