/* online_game.h - this game's names for the shared online pieces (joincode.cpp, room.cpp), which are the same in
 * every port that has them: what its codes and its room's packets start with, the prefix of its test switches
 * and its name in the version message.
 */
#pragma once

#define ONLINE_CODE_PREFIX "XM2"          /* in front of every join code (a code's payload starts with a digit 4-7) */
#define ONLINE_ROOM_MAGIC  "XM2ROOM1 "    /* the room protocol's first word, then a space: another game's room never
                                             seats this game's players */
#define ONLINE_ENV(name)   "XMEN2_" name  /* the tests' switches: XMEN2_ROOM_BIND, XMEN2_ROOM_VERSION */
#define ONLINE_GAME_NAME   "X-Men 2 for PC"   /* "...the same version of NAME" */
