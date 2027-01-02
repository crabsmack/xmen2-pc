/* updates.cpp - the launcher says when a new release is out (docs/NOTES.md "A new release, said in the launcher").
 *
 * It asks GitHub for the number of this project's newest release: at every start, but not again within 10 minutes of
 * an answer (an hour when GitHub says it was asked too often), and every hour while the launcher is open. The request
 * carries this program's name and version, as any web request does, and nothing else. Nothing is downloaded: the
 * button opens the release's page in the browser.
 *
 * xmen2.ini [updates]: check = 0 turns it off; latest and not_before are what was last learned, so a start within
 * the 10 minutes still shows it. A build without a release's number never asks.
 *
 * Testing (tools/launcher_check.py updates): a launcher nobody sees (updates_nobody_there) asks only the address
 * in XMEN2_UPDATE_URL, never GitHub.
 */
#include "updates.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <memory>
#include <mutex>

#include "achievements.h"
#include "http.h"
#include "native.h"

namespace {

const char *const RELEASES = "https://github.com/crabsmack/xmen2-pc/releases";
const char *const NEWEST = "https://api.github.com/repos/crabsmack/xmen2-pc/releases/latest";
const int HOUR = 3600, AGAIN = 600;   /* seconds */

struct Answer {
    std::mutex mu;
    bool done = false;
    HttpResult got;
};

bool s_on = true;
std::string s_latest;
long long s_not_before = 0;         /* time(): no question until then */
std::shared_ptr<Answer> s_asked;    /* on its way */
bool s_asked_once = false;
Uint32 s_asked_at = 0;              /* SDL_GetTicks() */

/* "1.9", "1.7.2"; anything else (a dev build's name, a tag of another kind) is no release's number */
bool number(const std::string &v)
{
    bool ok = !v.empty() && v.size() < 16 && v.find('.') != std::string::npos && v.find("..") == std::string::npos &&
              v.front() != '.' && v.back() != '.';
    for (char c : v) ok &= (c >= '0' && c <= '9') || c == '.';
    return ok;
}

/* part by part: 1.10 is newer than 1.9, and 1.9.0 is 1.9 */
bool newer(const std::string &a, const std::string &b)
{
    const char *p = a.c_str(), *q = b.c_str();
    while (*p || *q) {
        char *pe, *qe;
        const long x = strtol(p, &pe, 10), y = strtol(q, &qe, 10);
        if (x != y) return x > y;
        p = *pe == '.' ? pe + 1 : "";
        q = *qe == '.' ? qe + 1 : "";
    }
    return false;
}

/* the answer's "tag_name": "v1.12.0" -> "1.12.0"; "" if it has none. The same words inside the release's notes don't
   match: a quote inside one of JSON's strings has a backslash before it */
std::string tag_of(const std::string &json)
{
    const std::string key = "\"tag_name\":";
    size_t at = json.find(key);
    if (at == std::string::npos || (at = json.find('"', at + key.size())) == std::string::npos) return "";
    const size_t end = json.find('"', at + 1);
    std::string v = end == std::string::npos ? "" : json.substr(at + 1, end - at - 1);
    if (!v.empty() && v[0] == 'v') v.erase(0, 1);
    return number(v) ? v : "";
}

void keep(void)   /* a folder that can't be written: known until the launcher closes */
{
    std::vector<std::pair<std::string, std::string>> kv = {{"check", s_on ? "1" : "0"}};
    if (!s_latest.empty()) kv.push_back({"latest", s_latest});
    if (s_not_before) kv.push_back({"not_before", std::to_string(s_not_before)});
    options_ini_write("updates", kv, "check = 0: the launcher doesn't ask GitHub whether a new version is out");
}

void take_answer(void)
{
    HttpResult r;
    {
        std::lock_guard<std::mutex> g(s_asked->mu);
        if (!s_asked->done) return;
        r = s_asked->got;
    }
    s_asked.reset();
    const std::string v = r.status == 200 ? tag_of(r.body) : "";
    if (!v.empty()) {
        s_latest = v;
        fprintf(stderr, "[launcher] updates: the newest release is %s, this is %s\n", v.c_str(), program_version().c_str());
    } else
        fprintf(stderr, "[launcher] updates: the newest release isn't known (%s)\n",
                r.status == 200 ? "an answer without one" : r.status ? ("HTTP " + std::to_string(r.status)).c_str() : r.error.c_str());
    if (!r.status) return;   /* no connection: the next start asks again */
    s_not_before = (long long)time(nullptr) + (r.status == 403 || r.status == 429 ? HOUR : AGAIN);
    keep();
}

}   // namespace

/* a test's launcher, or one started by a script: it makes no connection of its own */
bool updates_nobody_there(void)
{
    for (const char *k : {"XMEN2_LAUNCHER_TEST", "XMEN2_NO_MESSAGEBOX", "GENESIS_NO_LAUNCHER"})
        if (const char *e = getenv(k); e && *e) return true;
    const char *v = SDL_GetCurrentVideoDriver();
    return v && (!strcmp(v, "dummy") || !strcmp(v, "offscreen"));
}

void updates_load(void)
{
    s_on = options_ini_get("updates", "check", "1") != "0";
    s_latest = options_ini_get("updates", "latest", "");
    if (!number(s_latest)) s_latest.clear();
    s_not_before = atoll(options_ini_get("updates", "not_before", "0").c_str());
}

void updates_poll(void)
{
    if (s_asked) take_answer();
    if (s_asked || !s_on || !updates_offered()) return;
    if (s_asked_once && SDL_GetTicks() - s_asked_at < (Uint32)HOUR * 1000) return;
    const long long left = s_not_before - (long long)time(nullptr);
    if (left > 0 && left <= HOUR) return;   /* (further off: the clock was changed) */
    const char *url = getenv("XMEN2_UPDATE_URL");
    if (!url || !*url) {
        if (updates_nobody_there()) return;
        url = NEWEST;
    }
    s_asked_once = true;
    s_asked_at = SDL_GetTicks();
    auto a = s_asked = std::make_shared<Answer>();
    fprintf(stderr, "[launcher] updates: asking %s\n", url);
    http_request_async(url, "", "", "xmen2-pc/" + program_version(), [a](HttpResult r) {
        std::lock_guard<std::mutex> g(a->mu);
        a->got = std::move(r);
        a->done = true;
    });
}

bool updates_offered(void) { return number(program_version()); }

std::string updates_newer(void)
{
    return s_on && updates_offered() && !s_latest.empty() && newer(s_latest, program_version()) ? s_latest : "";
}

std::string updates_page(const std::string &version) { return std::string(RELEASES) + "/tag/v" + version; }

bool updates_on(void) { return s_on; }

void updates_set_on(bool on)
{
    s_on = on;
    keep();
}

bool updates_answered(void) { return !s_asked; }

void updates_age(int seconds)
{
    s_asked_at -= (Uint32)seconds * 1000;
    if (s_not_before) s_not_before -= seconds;
}

void updates_close(void)
{
    for (int i = 0; s_asked && i < 100; i++) {   /* 2 s at most; the window is gone by now */
        take_answer();
        if (s_asked) SDL_Delay(20);
    }
}
