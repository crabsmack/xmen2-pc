/* updates.h - is a newer release out? (updates.cpp; docs/NOTES.md "A new release, said in the launcher") */
#pragma once

#include <string>

void updates_load(void);              /* xmen2.ini's [updates] */
void updates_poll(void);              /* every launcher frame: asks when it is due, takes the answer */
std::string updates_newer(void);      /* the newer release's number ("1.12.0"); "" none, turned off, or a dev build */
std::string updates_page(const std::string &version);   /* where it is downloaded */

bool updates_nobody_there(void);      /* a test's launcher, or one a script started: no connection, no browser */
bool updates_offered(void);           /* this build has a release's number, so there is something to compare */
bool updates_on(void);                /* the player's choice, kept at once */
void updates_set_on(bool on);

bool updates_answered(void);          /* tests: nothing is being asked now */
void updates_age(int seconds);        /* tests: as if what was asked had been asked that much earlier */
void updates_close(void);             /* the program is about to end: a moment for an answer on its way */
