/* crash_report.cpp - what a played run leaves when it stops (docs/NOTES.md "Crash reports").
 *
 * A played run keeps its inputs in memory (capture.cpp capture_record_memory). A stop (a host exception,
 * crash_win.cpp; one of the port's own fatal errors, native_rt.cpp xm_stopping) writes
 *
 *   crash-reports/<UTC time>/report.txt     why, the stack, the build, the frame, the options, the replay
 *   crash-reports/<UTC time>/inputs.input   every frame's pads from power-on, a --record-inputs file
 *
 * beside the program, or in the user's app-data folder when that can't be written. A run that ends any
 * other way writes nothing. No path, user or computer name goes in: a player sends the folder.
 *
 * The inputs are those of the timeline the game was on: a quick load, a rewind and a rollback replace what
 * followed them. Online they are every seat's rows as this seat's game last ran them, the last ones
 * perhaps still guesses: what the stopped frame ran with, which a playtest's recording leaves out.
 *
 * XMEN2_CRASH_REPORTS=DIR: the folders go in DIR, in headless runs too (0: no reports). The tests' stops:
 * XMEN2_CRASH_FRAME=N (a host exception, crash_win.cpp), XMEN2_CRASH_GAME_FRAME=N (one on the game's own stack)
 * and XMEN2_STOP_FRAME=N (a fatal error, main.cpp).
 * `uv run tools/capture.py crash FOLDER` replays one; tools/crashcheck.py checks all of it.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <filesystem>
#include <string>

#include "diag.h"
#include "native.h"

extern "C" void xm_set_crash_note(void (*note)(void));   /* game/runtime/crash_win.cpp */
extern "C" const char *xm_crash_text(void);              /* ... the "[crash]" lines so far */

namespace {

bool s_on, s_played, s_written;
std::string s_dir;   /* XMEN2_CRASH_REPORTS */

/* the new folder, "" if there is nowhere to make one; *shown: how the log names it */
std::string make_folder(const char *stamp, std::string *shown)
{
    namespace fs = std::filesystem;
    const std::string places[] = { s_dir.empty() ? options_exe_dir() : s_dir, s_dir.empty() ? options_user_dir() : "" };
    for (const std::string &base : places) {
        if (base.empty()) continue;
        std::error_code ec;
        fs::path all = s_dir.empty() ? fs::path(base) / "crash-reports" : fs::path(base);
        fs::create_directories(all, ec);
        for (int i = 1; i < 100; i++) {   /* two in one second (seats side by side): -2, -3, ... */
            std::string name = i == 1 ? stamp : std::string(stamp) + "-" + std::to_string(i);
            if (!fs::create_directory(all / name, ec)) {
                if (ec) break;
                continue;
            }
            *shown = "crash-reports/" + name + (&base == &places[1] ? " in the user's app-data folder (xmen2-pc)" : "");
            return (all / name).string();
        }
    }
    return "";
}

void write_report(const std::string &why, const std::string &stack)
{
    if (!s_on || s_written) return;
    s_written = true;   /* first: a fault in here ends it */
    char stamp[32], when[32];
    time_t t = time(nullptr);
    struct tm *g = gmtime(&t);
    if (!g || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", g) || !strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", g)) return;
    std::string shown, dir = make_folder(stamp, &shown);
    if (dir.empty()) {
        fprintf(stderr, "[crash] nowhere to write a crash report\n");
        return;
    }
    const uint64_t frames = capture_record_frames();
    const bool inputs = frames && capture_record_write(dir + "/inputs.input");
    /* the game's options as it began, the picture's and sound's as they are now (F9, F10) */
    const std::string game = capture_record_options(), look = options_replay_look(game);
    const std::string opts = game + (game.empty() || look.empty() ? "" : ",") + look;
#ifdef _WIN32
    const char *exe = "XMen2.exe";
#else
    const char *exe = "./xmen2";
#endif
    if (FILE *f = fopen((dir + "/report.txt").c_str(), "w")) {
        fprintf(f, "X-Men 2: Clone Wars (native PC port) stopped.\n\n");
        fprintf(f, "Why:     %s\n", why.c_str());
        fprintf(f, "Frame:   %llu since power-on\n", (unsigned long long)frames);
        fprintf(f, "Build:   %s\n", diag_build().c_str());
        fprintf(f, "System:  %s\n", diag_os().c_str());
        fprintf(f, "Time:    %s UTC\n", when);
        if (s_played) fprintf(f, "Played:  %s\n", diag_played().c_str());
        fprintf(f, "Online:  %s\n", netplay_enabled() ? "yes (the inputs are every player's)" : "no");
        fprintf(f, "Options: %s\n", opts.c_str());
        fprintf(f, "Inputs:  %s\n", inputs ? "inputs.input" : frames ? "could not be written" : "none: no frame was played");
        if (!stack.empty()) fprintf(f, "\n%s", stack.c_str());
        fprintf(f, "\nTo report it: attach this folder, zipped, to https://github.com/crabsmack/xmen2-pc/issues.\n"
                   "inputs.input holds this session's controller inputs and the options they were played with: no\n"
                   "picture, sound, names or paths.\n");
        const std::string gap = capture_record_gap();
        if (inputs && !gap.empty())
            fprintf(f, "\nThe inputs alone don't replay this game: %s.\n", gap.c_str());
        else if (inputs) {
            /* the frames after the stop: a replay that gets past it says so by ending normally */
            fprintf(f, "\nThe replay, with the same build:\n  %s xmen2.bin --benchmark %llu --input-script inputs.input --session %llu",
                    exe, (unsigned long long)(frames + 600), (unsigned long long)machine_session_seed());
            if (capture_record_scene() >= 0) fprintf(f, " --scene %d", capture_record_scene());
            fprintf(f, " --options %s\n", opts.c_str());
        }
        fclose(f);
    }
    fprintf(stderr, "[crash] a report and the session's inputs (%llu frames) are in %s\n", (unsigned long long)frames, shown.c_str());
    fflush(nullptr);   /* every open file: the process may end without closing them */
}

void on_crash(void)   /* a host exception, its stack printed */
{
    diag_crash_note();
    std::string text = xm_crash_text(), why = text.substr(0, text.find('\n'));
    if (why.rfind("[crash] ", 0) == 0) why.erase(0, 8);
    write_report(why, text);
}

void on_stop(const char *why) { write_report(why, ""); }

}  // namespace

void crash_report_install(bool played)
{
    const char *d = getenv("XMEN2_CRASH_REPORTS");
    s_played = played;
    s_on = d && *d ? strcmp(d, "0") != 0 : played;
    if (d && *d && s_on) s_dir = d;
    if (s_on) capture_record_memory();
    if (!s_on && !played) return;
    xm_set_crash_note(on_crash);   /* the log's note, whether or not a report follows */
    xm_set_stop_hook(on_stop);
}
