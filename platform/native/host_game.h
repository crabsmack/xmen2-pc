/* host_game.h - this game's answers for the shared window code (controls.cpp, shader.cpp), the same in every port
 * that has it.
 */
#pragma once

#define HOST_PLAYERS     4                /* players with controls of their own */
#define HOST_SIX_BUTTONS 1                /* the game reads X, Y, Z and Mode too */
#define HOST_INI_NAME    "xmen2.ini"      /* the options' file, named in messages */
#define HOST_HUD_LEFT    0.0f             /* the on-screen D-pad stays above this part of the screen's height; 0: in the corner,
                                             over player 1's health and lives (0.20f clears them) */

#include "native.h"   /* declares options_exe_dir, options_shader_preset, options_ini_get and options_ini_write */
