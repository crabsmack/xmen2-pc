/* problem_report.cpp - "Report a problem", the launcher's button (docs/NOTES.md "Report a problem").
 *
 * A click saves xmen2-report-<local time>.zip beside the program (or in the user's app-data folder when that
 * can't be written), shows it in its folder and opens a new issue on the game's GitHub page, with the version and
 * the system filled in. The player drags the zip in: the game itself never sends anything.
 *
 * In the zip: this run's log and the run before's, the newest crash reports with their inputs, xmen2.ini, and
 * README.txt (what is there and what was taken out). Nothing else: no saves, recordings, screenshots or ROM.
 * Taken out of every text, because issues are public: folders (a file keeps its name), the user's and the
 * computer's names, network addresses (IPv4 and IPv6; loopback stays), join codes, and the RetroAchievements sign-in.
 * When in doubt it takes out too much: a path runs to the last slash before something no path has.
 *
 * Testing (tools/problemreport_check.py): under XMEN2_LAUNCHER_TEST or where no dialog may open (XMEN2_NO_MESSAGEBOX)
 * nothing is opened: `[launcher] report folder|zip|page ...` on stdout says what would be. There alone,
 * XMEN2_REPORT_NOREDACT=1 takes nothing out (the control). Android has "Share the log..." instead.
 */
#ifndef __ANDROID__
#include "problem_report.h"

#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <filesystem>
#include <utility>

#include "achievements.h"
#include "diag.h"
#include "online_game.h"
#include "native.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

const char *const PROBLEM_REPORT_PAGE = "https://github.com/crabsmack/xmen2-pc/issues/new";

namespace {

const char *const FOLDER = "<folder>";
constexpr size_t CRASH_REPORTS = 3;
constexpr size_t TEXT_CAP = 3u << 20;      /* a text's start and end past this (GitHub takes 25 MB) */
constexpr size_t TEXT_HEAD = 512u << 10;
constexpr size_t INPUTS_CAP = 5u << 20;    /* days of play; cut, they wouldn't replay */

typedef std::vector<std::pair<std::string, std::string>> Entries;   /* name in the zip, bytes */

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alnum(char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c & 0x80); }
bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool is_sep(char c) { return c == '/' || c == '\\'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool same_at(const std::string &s, size_t i, const std::string &t)   /* t at s[i], whatever its case */
{
    if (i + t.size() > s.size()) return false;
    for (size_t k = 0; k < t.size(); k++)
        if (lower(s[i + k]) != lower(t[k])) return false;
    return true;
}

/* ---- what is taken out ------------------------------------------------------------------------ */

/* where it can't go on: a line's end, a quote, a character no file name has, the next option or argument */
size_t path_end(const std::string &s, size_t i, bool windows)
{
    for (; i < s.size(); i++) {
        const char c = s[i];
        if (strchr("\r\n\t\"<>|*", c)) break;
        if (c == ':' && (windows || i + 1 == s.size() || strchr(" /\r\n", s[i + 1]))) break;
        if (c == ' ' && !s.compare(i, 3, " --")) break;
        if (c == ',') {   /* ",name=" */
            size_t k = i + 1;
            while (k < s.size() && (is_alnum(s[k]) || s[k] == '_')) k++;
            if (k > i + 1 && k < s.size() && s[k] == '=') break;
        }
    }
    return i;
}

/* a known folder, whole. Its name may go on ("Games" in "Games (x86)/more"): only a slash, a quote or a line's end
   settles it, or that no slash follows in what could be the same path */
std::string take_folder(const std::string &s, const std::string &folder, int *count)
{
    std::string o;
    for (size_t i = 0; i < s.size();) {
        const size_t e = i + folder.size();
        bool hit = same_at(s, i, folder) && (!i || !is_alnum(s[i - 1])) && (e == s.size() || !is_alnum(s[e]));
        if (hit && e < s.size() && !strchr("/\\\"'\r\n", s[e])) hit = s.substr(e, path_end(s, e, true) - e).find_first_of("/\\") == std::string::npos;
        if (hit) {
            o += FOLDER;
            i = e;
            ++*count;
        } else o += s[i++];
    }
    return o;
}

/* text at s[i] is a shader preset's value: shader_preset=..., "shader_preset": "..." (it may be a relative path) */
bool preset_value(const std::string &s, size_t i)
{
    static const std::string name = "shader_preset";
    size_t k = i;
    while (k && strchr("\":= ", s[k - 1])) k--;
    return k < i && !strchr("\":= ,", s[i]) && k >= name.size() && !s.compare(k - name.size(), name.size(), name);
}

/* a folder's path starts at s[i]: C:\, \\server, /a/, ~/, what is left of a known one, or a shader preset's
   relative one */
bool path_starts(const std::string &s, size_t i)
{
    const char c = s[i], prev = i ? s[i - 1] : '\n', next = i + 1 < s.size() ? s[i + 1] : '\n';
    if (c == '<') return !s.compare(i, strlen(FOLDER), FOLDER) && i + strlen(FOLDER) < s.size() && is_sep(s[i + strlen(FOLDER)]);
    if (preset_value(s, i)) return true;
    if (next == ':' && i + 2 < s.size() && is_sep(s[i + 2])) return is_alnum(c) && !is_digit(c) && !is_alnum(prev);
    if (c == '\\') return next == '\\' && prev != '\\' && i + 2 < s.size() && (is_alnum(s[i + 2]) || s[i + 2] == '?' || s[i + 2] == '.');
    if (c == '~') return next == '/' && !is_alnum(prev);
    if (c != '/' || is_sep(next) || next == ' ' || next == '\n' || next == '\r') return false;
    if (i >= 7 && !s.compare(i - 7, 7, "file://")) return i + 2 >= s.size() || s[i + 2] != ':';   /* file:///C:/: from the drive */
    return !is_alnum(prev) && !strchr("/\\.<>-_%", prev);
}

/* every path's folders; its last part, the file's name, stays */
std::string take_paths(const std::string &s, int *count)
{
    std::string o;
    for (size_t i = 0; i < s.size();) {
        if (!path_starts(s, i)) { o += s[i++]; continue; }
        size_t from = i;
        const bool known = s[i] == '<', drive = !known && i + 1 < s.size() && s[i + 1] == ':';
        if (known) from += strlen(FOLDER);
        else if (drive) from += 2;
        else if (s[i] == '\\') from += s.compare(i, 4, "\\\\?\\") ? 2 : 4;
        if (!known && !drive && from + 1 < s.size() && s[from + 1] == ':') from += 2;   /* \\?\C:\ */
        const size_t end = path_end(s, from, drive || s[i] == '\\');
        size_t cut = end;
        while (cut > i && (!is_sep(s[cut - 1]) || (cut > i + 1 && cut < end && s[cut - 2] == ' ' && s[cut] == ' '))) cut--;   /* "a / b" */
        if (cut == i || (s[i] == '/' && cut == i + 1)) {   /* no folder after all: "name.slangp", "/word" */
            o.append(s, i, end > i ? end - i : 1);
            i = end > i ? end : i + 1;
            continue;
        }
        /* a bare home folder: the last part is somebody's name */
        size_t dir = cut;
        while (dir > i && is_sep(s[dir - 1])) dir--;
        const bool home = (dir >= i + 5 && same_at(s, dir - 5, "users")) || (dir >= i + 5 && same_at(s, dir - 5, "/home"));
        o += FOLDER;
        if (!home) o += "/" + s.substr(cut, end - cut);
        i = end;
        ++*count;
    }
    return o;
}

std::string take_codes(const std::string &s, int *count)
{
    const std::string label = ONLINE_CODE_PREFIX "-";
    std::string o;
    for (size_t i = 0; i < s.size();) {
        size_t e = i, chars = 0;
        if (same_at(s, i, label) && (!i || !is_alnum(s[i - 1])))
            for (e = i + label.size(); e < s.size() && (is_alnum(s[e]) || s[e] == '-'); e++) chars += s[e] != '-';
        if (chars < 8) { o += s[i++]; continue; }   /* the shortest code's payload */
        o += "<join code>";
        i = e;
        ++*count;
    }
    return o;
}

/* a.b.c.d at s[i], not part of a longer dotted number: its length, else 0 */
size_t ipv4_at(const std::string &s, size_t i)
{
    if (i && (is_alnum(s[i - 1]) || s[i - 1] == '.')) return 0;
    size_t j = i;
    for (int part = 0; part < 4; part++) {
        int v = 0, d = 0;
        while (j < s.size() && is_digit(s[j]) && d < 3) { v = v * 10 + (s[j++] - '0'); d++; }
        if (!d || v > 255) return 0;
        if (part < 3 && (j >= s.size() || s[j++] != '.')) return 0;
    }
    if (j < s.size() && (is_alnum(s[j]) || (s[j] == '.' && j + 1 < s.size() && is_digit(s[j + 1])))) return 0;
    return j - i;
}

/* an IPv6 or a hardware address at s[i]: hex digits with "::" or at least 5 colons (a time has 2) */
size_t ipv6_at(const std::string &s, size_t i)
{
    if (i && (is_alnum(s[i - 1]) || s[i - 1] == ':')) return 0;
    size_t j = i, colons = 0, digits = 0;
    bool twice = false;
    while (j < s.size() && (is_hex(s[j]) || s[j] == ':')) {
        if (s[j] == ':') { colons++; twice |= j > i && s[j - 1] == ':'; }
        else digits++;
        j++;
    }
    while (j > i && s[j - 1] == ':' && !(j > i + 1 && s[j - 2] == ':')) { j--; colons--; }   /* "...: " */
    if (j < s.size() && is_alnum(s[j])) return 0;
    if (j < s.size() && s[j] == '.')   /* ::ffff:1.2.3.4 */
        while (j < s.size() && (is_digit(s[j]) || (s[j] == '.' && j + 1 < s.size() && is_digit(s[j + 1])))) j++;
    return digits && (twice || colons >= 5) ? j - i : 0;
}

std::string take_addresses(const std::string &s, Redactions &r)
{
    std::string o;
    for (size_t i = 0; i < s.size();) {
        size_t n = is_digit(s[i]) ? ipv4_at(s, i) : 0;
        if (!n && (is_hex(s[i]) || s[i] == ':')) n = ipv6_at(s, i);
        if (!n) { o += s[i++]; continue; }
        std::string a = s.substr(i, n);
        i += n;
        if (!a.compare(0, 4, "127.") || a == "0.0.0.0" || a == "255.255.255.255" || a == "::1") { o += a; continue; }
        std::transform(a.begin(), a.end(), a.begin(), lower);
        size_t k = std::find(r.addresses.begin(), r.addresses.end(), a) - r.addresses.begin();
        if (k == r.addresses.size()) r.addresses.push_back(a);
        o += "<address " + std::to_string(k + 1) + ">";
        r.count++;
    }
    return o;
}

std::string take_word(const std::string &s, const std::string &word, const std::string &token, int *count)
{
    std::string o;
    for (size_t i = 0; i < s.size();) {
        const size_t e = i + word.size();
        if (same_at(s, i, word) && (!i || !is_alnum(s[i - 1])) && (e == s.size() || !is_alnum(s[e]))) {
            o += token;
            i = e;
            ++*count;
        } else o += s[i++];
    }
    return o;
}

}  // namespace

std::string problem_report_redact(const std::string &text, Redactions &r)
{
    std::vector<std::string> spellings;
    for (std::string f : r.folders) {
        while (!f.empty() && is_sep(f.back())) f.pop_back();
        if (f.size() < 4 || f.find_first_of("/\\") == std::string::npos) continue;   /* ".", "C:" */
        std::string fwd = f, back = f, json;
        std::replace(fwd.begin(), fwd.end(), '\\', '/');
        std::replace(back.begin(), back.end(), '/', '\\');
        for (char c : back) json += c == '\\' ? std::string("\\\\") : std::string(1, c);
        spellings.insert(spellings.end(), {f, fwd, back, json});
    }
    std::stable_sort(spellings.begin(), spellings.end(), [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
    spellings.erase(std::unique(spellings.begin(), spellings.end()), spellings.end());
    std::string s = text;
    for (const std::string &f : spellings) s = take_folder(s, f, &r.count);
    s = take_paths(s, &r.count);
    s = take_codes(s, &r.count);
    s = take_addresses(s, r);
    for (const auto &w : r.words) s = take_word(s, w.first, w.second, &r.count);
    return s;
}

namespace {

/* ---- what this computer's are --------------------------------------------------------------------- */

/* an environment variable; on Windows both ways a text may spell it (the system's code page, UTF-8) */
std::vector<std::string> env_spellings(const char *name)
{
    std::vector<std::string> out;
    if (const char *v = getenv(name); v && *v) out.push_back(v);
#ifdef _WIN32
    wchar_t w[1024], wn[64];
    char u[3072];
    if (MultiByteToWideChar(CP_ACP, 0, name, -1, wn, 64))
        if (const DWORD n = GetEnvironmentVariableW(wn, w, 1024); n && n < 1024 && WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, nullptr, nullptr))
            if (std::find(out.begin(), out.end(), u) == out.end()) out.push_back(u);
#endif
    return out;
}

void add_word(Redactions &r, const std::string &w, const char *token)
{
    if (w.size() < 2) return;   /* a letter would take out half the text */
    for (const auto &have : r.words)
        if (have.first == w) return;
    r.words.push_back({w, token});
}

void add_folder_of(Redactions &r, const std::string &file)
{
    const size_t cut = file.find_last_of("/\\");
    if (cut != std::string::npos) r.folders.push_back(file.substr(0, cut));
}

Redactions this_computer(void)
{
    Redactions r;
    add_word(r, options_ini_get("achievements", "token", ""), "<sign-in>");
    add_word(r, options_ini_get("achievements", "user", ""), "<name>");
    add_word(r, options_ini_get("netplay", "code", ""), "<join code>");
    r.folders = {options_exe_dir(), options_user_dir(), options_ini_get("netplay", "folder", "")};
    for (const std::string &f : {options_ini_rom(), options_shader_preset()}) add_folder_of(r, f);
#ifdef _WIN32
    const char *const homes[] = {"USERPROFILE"}, *const users[] = {"USERNAME"}, *const computers[] = {"COMPUTERNAME"};
    char name[256];
    DWORD n = sizeof name;
    if (GetUserNameA(name, &n)) add_word(r, name, "<name>");
    n = sizeof name;
    if (GetComputerNameA(name, &n)) add_word(r, name, "<computer>");
#else
    const char *const homes[] = {"HOME"}, *const users[] = {"USER", "LOGNAME"}, *const computers[] = {"HOSTNAME"};
    char name[256] = "";
    if (gethostname(name, sizeof name - 1) == 0) add_word(r, name, "<computer>");
#endif
    for (const char *v : homes)
        for (const std::string &h : env_spellings(v)) {
            r.folders.push_back(h);
            const size_t cut = h.find_last_of("/\\");
            if (cut != std::string::npos) add_word(r, h.substr(cut + 1), "<name>");
        }
    for (const char *v : users)
        for (const std::string &u : env_spellings(v)) add_word(r, u, "<name>");
    for (const char *v : computers)
        for (const std::string &c : env_spellings(v)) add_word(r, c, "<computer>");
    return r;
}

/* ---- the files ------------------------------------------------------------------------------------ */

bool read_text(const std::string &path, size_t cap, std::string *out)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size < 0) { fclose(f); return false; }
    auto part = [&](long at, size_t n) {
        std::string s(n, 0);
        fseek(f, at, SEEK_SET);
        s.resize(fread(&s[0], 1, n, f));
        return s;
    };
    if ((size_t)size <= cap) *out = part(0, (size_t)size);
    else {   /* whole lines only: half a path would not be seen as one */
        std::string head = part(0, TEXT_HEAD), tail = part(size - (long)(cap - TEXT_HEAD), cap - TEXT_HEAD);
        head.resize(head.rfind('\n') == std::string::npos ? 0 : head.rfind('\n') + 1);
        tail.erase(0, tail.find('\n') == std::string::npos ? tail.size() : tail.find('\n') + 1);
        *out = head + "[... " + std::to_string((size_t)size - head.size() - tail.size()) + " bytes left out here ...]\n" + tail;
    }
    fclose(f);
    return true;
}

std::string trimmed(const std::string &s)
{
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

template <class F> std::string each_line(const std::string &s, F f)   /* f: the line (with its end) -> what stays */
{
    std::string o;
    for (size_t i = 0; i < s.size();) {
        size_t e = s.find('\n', i);
        e = e == std::string::npos ? s.size() : e + 1;
        o += f(s.substr(i, e - i));
        i = e;
    }
    return o;
}

/* xmen2.ini: of the sign-in only whether it is on; of the online page nothing that says where a player is;
   of a chosen file its name */
std::string redact_settings(const std::string &s, Redactions &r)
{
    std::string sect;
    const std::string o = each_line(s, [&](const std::string &line) -> std::string {
        const std::string t = trimmed(line);
        if (!t.empty() && t[0] == '[') { sect = t; std::transform(sect.begin(), sect.end(), sect.begin(), lower); return line; }
        const size_t eq = line.find('=');
        std::string key = trimmed(line.substr(0, eq)), value = eq == std::string::npos ? "" : trimmed(line.substr(eq + 1));
        std::transform(key.begin(), key.end(), key.begin(), lower);
        const std::string end = line.size() > 1 && line[line.size() - 2] == '\r' ? "\r\n" : "\n";
        if (sect == "[achievements]" && !t.empty() && key != "enabled") { r.count++; return ""; }
        if (sect == "[netplay]" && !t.empty() && key != "mode" && key != "connection" && key != "router" && key != "port" && key != "players" && key != "seat") {
            if (t[0] == '#' || t[0] == ';') return "";
            if (value.empty()) return line;
            r.count++;
            return key + " = <taken out>" + end;
        }
        if ((key == "path" || key == "shader_preset") && value.find_first_of("/\\") != std::string::npos) {
            r.count++;
            return key + " = " + FOLDER + "/" + value.substr(value.find_last_of("/\\") + 1) + end;
        }
        return line;
    });
    return problem_report_redact(o, r);
}

/* inputs.input: the replay needs its PADS and WAIT lines as they are, and they hold nothing else */
std::string redact_inputs(const std::string &s, Redactions &r)
{
    return each_line(s, [&](const std::string &line) {
        return !line.compare(0, 5, "PADS ") || !line.compare(0, 5, "WAIT ") ? line : problem_report_redact(line, r);
    });
}

std::vector<std::string> places(void)   /* where the log and the reports are: beside the program, or the user's folder */
{
    std::vector<std::string> d = {options_exe_dir()};
    if (const std::string u = options_user_dir(); !u.empty()) d.push_back(u);
    return d;
}

/* the crash reports' folders, the newest first; only names the game gave (crash_report.cpp's time stamp) */
std::vector<std::pair<std::string, std::string>> crash_folders(void)
{
    std::vector<std::pair<std::string, std::string>> all;   /* name, folder */
    for (const std::string &p : places()) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it(p + "/crash-reports", ec), last; !ec && it != last; it.increment(ec)) {
            std::string name;
            bool ours = true;
            const std::filesystem::path file = it->path().filename();
            for (auto c : file.native()) {
                ours = ours && ((c >= '0' && c <= '9') || c == '-');
                name += (char)c;
            }
            if (ours && name.size() >= 15 && name[8] == '-') all.push_back({name, p + "/crash-reports/" + name});
        }
    }
    std::sort(all.rbegin(), all.rend());
    if (all.size() > CRASH_REPORTS) all.resize(CRASH_REPORTS);
    return all;
}

std::string log_place(void)   /* the place of this run's log: the newest */
{
    std::string best;
    std::filesystem::file_time_type when;
    for (const std::string &p : places()) {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(p + "/xmen2.log", ec);
        if (!ec && (best.empty() || t > when)) { best = p; when = t; }
    }
    return best.empty() ? options_exe_dir() : best;
}

/* ---- the zip: stored, which every unzipper opens ------------------------------------------------- */

void put16(std::string &b, uint32_t v) { b += (char)(v & 255); b += (char)(v >> 8 & 255); }
void put32(std::string &b, uint32_t v) { put16(b, v & 0xFFFF); put16(b, v >> 16); }

std::string zip_bytes(const Entries &entries, const struct tm &t)
{
    std::string body, central;
    for (const auto &e : entries) {
        const uint32_t at = (uint32_t)body.size(), n = (uint32_t)e.second.size();
        std::string h;   /* what the local and the central header share */
        put16(h, 20); put16(h, 0x0800); put16(h, 0);   /* version, UTF-8 names, stored */
        put16(h, (uint32_t)(t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2));
        put16(h, (uint32_t)((t.tm_year - 80) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday));
        put32(h, SDL_crc32(0, e.second.data(), n));
        put32(h, n); put32(h, n);
        put16(h, (uint32_t)e.first.size()); put16(h, 0);
        put32(body, 0x04034b50);
        body += h + e.first + e.second;
        put32(central, 0x02014b50);
        put16(central, 20);
        central += h;
        put16(central, 0); put16(central, 0); put16(central, 0); put32(central, 0); put32(central, at);
        central += e.first;
    }
    std::string end;
    put32(end, 0x06054b50);
    put16(end, 0); put16(end, 0);
    put16(end, (uint32_t)entries.size()); put16(end, (uint32_t)entries.size());
    put32(end, (uint32_t)central.size()); put32(end, (uint32_t)body.size());
    put16(end, 0);
    return body + central + end;
}

bool write_whole(const std::string &path, const std::string &bytes)
{
    const std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    ok = fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, path, ec);
    if (ok && !ec) return true;
    std::filesystem::remove(tmp, ec);
    return false;
}

/* ---- the folder and the page ------------------------------------------------------------------- */

std::string percent(const std::string &s, const char *keep)
{
    std::string o;
    for (char c : s) {
        char b[4];
        if ((is_alnum(c) && !(c & 0x80)) || (c && strchr(keep, c))) o += c;
        else { snprintf(b, sizeof b, "%%%02X", (unsigned char)c); o += b; }
    }
    return o;
}

/* the version, the system and the questions: nothing else goes into the address */
std::string issue_url(void)
{
    const std::string v = program_version();
    const std::string body = "**Game version:** " + (v.empty() ? std::string("dev build") : "v" + v) + "\n**System:** " + diag_os() +
                             "\n\n**What happened?**\n\n\n**Where in the game?** (stage, how many players, online or not)\n\n\n"
                             "**The zip:** drag it here from the folder that opened\n";
    return std::string(PROBLEM_REPORT_PAGE) + "?body=" + percent(body, "-._~");
}

void show_in_folder(const std::string &zip)
{
#ifdef _WIN32
    std::string p = zip;
    std::replace(p.begin(), p.end(), '/', '\\');
    char win[MAX_PATH] = "";
    GetWindowsDirectoryA(win, sizeof win);
    if ((INT_PTR)ShellExecuteA(nullptr, "open", (std::string(win) + "\\explorer.exe").c_str(), ("/select,\"" + p + "\"").c_str(),
                               nullptr, SW_SHOWNORMAL) <= 32)
        fprintf(stderr, "[launcher] the report's folder did not open\n");
#else
    /* the file manager's own call selects the file; one without it gets the folder. The address has only
       letters, digits and -._~/%, so the shell reads nothing into it */
    const std::string dir = zip.substr(0, zip.rfind('/'));
    const std::string call = "dbus-send --session --print-reply --reply-timeout=3000 --dest=org.freedesktop.FileManager1 "
                             "--type=method_call /org/freedesktop/FileManager1 org.freedesktop.FileManager1.ShowItems "
                             "array:string:'file://" + percent(zip, "-._~/") + "' string:'' >/dev/null 2>&1";
    const int rc = system(call.c_str());
    if (!(rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 0) && SDL_OpenURL(("file://" + percent(dir, "-._~/")).c_str()) != 0)
        fprintf(stderr, "[launcher] the report's folder did not open\n");
#endif
}

}  // namespace

ProblemReport problem_report_make(void)
{
    const char *test = getenv("XMEN2_LAUNCHER_TEST"), *quiet = getenv("XMEN2_NO_MESSAGEBOX"), *plain = getenv("XMEN2_REPORT_NOREDACT");
    const bool headless = (quiet && *quiet) || (test && *test), as_is = headless && plain && *plain;
    Redactions r = this_computer();
    Entries files;
    auto add = [&](const std::string &name, const std::string &path, size_t cap, std::string (*how)(const std::string &, Redactions &)) {
        std::string s;
        if (read_text(path, cap, &s)) files.push_back({name, as_is ? s : how(s, r)});
    };
    fflush(stderr);
    const std::string logs = log_place();
    for (const char *n : {"xmen2.log", "xmen2.prev.log"}) add(n, logs + "/" + n, TEXT_CAP, problem_report_redact);
    for (const auto &c : crash_folders()) {
        add("crash-reports/" + c.first + "/report.txt", c.second + "/report.txt", TEXT_CAP, problem_report_redact);
        add("crash-reports/" + c.first + "/inputs.input", c.second + "/inputs.input", INPUTS_CAP, redact_inputs);
    }
    add("xmen2.ini", options_exe_dir() + "/xmen2.ini", TEXT_CAP, redact_settings);

    const time_t now = time(nullptr);
    struct tm t;
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &t);
    const std::string v = program_version();
    std::string about = "X-Men 2: Clone Wars for PC: a problem report\n\nGame version: " +
                        (v.empty() ? std::string("dev build") : "v" + v) + "\nSystem: " + diag_os() + "\nSaved: " + stamp +
                        " (local time)\n\nIn this zip:\n";
    for (const auto &f : files) about += "  " + f.first + " (" + std::to_string(f.second.size()) + " bytes)\n";
    if (files.empty()) about += "  (no log, crash report or settings were found)\n";
    about += as_is ? "\nNothing was taken out (a test).\n"
                   : "\nTaken out of these texts (" + std::to_string(r.count) + " places): folders (<folder>), your user name (<name>) and "
                     "computer name\n(<computer>), network addresses (<address 1>, ...), join codes and your RetroAchievements sign-in.\n"
                     "File names you chose are still there. The game has not sent this anywhere.\n";
    files.insert(files.begin(), {"README.txt", about});

    ProblemReport res;
    const std::string bytes = zip_bytes(files, t);
    for (const std::string &p : places()) {
        const std::string path = p + "/xmen2-report-" + stamp + ".zip";
        if (!write_whole(path, bytes)) continue;
        res.saved = true;
        res.path = path;
#ifdef _WIN32
        std::replace(res.path.begin(), res.path.end(), '/', '\\');
#endif
        break;
    }
    std::error_code ec;
    if (const std::string u = options_user_dir(); !u.empty()) std::filesystem::remove(u, ec);   /* made by asking for it; only if empty */
    if (!res.saved) res.error = "neither the program's folder nor your app-data folder can be written";
    fprintf(stderr, "[launcher] problem report: %s\n", res.saved ? res.path.substr(res.path.find_last_of("/\\") + 1).c_str() : res.error.c_str());

    const std::string url = issue_url();
    if (headless) {
        if (res.saved) printf("[launcher] report folder %s\n[launcher] report zip %s\n", res.path.substr(0, res.path.find_last_of("/\\")).c_str(), res.path.c_str());
        printf("[launcher] report page %s\n", url.c_str());
        fflush(stdout);
        const char *shut = getenv("XMEN2_REPORT_NOBROWSER");   /* as if no browser had opened */
        res.page_opened = !(shut && *shut);
        return res;
    }
    if (res.saved) show_in_folder(res.path);
    res.page_opened = SDL_OpenURL(url.c_str()) == 0;   /* last: the browser comes up over the folder */
    if (!res.page_opened) fprintf(stderr, "[launcher] no browser opened: %s\n", SDL_GetError());
    return res;
}
#endif
