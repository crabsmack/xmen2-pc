/* SpaceB1_InitCamera - the Maintenance Shaft camera's hook (Cam_New, SpaceB1_InstallHooks): unless
 * both players are alive, the camera's dead zone ends $C0 px down the screen (Camera.deadBottom).
 *
 * cam: the camera. */
#include "xmen2.h"

void SpaceB1_InitCamera(Camera *cam)
{
#if defined(XMEN2_NATIVE)
	if (g_opt.players > 2) {	/* phase 7: "both players" = two or more in play */
		if (P34_InPlay() < 2)
			cam->deadBottom = 0xC0;
		return;
	}
#endif
	if (!IS_ALIVE(&g_Player1) || !IS_ALIVE(&g_Player2))
		cam->deadBottom = 0xC0;
}
