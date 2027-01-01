/* host_sdl.cpp - the native runner's window, input and sound (phase 5 P8): the game played on the
 * PC. SDL2 for the window, the keyboard and game controllers and the audio device; the sound chips
 * and their mixer are the engine's (audio/: ymfm's YM2612, the SN76489, the cycle-stamped event
 * queue the Z80's writes go into, audio.c's device bridge).
 *
 *   The players' keys and controllers are controls.cpp's (the launcher's Controls page, xmen2.ini's
 *   [player1]..[player4]); by default the keyboard is player 1's: arrows; Z = A, X = B, C = C,
 *   Enter = Start; A = X, S = Y, D = Z, Q = Mode; game controllers are players 1-4 in plug-in order
 *   (an unplugged one frees its player): D-pad or left stick; X = A, A = B, B = C, Start;
 *   LB = X, Y = Y, RB = Z, Back = Mode; Rewind (held: Backspace, a controller's left trigger).
 *   Esc or closing the window quits. F5 quick save, F6 the next slot, F7 quick load (rewind.cpp).
 * XMEN2_PAD_SELFTEST=1: the slots checked with virtual controllers, headless (host_pad_selftest).
 * On a touchscreen (Android) the on-screen buttons are player 1's (touch.cpp; XMEN2_TOUCH_SELFTEST=1), and an
 * in-game menu stands for the F keys (menu_open).
 * Frames are paced to the NTSC rate (59.92 Hz) by the clock (high_fps: present.cpp's clock); F11
 * toggles fullscreen, F9 high_fps, F10 widescreen (from the next screen), F8 the shader preset
 * (shader_preset, shader.cpp: the picture through a RetroArch .slangp preset), F4 the next scaling
 * (sharp_bilinear, integer, nearest: draw()), F12 saves the game's picture as a PNG (screenshot.cpp).
 * The renderer is Direct3D 11 on Windows where it can be (SDL's default, Direct3D 9, loses its
 * device when the window moves to another monitor or the displays change, and the picture froze
 * while the game and its music went on); a device reset or 30 failed draws in a row rebuild the
 * renderer and its texture.
 */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include "audio.h"
#include "audio/event_queue.h"
#include "audio/mixer.h"
#include "genesis_clocks.h"
#include "video/genesis_bus.h"
}
#include "controls.h"
#include "diag.h"
#include "host_sdl.h"
#include "native.h"
#include "osd_font.h"
#include "shader.h"
#include "touch.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#ifdef __ANDROID__
#include <dlfcn.h>
#include <unistd.h>
#include <android/native_window.h>
#include <SDL_syswm.h>
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"
#include "android_host.h"
#endif
#endif

/* a run started without a ROM (main.cpp find_rom): what went wrong, and the ROM to play */
/* Windows: the program is a console program (its output is for the command line and the harness), so a
   start from Explorer gets a console window of its own, empty but for log lines. A played run that is
   the only process on its console (a double-click; a terminal or a script shares theirs) lets it go:
   the window closes, and what a player must know comes in message boxes (host_message, netplay's
   failures). Output a parent redirected (pipes) is unaffected. true: the log has nowhere to go (that
   console let go; on Linux, stderr closed or /dev/null, as a start from a file manager), so main.cpp
   writes it to xmen2.log (diag.cpp). */
bool host_detach_lone_console(void)
{
#ifdef _WIN32
    /* stderr redirected by the parent (RecompLauncher's pipe, a file) still goes there: only a log that
       was the console's (or no handle at all) has nowhere to go */
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    bool none = !h || h == INVALID_HANDLE_VALUE, console = !none && GetFileType(h) == FILE_TYPE_CHAR;
    DWORD pids[2];
    if (GetConsoleWindow() && GetConsoleProcessList(pids, 2) == 1) {
        FreeConsole();
        return console || none;
    }
    return none || (console && !GetConsoleWindow());   /* a launcher's hidden console (CREATE_NO_WINDOW) */
#else
    struct stat a, n;
    if (fstat(2, &a) != 0) return true;
    return S_ISCHR(a.st_mode) && stat("/dev/null", &n) == 0 && a.st_rdev == n.st_rdev;
#endif
}

void host_message(const char *text)
{
    if (getenv("XMEN2_NO_MESSAGEBOX")) {   /* tests: the text, no dialog on the desktop */
        fprintf(stderr, "[native] message: %s\n", text);
        return;
    }
    if (SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "X-Men 2: Clone Wars", text, nullptr) != 0)
        fprintf(stderr, "[native] %s\n", text);
}

/* a file picker: filter is Windows' ("Name\0*.a;*.b\0...\0"), glob the same patterns for zenity
   ("*.a *.b"); title has no single quote */
static bool pick_file(char *path, size_t cap, const char *filter, const char *glob, const char *title)
{
#ifdef _WIN32
    (void)glob;
    OPENFILENAMEA o = {};
    path[0] = 0;
    o.lStructSize = sizeof o;
    o.lpstrFilter = filter;
    o.lpstrFile = path;
    o.nMaxFile = (DWORD)cap;
    o.lpstrTitle = title;
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&o) != 0;
#else
    (void)filter;
    /* zenity (GNOME and most desktops) or kdialog (KDE); neither: false */
    std::string z = std::string("zenity --file-selection --title='") + title + "' --file-filter='" + glob +
                    "' --file-filter='*' 2>/dev/null";
    std::string k = std::string("kdialog --getopenfilename . '") + glob + "' 2>/dev/null";
    const char *const cmds[] = { z.c_str(), k.c_str() };
    for (const char *cmd : cmds) {
        FILE *p = popen(cmd, "r");
        if (!p) continue;
        bool got = fgets(path, (int)cap, p) != nullptr;
        int rc = pclose(p);
        if (got) {
            size_t n = strlen(path);
            while (n && (path[n - 1] == '\n' || path[n - 1] == '\r')) path[--n] = 0;
            if (n) return true;
        }
        if (WIFEXITED(rc) && WEXITSTATUS(rc) == 1) return false;   /* it ran and was cancelled: not the next one */
    }
    return false;
#endif
}

bool host_pick_rom(char *path, size_t cap)
{
    if (const char *t = getenv("XMEN2_PICK_ROM_TEST")) {   /* testing: the picker's answer ("" = cancelled) */
        snprintf(path, cap, "%s", t);
        return *t != 0;
    }
#ifdef __ANDROID__
    /* the system's picker; the chosen file arrives as rom.new and takes rom.md's place once it is the game.
       false: path holds why ("" = cancelled) */
    std::string got, why, dst = options_exe_dir() + "/rom.md";
    if (android_pick_rom(&got, &why)) {
        why = rom_check_path(got.c_str());
        if (why.empty()) {
            if (rename(got.c_str(), dst.c_str()) == 0) { snprintf(path, cap, "%s", dst.c_str()); return true; }
            why = "The ROM could not be kept in the app's folder.";
        } else {
            why = "That file isn't X-Men 2: Clone Wars (USA/Europe). Other versions of the cartridge aren't supported.";
        }
        remove(got.c_str());
    }
    snprintf(path, cap, "%s", why.c_str());
    return false;
#endif
    return pick_file(path, cap, "Genesis ROM (*.bin, *.md, *.gen)\0*.bin;*.md;*.gen\0All files\0*.*\0", "*.bin *.md *.gen",
                     "X-Men 2: Clone Wars - choose your ROM (USA/Europe)");
}

bool host_pick_shader(char *path, size_t cap)
{
    if (const char *t = getenv("XMEN2_PICK_SHADER_TEST")) {   /* testing: the picker's answer ("" = cancelled) */
        snprintf(path, cap, "%s", t);
        return *t != 0;
    }
    return pick_file(path, cap, "RetroArch shader preset (*.slangp)\0*.slangp\0All files\0*.*\0", "*.slangp",
                     "X-Men 2: Clone Wars - choose a shader preset (.slangp)");
}

static SDL_Window *s_win;
static SDL_Renderer *s_ren;
static SDL_Texture *s_tex;
static SDL_Texture *s_osd_tex;   /* shader_preset: the hotkeys' messages, drawn over the shaded picture */
static SDL_Texture *s_pre;       /* scaling=sharp_bilinear: the picture at a whole multiple, smoothed from there */
static int s_pre_w, s_pre_h;
static uint64_t s_next;         /* performance-counter time of the next frame */
static double s_period;          /* counter ticks per frame */
static bool s_at_started;        /* high_fps: the present clock has started */
static double s_at_base;         /* high_fps: performance-counter ticks at t_us 0 */
static int s_audio;
static bool s_rebuild;           /* the renderer's device was reset: make it again before drawing */
static bool s_vsync;             /* pacing=display: the renderer presents on the refresh */
static double s_disp_period;     /* counter ticks per refresh of the display the window opened on (0: unknown) */
static uint64_t s_last_flip;     /* when the last vsync'd present returned (the refresh grid off Windows) */
static double s_last_refresh;    /* the counter time of the refresh the last picture was for */
static uint64_t s_vsync_off_until; /* the display is holding presents back: the timer paces until then */
static uint64_t s_vsync_holds;   /* how often (stderr at the first) */
static int s_draw_fails;         /* failed draws in a row */
static void ptrace_open(void);   /* XMEN2_PRESENT_TRACE (below, with draw) */
static bool s_touch_ui = true;   /* the on-screen buttons over the picture (not over a waiting screen) */
static SDL_Rect s_shown_src, s_shown_dst;   /* the picture last drawn: its part of s_tex, and where on the window */
static void clock_reset(void);

#ifdef __ANDROID__
/* Android holds a game to 60 Hz on a faster display unless its window asks for more (Android 15 and later),
   and the window's surface is a new one each time the app comes back. ANativeWindow_setFrameRate is
   API 30's: looked up, so older systems still run. */
static void android_frame_rate(void)
{
    typedef int32_t (*SetRate)(ANativeWindow *, float, int8_t);
    /* by the library's name: RTLD_DEFAULT doesn't see libandroid from a library Java loaded */
    static void *lib = dlopen("libandroid.so", RTLD_NOW);
    static SetRate set_rate = lib ? (SetRate)dlsym(lib, "ANativeWindow_setFrameRate") : nullptr;
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (!s_win) return;
    if (!set_rate || !SDL_GetWindowWMInfo(s_win, &wm) || !wm.info.android.window) {
        fprintf(stderr, "[native] can't ask the display for its rate: %s\n", set_rate ? "no window surface" : "not in this Android");
        return;
    }
    float hz = g_opt.high_fps > 60 ? (float)g_opt.high_fps : 60.0f;
    int rc = set_rate(wm.info.android.window, hz, 0);
    fprintf(stderr, "[native] asked the display for %.0f Hz: %s\n", hz, rc == 0 ? "ok" : "refused");
}

/* How long each frame's work takes, told to Android (its performance hints), so it gives the game's threads cores and
   clocks that finish in time. Without them a phone took the game for light work: it ran on the small cores at a
   fifth of their speed, at 95% of the game's speed, and the sound slowed with it. API 33's, looked up; a phone
   without them runs as before. Work: the frame's time less the pacing waits; aimed at half a frame, as with high_fps
   each half has a picture due at its end. */
static uint64_t s_perf_waited;   /* counter ticks the pacing slept since the last frame */
static std::mutex s_perf_m;
static std::vector<int32_t> s_perf_tids;

void host_perf_thread(void)   /* the calling thread works for the picture (present.cpp's workers) */
{
    std::lock_guard<std::mutex> lk(s_perf_m);
    s_perf_tids.push_back((int32_t)gettid());
}

static struct {
    void *(*manager)(void);
    void *(*create)(void *, const int32_t *, size_t, int64_t);
    int (*report)(void *, int64_t);
    void (*close)(void *);
    void *session;
    size_t threads;   /* in the session */
    bool looked, on = true;
    std::vector<uint32_t> busy_us;
} s_perf;

static void perf_log(void)
{
    std::vector<uint32_t> &v = s_perf.busy_us;
    if (v.size() < 60) return;
    std::sort(v.begin(), v.end());
    diag_event("work a frame: p50 %.1f ms, p99 %.1f ms over %d frames, performance hints %s", v[v.size() / 2] / 1000.0,
               v[(v.size() - 1) * 99 / 100] / 1000.0, (int)v.size(), s_perf.session ? "on" : "off");
    v.clear();
}

void host_perf_frame(void)   /* a frame was shown: main.cpp's plat_frame_end, on the game's thread */
{
    const int64_t target_ns = 8300000;
    static uint64_t last;
    uint64_t t = SDL_GetPerformanceCounter(), waited = s_perf_waited;
    double ms = last ? (double)(t - last - std::min(waited, t - last)) * 1e3 / (double)SDL_GetPerformanceFrequency() : 0;
    last = t;
    s_perf_waited = 0;
    if (ms <= 0 || ms > 100) return;   /* the first; a pause, a wait for another player */
    s_perf.busy_us.push_back((uint32_t)(ms * 1000));
    if (s_perf.busy_us.size() >= 18000) perf_log();
    if (!s_perf.looked) {
        s_perf.looked = true;
        if (void *lib = dlopen("libandroid.so", RTLD_NOW)) {
            s_perf.manager = (void *(*)(void))dlsym(lib, "APerformanceHint_getManager");
            s_perf.create = (void *(*)(void *, const int32_t *, size_t, int64_t))dlsym(lib, "APerformanceHint_createSession");
            s_perf.report = (int (*)(void *, int64_t))dlsym(lib, "APerformanceHint_reportActualWorkDuration");
            s_perf.close = (void (*)(void *))dlsym(lib, "APerformanceHint_closeSession");
        }
        if (!s_perf.manager || !s_perf.create || !s_perf.report || !s_perf.close) {
            s_perf.on = false;
            fprintf(stderr, "[native] performance hints: not in this Android\n");
        }
    }
    if (!s_perf.on) return;
    std::vector<int32_t> tids;
    {
        std::lock_guard<std::mutex> lk(s_perf_m);
        if (!s_perf.session || s_perf.threads != s_perf_tids.size() + 1) tids = s_perf_tids;
        else { s_perf.report(s_perf.session, (int64_t)(ms * 1e6)); return; }
    }
    tids.push_back((int32_t)gettid());
    if (s_perf.session) s_perf.close(s_perf.session);
    void *m = s_perf.manager();
    s_perf.session = m ? s_perf.create(m, tids.data(), tids.size(), target_ns) : nullptr;
    s_perf.threads = tids.size();
    if (!s_perf.session) s_perf.on = false;
    fprintf(stderr, "[native] performance hints: %s (%d threads)\n", s_perf.session ? "on" : "refused", (int)tids.size());
}

/* The app left and shown again (the home gesture, another app, the screen off). The window loses the focus
   first; Android says the app is hidden a second or more later, and SDL stops this thread only then. In
   between, the game ran on where nobody saw it and the sound stuttered. So the game stops at the first sign:
   the sound fades out and host_input waits (android_held) until the app is shown and has the focus again.
   The recording is written each time: a hidden app is usually ended without notice.
   Online the other player's game goes on, so this one does too until Android stops it: only being hidden
   ends its sound. */
static bool s_away, s_hidden;

static bool android_held(void)
{
    if (!s_away) return false;
    if (s_hidden || !(SDL_GetWindowFlags(s_win) & SDL_WINDOW_INPUT_FOCUS)) return true;
    s_away = false;
    clock_reset();
    if (s_audio) audio_set_playback_enabled(1);
    fprintf(stderr, "[native] going on\n");
    return false;
}

static void android_app_event(const SDL_Event &e)
{
    bool lost = e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST && !netplay_enabled();
    if (lost || e.type == SDL_APP_WILLENTERBACKGROUND) {
        if (!lost) s_hidden = true;
        if (!s_away) {
            s_away = true;
            touch_release();
            if (s_audio) audio_fade_out();
            capture_record_save();
            perf_log();
        }
        fprintf(stderr, "[native] %s\n", lost ? "focus lost: waiting" : "hidden");
    } else if (e.type == SDL_APP_DIDENTERFOREGROUND) {
        s_hidden = false;
        android_frame_rate();
        /* the new surface starts at swap interval 1 (SDL sets ours only on the first): with more pictures a
           second than Android shows, each present would wait for the screen and the game run slow */
        int vs = SDL_GL_SetSwapInterval(0);
        if (vs != 0) fprintf(stderr, "[native] swap interval: %s\n", SDL_GetError());
        fprintf(stderr, "[native] shown again\n");
    }
}
#endif

/* the renderer and the frame's texture, (re)made; 0 when there is none */
/* SDL found no graphics driver it can use and draws on the CPU (GitHub issue #7: "5 to 8 fps" on a 4K, 240 Hz
   display, where a picture takes 40 ms). It shows only the game's own frames (high_fps=auto is off; a rate
   the player set stays) and scales without the smoothing pass, so a picture takes 10 to 12 ms there. Testing:
   XMEN2_SOFTWARE_TEST=0 draws as a graphics card would (the control). */
static bool s_software;

static int make_renderer(void)
{
    shader_close();   /* its objects are the old device's */
    touch_draw_reset();
    if (s_osd_tex) { SDL_DestroyTexture(s_osd_tex); s_osd_tex = nullptr; }
    if (s_pre) { SDL_DestroyTexture(s_pre); s_pre = nullptr; s_pre_w = s_pre_h = 0; }
    if (s_tex) { SDL_DestroyTexture(s_tex); s_tex = nullptr; }
    if (s_ren) { SDL_DestroyRenderer(s_ren); s_ren = nullptr; }
#ifdef _WIN32
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");
    s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED);
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "");
#else
    if (!options_shader_preset().empty()) {   /* shader.cpp's runtime there is OpenGL; else SDL's own choice */
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
        s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED);
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "");
    }
#endif
    if (!s_ren) s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED);
    if (!s_ren) s_ren = SDL_CreateRenderer(s_win, -1, 0);
    if (!s_ren) { fprintf(stderr, "[native] SDL renderer: %s\n", SDL_GetError()); return 0; }
    /* pacing=display: the present waits for the display's refresh */
    s_vsync = g_opt.pacing && SDL_RenderSetVSync(s_ren, 1) == 0;
    s_vsync_off_until = 0;
    if (g_opt.pacing && !s_vsync) fprintf(stderr, "[native] pacing=display: no vsync (%s), the timer paces\n", SDL_GetError());
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    s_tex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 512, 480);
    if (!s_tex) { fprintf(stderr, "[native] SDL texture: %s\n", SDL_GetError()); return 0; }
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(s_ren, &info) == 0) {
        fprintf(stderr, "[native] renderer: %s\n", info.name);
        const char *t = getenv("XMEN2_SOFTWARE_TEST");
        s_software = (info.flags & SDL_RENDERER_SOFTWARE) && !(t && *t == '0');
        if (s_software) {
            fprintf(stderr, "[native] no graphics driver SDL can use: the picture is drawn on the CPU, "
                            "without the smoothing pass%s\n", options_high_fps_auto() ? " or frames in between" : "");
            if (options_high_fps_auto() && g_opt.high_fps) {
                options_detect_display(0, 0, 0, false);
                present_reset();
            }
        }
    }
    shader_open(s_ren);   /* shader_preset (shader.cpp); nothing when it is unset */
    if (!options_shader_preset().empty()) {
        s_osd_tex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 512, 256);
        if (s_osd_tex) SDL_SetTextureBlendMode(s_osd_tex, SDL_BLENDMODE_BLEND);
    }
    s_rebuild = false;
    s_draw_fails = 0;
    return 1;
}

/* The controllers (controls.cpp): each player's, plugged in and out while playing. A change shows on
   the picture ("PLAYER 2: Xbox Controller") once the game is running; host_open's own scan doesn't. */
static bool s_pads_osd;

static void pad_event(const SDL_Event &e)
{
    std::string msg = controls_event(e);
    if (!msg.empty() && s_pads_osd) {
        for (char &c : msg) c = (char)toupper((unsigned char)c);
        host_osd(msg.c_str());
    }
}

static void pads_scan(void)   /* those present at SDL_Init */
{
    controls_devices_init();
}

int host_open(const char *title)
{
    SDL_SetMainReady();
    controls_sdl_hints();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[native] SDL: %s\n", SDL_GetError());
        return 0;
    }
    /* high_fps / widescreen auto: the display the window opens on (centred on the first); a failed
       query leaves both off */
    SDL_DisplayMode dm = {};
    if (SDL_GetDesktopDisplayMode(0, &dm) != 0) dm = SDL_DisplayMode{};
    if (const char *t = getenv("XMEN2_DISPLAY_TEST"))   /* testing: W,H,HZ in place of the display's */
        if (sscanf(t, "%d,%d,%d", &dm.w, &dm.h, &dm.refresh_rate) != 3) dm = SDL_DisplayMode{};
    options_detect_display(dm.w, dm.h, dm.refresh_rate, true);
    Uint32 wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
#ifdef __ANDROID__
    wflags |= SDL_WINDOW_FULLSCREEN_DESKTOP;   /* the system bars hidden */
#endif
    s_win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, (g_opt.widescreen ? ws_canvas_width() : 320) * 3,
                             224 * 3, wflags);
#ifdef __ANDROID__
    /* started behind the lock screen, or left at once: there is no surface until the app is shown. The event
       pump waits while it is hidden, so this counts only time on screen (10 s) */
    for (int i = 0; !s_win && i < 200; i++) {
        if (i == 0) fprintf(stderr, "[native] no window yet (%s): waiting to be shown\n", SDL_GetError());
        SDL_Event e;
        while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT) return 0;
        SDL_Delay(50);
        s_win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 320 * 3, 224 * 3, wflags);
    }
#endif
    if (!s_win) { fprintf(stderr, "[native] SDL window: %s\n", SDL_GetError()); return 0; }
    if (getenv("XMEN2_FULLSCREEN")) SDL_SetWindowFullscreen(s_win, SDL_WINDOW_FULLSCREEN_DESKTOP);   /* as F11 (measuring) */
    int tw, th;   /* testing: XMEN2_WINDOW_SIZE=W,H the window's size in place of 3x (scaling's checks) */
    if (const char *t = getenv("XMEN2_WINDOW_SIZE"))
        if (sscanf(t, "%d,%d", &tw, &th) == 2 && tw > 0 && th > 0) SDL_SetWindowSize(s_win, tw, th);
    if (!make_renderer()) return 0;
#ifdef __ANDROID__
    android_frame_rate();
#endif
    pads_scan();
    touch_load();
    s_audio = audio_init((int)GENESIS_PSG_SAMPLE_RATE_NTSC) == 0;
    if (s_audio) audio_set_playback_enabled(1);
    else fprintf(stderr, "[native] no audio device: playing silent\n");
    s_period = (double)SDL_GetPerformanceFrequency() * 262.0 * 3420.0 / 53693175.0;   /* one NTSC frame */
    s_disp_period = dm.refresh_rate > 0 ? (double)SDL_GetPerformanceFrequency() / dm.refresh_rate : 0;
    s_next = SDL_GetPerformanceCounter();
    ptrace_open();
    diag_open(s_win, s_ren, s_audio);   /* the log's header: build, system, GPU, displays, options */
    return 1;
}

[[noreturn]] static void quit_game(const char *how)
{
    diag_event("quit (%s)", how);
    audio_close();
    SDL_Quit();
    exit(0);
}

#ifdef __ANDROID__
static void menu_open(void);
static bool s_menu_want;

/* the controller's Back/Select, unless it is bound on the Controls page */
static bool menu_event(const SDL_Event &e)
{
    if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_AC_BACK) return !e.key.repeat;
    /* a touch: only where there is neither a controller to press Back on nor the on-screen buttons' own */
    if (e.type == SDL_FINGERDOWN) return !controls_player_pad(0) && g_touch.show == TOUCH_OFF;
    if (e.type != SDL_CONTROLLERBUTTONDOWN || e.cbutton.button != SDL_CONTROLLER_BUTTON_BACK) return false;
    for (int p = 0; p < CTL_PLAYERS; p++)
        for (int b = 0; b < CB_COUNT; b++)
            for (int s = 0; s < CTL_SLOTS; s++)
                if (g_controls[p].pad[b][s].kind == PadIn::BUTTON && g_controls[p].pad[b][s].code == SDL_CONTROLLER_BUTTON_BACK) return false;
    return true;
}
#endif

void host_input(uint16_t pads[4])
{
    s_pads_osd = true;
    SDL_Event e;
    controls_poll();   /* keys Steam types for a controller's buttons are kept from the loop below and from controls_mask */
#ifdef __ANDROID__
    for (;;) {
        if (!SDL_PollEvent(&e)) {
            if (!android_held()) {
                if (touch_take_menu()) s_menu_want = true;
                if (!s_menu_want) break;
                s_menu_want = false;
                menu_open();
                continue;
            }
            if (!SDL_WaitEventTimeout(&e, 100)) continue;
        }
#else
    while (SDL_PollEvent(&e)) {
#endif
        diag_sdl_event(&e);   /* the log's window, device and display events */
        if (e.type == SDL_QUIT || (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE))
            quit_game(e.type == SDL_QUIT ? "the window closed" : "Escape");
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F11 && !e.key.repeat) {
            Uint32 f = SDL_GetWindowFlags(s_win);
            bool full = !(f & SDL_WINDOW_FULLSCREEN_DESKTOP);
            SDL_SetWindowFullscreen(s_win, full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
            host_osd(full ? "FULLSCREEN" : "WINDOWED");
            diag_window("F11");
        }
        /* phase 6 R1: the two presentation options; each hotkey's result goes to the log too */
        if (e.type == SDL_KEYDOWN && !e.key.repeat) {
            SDL_Scancode k = e.key.keysym.scancode;
            if (k == SDL_SCANCODE_F9) options_toggle_high_fps();
            if (k == SDL_SCANCODE_F10) options_toggle_widescreen();
            if (k == SDL_SCANCODE_F8) shader_toggle();
            if (k == SDL_SCANCODE_F4) options_toggle_scaling();
#ifndef __ANDROID__   /* a phone has its own, and the app's folder can't be opened there */
            if (k == SDL_SCANCODE_F12) screenshot_key();
#endif
            if (k == SDL_SCANCODE_F4 || k == SDL_SCANCODE_F8 || k == SDL_SCANCODE_F9 || k == SDL_SCANCODE_F10)
                diag_event("%s: options %s", SDL_GetScancodeName(k), options_effective_json().c_str());
            if (k == SDL_SCANCODE_F5 || k == SDL_SCANCODE_F6 || k == SDL_SCANCODE_F7)
                diag_event("%s (%s)", SDL_GetScancodeName(k), k == SDL_SCANCODE_F5 ? "quick save" : k == SDL_SCANCODE_F6 ? "next slot" : "quick load");
        }
        /* quick saves (rewind.cpp): F5 save, F6 the next slot, F7 load; Rewind held (controls.cpp, by
           default Backspace and a controller's left trigger) rewinds (below) */
        if (e.type == SDL_KEYDOWN && !e.key.repeat &&
            (e.key.keysym.scancode == SDL_SCANCODE_F5 || e.key.keysym.scancode == SDL_SCANCODE_F6 ||
             e.key.keysym.scancode == SDL_SCANCODE_F7)) {
            if (!rewind_on()) host_osd(netplay_enabled() ? "NO SAVES OR REWIND ONLINE" : "REWIND AND SAVES ARE OFF");
            else if (e.key.keysym.scancode == SDL_SCANCODE_F5) rewind_key_save();
            else if (e.key.keysym.scancode == SDL_SCANCODE_F6) rewind_key_slot();
            else if (e.key.keysym.scancode == SDL_SCANCODE_F7) rewind_key_load();
        }
        if (e.type == SDL_RENDER_DEVICE_RESET) s_rebuild = true;
        /* high_fps=auto follows the window to another display's rate (the wide view stays as it is) */
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED && options_high_fps_auto()) {
            SDL_DisplayMode dm = {};
            if (SDL_GetDesktopDisplayMode(e.window.data1, &dm) != 0) dm = SDL_DisplayMode{};
            options_detect_display(dm.w, dm.h, s_software ? 0 : dm.refresh_rate, false);
            present_reset();
        }
#ifdef __ANDROID__
        android_app_event(e);
        if (menu_event(e)) s_menu_want = true;
#endif
        pad_event(e);
        touch_event(e);
    }
    touch_update();
    for (int p = 0; p < 4; p++) pads[p] = controls_mask(p);
    /* the on-screen buttons are player 1's; a direction held on a controller or keyboard goes before theirs */
    const uint16_t ways = GPAD_UP | GPAD_DOWN | GPAD_LEFT | GPAD_RIGHT, touched = touch_mask();
    pads[0] |= pads[0] & ways ? touched & ~ways : touched;
    if (rewind_on()) {
        static bool was;
        bool held = controls_rewind_held() || touch_rewind_held();
        if (held != was) diag_event(held ? "rewind held" : "rewind let go");
        was = held;
        rewind_key_held(held);
    }
}

/* XMEN2_PAD_SELFTEST=1: the slots with SDL's virtual game controllers, headless (no window, no ROM).
   A controller attached after SDL_Init is found by host_open's scan and then announced by
   SDL_CONTROLLERDEVICEADDED, as one plugged in before launch; unplugged, plugged in again, a second
   one, the first replugged. Each step's slots are printed; exit 0 when every step holds. */
static int virtual_pad(bool generic = false)   /* its instance ID, or -1; generic: a joystick SDL has no mapping for */
{
    SDL_VirtualJoystickDesc d;
    SDL_zero(d);
    d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    d.type = generic ? SDL_JOYSTICK_TYPE_UNKNOWN : SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d.naxes = generic ? 2 : SDL_CONTROLLER_AXIS_MAX;
    d.nbuttons = generic ? 10 : SDL_CONTROLLER_BUTTON_MAX;
    d.nhats = generic ? 1 : 0;
    d.vendor_id = generic ? 0x1234 : 0;   /* its own GUID */
    d.product_id = generic ? 0x5678 : 0;
    d.name = generic ? "xmen2 selftest generic pad" : "xmen2 selftest pad";
    int index = SDL_JoystickAttachVirtualEx(&d);
    return index < 0 ? -1 : (int)SDL_JoystickGetDeviceInstanceID(index);
}

static SDL_Joystick *joy_of(int id)   /* an instance ID's open joystick */
{
    for (int p = 0; p < 4; p++)
        if (SDL_GameController *c = controls_player_pad(p))
            if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)) == id) return SDL_GameControllerGetJoystick(c);
    return SDL_JoystickFromInstanceID(id);
}

static void unplug(int id)
{
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_JoystickGetDeviceInstanceID(i) == id) { SDL_JoystickDetachVirtual(i); return; }
}

static void pump(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) pad_event(e);
}

int host_pad_selftest(void)
{
    SDL_SetMainReady();
    controls_sdl_hints();
    if (SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[native] pad selftest: SDL: %s\n", SDL_GetError());
        return 2;
    }
    controls_load();
    for (int p = 0; p < 4; p++) controls_defaults(p);   /* not this folder's xmen2.ini */
    g_keyboard_with_pad = false;
    int steps = 0, good = 0;
    auto pad_id = [](SDL_GameController *c) { return SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)); };
    auto expect = [&](const char *what, int p1, int p2) {   /* instance IDs in slots 1 and 2, -1 empty; 3-4 empty */
        int got[4];
        for (int n = 0; n < 4; n++) got[n] = controls_player_pad(n) ? (int)pad_id(controls_player_pad(n)) : -1;
        bool ok = got[0] == p1 && got[1] == p2 && got[2] == -1 && got[3] == -1;
        steps++;
        good += ok;
        fprintf(stderr, "[native] pad selftest: %s: slots %d %d %d %d (want %d %d -1 -1) %s\n", what, got[0], got[1], got[2],
                got[3], p1, p2, ok ? "ok" : "WRONG");
    };
    int a = virtual_pad();
    if (a < 0) {
        fprintf(stderr, "[native] pad selftest: no virtual controller: %s\n", SDL_GetError());
        return 2;
    }
    pads_scan();   /* host_open's, then the event SDL queued for it */
    pump();
    expect("one controller before launch", a, -1);
    auto expect_pads = [&](const char *what, uint16_t w0, uint16_t w1) {   /* players 1 and 2's bits; 3-4 none */
        uint16_t pads[4];
        host_input(pads);
        bool ok = pads[0] == w0 && pads[1] == w1 && !pads[2] && !pads[3];
        steps++;
        good += ok;
        fprintf(stderr, "[native] pad selftest: %s: pads %04x %04x %04x %04x (want %04x %04x 0 0) %s\n", what, pads[0], pads[1],
                pads[2], pads[3], w0, w1, ok ? "ok" : "WRONG");
    };
    if (SDL_Joystick *j = joy_of(a)) {   /* its button reaches player 1 only */
        SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_A, 1);
        expect_pads("its A button", GPAD_B, 0);
        /* Steam's desktop layout types Enter for it (controls_poll): the button alone; with the rule off Start too */
        SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_A, 0);
        expect_pads("let go", 0, 0);
        SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_A, 1);
        controls_test_key(SDL_SCANCODE_RETURN, true);
        expect_pads("A with a typed Enter: A alone", GPAD_B, 0);
        g_keyboard_with_pad = true;
        expect_pads("the same with keyboard_with_pad = 1: both", GPAD_B | GPAD_START, 0);
        controls_test_key(SDL_SCANCODE_RETURN, false);
        g_keyboard_with_pad = false;
        expect_pads("Enter let go", GPAD_B, 0);
        /* remapped: the south button is C, and the left stick (pushed right, past the dead zone) is nothing */
        controls_bind_pad(0, CB_C, 0, PadIn{PadIn::BUTTON, SDL_CONTROLLER_BUTTON_A, 0});
        g_controls[0].pad[CB_RIGHT][1] = PadIn();
        SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTX, 30000);
        expect_pads("remapped: A = C, no stick", GPAD_C, 0);
        controls_defaults(0);
        expect_pads("the defaults again: A = B, stick right", GPAD_B | GPAD_RIGHT, 0);
        g_controls[0].deadzone = 95;
        expect_pads("a dead zone past the stick", GPAD_B, 0);
        controls_defaults(0);
        /* Rewind (rewind.cpp): the left trigger by default, held; no pad bit; then unbound, not held */
        SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_TRIGGERLEFT, 30000);
        expect_pads("the left trigger: no game button", GPAD_B | GPAD_RIGHT, 0);
        bool rw = controls_rewind_held() && controls_rewind_held_by(0) && !controls_rewind_held_by(1);
        g_controls[0].pad[CB_REWIND][0] = PadIn();
        rw = rw && !controls_rewind_held();
        steps++;
        good += rw;
        fprintf(stderr, "[native] pad selftest: the left trigger is player 1's Rewind, unbound it is nothing: %s\n", rw ? "ok" : "WRONG");
        controls_defaults(0);
        SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
        SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_A, 0);
        SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTX, 0);
        /* player 1 with no controller: it goes to player 2 */
        g_controls[0].device = "none";
        controls_reassign();
        expect("player 1 set to none", -1, a);
        g_controls[0].device = "auto";
        controls_reassign();
    }
    unplug(a);
    pump();
    expect("unplugged", -1, -1);
    int a2 = virtual_pad();
    pump();
    expect("plugged in again", a2, -1);
    int b = virtual_pad();
    pump();
    expect("a second controller", a2, b);
    unplug(a2);
    pump();
    expect("the first unplugged", -1, b);
    int a3 = virtual_pad();
    pump();
    expect("the first plugged in again", a3, b);
    /* player 2 asks for this model by GUID (all the virtual ones share it): it takes the first plugged in */
    char guid[64];
    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(joy_of(a3)), guid, sizeof guid);
    g_controls[1].device = guid;
    controls_reassign();
    expect("player 2 pinned to the model: the first plugged in (b)", a3, b);
    g_controls[1].device = "auto";
    controls_reassign();   /* a settings change: plug-in order */
    expect("player 2 auto again", b, a3);
    /* a joystick SDL has no mapping for: mapped here, player 3, its buttons in order and its hat */
    int g = virtual_pad(true);
    pump();
    SDL_GameController *gc = controls_player_pad(2);
    bool mapped = gc && (int)pad_id(gc) == g;
    steps++;
    good += mapped;
    fprintf(stderr, "[native] pad selftest: a generic joystick is player 3: %s\n", mapped ? "ok" : "WRONG");
    if (mapped) {
        SDL_Joystick *j = SDL_GameControllerGetJoystick(gc);
        SDL_JoystickSetVirtualButton(j, 0, 1);
        SDL_JoystickSetVirtualButton(j, 9, 1);
        SDL_JoystickSetVirtualHat(j, 0, SDL_HAT_UP);
        uint16_t pads[4];
        host_input(pads);
        bool ok = pads[2] == (GPAD_B | GPAD_START | GPAD_UP) && !pads[0] && !pads[1];
        steps++;
        good += ok;
        fprintf(stderr, "[native] pad selftest: its button 1, button 10 and hat up: player 3 %04x (want %04x) %s; labels %s, %s\n",
                pads[2], GPAD_B | GPAD_START | GPAD_UP, ok ? "ok" : "WRONG",
                controls_pad_label(g_controls[2].pad[CB_B][0], 2).c_str(), controls_pad_label(g_controls[2].pad[CB_START][0], 2).c_str());
    }
    int bad = controls_selftest();
    steps++;
    good += bad == 0;
    fprintf(stderr, "[native] pad selftest: %d of %d steps ok\n", good, steps);
    SDL_Quit();
    return good == steps ? 0 : 1;
}

/* XMEN2_TOUCH_SELFTEST=1: the on-screen buttons (touch.cpp), headless: where they are on five screens at every
   size, what fingers on them press (through host_input, as in the game), and when they show. */
int host_touch_selftest(void)
{
    SDL_SetMainReady();
    controls_sdl_hints();
#ifdef _WIN32
    _putenv_s("XMEN2_TOUCH", "1");
#else
    setenv("XMEN2_TOUCH", "1", 1);
#endif
    if (SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[native] touch selftest: SDL: %s\n", SDL_GetError());
        return 2;
    }
    controls_load();
    for (int p = 0; p < CTL_PLAYERS; p++) controls_defaults(p);   /* not this folder's xmen2.ini */
    touch_load();
    g_touch = TouchSettings();
    int steps = 0, good = 0;
    auto check = [&](const std::string &what, bool ok) {
        steps++;
        good += ok;
        fprintf(stderr, "[native] touch selftest: %s %s\n", what.c_str(), ok ? "ok" : "WRONG");
    };
    struct Screen { const char *name; int w, h; float dpi; };
    static const Screen screens[] = {{"a 20:9 phone", 2424, 1080, 420}, {"a 16:9 handheld", 1920, 1080, 370}, {"a small 16:9 one", 1280, 720, 0},
                                     {"a 4:3 one", 1280, 960, 320}, {"a tablet", 2560, 1600, 280}};
    for (const Screen &sc : screens) {
        bool on_screen = true, apart = true;
        for (int size = TOUCH_SIZE_MIN; size <= TOUCH_SIZE_MAX; size += 10) {
            g_touch.size = size;
            touch_layout(sc.w, sc.h, sc.dpi);
            float x[TS_COUNT], y[TS_COUNT], rx[TS_COUNT], ry[TS_COUNT];
            for (int i = 0; i < TS_COUNT; i++) {
                touch_spot(i, &x[i], &y[i], &rx[i], &ry[i]);
                on_screen &= x[i] - rx[i] >= 0 && y[i] - ry[i] >= 0 && x[i] + rx[i] <= sc.w && y[i] + ry[i] <= sc.h;
            }
            for (int i = 0; i < TS_COUNT; i++)
                for (int j = 0; j < i; j++) {
                    bool round = i <= TS_C && j <= TS_C;   /* two circles; else their boxes */
                    apart &= round ? hypotf(x[i] - x[j], y[i] - y[j]) >= rx[i] + rx[j]
                                   : fabsf(x[i] - x[j]) >= rx[i] + rx[j] || fabsf(y[i] - y[j]) >= ry[i] + ry[j];
                }
        }
        check(std::string(sc.name) + ": every button on the screen", on_screen);
        check(std::string(sc.name) + ": no two overlap", apart);
    }
    g_touch.size = 100;
    const int W = 2424, H = 1080;
    touch_layout(W, H, 420);
    auto at = [&](int spot, float dx, float dy, float *px, float *py) {   /* dx, dy in the spot's half sizes */
        float x, y, rx, ry;
        touch_spot(spot, &x, &y, &rx, &ry);
        *px = x + dx * rx;
        *py = y + dy * ry;
    };
    auto finger = [&](Uint32 type, int id, float x, float y) {
        SDL_Event e;
        SDL_zero(e);
        e.type = type;
        e.tfinger.touchId = 1;
        e.tfinger.fingerId = id;
        e.tfinger.x = x / W;
        e.tfinger.y = y / H;
        SDL_PushEvent(&e);
    };
    auto on = [&](Uint32 type, int id, int spot, float dx = 0, float dy = 0) {
        float x, y;
        at(spot, dx, dy, &x, &y);
        finger(type, id, x, y);
    };
    auto pads = [&](const char *what, uint16_t w0) {
        uint16_t p[4];
        host_input(p);
        char t[160];
        snprintf(t, sizeof t, "%s: pads %04x %04x (want %04x 0000)", what, p[0], p[1], w0);
        check(t, p[0] == w0 && !p[1] && !p[2] && !p[3]);
    };
    pads("no finger", 0);
    const float d = 0.7f;
    struct Dir { const char *name; float x, y; uint16_t bits; };
    static const Dir dirs[] = {{"right", 1, 0, GPAD_RIGHT}, {"down right", 0.7f, 0.7f, GPAD_DOWN | GPAD_RIGHT}, {"down", 0, 1, GPAD_DOWN},
                               {"down left", -0.7f, 0.7f, GPAD_DOWN | GPAD_LEFT}, {"left", -1, 0, GPAD_LEFT}, {"up left", -0.7f, -0.7f, GPAD_UP | GPAD_LEFT},
                               {"up", 0, -1, GPAD_UP}, {"up right", 0.7f, -0.7f, GPAD_UP | GPAD_RIGHT}};
    on(SDL_FINGERDOWN, 1, TS_PAD);
    pads("the D-pad's middle", 0);
    for (const Dir &q : dirs) {
        on(SDL_FINGERMOTION, 1, TS_PAD, q.x * d, q.y * d);
        pads(q.name, q.bits);
    }
    finger(SDL_FINGERMOTION, 1, W * 0.45f, H - 21 * H / 68.0f);
    pads("the thumb slid far off to the right: still right", GPAD_RIGHT);
    on(SDL_FINGERDOWN, 2, TS_A);
    pads("... and A with another", GPAD_RIGHT | GPAD_A);
    float ax, ay, bx, by, r;
    touch_spot(TS_A, &ax, &ay, &r, &r);
    touch_spot(TS_B, &bx, &by, &r, &r);
    finger(SDL_FINGERMOTION, 2, (ax + bx) / 2, (ay + by) / 2);
    pads("... between A and B: both", GPAD_RIGHT | GPAD_A | GPAD_B);
    on(SDL_FINGERMOTION, 2, TS_B);
    pads("... slid onto B", GPAD_RIGHT | GPAD_B);
    on(SDL_FINGERDOWN, 3, TS_C);
    pads("... and C with a third", GPAD_RIGHT | GPAD_B | GPAD_C);
    on(SDL_FINGERUP, 1, TS_PAD);
    on(SDL_FINGERUP, 2, TS_B);
    on(SDL_FINGERUP, 3, TS_C);
    pads("all let go", 0);
    on(SDL_FINGERDOWN, 1, TS_B);
    on(SDL_FINGERUP, 1, TS_B);
    pads("a tap within one poll", GPAD_B);
    pads("... counts once", 0);
    on(SDL_FINGERDOWN, 1, TS_PAD, -d, 0);
    on(SDL_FINGERUP, 1, TS_PAD, -d, 0);
    on(SDL_FINGERDOWN, 1, TS_PAD, d, 0);
    pads("left tapped and right held within one poll: never both", GPAD_RIGHT);
    on(SDL_FINGERUP, 1, TS_PAD);
    on(SDL_FINGERDOWN, 1, TS_START);
    pads("Start", GPAD_START);
    on(SDL_FINGERUP, 1, TS_START);
    pads("... let go", 0);
#ifndef __ANDROID__   /* there the menu opens */
    check("the menu's button not pressed yet", !touch_take_menu());
    on(SDL_FINGERDOWN, 1, TS_MENU);
    pads("the menu's button: no game button", 0);
    check("... and the menu asked for once", touch_take_menu() && !touch_take_menu());
    on(SDL_FINGERUP, 1, TS_MENU);
#endif
    check("shown with no controller", touch_shown());
    on(SDL_FINGERDOWN, 1, TS_B);
    pads("B held", GPAD_B);
    int a = virtual_pad();
    if (a < 0) { fprintf(stderr, "[native] touch selftest: no virtual controller: %s\n", SDL_GetError()); return 2; }
    pads("a controller connected: B let go", 0);
    check("... and hidden", !touch_shown());
    on(SDL_FINGERUP, 1, TS_B);
    on(SDL_FINGERDOWN, 1, TS_B);
    pads("... a touch presses nothing", 0);
    on(SDL_FINGERUP, 1, TS_B);
    g_touch.show = TOUCH_ON;
    check("always: shown with a controller", touch_shown());
    if (SDL_Joystick *j = joy_of(a)) {
        SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_DPAD_LEFT, 1);
        pads("... whose D-pad moves", GPAD_LEFT);
        on(SDL_FINGERDOWN, 1, TS_PAD, d, 0);
        on(SDL_FINGERDOWN, 2, TS_C);
        pads("... before the screen's, which adds its C", GPAD_LEFT | GPAD_C);
        on(SDL_FINGERUP, 1, TS_PAD);
        on(SDL_FINGERUP, 2, TS_C);
        SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0);
        pads("... let go", 0);
    }
    g_touch.show = TOUCH_AUTO;
    g_controls[0].device = "none";
    controls_reassign();
    check("the controller given to player 2: shown for player 1", touch_shown() && controls_player_pad(1));
    g_controls[0].device = "auto";
    controls_reassign();
    check("... and back: hidden", !touch_shown());
    unplug(a);
    pads("the controller gone", 0);
    check("... shown again", touch_shown());
    g_touch.show = TOUCH_OFF;
    check("never: hidden with no controller", !touch_shown());
    g_touch.show = TOUCH_AUTO;
    SDL_Event k;
    SDL_zero(k);
    k.type = SDL_KEYDOWN;
    k.key.keysym.scancode = SDL_SCANCODE_VOLUMEUP;
    SDL_PushEvent(&k);
    pads("a key that is no game button", 0);
    check("... leaves them", touch_shown());
    k.key.keysym.scancode = SDL_SCANCODE_Z;
    SDL_PushEvent(&k);
    pads("a game key on a keyboard", 0);
    check("... hides them", !touch_shown());
    on(SDL_FINGERDOWN, 1, TS_B);
    pads("the next touch presses nothing", 0);
    check("... and shows them", touch_shown());
    fprintf(stderr, "[native] touch selftest: %d of %d steps ok\n", good, steps);
    SDL_Quit();
    return good == steps ? 0 : 1;
}

void host_screenshot(const char *path, const uint32_t *fb, int stride, int w, int h)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom((void *)fb, w, h, 32, stride * 4, SDL_PIXELFORMAT_ARGB8888);
    if (!s || SDL_SaveBMP(s, path) != 0) fprintf(stderr, "[native] screenshot %s: %s\n", path, SDL_GetError());
    if (s) SDL_FreeSurface(s);
}

/* XMEN2_WAV=path (dev, for recordings): the generated sound as a WAV (the engine's bit-exact tap,
   223,721 Hz stereo, from the first frame with sound), headless too: with no window, an audio device
   opened for it (SDL_AUDIODRIVER=dummy plays nothing) */
static void wav_stop(void) { audio_wav_stop(); }

static void wav_maybe_start(void)
{
    static bool tried;
    if (tried) return;
    tried = true;
    const char *path = getenv("XMEN2_WAV");
    if (!path || !*path) return;
    if (!s_audio) {
        SDL_SetMainReady();
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) s_audio = audio_init((int)GENESIS_PSG_SAMPLE_RATE_NTSC) == 0;
        if (s_audio) audio_set_playback_enabled(1);
    }
    if (s_audio && audio_wav_start(path) == 0) atexit(wav_stop);
    else fprintf(stderr, "[native] XMEN2_WAV: no audio device or can't write %s\n", path);
}

/* [rewind] sound = reversed: a rewind step's frame (frame C-1, played again after C) is heard
   backwards, so the steps C-1, C-2, ... are the sound before them backwards, end to end. A
   backwards frame is held back one frame: the last one, before the game plays on, the held picture's
   silence or a load, ends faded out, and the first sound after it starts faded in (no click where the
   wave turns round). The fades are an eighth of a frame (~2 ms). */
namespace {
struct Rev {
    std::vector<int16_t> fm, psg;   /* fm stereo pairs */
    uint32_t frame = 0;
    bool held = false;      /* a backwards frame waits */
    bool fade_in = false;   /* the next sound starts faded in */
} s_rev;

void ramp(int16_t *b, size_t n, int ch, bool in)
{
    size_t k = n / 8;
    for (size_t i = 0; i < k; i++) {
        float g = ((float)i + 0.5f) / (float)k;
        size_t at = in ? i : n - 1 - i;
        for (int c = 0; c < ch; c++) b[at * ch + c] = (int16_t)((float)b[at * ch + c] * g);
    }
}

void rev_send(bool fade_out)
{
    if (!s_rev.held) return;
    s_rev.held = false;
    size_t fm_n = s_rev.fm.size() / 2, psg_n = s_rev.psg.size();
    if (fade_out) {
        ramp(s_rev.fm.data(), fm_n, 2, false);
        ramp(s_rev.psg.data(), psg_n, 1, false);
        s_rev.fade_in = true;
    }
    if (s_audio) audio_flush(s_rev.frame, 1, s_rev.fm.data(), fm_n, s_rev.psg.data(), psg_n);
}
}  // namespace

static bool s_hash_on;
static uint64_t s_hash = 0xCBF29CE484222325ull, s_hash_n;

void host_audio_hash_on(void) { s_hash_on = true; }

static uint64_t hash_pcm(uint64_t h, const int16_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h = (h ^ ((uint16_t)p[i] & 0xFF)) * 0x100000001B3ull;
        h = (h ^ ((uint16_t)p[i] >> 8)) * 0x100000001B3ull;
    }
    return h;
}

/* testing: XMEN2_SOUND_ROWS=FILE, a line a frame: its number, the samples, their hash */
static void sound_row(uint64_t frame, const int16_t *fm, size_t fm_n, const int16_t *psg, size_t psg_n)
{
    static FILE *f = [] { const char *p = getenv("XMEN2_SOUND_ROWS"); return p && *p ? fopen(p, "w") : nullptr; }();
    if (f) fprintf(f, "%llu,%zu,%zu,%016llX\n", (unsigned long long)frame, fm_n, psg_n,
                   (unsigned long long)hash_pcm(hash_pcm(0xCBF29CE484222325ull, fm, fm_n), psg, psg_n));
}

std::string host_audio_hash_json(void)
{
    if (!s_hash_on) return "";
    char b[96];
    snprintf(b, sizeof b, ", \"audio\": {\"pcm_fnv1a64\": \"%016llX\", \"pcm_samples\": %llu}", (unsigned long long)s_hash,
             (unsigned long long)s_hash_n);
    return b;
}

void host_audio(uint64_t frame, bool mute, int how)
{
    wav_maybe_start();
    /* the chips' writes of the Z80's frame (stamped in master clocks from its start), mixed, to
       the device (as the engine's sim step: GENESIS_SIM_WALL_FRAME_MASTER_CYCLES); muted (a
       rollback's replay of frames already heard), the chips still run; a rewind's frames shown
       again (how): the chips run and the device gets the frame's length of silence, or its sound
       backwards */
    static int16_t fm[8192 * 2], psg[16384];
    size_t fm_n = 0, psg_n = 0;
    bool silent = how == REWIND_AUDIO_SILENT, reversed = how == REWIND_AUDIO_REVERSED && !mute;
    audio_mixer_drain(895780u, fm, 8192, &fm_n, psg, sizeof psg / sizeof psg[0], &psg_n);
    /* phase 7 R9: players 3-4's parts; music_voices: the music (XMEN2_STEM=sfx: silent) */
    sound_mix(fm, fm_n, psg, psg_n, mute || silent || capture_mute_snd2());
    if (silent) {
        memset(fm, 0, fm_n * 2 * sizeof fm[0]);
        memset(psg, 0, psg_n * sizeof psg[0]);
    }
    if (s_hash_on && !mute) {
        s_hash = hash_pcm(hash_pcm(s_hash, fm, fm_n * 2), psg, psg_n);
        s_hash_n += fm_n * 2 + psg_n;
    }
    if (!mute) sound_row(frame, fm, fm_n * 2, psg, psg_n);
    rev_send(!reversed);   /* a backwards frame before this one: as it is, or faded out when this one isn't */
    if (reversed) {
        /* the FM taken to the PSG rate first, as audio_flush's mix does (nearest: fi = i * fm_n / psg_n), so
           the two reversed at one rate mix to the forward sound exactly backwards (FM reversed at its own
           rate would pick the neighbouring sample for about one in four) */
        s_rev.fm.resize(psg_n * 2);
        for (size_t i = 0; i < psg_n; i++) {
            size_t fi = fm_n ? i * fm_n / psg_n : 0, at = psg_n - 1 - i;
            s_rev.fm[2 * at] = fm_n ? fm[2 * fi] : 0;
            s_rev.fm[2 * at + 1] = fm_n ? fm[2 * fi + 1] : 0;
        }
        s_rev.psg.assign(psg, psg + psg_n);
        std::reverse(s_rev.psg.begin(), s_rev.psg.end());
        if (s_rev.fade_in) {
            ramp(s_rev.fm.data(), psg_n, 2, true);
            ramp(s_rev.psg.data(), psg_n, 1, true);
        }
        s_rev.fade_in = false;
        s_rev.frame = (uint32_t)frame;
        s_rev.held = true;
        return;
    }
    if (s_rev.fade_in && !mute && !silent) {
        ramp(fm, fm_n, 2, true);
        ramp(psg, psg_n, 1, true);
    }
    if (!mute) s_rev.fade_in = silent;   /* forward after a silent stretch fades in too */
    if (s_audio && !mute) audio_flush((uint32_t)frame, 1, fm, fm_n, psg, psg_n);
}

/* rewind.cpp: a frame's length of silence (the picture held at the rewind's oldest frame) */
void host_audio_silence(void)
{
    static int16_t psg[3734];   /* one NTSC frame at the PSG rate (223,721 Hz / 59.92) */
    rev_send(true);
    s_rev.fade_in = true;
    if (s_audio) audio_flush(0, 1, nullptr, 0, psg, sizeof psg / sizeof psg[0]);
}

/* ... the sound queued for the device, dropped (a load: it was the other timeline's; a rewind's
   start) */
void host_audio_discard(void)
{
    s_rev.held = false;
    s_rev.fade_in = true;
    if (s_audio) audio_discard_playback();
}

/* The hotkeys' messages (F9, F10, F11): 8x8 text, white on a translucent black box, centred at the
   top of the game's picture for 2 s. Drawn on a copy at present time, so the game's frame (its
   screenshots, captures and --fb hashes) never has it. */
static char     s_osd[48];
static uint64_t s_osd_until;   /* SDL ticks (ms) */

void host_osd(const char *text)
{
    snprintf(s_osd, sizeof s_osd, "%s", text);
    s_osd_until = SDL_GetTicks64() + 2000;
}

/* the notices (host_notice): the one showing and the queue behind it */
struct Notice { std::string lines[5]; int n; int ms; std::vector<uint32_t> img; int iw = 0, ih = 0; };
static std::deque<Notice> s_notices;
static uint64_t s_notice_until;   /* SDL ticks (ms) of the front one; 0: not started */

void host_notice(const char *const *lines, int n, int ms)
{
    Notice t;
    t.n = n < 0 ? 0 : n > 5 ? 5 : n;
    t.ms = ms;
    for (int i = 0; i < t.n; i++) {   /* the font's ASCII: a UTF-8 sequence becomes one '?' */
        for (const unsigned char *p = (const unsigned char *)(lines[i] ? lines[i] : ""); *p; p++) {
            if (*p >= 0x80 && (*p & 0xC0) == 0x80) continue;
            t.lines[i] += (*p >= 0x20 && *p <= 0x7E) ? (char)*p : '?';
        }
    }
    if (s_notices.size() < 16) s_notices.push_back(t);
}

/* ... with an image at its left (ARGB, iw x ih game pixels: an achievement's badge, achievements.cpp) */
void host_notice_image(const char *const *lines, int n, int ms, const uint32_t *argb, int iw, int ih)
{
    size_t before = s_notices.size();
    host_notice(lines, n, ms);
    if (!argb || iw <= 0 || ih <= 0 || iw > 64 || ih > 64 || s_notices.size() == before) return;
    Notice &t = s_notices.back();
    t.img.assign(argb, argb + (size_t)iw * ih);
    t.iw = iw;
    t.ih = ih;
}

static bool notice_live(int w, int h)
{
    if (w > 512 || h > 256) return false;
    uint64_t now = SDL_GetTicks64();
    while (!s_notices.empty()) {
        if (!s_notice_until) s_notice_until = now + (uint64_t)s_notices.front().ms;
        if (now < s_notice_until) return true;
        s_notices.pop_front();
        s_notice_until = 0;
    }
    return false;
}

static bool osd_live(int w, int h) { return s_osd[0] && SDL_GetTicks64() < s_osd_until && w <= 512 && h <= 256; }
static int s_countdown;   /* host_countdown's seconds, 0: none */
static bool osd_any(int w, int h)
{
    bool a = osd_live(w, h), b = notice_live(w, h);
    return a || b || (s_countdown && w <= 512 && h <= 256);
}

/* rewind.cpp: Continue's countdown over the held picture: Resuming in... and the seconds left, the picture dimmed; 0: none */
void host_countdown(int seconds) { s_countdown = seconds; }

/* one line of the 8x8 font, k times its size, centred, with a black edge (buf 512 wide, as osd_box) */
static void big_text(uint32_t *buf, int w, int h, const char *text, int y0, int k, uint32_t ink)
{
    const int x0 = (w - (int)strlen(text) * 8 * k) / 2, edge = k > 2 ? 2 : 1;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; text[i]; i++)
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++) {
                    if (!(k_osd_font[(unsigned char)text[i] - 0x20][y] >> x & 1)) continue;
                    const int e = pass ? 0 : edge, px = x0 + (i * 8 + x) * k, py = y0 + y * k;
                    for (int yy = std::max(py - e, 0); yy < std::min(py + k + e, h); yy++)
                        for (int xx = std::max(px - e, 0); xx < std::min(px + k + e, w); xx++)
                            buf[yy * 512 + xx] = pass ? ink : 0xFF000000u;
                }
}

static void countdown_paint(uint32_t *buf, int w, int h, bool layer)
{
    for (int y = 0; y < h; y++)   /* half black over the picture */
        for (int x = 0; x < w; x++) {
            uint32_t &p = buf[y * 512 + x];
            p = layer ? 0x80000000u : (p & 0xFF000000u) | (p >> 1 & 0x007F7F7Fu);
        }
    const char digit[2] = { (char)('0' + s_countdown), 0 };
    big_text(buf, w, h, "Resuming in...", h / 2 - 48, 2, 0xFFFFFFFFu);
    big_text(buf, w, h, digit, h / 2 - 20, 8, 0xFFF8D800u);
}

/* one box of text lines centred at y0 (the first line's top): 2/3 black, white 8x8 text; a line wider than
   the picture is cut */
static void osd_box(uint32_t *buf, int w, int h, bool layer, const std::string *lines, int n, int y0)
{
    int cols = w / 8 - 2, tw = 0;
    for (int l = 0; l < n; l++) tw = std::max(tw, std::min((int)lines[l].size(), cols) * 8);
    int x0 = (w - tw) / 2;
    for (int y = y0 - 3; y < y0 + 10 * n + 1; y++)
        for (int x = x0 - 4; x < x0 + tw + 3; x++) {
            if (x < 0 || x >= w || y < 0 || y >= h) continue;
            uint32_t p = buf[y * 512 + x];   /* 2/3 black over the picture */
            buf[y * 512 + x] = layer ? 0xAA000000u
                                     : (p & 0xFF000000u) | ((p >> 16 & 0xFF) / 3) << 16 | ((p >> 8 & 0xFF) / 3) << 8 | (p & 0xFF) / 3;
        }
    for (int l = 0; l < n; l++) {
        int len = std::min((int)lines[l].size(), cols), lx = (w - len * 8) / 2, ly = y0 + 10 * l;
        for (int i = 0; i < len; i++) {
            unsigned char c = (unsigned char)lines[l][(size_t)i];
            if (c < 0x20 || c > 0x7E) continue;
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++)
                    if (k_osd_font[c - 0x20][y] >> x & 1) {
                        int px = lx + i * 8 + x, py = ly + y;
                        if (px >= 0 && px < w && py >= 0 && py < h) buf[py * 512 + px] = 0xFFFFFFFFu;
                    }
        }
    }
}

/* a notice's box: its image (if any) at the left, the lines centred in the rest, the box at the bottom of the
   picture (buf 512 wide, as osd_box) */
static void notice_box(uint32_t *buf, int w, int h, bool layer, const Notice &t)
{
    if (t.img.empty()) {
        osd_box(buf, w, h, layer, t.lines, t.n, h - 8 - 10 * t.n);
        return;
    }
    int cols = (w - t.iw - 6) / 8 - 2, tw = 0;
    for (int l = 0; l < t.n; l++) tw = std::max(tw, std::min((int)t.lines[l].size(), cols) * 8);
    int bw = t.iw + 6 + tw, bh = std::max(t.ih, 10 * t.n - 2) + 6;
    int x0 = (w - bw) / 2, y0 = h - 8 - bh;
    for (int y = y0; y < y0 + bh; y++)   /* the box: 2/3 black over the picture */
        for (int x = x0 - 1; x < x0 + bw + 1; x++) {
            if (x < 0 || x >= w || y < 0 || y >= h) continue;
            uint32_t p = buf[y * 512 + x];
            buf[y * 512 + x] = layer ? 0xAA000000u
                                     : (p & 0xFF000000u) | ((p >> 16 & 0xFF) / 3) << 16 | ((p >> 8 & 0xFF) / 3) << 8 | (p & 0xFF) / 3;
        }
    int ix = x0 + 3, iy = y0 + (bh - t.ih) / 2;   /* the image, alpha-blended over the box */
    for (int y = 0; y < t.ih; y++)
        for (int x = 0; x < t.iw; x++) {
            int px = ix + x, py = iy + y;
            if (px < 0 || px >= w || py < 0 || py >= h) continue;
            uint32_t s = t.img[(size_t)y * t.iw + x], a = s >> 24;
            if (!a) continue;
            uint32_t d = buf[py * 512 + px];
            if (layer && !(d >> 24)) d = 0;
            uint32_t r = ((s >> 16 & 0xFF) * a + (d >> 16 & 0xFF) * (255 - a)) / 255;
            uint32_t g = ((s >> 8 & 0xFF) * a + (d >> 8 & 0xFF) * (255 - a)) / 255;
            uint32_t b = ((s & 0xFF) * a + (d & 0xFF) * (255 - a)) / 255;
            uint32_t oa = layer ? std::max(a, d >> 24) : (d >> 24);
            buf[py * 512 + px] = oa << 24 | r << 16 | g << 8 | b;
        }
    int tx0 = ix + t.iw + 3, ty0 = y0 + (bh - (10 * t.n - 2)) / 2;   /* the lines, centred in the rest */
    for (int l = 0; l < t.n; l++) {
        int len = std::min((int)t.lines[l].size(), cols), lx = tx0 + (tw - len * 8) / 2, ly = ty0 + 10 * l;
        for (int i = 0; i < len; i++) {
            unsigned char c = (unsigned char)t.lines[l][(size_t)i];
            if (c < 0x20 || c > 0x7E) continue;
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++)
                    if (k_osd_font[c - 0x20][y] >> x & 1) {
                        int px = lx + i * 8 + x, py = ly + y;
                        if (px >= 0 && px < w && py >= 0 && py < h) buf[py * 512 + px] = 0xFFFFFFFFu;
                    }
        }
    }
}

/* XMEN2_CAPTURE_NOTICES (capture.cpp, a headless run's video): the notices drawn into the captured picture
   (buf, stride px) as the window draws them, each for its ms in frames of 60 Hz, not wall time */
void host_notice_into(uint32_t *buf, int stride, int w, int h)
{
    static int left = -1;   /* frames the front notice has left; -1: not started */
    while (!s_notices.empty()) {
        if (left < 0) left = s_notices.front().ms * 60 / 1000;
        if (left > 0) break;
        s_notices.pop_front();
        left = -1;
    }
    if (s_notices.empty() || w > 512 || h > 256) return;
    static uint32_t tmp[256 * 512];
    for (int y = 0; y < h; y++) memcpy(tmp + y * 512, buf + (size_t)y * stride, (size_t)w * 4);
    notice_box(tmp, w, h, false, s_notices.front());
    for (int y = 0; y < h; y++) memcpy(buf + (size_t)y * stride, tmp + y * 512, (size_t)w * 4);
    left--;
}

/* the boxes and the text into buf (512 wide): over the picture copied there, or (layer, the shaded picture's:
   drawn over it after the chain) on a clear layer of their own, the box as black at 2/3 alpha. The hotkeys'
   message at the top, a notice at the bottom. */
static void osd_paint(uint32_t *buf, int w, int h, bool layer)
{
    if (s_countdown) countdown_paint(buf, w, h, layer);
    if (osd_live(w, h)) {
        std::string l = s_osd;
        osd_box(buf, w, h, layer, &l, 1, 8);
    }
    if (notice_live(w, h)) notice_box(buf, w, h, layer, s_notices.front());
}

static const uint32_t *osd_overlay(const uint32_t *fb, int *stride, int w, int h)
{
    static uint32_t buf[256 * 512];
    if (!osd_any(w, h)) return fb;
    for (int y = 0; y < h; y++) memcpy(buf + y * 512, fb + y * *stride, (size_t)w * 4);
    osd_paint(buf, w, h, false);
    *stride = 512;
    return buf;
}

/* ... the layer over the shaded picture (shader.cpp): s_osd_tex at dst; false if there is no message */
static bool osd_layer(int w, int h)
{
    static uint32_t buf[256 * 512];
    if (!s_osd_tex || !osd_any(w, h)) return false;
    memset(buf, 0, sizeof buf);
    osd_paint(buf, w, h, true);
    SDL_Rect src = { 0, 0, w, h };
    return SDL_UpdateTexture(s_osd_tex, &src, buf, 512 * 4) == 0;
}

/* A played netplay session waiting for the other seats (netplay.cpp seal_exchange): the window stays
   responsive (Esc or closing it quits, F11 fullscreen, pads plugged in are kept) and shows LINES,
   centred, in the OSD font on black. Testing: XMEN2_WAIT_QUIT_MS=N acts as a close after N ms,
   XMEN2_WAIT_SHOT=FILE saves the screen once (BMP). */
static void draw(const uint32_t *fb, int stride, int w, int h);
void host_wait_screen(const char *const *lines, int n)
{
    static uint64_t t0 = SDL_GetTicks64();
    static const char *quit_ms = getenv("XMEN2_WAIT_QUIT_MS");
    bool quit = quit_ms && *quit_ms && SDL_GetTicks64() - t0 >= (uint64_t)atoll(quit_ms);
    SDL_Event e;
    diag_hold_all();   /* waiting for the other players: not the machine's lateness */
    controls_poll();
    while (SDL_PollEvent(&e)) {
        diag_sdl_event(&e);
        if (e.type == SDL_QUIT || (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE)) quit = true;
#ifdef __ANDROID__
        android_app_event(e);
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_AC_BACK) quit = true;
#endif
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F11 && !e.key.repeat) {
            Uint32 f = SDL_GetWindowFlags(s_win);
            SDL_SetWindowFullscreen(s_win, (f & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        }
        if (e.type == SDL_RENDER_DEVICE_RESET) s_rebuild = true;
        pad_event(e);
    }
    if (quit) {
        fprintf(stderr, "[native] closed while waiting for the other players\n");
        audio_close();
        SDL_Quit();
        exit(0);
    }
    enum { W = 320, H = 224 };
    static uint32_t fb[W * H];
    for (uint32_t &p : fb) p = 0xFF000000u;   /* opaque black, as the game's own frames */
    int y0 = (H - n * 14) / 2;
    for (int l = 0; l < n; l++) {
        int len = (int)strlen(lines[l]);
        if (len > W / 8) len = W / 8;
        int x0 = (W - len * 8) / 2, y = y0 + l * 14;
        uint32_t ink = l == 0 ? 0xFFCECE00u : 0xFFDCDCF0u;   /* the first line in the Cerebro screens' yellow */
        for (int i = 0; i < len; i++) {
            unsigned char c = (unsigned char)lines[l][i];
            if (c < 0x20 || c > 0x7E) continue;
            for (int ry = 0; ry < 8; ry++)
                for (int rx = 0; rx < 8; rx++)
                    if (k_osd_font[c - 0x20][ry] >> rx & 1) fb[(y + ry) * W + x0 + i * 8 + rx] = ink;
        }
    }
    static const char *shot = getenv("XMEN2_WAIT_SHOT");
    if (shot && *shot) { host_screenshot(shot, fb, W, W, H); shot = nullptr; }
    s_touch_ui = false;
    draw(fb, W, W, H);
    s_touch_ui = true;
}

/* XMEN2_PRESENT_TRACE=FILE (played runs; the frame-pacing work, NOTES "Present trace"): a row per
   picture shown: its content time (us on the present clock), when it was due and the performance
   counter before and after SDL_RenderPresent; on Windows also DWM's last V-blank and refresh period
   (DwmGetCompositionTimingInfo). tools/presenttrace.py works out from them what each refresh of the
   display showed. */
static FILE *s_ptrace;
static double s_content_us;      /* the picture being drawn: its time on the present clock */
static uint64_t s_due;           /* when it was due (performance counter) */

static void ptrace_open(void)
{
    const char *path = getenv("XMEN2_PRESENT_TRACE");
    if (!path || !*path) return;
    s_ptrace = fopen(path, "w");
    if (!s_ptrace) { fprintf(stderr, "[native] cannot write XMEN2_PRESENT_TRACE %s\n", path); return; }
    setvbuf(s_ptrace, nullptr, _IOFBF, 1 << 20);
    SDL_DisplayMode dm = {};
    SDL_GetDesktopDisplayMode(SDL_GetWindowDisplayIndex(s_win), &dm);
    SDL_RendererInfo info = {};
    if (s_ren) SDL_GetRendererInfo(s_ren, &info);
    fprintf(s_ptrace, "# freq %llu display_hz %d renderer %s high_fps %d\n",
            (unsigned long long)SDL_GetPerformanceFrequency(), dm.refresh_rate, info.name ? info.name : "?", g_opt.high_fps);
    fprintf(s_ptrace, "content_us,due,pre,post,vblank,period,fullscreen,high_fps\n");
    atexit([] { if (s_ptrace) fclose(s_ptrace); });
}

static void ptrace_row(uint64_t pre, uint64_t post)
{
    uint64_t vblank = 0, period = 0;
#ifdef _WIN32
    DWM_TIMING_INFO ti = {};
    ti.cbSize = sizeof ti;
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti))) { vblank = ti.qpcVBlank; period = ti.qpcRefreshPeriod; }
#endif
    int fs = (SDL_GetWindowFlags(s_win) & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 1 : 0;
    fprintf(s_ptrace, "%.1f,%llu,%llu,%llu,%llu,%llu,%d,%d\n", s_content_us, (unsigned long long)s_due,
            (unsigned long long)pre, (unsigned long long)post, (unsigned long long)vblank, (unsigned long long)period,
            fs, g_opt.high_fps);
}

static void draw_inner(const uint32_t *fb, int stride, int w, int h);

/* Drawing slower than the game (GitHub issue #7, "5 to 8 fps"): a present that blocks (vsync forced in
   the graphics driver with several pictures a frame, a display that takes few of them) or a renderer
   without a GPU held the whole game back to its rate, because every picture was drawn however late it
   was. When drawing has kept the game behind for two seconds running, pictures already late are left out
   and the game keeps its speed, at least one picture every 100 ms. One hitch is not that: the game then
   waits it out, as before. Timer pacing only (pacing=display has its own guard, host_present_refresh).
   Testing: XMEN2_DRAW_SLOW_TEST=MS makes each picture take MS longer; XMEN2_NO_PICTURE_SKIP=1 turns
   this off (the control). */
static struct {
    uint64_t t0, until, ended;          /* the window's start; on until; when the last picture was drawn */
    double content, drawing, blocked;   /* ticks: game time shown and time drawing in the window; drawing since on time */
    int behind;                         /* windows in a row that drawing held back */
    unsigned skipped;                   /* pictures left out in the window */
    bool on;
} s_slow;

static void slow_tick(double content)   /* a picture's time has come: `content` ticks of game since the last one */
{
    static const bool off = getenv("XMEN2_NO_PICTURE_SKIP") != nullptr;
    uint64_t now = SDL_GetPerformanceCounter();
    double f = (double)SDL_GetPerformanceFrequency(), wall = (double)(now - s_slow.t0);
    if (off) return;
    if (content > 0 && content < f) s_slow.content += content;
    if (s_slow.t0 && wall < f) return;
    if (s_slow.t0) {
        s_slow.behind = s_slow.content < 0.9 * wall && s_slow.drawing > 0.5 * wall ? s_slow.behind + 1 : 0;
        if (s_slow.behind >= 2 || (s_slow.on && s_slow.skipped)) {
            if (!s_slow.on)
                diag_event("drawing holds the game back (%.0f%% of its time, speed %.0f%%): late pictures are left out",
                           100 * s_slow.drawing / wall, 100 * s_slow.content / wall);
            s_slow.on = true;
            s_slow.until = now + (uint64_t)(5 * f);
        } else if (s_slow.on && now > s_slow.until) {
            s_slow.on = false;
            diag_event("drawing keeps up again: every picture is drawn");
        }
    }
    s_slow.t0 = now;
    s_slow.content = s_slow.drawing = 0;
    s_slow.skipped = 0;
}

static bool slow_skip(double late)   /* the picture is `late` ticks past its time: leave it out? */
{
    if (late < s_period) { s_slow.blocked = 0; return false; }
    if (!s_slow.on || s_slow.blocked < late / 2) return false;
    if ((double)(SDL_GetPerformanceCounter() - s_slow.ended) > 0.1 * (double)SDL_GetPerformanceFrequency()) return false;
    s_slow.skipped++;
    diag_skipped();
    return true;
}

/* how far a late clock moves instead of hurrying: all of it past 4 NTSC frames; while pictures are left
   out, not the part drawing took (up to half a second), which the game makes up */
static double slow_shift(double late)
{
    if (s_slow.on) late -= std::min(s_slow.blocked, 0.5 * (double)SDL_GetPerformanceFrequency());
    return late > 4 * s_period ? late : 0;
}

static void draw(const uint32_t *fb, int stride, int w, int h)
{
    if (s_rebuild || s_draw_fails >= 30) {
        static bool failing;   /* one line per streak of failed remakes, not one a frame */
        if (!failing)
            diag_event(s_rebuild ? "renderer made again after a device reset" : "30 draws failed in a row (%s): renderer made again",
                       SDL_GetError());
        if (!make_renderer()) {
            if (!failing) diag_event("no renderer: %s", SDL_GetError());
            failing = true;
            return;
        }
        failing = false;
    }
    if (!s_ren || !s_tex) return;
    uint64_t t0 = SDL_GetPerformanceCounter();
    draw_inner(fb, stride, w, h);
    s_slow.ended = SDL_GetPerformanceCounter();
    s_slow.drawing += (double)(s_slow.ended - t0);
    s_slow.blocked += (double)(s_slow.ended - t0);
    diag_draw_us((double)(s_slow.ended - t0) * 1e6 / (double)SDL_GetPerformanceFrequency());
}

static void draw_inner(const uint32_t *fb, int stride, int w, int h)
{
    /* testing: XMEN2_OSD_TEST=N:TEXT shows TEXT at the Nth picture drawn, which goes to
       $XMEN2_DUMP_DIR/osd.bmp with it */
    static const char *osd_test = getenv("XMEN2_OSD_TEST");
    static long draws;
    bool osd_dump = false;
    if (osd_test && ++draws == atol(osd_test) && strchr(osd_test, ':')) {
        host_osd(strchr(osd_test, ':') + 1);
        osd_dump = getenv("XMEN2_DUMP_DIR") != nullptr;
    }
    /* testing: XMEN2_KEY_TEST=N:KEY,... presses KEY (an SDL scancode name: F4) as the Nth picture is drawn,
       through the event queue the keyboard's presses take */
    static const char *key_test = getenv("XMEN2_KEY_TEST");
    static long key_draws;
    if (key_test) {
        ++key_draws;
        for (const char *q = key_test; *q; ) {
            char *e, name[32] = "";
            long n = strtol(q, &e, 10);
            if (e == q || *e != ':') break;
            size_t len = strcspn(e + 1, ",");
            snprintf(name, sizeof name, "%.*s", (int)(len < 31 ? len : 31), e + 1);
            if (n == key_draws) {
                SDL_Event ev = {};
                ev.type = SDL_KEYDOWN;
                ev.key.keysym.scancode = SDL_GetScancodeFromName(name);
                SDL_PushEvent(&ev);
            }
            q = e + 1 + len;
            if (*q == ',') q++;
        }
    }
    int ww, wh;
    if (SDL_GetRendererOutputSize(s_ren, &ww, &wh) != 0 || ww <= 0 || wh <= 0) { s_draw_fails++; return; }
    /* scaling: the largest size that fits; integer keeps a whole multiple of it (when one fits) */
    double sx = (double)ww / w, sy = (double)wh / (h * 1.0);
    double s = sx < sy ? sx : sy;
    int mode = options_scaling(), k = (int)s;
    if (mode == SCALE_INTEGER && k >= 1) s = k;
    SDL_Rect dst = { (int)((ww - w * s) / 2), (int)((wh - h * s) / 2), (int)(w * s), (int)(h * s) };
    SDL_Rect src = { 0, 0, w, h };
    s_shown_src = src;
    s_shown_dst = dst;
    /* sharp_bilinear between whole multiples: sharp to k times, then smoothed to the size (each game pixel
       k screen pixels plus at most one blended one where it meets the next); at a whole multiple, or with
       no render targets or no graphics driver, it is drawn as nearest */
    bool prescale = mode == SCALE_SHARP_BILINEAR && !s_software && k >= 1 && s - k > 1e-6 && SDL_RenderTargetSupported(s_ren);
    if (prescale && (s_pre_w != w * k || s_pre_h != h * k)) {
        if (s_pre) SDL_DestroyTexture(s_pre);
        s_pre = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w * k, h * k);
        s_pre_w = s_pre ? w * k : 0;
        s_pre_h = s_pre ? h * k : 0;
        if (s_pre) SDL_SetTextureScaleMode(s_pre, SDL_ScaleModeLinear);
        else fprintf(stderr, "[native] scaling=sharp_bilinear: no %dx%d target (%s), drawn sharp\n", w * k, h * k, SDL_GetError());
    }
    prescale = prescale && s_pre;
    SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
    SDL_RenderClear(s_ren);
    int bad = 0;
    if (shader_draw(s_ren, fb, stride, w, h, &dst)) {   /* shader_preset: the message over the shaded picture */
        if (osd_layer(w, h)) bad |= SDL_RenderCopy(s_ren, s_osd_tex, &src, &dst) != 0;
    } else {
        fb = osd_overlay(fb, &stride, w, h);
        if (osd_dump) host_screenshot((std::string(getenv("XMEN2_DUMP_DIR")) + "/osd.bmp").c_str(), fb, stride, w, h);
        bad |= SDL_UpdateTexture(s_tex, &src, fb, stride * 4) != 0;
        if (prescale) {
            SDL_Rect whole = { 0, 0, w * k, h * k };
            bad |= SDL_SetRenderTarget(s_ren, s_pre) != 0;
            bad |= SDL_RenderCopy(s_ren, s_tex, &src, &whole) != 0;
            bad |= SDL_SetRenderTarget(s_ren, nullptr) != 0;
            bad |= SDL_RenderCopy(s_ren, s_pre, &whole, &dst) != 0;
        } else {
            bad |= SDL_RenderCopy(s_ren, s_tex, &src, &dst) != 0;
        }
    }
    if (s_touch_ui) touch_draw(s_ren, false);
    /* testing: XMEN2_BACKBUFFER_SHOT=N,M,... the window as presented at the Nth picture drawn (after the
       shader chain and the message), as $XMEN2_DUMP_DIR/backbuffer_N.bmp */
    static const char *bb_list = getenv("XMEN2_BACKBUFFER_SHOT"), *bb_dir = getenv("XMEN2_DUMP_DIR");
    static long bb_draws;
    if (bb_list && bb_dir) {
        ++bb_draws;
        for (const char *q = bb_list; *q; ) {
            char *e;
            long n = strtol(q, &e, 10);
            if (e == q) break;
            if (n == bb_draws) {
                SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, ww, wh, 32, SDL_PIXELFORMAT_ARGB8888);
                char path[600];
                snprintf(path, sizeof path, "%s/backbuffer_%ld.bmp", bb_dir, n);
                if (!sf || SDL_RenderReadPixels(s_ren, nullptr, SDL_PIXELFORMAT_ARGB8888, sf->pixels, sf->pitch) != 0 ||
                    SDL_SaveBMP(sf, path) != 0)
                    fprintf(stderr, "[native] XMEN2_BACKBUFFER_SHOT %s: %s\n", path, SDL_GetError());
                if (sf) SDL_FreeSurface(sf);
            }
            q = *e == ',' ? e + 1 : e;
        }
    }
    static const char *slow_test = getenv("XMEN2_DRAW_SLOW_TEST");   /* testing: a present that blocks (s_slow) */
    if (slow_test) SDL_Delay((Uint32)atoi(slow_test));
    uint64_t pre = s_ptrace ? SDL_GetPerformanceCounter() : 0;
    SDL_RenderPresent(s_ren);
    if (s_ptrace) ptrace_row(pre, SDL_GetPerformanceCounter());
    s_draw_fails = bad ? s_draw_fails + 1 : 0;
}

/* the pacing waits: sleep to ~1.5 ms before `due` (performance-counter ticks), spin the rest; how late
   the wait woke (the OS's timer, a busy machine) goes to the log's "wait over" (diag.cpp) */
static void pace_wait(double due)
{
    double f = (double)SDL_GetPerformanceFrequency(), now = (double)SDL_GetPerformanceCounter();
    if (now >= due) return;
#ifdef __ANDROID__
    const uint64_t from = SDL_GetPerformanceCounter();
#endif
    while ((now = (double)SDL_GetPerformanceCounter()) < due) {
        double left_ms = (due - now) * 1000.0 / f;
#ifdef __ANDROID__   /* its sleep is exact to about 0.1 ms, and a phone's battery pays for the spinning */
        if (left_ms > 0.35) usleep((useconds_t)((left_ms - 0.25) * 1000));
#else
        if (left_ms > 2.0) SDL_Delay((Uint32)(left_ms - 1.5));
#endif
    }
#ifdef __ANDROID__
    s_perf_waited += SDL_GetPerformanceCounter() - from;
#endif
    diag_wait_over_us((now - due) * 1e6 / f);
}

/* high_fps (phase 6 R4): the picture waits for its time on the present clock (us since the first
   frame); a frame more than 4 NTSC frames late moves the clock instead of hurrying. */
void host_present_at(const uint32_t *fb, int stride, int w, int h, double t_us)
{
    double f = (double)SDL_GetPerformanceFrequency();
    double now = (double)SDL_GetPerformanceCounter();
    if (!s_at_started) { s_at_base = now - t_us * f / 1e6; s_at_started = true; }
    double due = s_at_base + t_us * f / 1e6;
    static double last_us;
    slow_tick((t_us - last_us) * f / 1e6);
    last_us = t_us;
    s_at_base += slow_shift(now - due);
    if (slow_skip(now - due)) return;
    pace_wait(due);
    s_content_us = t_us;
    s_due = (uint64_t)due;
    draw(fb, stride, w, h);
}

/* pacing=display (the vsync work, NOTES "Present trace"): the refresh grid as a V-blank and a period
   in counter ticks: DWM's on Windows (the trace's), else the last vsync'd present's return and the
   display's rate. false: none known, the timer paces. */
static bool grid(double *vblank, double *period)
{
#ifdef _WIN32
    DWM_TIMING_INFO ti = {};
    ti.cbSize = sizeof ti;
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod && ti.qpcVBlank) {
        *vblank = (double)ti.qpcVBlank;
        *period = (double)ti.qpcRefreshPeriod;
        return true;
    }
#endif
    if (!s_disp_period || !s_last_flip) return false;
    *vblank = (double)s_last_flip;
    *period = s_disp_period;
    return true;
}

/* A vsync'd present that blocks longer than two NTSC frames means the display isn't taking pictures
   at its rate: a locked session gave 260 ms a present (2026-10-31), so the game, paced by its
   presents, ran at 4 frames a second. Then vsync is off and the timer paces for 5 s, and is tried
   again. */
bool host_vsync(void)
{
    double v, p;
    if (!s_vsync || !s_ren) return false;
    if (s_vsync_off_until) {
        if (SDL_GetPerformanceCounter() < s_vsync_off_until) return false;
        s_vsync_off_until = 0;
        SDL_RenderSetVSync(s_ren, 1);
        s_last_refresh = 0;
    }
    return grid(&v, &p);
}

static double clock_start(double t_us)   /* the present clock's start (host_present_at's), set at its first use */
{
    double f = (double)SDL_GetPerformanceFrequency();
    if (!s_at_started) { s_at_base = (double)SDL_GetPerformanceCounter() - t_us * f / 1e6; s_at_started = true; }
    return f;
}

double host_refresh_us(void)
{
    double v, p;
    return grid(&v, &p) ? p * 1e6 / (double)SDL_GetPerformanceFrequency() : 0;
}

int host_refreshes(double t0_us, double t1_us, double *t_us, int max)
{
    double v, p, f = clock_start(t0_us);
    if (!grid(&v, &p)) return 0;
    double w0 = s_at_base + t0_us * f / 1e6, w1 = s_at_base + t1_us * f / 1e6;
    int n = 0;
    for (double w = v + std::ceil((w0 - v) / p) * p; w < w1 && n < max; w += p) t_us[n++] = (w - s_at_base) * 1e6 / f;
    return n;
}

/* The picture at the refresh nearest t_us, a refresh after the last picture's at the earliest: drawn
   half a refresh before it, so the vsync'd present gives it that refresh (a present returns when the
   picture is queued; later than that refresh, the next one). A refresh more than 4 NTSC frames late
   moves the clock, as host_present_at. */
void host_present_refresh(const uint32_t *fb, int stride, int w, int h, double t_us)
{
    double v, p, f = clock_start(t_us);
    if (!grid(&v, &p)) { host_present_at(fb, stride, w, h, t_us); return; }
    double due = s_at_base + t_us * f / 1e6, now = (double)SDL_GetPerformanceCounter();
    if (now > due + 4 * s_period) { s_at_base += now - due; due = now; }
    double r = v + std::floor((due - v) / p + 0.5) * p;
    if (r < s_last_refresh + p * 0.5) r = s_last_refresh + p;
    s_last_refresh = r;
    pace_wait(r - p * 0.5);
    s_content_us = t_us;
    s_due = (uint64_t)r;
    uint64_t pre = SDL_GetPerformanceCounter();
    draw(fb, stride, w, h);
    s_last_flip = SDL_GetPerformanceCounter();
    if ((double)(s_last_flip - pre) > 2 * s_period) {   /* held back (host_vsync) */
        if (!s_vsync_holds++)
            fprintf(stderr, "[native] pacing=display: the display held a present %.0f ms (a locked, hidden or minimized "
                    "window?): the timer paces, vsync tried again every 5 s\n", (double)(s_last_flip - pre) * 1e3 / f);
        diag_event("pacing=display: the display held a present %.0f ms (hold %llu): the timer paces for 5 s",
                   (double)(s_last_flip - pre) * 1e3 / f, (unsigned long long)s_vsync_holds);
        SDL_RenderSetVSync(s_ren, 0);
        s_vsync_off_until = s_last_flip + (uint64_t)(5 * f);
        s_next = s_last_flip + (uint64_t)s_period;   /* the timer's next frame (host_present) */
    }
}

void host_present(const uint32_t *fb, int stride, int w, int h)
{
    static uint64_t shown;   /* pictures this way so far: the content time is one NTSC frame each */
    s_content_us = (double)shown++ * 1e6 * 262.0 * 3420.0 / 53693175.0;
    s_due = s_next;
    slow_tick(s_period);
    if (!slow_skip((double)SDL_GetPerformanceCounter() - (double)s_next)) draw(fb, stride, w, h);

    /* pace: one NTSC frame per frame; a late frame does not try to catch up */
    s_next += (uint64_t)s_period;
    s_next += (uint64_t)slow_shift((double)SDL_GetPerformanceCounter() - (double)s_next);
    pace_wait((double)s_next);
}

/* netplay (phase 7): the scheduler held a frame (its timesync pacing, its wait for a remote input);
   the clocks move by the hold, so it slows this seat instead of being made up on the next frames */
void host_slip(double us)
{
    double ticks = us * (double)SDL_GetPerformanceFrequency() / 1e6;
    diag_hold_us(us);   /* the log's frame timing leaves the hold out */
    s_next += (uint64_t)ticks;
    s_at_base += ticks;
}

/* rewind.cpp (present_jump): the frame-numbered present clock only (host_present's timer counts
   pictures, not frames) */
void host_present_shift(double us)
{
    if (s_at_started) s_at_base += us * (double)SDL_GetPerformanceFrequency() / 1e6;
}

/* Android's menu, or the app left: the time since is not a slow game's; both clocks start again from now */
static void clock_reset(void)
{
    s_at_started = false;
    s_next = SDL_GetPerformanceCounter();
    s_slow.t0 = 0;
    s_slow.behind = 0;
    diag_hold_all();
}

#ifdef __ANDROID__
/* ---- the in-game menu (Android: no F keys and no window to close) -------------------------------------
   The controller's Back/Select, the system's Back, or the on-screen buttons' own (a touch anywhere when they
   are off and there is no controller). The game stops
   under it, its sound faded out; what it changes is what the F keys change on a PC (options.cpp, rewind.cpp).
   Online the other player's game can't stop: a second press within 3 s leaves instead. */

[[noreturn]] static void to_launcher(void)
{
    fprintf(stderr, "[native] menu: to the launcher\n");
    android_relaunch();
    quit_game("the menu: to the launcher");
}

static void menu_open(void)
{
    touch_release();
    if (netplay_enabled()) {
        static uint64_t asked;
        uint64_t now = SDL_GetTicks64();
        if (asked && now - asked < 3000) to_launcher();
        asked = now;
        host_osd("AGAIN TO LEAVE THE GAME");
        return;
    }
    if (!s_ren || !s_tex) return;
    fprintf(stderr, "[native] menu\n");
    if (s_audio) audio_fade_out();
    int ww = 0, wh = 0;
    SDL_GetRendererOutputSize(s_ren, &ww, &wh);
    const float k = launcher_ui_scale(ww, wh);
    launcher_ui_begin(s_win, s_ren, k);
    enum { STAY, RESUME, LAUNCHER, QUIT } pick = STAY;
    bool first = true;
    while (pick == STAY) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) pick = QUIT;
            android_app_event(e);
            pad_event(e);
            if (e.type == SDL_RENDER_DEVICE_RESET) make_renderer();
            if (!first && ((e.type == SDL_KEYDOWN && !e.key.repeat && (e.key.keysym.sym == SDLK_AC_BACK || e.key.keysym.sym == SDLK_ESCAPE)) ||
                           (e.type == SDL_CONTROLLERBUTTONDOWN && (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK ||
                                                                   e.cbutton.button == SDL_CONTROLLER_BUTTON_START ||
                                                                   e.cbutton.button == SDL_CONTROLLER_BUTTON_B)))) {
                if (pick == STAY) pick = RESUME;
                continue;
            }
            launcher_ui_event(e);
        }
        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        launcher_ui_touch();
        ImGui::SetNavCursorVisible(true);
        ImGuiIO &io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), 0, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(440 * k, 0));
        ImGui::Begin("menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        const ImVec2 row(-1, 38 * k);
        auto item = [&](const std::string &label, const char *id) { return ImGui::Button((label + "###" + id).c_str(), row); };
        if (item("Resume", "resume")) pick = RESUME;
        if (first) ImGui::SetItemDefaultFocus();
        if (rewind_on()) {
            bool used = false;
            std::string slot = "slot " + std::to_string(rewind_slot(&used));
            if (item("Quick save (" + slot + ")", "save")) { rewind_key_save(); pick = RESUME; }
            ImGui::BeginDisabled(!used);
            if (item("Quick load (" + slot + (used ? ")" : ", empty)"), "load")) { rewind_key_load(); pick = RESUME; }
            ImGui::EndDisabled();
            if (item("Next slot", "slot")) rewind_slot_next();
        }
        ImGui::Separator();
        static const char *const scal[] = {"even pixels", "whole number", "sharp"};
        if (item(std::string("Aspect: ") + (!ws_wanted() ? "4:3" : options_aspect_name(g_opt.ws_margin) + (g_opt.widescreen_gameplay ? ", wide gameplay" : "")) + (ws_wanted() != g_opt.widescreen ? " (from the next screen)" : ""), "ws"))
            options_toggle_widescreen();
        if (item("Frame rate: " + std::to_string(g_opt.high_fps ? g_opt.high_fps : 60), "hf")) options_toggle_high_fps();
        if (item(std::string("Scaling: ") + scal[options_scaling()], "scale")) options_toggle_scaling();
        if (touch_available()) {
            static const char *const show[] = {"automatic", "always", "never"};
            if (item(std::string("On-screen buttons: ") + show[g_touch.show] + (g_touch.show != TOUCH_AUTO ? "" : touch_shown() ? " (now on)" : " (now off)"), "touch")) {
                g_touch.show = (g_touch.show + 1) % 3;
                touch_save();
            }
        }
        ImGui::Separator();
        if (item("Launcher: options, controls (ends this game)", "launcher")) pick = LAUNCHER;
        if (item("Quit", "quit")) pick = QUIT;
        ImGui::End();
        ImGui::Render();
        SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
        SDL_RenderClear(s_ren);
        SDL_RenderCopy(s_ren, s_tex, &s_shown_src, &s_shown_dst);   /* the game where it stopped, dimmed */
        SDL_SetRenderDrawBlendMode(s_ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 150);
        SDL_RenderFillRect(s_ren, nullptr);
        SDL_SetRenderDrawBlendMode(s_ren, SDL_BLENDMODE_NONE);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), s_ren);
        SDL_RenderPresent(s_ren);
        SDL_Delay(12);
        first = false;
    }
    launcher_ui_end();
    if (pick == LAUNCHER) to_launcher();
    if (pick == QUIT) quit_game("the menu");
    /* the button that chose isn't the game's: until it is let go (2 s at most) */
    for (int i = 0; i < 100 && controls_any_pad_held(); i++) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) { android_app_event(e); pad_event(e); }
        SDL_Delay(20);
    }
    s_menu_want = false;
    touch_release();
    clock_reset();
    if (!s_away && s_audio) audio_set_playback_enabled(1);   /* s_away: android_held does it */
}
#endif
