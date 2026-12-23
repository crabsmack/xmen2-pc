/* host_game.h - this game's answers for the shared window code (controls.cpp, shader.cpp), the same in every port
 * that has it.
 */
#pragma once

#define HOST_PLAYERS     4                /* players with controls of their own */
#define HOST_SIX_BUTTONS 1                /* the game reads X, Y, Z and Mode too */
#define HOST_INI_NAME    "xmen2.ini"      /* the options' file, named in messages */

#include "native.h"   /* declares options_exe_dir, options_shader_preset, options_ini_get and options_ini_write */
