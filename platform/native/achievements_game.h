/* achievements_game.h - this game's names for the shared RetroAchievements client (achievements.cpp, http.cpp), the
 * same in every port that has it: the program's name in the User-Agent, the prefix of its test switches, its
 * settings file's name, and where the 68000's work RAM image comes from.
 */
#pragma once

#include <stdint.h>
#include "native.h"   /* declares options_exe_dir, options_ini_get and options_ini_write */

#define ACH_AGENT_NAME "xmen2-pc"              /* the User-Agent's product: "xmen2-pc/1.7.0 (Windows 11)" */
#define ACH_ENV(name)  "XMEN2_" name           /* the tests' switches: XMEN2_RA_FAKE, XMEN2_RA_SKIP_RESTORE, ... */
#define ACH_INI_NAME   "xmen2.ini"             /* where [achievements] is kept (the options' file) */
#define ACH_LOG_TAG    "[achievements]"

/* Work RAM ($FF0000-$FFFFFF) as the 68000 sees it, big-endian, 65,536 bytes: the image the sync rows are made
   from (game/runtime/export.cpp). achievements.cpp reads it at A^1, Genesis Plus GX's layout that the Mega Drive
   sets are made on. */
extern "C" void xm_export_ram(uint8_t ram[0x10000]);
static inline void ach_game_ram(uint8_t ram[0x10000]) { xm_export_ram(ram); }
