/* diag.cpp - what a played run's log says about the machine and the run (NOTES "Diagnostics").
 *
 * A player's report comes with the run's log and little else, so the log has to answer the first
 * questions by itself: which build, on what (OS, CPU, GPU and driver, displays, sound driver), what
 * happened when (an event line per screen, focus change, fullscreen toggle, hotkey, device reset,
 * long stall), and how well the machine kept up: the frame cadence (late frames, frames lost, the
 * worst ones and where), how long the game's logic, the drawing and the pacing waits' oversleep took
 * (p50/p99/max), and the sound device's underruns. A summary line every 5 minutes keeps that when
 * the run never reaches its exit (a crash, a kill), and the exit's counters line carries the totals
 * as "host". Nothing personal: no paths, user or device names (a Bluetooth headset's name can be its
 * owner's), only the hardware's own product names.
 *
 * Played runs only (diag_open from host_open): headless and harness runs print and count nothing
 * new, so their logs and counters lines are unchanged. Nothing here touches the game's state. */
#include "diag.h"

#include <SDL.h>
#include <algorithm>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>
#include <vector>

extern "C" {
#include "audio.h"
}
#include "native.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dxgi.h>
#else
#include <sys/utsname.h>
#endif


namespace {

constexpr double kPeriodMs = 1000.0 * 262.0 * 3420.0 / 53693175.0;   /* one NTSC frame, 16.68 ms */
constexpr double kSummaryS = 300.0;                                  /* a summary line every 5 minutes */
constexpr double kStallEventMs = 250.0;                              /* a frame this late gets an event line */
constexpr uint64_t kEventLines = 500;                                /* then every 100th */

struct Hist {   /* ms in 0.1 ms bins to 100 ms; max exact */
    uint32_t b[1001];
    uint64_t n;
    double max;
    void reset() { memset(this, 0, sizeof *this); }
    void add(double ms)
    {
        int i = ms <= 0 ? 0 : ms >= 100.0 ? 1000 : (int)(ms * 10.0);
        b[i]++;
        n++;
        if (ms > max) max = ms;
    }
    double pct(double q) const
    {
        if (!n) return 0;
        uint64_t want = (uint64_t)(q * (double)n), seen = 0;
        for (int i = 0; i <= 1000; i++)
            if ((seen += b[i]) > want) return i == 1000 ? max : std::min((i + 1) * 0.1, max);   /* the bin's top */
        return max;
    }
};

struct Stats {
    uint64_t frames, late, lost, stalls, skipped;
    double held_ms, worst_ms;
    uint64_t worst_frame;
    Hist logic, draw, over;
    void reset()
    {
        frames = late = lost = stalls = skipped = worst_frame = 0;
        held_ms = worst_ms = 0;
        logic.reset();
        draw.reset();
        over.reset();
    }
};

struct Worst {
    double ms;
    uint64_t frame;
    double t_s;
    std::string screen;
};

bool s_on;
SDL_Window *s_win;
SDL_Renderer *s_ren;
int s_audio;
double s_freq;
uint64_t s_t0, s_out, s_win_t0;
uint64_t s_frame, s_ends;
double s_logic_ms, s_draw_ms, s_hold_ms;
bool s_hold_all;
Stats s_tot, s_w;
std::vector<Worst> s_worst;   /* the 8 latest-shown frames of the run, worst first */
std::string s_build = "dev build (no build.txt)", s_screen = "boot";
uint64_t s_events, s_focus_lost, s_minimized, s_resets, s_audio_removed;
uint32_t s_underruns_w0;
bool s_resize_pending;
uint64_t s_resize_at;
int s_power_last = -2;

double secs(uint64_t pc) { return s_t0 ? (double)(pc - s_t0) / s_freq : 0; }
double ms(uint64_t d) { return (double)d * 1000.0 / s_freq; }
uint64_t now() { return SDL_GetPerformanceCounter(); }

std::string clean(const std::string &s, size_t cap = 160)   /* printable, JSON-safe */
{
    std::string o;
    for (char c : s) {
        if (o.size() >= cap) break;
        if (c == '\r' || c == '\n') break;
        o += (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') ? c : '?';
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    size_t a = o.find_first_not_of(' ');
    return a == std::string::npos ? std::string() : o.substr(a);
}

#ifdef _WIN32
std::string narrow(const wchar_t *w)
{
    char b[512];
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof b, nullptr, nullptr);
    return n > 0 ? std::string(b) : std::string();
}
#endif

/* ---- the header ------------------------------------------------------------------------------ */

std::string read_build(void)   /* build.txt beside the program: the package's version and commit */
{
#ifdef __ANDROID__   /* no program folder: the app's own (android_main.cpp writes it) */
    std::string path = options_exe_dir() + "/build.txt";
#else
    char *base = SDL_GetBasePath();
    if (!base) return s_build;
    std::string path = std::string(base) + "build.txt";
    SDL_free(base);
#endif
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return s_build;
    char line[256] = "";
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    std::string b = clean(line);
    return b.empty() ? s_build : b;
}

std::string os_name(void)
{
#ifdef _WIN32
    std::string s = "Windows";
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    typedef LONG(WINAPI * RtlGetVersion_t)(OSVERSIONINFOW *);
    if (auto rgv = nt ? (RtlGetVersion_t)(void *)GetProcAddress(nt, "RtlGetVersion") : nullptr) {
        OSVERSIONINFOW v = {};
        v.dwOSVersionInfoSize = sizeof v;
        if (rgv(&v) == 0) {
            char b[64];
            snprintf(b, sizeof b, " %lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
            s += b;
        }
    }
    typedef const char *(CDECL * wine_get_version_t)(void);
    if (auto wv = nt ? (wine_get_version_t)(void *)GetProcAddress(nt, "wine_get_version") : nullptr)
        s += std::string(" (Wine ") + clean(wv()) + ")";   /* Proton, a Steam Deck */
    return s;
#else
    std::string s;
    if (FILE *f = fopen("/etc/os-release", "r")) {
        char line[256];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "PRETTY_NAME=", 12)) {
                std::string v = line + 12;
                v.erase(std::remove(v.begin(), v.end(), '"'), v.end());
                s = clean(v);
            }
        fclose(f);
    }
    struct utsname u;
    if (uname(&u) == 0) s += (s.empty() ? "" : ", ") + clean(std::string(u.sysname) + " " + u.release + " " + u.machine);
    return s.empty() ? "unknown" : s;
#endif
}

std::string cpu_name(void)
{
#ifdef _WIN32
    char b[256] = "";
    DWORD n = sizeof b;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS)
        return clean(b);
#else
    if (FILE *f = fopen("/proc/cpuinfo", "r")) {
        char line[512];
        std::string s;
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "model name", 10) && strchr(line, ':')) { s = clean(strchr(line, ':') + 1); break; }
        fclose(f);
        if (!s.empty()) return s;
    }
#endif
    return "unknown CPU";
}

std::string gpu_name(void)   /* the adapter the renderer draws on (a hybrid-graphics PC's integrated one shows here) */
{
#ifdef _WIN32
    std::string s;
    IUnknown *dev = reinterpret_cast<IUnknown *>(SDL_RenderGetD3D11Device(s_ren));
    if (!dev) return s;
    IDXGIDevice *dx = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dx)) && dx) {
        IDXGIAdapter *ad = nullptr;
        if (SUCCEEDED(dx->GetAdapter(&ad)) && ad) {
            DXGI_ADAPTER_DESC d;
            if (SUCCEEDED(ad->GetDesc(&d))) {
                char b[96];
                s = clean(narrow(d.Description));
                snprintf(b, sizeof b, ", %llu MB, id %04x:%04x", (unsigned long long)(d.DedicatedVideoMemory >> 20),
                         d.VendorId, d.DeviceId);
                s += b;
                LARGE_INTEGER umd;
                if (SUCCEEDED(ad->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
                    snprintf(b, sizeof b, ", driver %u.%u.%u.%u", HIWORD(umd.HighPart), LOWORD(umd.HighPart),
                             HIWORD(umd.LowPart), LOWORD(umd.LowPart));
                    s += b;
                }
            }
            ad->Release();
        }
        dx->Release();
    }
    dev->Release();   /* SDL_RenderGetD3D11Device added a reference */
    return s;
#else
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(s_ren, &info) != 0 || strncmp(info.name, "opengl", 6) || !SDL_GL_GetCurrentContext())
        return "";
    typedef const unsigned char *(*glGetString_t)(unsigned);
    auto gs = (glGetString_t)SDL_GL_GetProcAddress("glGetString");
    if (!gs) return "";
    const unsigned char *r = gs(0x1F01), *v = gs(0x1F02);   /* GL_RENDERER, GL_VERSION */
    return clean(std::string(r ? (const char *)r : "?") + ", GL " + (v ? (const char *)v : "?"));
#endif
}

std::string power_now(int *state)
{
    int secs_left = 0, pct = -1;
    SDL_PowerState p = SDL_GetPowerInfo(&secs_left, &pct);
    *state = (int)p;
    char b[64];
    switch (p) {
    case SDL_POWERSTATE_ON_BATTERY: snprintf(b, sizeof b, "on battery (%d%%)", pct); return b;
    case SDL_POWERSTATE_CHARGING:
    case SDL_POWERSTATE_CHARGED: snprintf(b, sizeof b, "plugged in (battery %d%%)", pct); return b;
    case SDL_POWERSTATE_NO_BATTERY: return "plugged in";
    default: return "unknown";
    }
}

std::string displays(void)
{
    std::string s;
    int n = SDL_GetNumVideoDisplays();
    for (int i = 0; i < n; i++) {
        SDL_DisplayMode m = {};
        float ddpi = 0;
        if (SDL_GetCurrentDisplayMode(i, &m) != 0) continue;
        char b[96];
        snprintf(b, sizeof b, "%s%d: %dx%d at %d Hz", s.empty() ? "" : ", ", i + 1, m.w, m.h, m.refresh_rate);
        s += b;
        if (SDL_GetDisplayDPI(i, &ddpi, nullptr, nullptr) == 0 && ddpi > 0) {
            snprintf(b, sizeof b, " (%.0f dpi)", ddpi);
            s += b;
        }
    }
    return s.empty() ? "none found" : s;
}

std::string window_now(void)
{
    int w = 0, h = 0, ow = 0, oh = 0;
    SDL_GetWindowSize(s_win, &w, &h);
    if (s_ren) SDL_GetRendererOutputSize(s_ren, &ow, &oh);
    Uint32 f = SDL_GetWindowFlags(s_win);
    const char *mode = (f & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN_DESKTOP ? "fullscreen"
                       : (f & SDL_WINDOW_FULLSCREEN)                                       ? "exclusive fullscreen"
                       : (f & SDL_WINDOW_MINIMIZED)                                        ? "minimized"
                       : (f & SDL_WINDOW_MAXIMIZED)                                        ? "maximized"
                                                                                            : "windowed";
    SDL_DisplayMode m = {};
    int d = SDL_GetWindowDisplayIndex(s_win);
    if (d >= 0) SDL_GetCurrentDisplayMode(d, &m);
    char b[160];
    snprintf(b, sizeof b, "%s %dx%d (drawn %dx%d) on display %d at %d Hz", mode, w, h, ow, oh, d + 1, m.refresh_rate);
    return b;
}

/* ---- the summary ----------------------------------------------------------------------------- */

std::string sound_now(bool window)
{
    if (!s_audio) return "no sound device";
    AudioStats st;
    audio_get_stats(&st);
    char b[128];
    snprintf(b, sizeof b, "sound underruns %u, drops %u, fill min %s ms", window ? st.underrun_flushes - s_underruns_w0 : st.underrun_flushes,
             st.dropped_flushes, st.min_queued_bytes == UINT32_MAX ? "-" : std::to_string(st.min_queued_bytes).c_str());
    return b;
}

double speed(const Stats &s, double wall_s)
{
    double run = wall_s - s.held_ms / 1000.0;
    return run > 0 ? 100.0 * (double)s.frames * kPeriodMs / 1000.0 / run : 0;
}

void summary(const char *what, const Stats &s, double wall_s, bool window)
{
    int ps;
    std::string pw = power_now(&ps);
    fprintf(stderr,
            "[diag] %s %.0f s, frame %llu, %s: speed %.1f%%, late %llu (lost %llu), stalls %llu, worst %.0f ms "
            "(frame %llu); logic ms p50 %.1f p99 %.1f max %.1f; draw p99 %.1f max %.1f; wait over p99 %.1f max %.1f; "
            "%s; power %s\n",
            what, wall_s, (unsigned long long)s_frame, s_screen.c_str(), speed(s, wall_s), (unsigned long long)s.late,
            (unsigned long long)s.lost, (unsigned long long)s.stalls, s.worst_ms, (unsigned long long)s.worst_frame,
            s.logic.pct(0.5), s.logic.pct(0.99), s.logic.max, s.draw.pct(0.99), s.draw.max, s.over.pct(0.99), s.over.max,
            sound_now(window).c_str(), pw.c_str());
    fflush(stderr);
}

void at_exit(void)
{
    if (!s_on) return;
    summary("end:", s_tot, secs(now()), false);
}

}  // namespace

std::string diag_played(void)
{
    char b[64];
    snprintf(b, sizeof b, "%.1f s, frame %llu, screen ", s_on ? secs(now()) : 0.0, (unsigned long long)s_frame);
    return b + s_screen;
}

void diag_crash_note(void)
{
    if (!s_on) return;
    fprintf(stderr, "[crash] played %s, late frames %llu, events %llu\n", diag_played().c_str(),
            (unsigned long long)s_tot.late, (unsigned long long)s_events);
    capture_record_save();   /* a playtest build's inputs up to here */
}

/* achievements.cpp's User-Agent: the build (build.txt's line) and the system, as the log names them */
std::string diag_build(void) { return read_build(); }
std::string diag_os(void) { return os_name(); }

/* A start with nowhere for the log to go (a double-click: its console let go; a file manager's start on
   Linux) writes it to a file instead, so a player can attach it to a report: xmen2.log beside the
   program, the run before's renamed xmen2.prev.log (a crash's log survives the next start). A program
   folder that can't be written (Program Files, a read-only share): the user's app-data folder, the same
   names. stderr is unbuffered, so a crash's last lines are in the file. */
static bool log_to(const std::string &path, const char *where)
{
    std::string prev = path;
    size_t dot = prev.find_last_of('.'), sep = prev.find_last_of("/\\");
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep)) prev.insert(dot, ".prev");
    else prev += ".prev";
    remove(prev.c_str());
    rename(path.c_str(), prev.c_str());
    FILE *f = fopen(path.c_str(), "w");   /* asked first: a freopen that fails leaves no stderr at all */
    if (!f) return false;
    fclose(f);
    if (!freopen(path.c_str(), "w", stderr)) return false;
    setvbuf(stderr, nullptr, _IONBF, 0);
    size_t s = path.find_last_of("/\\");
    fprintf(stderr, "[diag] log file %s (the run before's: %s)%s\n", path.substr(s == std::string::npos ? 0 : s + 1).c_str(),
            prev.substr(s == std::string::npos ? 0 : s + 1).c_str(), where);
    return true;
}

bool diag_log_to_file(const std::string &path)
{
    if (log_to(path, "")) return true;
    std::string d = options_user_dir();
    size_t s = path.find_last_of("/\\");
    return !d.empty() && log_to(d + "/" + path.substr(s == std::string::npos ? 0 : s + 1),
                                " in the user's app-data folder (xmen2-pc): the program's can't be written");
}

void diag_open(void *sdl_window, void *sdl_renderer, int audio_ok)
{
    s_win = (SDL_Window *)sdl_window;
    s_ren = (SDL_Renderer *)sdl_renderer;
    s_audio = audio_ok;
    s_freq = (double)SDL_GetPerformanceFrequency();
    s_t0 = s_win_t0 = now();
    s_tot.reset();
    s_w.reset();
    s_on = true;
    s_build = read_build();
    SDL_version v;
    SDL_GetVersion(&v);
    int ps;
    std::string pw = power_now(&ps);
    s_power_last = ps;
    char started[32] = "?";
    time_t tt = time(nullptr);
    if (struct tm *g = gmtime(&tt)) strftime(started, sizeof started, "%Y-%m-%d %H:%M:%S", g);
    fprintf(stderr, "[diag] build %s; started %s UTC\n", s_build.c_str(), started);
    fprintf(stderr, "[diag] system %s; %s, %d threads; %d MB RAM; power %s\n", os_name().c_str(), cpu_name().c_str(),
            SDL_GetCPUCount(), SDL_GetSystemRAM(), pw.c_str());
    SDL_RendererInfo info = {};
    if (s_ren) SDL_GetRendererInfo(s_ren, &info);
    std::string gpu = s_ren ? gpu_name() : "";
    fprintf(stderr, "[diag] SDL %d.%d.%d, video %s, renderer %s, GPU %s\n", v.major, v.minor, v.patch,
            SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "none", info.name ? info.name : "none",
            gpu.empty() ? "unknown" : gpu.c_str());
    fprintf(stderr, "[diag] sound driver %s, %d output devices%s\n",
            SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "none", SDL_GetNumAudioDevices(0),
            audio_ok ? "" : ", none opened");
    fprintf(stderr, "[diag] displays %s; window %s\n", displays().c_str(), window_now().c_str());
    fprintf(stderr, "[diag] options %s\n", options_effective_json().c_str());
    AudioStats st;
    audio_get_stats(&st);
    s_underruns_w0 = st.underrun_flushes;
    atexit(at_exit);   /* the "end:" summary, after main.cpp's counters line (registered later, run first) */
}

bool diag_active(void) { return s_on; }

void diag_event(const char *fmt, ...)
{
    if (!s_on) return;
    if (++s_events > kEventLines && s_events % 100) return;
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[event] %.1f s, frame %llu: %s%s\n", secs(now()), (unsigned long long)s_frame, b,
            s_events == kEventLines ? " (from here on, every 100th event)" : "");
}

void diag_window(const char *why)
{
    if (s_on) diag_event("%s: %s", why, window_now().c_str());
}

void diag_sdl_event(const void *ev)
{
    if (!s_on) return;
    const SDL_Event &e = *(const SDL_Event *)ev;
    if (e.type == SDL_WINDOWEVENT) {
        switch (e.window.event) {
        case SDL_WINDOWEVENT_FOCUS_LOST: s_focus_lost++; diag_event("window lost focus"); break;
        case SDL_WINDOWEVENT_FOCUS_GAINED: diag_event("window has focus"); break;
        case SDL_WINDOWEVENT_MINIMIZED: s_minimized++; diag_event("window minimized"); break;
        case SDL_WINDOWEVENT_RESTORED: diag_window("window restored"); break;
        case SDL_WINDOWEVENT_MAXIMIZED: diag_window("window maximized"); break;
        case SDL_WINDOWEVENT_DISPLAY_CHANGED: diag_window("window moved to another display"); break;
        case SDL_WINDOWEVENT_SIZE_CHANGED:   /* dragging gives many: one line once it settles (diag_frame_end) */
            s_resize_pending = true;
            s_resize_at = now();
            break;
        default: break;
        }
    } else if (e.type == SDL_RENDER_DEVICE_RESET) {
        s_resets++;
        diag_event("the graphics device was reset (driver update or crash, GPU switch): the renderer is made again");
    } else if (e.type == SDL_RENDER_TARGETS_RESET) {
        diag_event("the graphics device dropped its render targets");
    } else if (e.type == SDL_AUDIODEVICEREMOVED && !e.adevice.iscapture) {
        s_audio_removed++;
        diag_event("a sound output device was removed");
    } else if (e.type == SDL_AUDIODEVICEADDED && !e.adevice.iscapture && secs(now()) > 3.0) {
        diag_event("a sound output device was added");
    } else if (e.type == SDL_DISPLAYEVENT) {
        diag_event("display %d %s; displays %s", e.display.display + 1,
                   e.display.event == SDL_DISPLAYEVENT_CONNECTED      ? "connected"
                   : e.display.event == SDL_DISPLAYEVENT_DISCONNECTED ? "disconnected"
                                                                      : "changed",
                   displays().c_str());
    }
}

void diag_frame_begin(uint64_t frame)
{
    if (!s_on) return;
    uint64_t t = now();
    s_frame = frame;
    if (s_out) {
        s_logic_ms = std::max(0.0, ms(t - s_out) - s_hold_ms);   /* a held frame's wait is no logic */
        s_tot.logic.add(s_logic_ms);
        s_w.logic.add(s_logic_ms);
    }
    const char *scr = ws_screen_now();
    if (scr && s_screen != scr) {
        s_screen = scr;
        diag_event("screen %s", scr);
    }
}

void diag_frame_end(void)
{
    if (!s_on) return;
    uint64_t t = now();
    if (s_out && s_ends >= 2) {
        double iv = ms(t - s_out), held = s_hold_all ? iv : std::min(s_hold_ms, iv);
        iv -= held;
        s_tot.held_ms += held;
        s_w.held_ms += held;
        for (Stats *s : { &s_tot, &s_w }) {
            s->frames++;
            if (iv > 1.5 * kPeriodMs) {
                s->late++;
                s->lost += (uint64_t)(iv / kPeriodMs + 0.5) - 1;
            }
            if (iv >= 100.0) s->stalls++;
            if (iv > s->worst_ms) { s->worst_ms = iv; s->worst_frame = s_frame; }
        }
        if (iv >= kStallEventMs)
            diag_event("stall %.0f ms (logic %.1f ms, draw %.1f ms)", iv, s_logic_ms, s_draw_ms);
        if (iv > 1.5 * kPeriodMs && (s_worst.size() < 8 || iv > s_worst.back().ms)) {
            s_worst.push_back({ iv, s_frame, secs(t), s_screen });
            std::sort(s_worst.begin(), s_worst.end(), [](const Worst &a, const Worst &b) { return a.ms > b.ms; });
            if (s_worst.size() > 8) s_worst.pop_back();
        }
    }
    s_hold_ms = 0;
    s_hold_all = false;
    s_out = t;
    s_ends++;
    if (s_resize_pending && ms(t - s_resize_at) > 500.0) {
        s_resize_pending = false;
        diag_window("window resized");
    }
    double w_s = (double)(t - s_win_t0) / s_freq;
    if (w_s >= kSummaryS) {
        char what[32];
        snprintf(what, sizeof what, "at %.0f s, last", secs(t));
        summary(what, s_w, w_s, true);
        int ps;
        power_now(&ps);
        if (ps != s_power_last) {
            int dummy;
            diag_event("power %s", power_now(&dummy).c_str());
            s_power_last = ps;
        }
        s_w.reset();
        s_win_t0 = t;
        if (s_audio) {
            AudioStats st;
            audio_get_stats(&st);
            s_underruns_w0 = st.underrun_flushes;
        }
    }
}

void diag_draw_us(double us)
{
    if (!s_on) return;
    s_draw_ms = us / 1000.0;
    s_tot.draw.add(s_draw_ms);
    s_w.draw.add(s_draw_ms);
}

void diag_skipped(void)   /* a picture left out: drawing holds the game back (host_sdl.cpp s_slow) */
{
    if (!s_on) return;
    s_tot.skipped++;
    s_w.skipped++;
}

void diag_wait_over_us(double us)
{
    if (!s_on || us < 0) return;
    s_tot.over.add(us / 1000.0);
    s_w.over.add(us / 1000.0);
}

void diag_hold_us(double us)
{
    if (s_on && us > 0) s_hold_ms += us / 1000.0;
}

void diag_hold_all(void)
{
    if (s_on) s_hold_all = true;
}

std::string diag_counters_json(void)
{
    if (!s_on) return "";
    double wall = secs(now());
    char b[1024];
    std::string worst;
    for (const Worst &w : s_worst) {
        snprintf(b, sizeof b, "%s[%llu, %.1f, %.1f, \"%s\"]", worst.empty() ? "" : ", ", (unsigned long long)w.frame, w.ms,
                 w.t_s, clean(w.screen).c_str());
        worst += b;
    }
    AudioStats st = {};
    if (s_audio) audio_get_stats(&st);
    snprintf(b, sizeof b,
             "{\"build\": \"%s\", \"seconds\": %.1f, \"frames\": %llu, \"speed\": %.2f, \"late\": %llu, \"lost\": %llu, "
             "\"skipped\": %llu, \"stalls\": %llu, \"held_s\": %.1f, \"logic_ms\": [%.1f, %.1f, %.1f], \"draw_ms\": [%.1f, %.1f, %.1f], "
             "\"wait_over_ms\": [%.1f, %.1f, %.1f], \"events\": %llu, \"focus_lost\": %llu, \"minimized\": %llu, "
             "\"device_resets\": %llu, \"sound\": {\"device\": %s, \"underruns\": %u, \"drops\": %u, \"fill_min_ms\": %d, "
             "\"devices_removed\": %llu}, \"worst\": [",
             clean(s_build).c_str(), wall, (unsigned long long)s_tot.frames, speed(s_tot, wall),
             (unsigned long long)s_tot.late, (unsigned long long)s_tot.lost, (unsigned long long)s_tot.skipped, (unsigned long long)s_tot.stalls,
             s_tot.held_ms / 1000.0, s_tot.logic.pct(0.5), s_tot.logic.pct(0.99), s_tot.logic.max, s_tot.draw.pct(0.5),
             s_tot.draw.pct(0.99), s_tot.draw.max, s_tot.over.pct(0.5), s_tot.over.pct(0.99), s_tot.over.max,
             (unsigned long long)s_events, (unsigned long long)s_focus_lost, (unsigned long long)s_minimized,
             (unsigned long long)s_resets, s_audio ? "true" : "false", st.underrun_flushes, st.dropped_flushes,
             !s_audio || st.min_queued_bytes == UINT32_MAX ? -1 : (int)st.min_queued_bytes,
             (unsigned long long)s_audio_removed);
    return std::string(b) + worst + "]}";
}
