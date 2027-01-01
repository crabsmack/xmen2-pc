/* disk_game.cpp - the players' own records for a saved file (disk_game.h; platform/native/diskstate.cpp):
   read from the game, and put into a new game that begins at the saved scene. XMen2Native only. */
#include "xmen2.h"
#include "xmen2_players34.h"
#include "disk_game.h"

extern "C" struct Class *P34_ClassOf(short c);

static DiskGame s_next;
static int s_have;

extern "C" void disk_game_get(DiskGame *g)
{
	g->scene = g_SceneIndex;
	g->resume = g_ResumeSceneIndex;
	g->progress = (unsigned short)g_ProgressFlags;
	g->who[0] = g_P1CharIndex;
	g->who[1] = g_P2CharIndex;
	g->health[0] = g_P1Health;
	g->health[1] = g_P2Health;
	g->lives[0] = g_P1Lives;
	g->lives[1] = g_P2Lives;
	for (int k = 3; k <= 4; k++) {
		const int in = k - 2 <= P34_COUNT;
		g->who[k - 1] = in ? g_PX[k - 3].charIndex : -1;
		g->health[k - 1] = in ? g_PX[k - 3].health : 0;
		g->lives[k - 1] = in ? g_PX[k - 3].lives : 0;
	}
}

extern "C" void disk_game_next_new(const DiskGame *g)
{
	s_have = g != 0;
	if (g)
		s_next = *g;
}

extern "C" int disk_game_waiting(void) { return s_have; }
extern "C" int disk_game_flags(void) { return g_DemoActive || g_DemoSkipped ? 1 : 0; }

/* a player as the player select leaves them (PlayerSelect_Run's end) */
template <class C, class H, class L, class P>
static void one(int i, C &ch, H &health, L &lives, P *p)
{
	ch = (s8)s_next.who[i];
	health = (s16)s_next.health[i];
	lives = (s16)s_next.lives[i];
	p->cls = P34_ClassOf((short)s_next.who[i]);
	p->flags = (s16)(s_next.who[i] >= 0 ? 0xC000 : 0);
}

/* Game_ResetPlayers' end: the saved players over the new game's, at the saved scene */
extern "C" void plat_new_game(void)
{
	if (!s_have)
		return;
	s_have = 0;
	one(0, g_P1CharIndex, g_P1Health, g_P1Lives, &g_Player1);
	one(1, g_P2CharIndex, g_P2Health, g_P2Lives, &g_Player2);
	for (int k = 3; k <= 2 + P34_COUNT; k++)
		one(k - 1, g_PX[k - 3].charIndex, g_PX[k - 3].health, g_PX[k - 3].lives, PLAYER34(k));
	g_ProgressFlags = (s16)s_next.progress;
	g_ResumeSceneIndex = (s16)s_next.resume;
	g_SceneIndex = (s16)s_next.scene;
}
