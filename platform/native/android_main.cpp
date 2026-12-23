/* android_main.cpp - the Android app's entry point: SDLActivity (SDL2's Java side) loads libmain.so and calls
 * SDL_main on a thread of its own; this calls the runner's main (built as xmen2_main: native.cmake).
 *
 * The app has no folder of its own beside a program: xmen2.ini, the log, crash reports and recordings live
 * in its files folder on shared storage (Android/data/<package>/files), which a USB or adb copy can reach and
 * which goes with the app. The player's ROM is found there too (main.cpp's find_rom: any file of the
 * cartridge's size that passes the check).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <android/log.h>
#include <SDL.h>

#include "android_host.h"

int xmen2_main(int argc, char **argv);

/* The last exit handler (registered first, so every one of the runner's has run): out without the libraries'
   destructors. The app's Java threads still run and would use SDL's mutexes after them (an abort, or a hang). */
static void leave(void)
{
    android_leave();
    usleep(100000);
    fflush(nullptr);
    _exit(0);
}

/* build.txt, as in the PC packages: the log's "build" line and crash reports read it, and without one a run is a
   dev build's, which records every session's inputs. Written at each start, as an update keeps the folder. */
#ifndef XMEN2_ANDROID_COMMIT
#define XMEN2_ANDROID_COMMIT ""   /* tools/android_build.py --version gives it */
#endif
static void build_txt(void)
{
    static const char commit[] = XMEN2_ANDROID_COMMIT;
    if (!commit[0]) { remove("build.txt"); return; }
    FILE *f = fopen("build.txt", "w");
    if (!f) return;
    fprintf(f, "v%s %s\n", android_version().c_str(), commit);
    fclose(f);
}

/* dev.env in the files folder (testing: adb push): KEY=VALUE lines for the runner's environment (XMEN2_...) */
static void dev_env(void)
{
    FILE *f = fopen("dev.env", "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
    }
    fclose(f);
}

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char **argv)
{
    (void)argc;
    atexit(leave);
    const char *dir = SDL_AndroidGetExternalStoragePath();
    if (!dir) dir = SDL_AndroidGetInternalStoragePath();
    if (!dir || chdir(dir) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "xmen2", "no files folder: %s", SDL_GetError());
        exit(1);
    }
    setenv("XMEN2_DATA_DIR", dir, 1);   /* options.cpp: the folder that stands for the program's */
    build_txt();
    dev_env();
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");   /* Back is the menu's (host_sdl.cpp) */
    __android_log_print(ANDROID_LOG_INFO, "xmen2", "files: %s", dir);
    /* the launcher as on a double-click: unless xmen2.ini's [launcher] show = 0, or asked for by the menu */
    char name[] = "xmen2", flag[] = "--launcher";
    char *av[] = { argv && argv[0] ? argv[0] : name, android_want_launcher() ? flag : nullptr, nullptr };
    /* the process ends with the game: the runner's state is made once per process, and Android would
       otherwise start the next session in this one */
    exit(xmen2_main(av[1] ? 2 : 1, av));
}
