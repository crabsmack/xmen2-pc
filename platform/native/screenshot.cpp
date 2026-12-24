/* screenshot.cpp - the screenshot key, F12 (docs/NOTES.md "Screenshots").
 *
 * A press keeps the picture of the frame that runs next, as the game drew it: 320x224, or the wide view's
 * width. Not the window: no scaling, shader preset, on-screen message or frame in between. It goes to
 *
 *   screenshots/xmen2-<local time>.png
 *
 * beside the program, or in the user's app-data folder when that can't be written. The game's thread only
 * copies the picture: a thread of its own makes the PNG and writes it (on a busy PC the file alone took half
 * a second, which online would hold up every player), and quitting waits for it. It only reads the
 * picture, so it isn't an option: nothing of it is in the game's state, a digest or an online match.
 * tools/screenshotcheck.py checks it.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <system_error>
#include <vector>

#include "diag.h"
#include "host_sdl.h"
#include "native.h"

/* stb_image_write v1.19 (public domain / MIT, vendored in external/stb) */
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_image_write.h"

namespace {

bool s_want;

void append(void *to, void *data, int n)
{
    auto *v = (std::vector<uint8_t> *)to;
    v->insert(v->end(), (uint8_t *)data, (uint8_t *)data + n);
}

/* a new file in base/screenshots; its name, "" if it can't be written */
std::string write_new(const std::string &base, const char *stamp, const std::vector<uint8_t> &png)
{
    namespace fs = std::filesystem;
    if (base.empty()) return "";
    std::error_code ec;
    const fs::path dir = fs::path(base) / "screenshots";
    fs::create_directories(dir, ec);
    for (int i = 1; i < 100; i++) {   /* several in one second: -2, -3, ...; never over another file */
        const std::string name = std::string(stamp) + (i == 1 ? "" : "-" + std::to_string(i)) + ".png";
        const std::string path = (dir / name).string();
        FILE *f = fopen(path.c_str(), "wbx");   /* a new file only */
        if (!f && errno == EEXIST) continue;
        if (!f) return "";
        bool ok = fwrite(png.data(), 1, png.size(), f) == png.size();
        ok = fclose(f) == 0 && ok;
        if (ok) return name;
        fs::remove(path, ec);   /* a full disk: no half a picture */
        return "";
    }
    return "";
}

struct Shot {
    uint64_t frame;
    int w, h;
    std::string name;   /* "": not written */
    bool fallback;      /* in the user's app-data folder */
};

/* on its own thread: everything it needs is its own */
Shot save(Shot s, std::vector<uint32_t> argb, const std::string &beside)
{
    std::vector<uint8_t> rgb, png;
    rgb.reserve(argb.size() * 3);
    for (uint32_t p : argb) {
        rgb.push_back((uint8_t)(p >> 16));
        rgb.push_back((uint8_t)(p >> 8));
        rgb.push_back((uint8_t)p);
    }
    char stamp[40] = "xmen2";
    const time_t t = time(nullptr);
    struct tm l = {};
#ifdef _WIN32
    if (localtime_s(&l, &t) == 0) strftime(stamp, sizeof stamp, "xmen2-%Y%m%d-%H%M%S", &l);
#else
    if (localtime_r(&t, &l)) strftime(stamp, sizeof stamp, "xmen2-%Y%m%d-%H%M%S", &l);
#endif
    if (!stbi_write_png_to_func(append, &png, s.w, s.h, 3, rgb.data(), (ptrdiff_t)s.w * 3)) return s;
    s.name = write_new(beside, stamp, png);
    if (s.name.empty()) {
        s.name = write_new(options_user_dir(), stamp, png);
        s.fallback = !s.name.empty();
    }
    return s;
}

std::vector<std::future<Shot>> s_saving;   /* std::async's: at exit each waits for its file */

void failed(uint64_t frame)
{
    host_osd("SCREENSHOT NOT SAVED");
    diag_event("F12: frame %llu's screenshot could not be written", (unsigned long long)frame);
}

}  // namespace

void screenshot_key(void) { s_want = true; }

void screenshot_frame(uint64_t frame, const uint32_t *fb, int stride, int w, int h)
{
    for (size_t i = 0; i < s_saving.size();) {
        if (s_saving[i].wait_for(std::chrono::seconds(0)) != std::future_status::ready) { i++; continue; }
        const Shot s = s_saving[i].get();
        s_saving.erase(s_saving.begin() + (ptrdiff_t)i);
        if (s.name.empty()) { failed(s.frame); continue; }
        host_osd(s.fallback ? "SCREENSHOT SAVED (APP-DATA FOLDER)" : "SCREENSHOT SAVED");
        diag_event("F12: frame %llu, %dx%d, screenshots/%s%s", (unsigned long long)s.frame, s.w, s.h, s.name.c_str(),
                   s.fallback ? " in the user's app-data folder (xmen2-pc)" : "");
    }
    if (!s_want) return;
    s_want = false;
    std::vector<uint32_t> argb;
    argb.reserve((size_t)w * h);
    for (int y = 0; y < h; y++) argb.insert(argb.end(), fb + (size_t)y * stride, fb + (size_t)y * stride + w);
    try {
        s_saving.push_back(std::async(std::launch::async, save, Shot{ frame, w, h, "", false }, std::move(argb),
                                      options_exe_dir()));
    } catch (const std::system_error &) {   /* no thread to be had */
        failed(frame);
    }
}
