/* Pause_Loop - the pause: frame after frame run the pause-screen input (Pause_HandleInput) until
 * it ends the pause (g_PauseExit). The pads' latched directions are dropped first, so a held
 * direction doesn't count as a press. */
#include "xmen2.h"

void Pause_Loop(void)
{
	g_Pad1Latch = g_Pad1Latch & ~0xF0;
	g_Pad2Latch = g_Pad2Latch & ~0xF0;
#if defined(XMEN2_NATIVE)
	if (g_opt.players > 2) {	/* phase 7: players 3-4's too (their Start ends the pause: Pause_HandleInput) */
		register PlayerX *x;

		for (x = &g_PX[0]; x <= &g_PX[g_opt.players - 3]; x++)
			x->padLatch = x->padLatch & ~0xF0;
	}
#endif
	do {
		g_FrameTick = 0;
		g_DmaFlushReq = 1;
		Pause_HandleInput();
		VDP_WaitVBlank();
	} while (!g_PauseExit);
}
