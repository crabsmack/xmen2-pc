/* http.cpp - HTTPS for the RetroAchievements client (http.h). Windows: WinHTTP (the system's TLS and
 * proxy settings). Linux: libcurl, loaded at run time (libcurl.so.4 or its GnuTLS build), so the
 * package needs no libcurl to start; without one, achievements say so and the game plays on. Android:
 * the system's HttpURLConnection (android_host.cpp). */
#include "http.h"

#include <atomic>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#elif defined(__ANDROID__)
#include "android_host.h"
#else
#include <dlfcn.h>
#endif

namespace {

std::atomic<int> s_in_flight{ 0 };
const int TIMEOUT_MS = 30000;

#ifdef _WIN32

std::wstring widen(const std::string &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string win_error(const char *what)
{
    char b[96];
    snprintf(b, sizeof b, "%s failed (error %lu)", what, (unsigned long)GetLastError());
    return b;
}

HttpResult request(const std::string &url, const std::string &post, const std::string &ctype, const std::string &ua)
{
    HttpResult r;
    std::wstring wurl = widen(url);
    URL_COMPONENTS u = {};
    u.dwStructSize = sizeof u;
    wchar_t host[256] = {}, path[4096] = {};
    u.lpszHostName = host;
    u.dwHostNameLength = 255;
    u.lpszUrlPath = path;
    u.dwUrlPathLength = 4095;
    wchar_t extra[4096] = {};
    u.lpszExtraInfo = extra;
    u.dwExtraInfoLength = 4095;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &u)) { r.error = win_error("WinHttpCrackUrl"); return r; }
    std::wstring target = std::wstring(path) + extra;
    HINTERNET ses = WinHttpOpen(widen(ua).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { r.error = win_error("WinHttpOpen"); return r; }
    WinHttpSetTimeouts(ses, TIMEOUT_MS, TIMEOUT_MS, TIMEOUT_MS, TIMEOUT_MS);
    HINTERNET con = WinHttpConnect(ses, host, u.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, post.empty() ? L"GET" : L"POST", target.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (!req) r.error = win_error(con ? "WinHttpOpenRequest" : "WinHttpConnect");
    else {
        std::wstring hdr = post.empty() ? std::wstring() : L"Content-Type: " + widen(ctype) + L"\r\n";
        BOOL ok = WinHttpSendRequest(req, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
                                     hdr.empty() ? 0 : (DWORD)-1L, post.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)post.data(),
                                     (DWORD)post.size(), (DWORD)post.size(), 0)
                  && WinHttpReceiveResponse(req, nullptr);
        if (!ok) r.error = win_error("the request");
        else {
            DWORD status = 0, len = sizeof status;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &len, WINHTTP_NO_HEADER_INDEX);
            r.status = (int)status;
            for (;;) {
                DWORD avail = 0, got = 0;
                if (!WinHttpQueryDataAvailable(req, &avail) || !avail) break;
                size_t at = r.body.size();
                r.body.resize(at + avail);
                if (!WinHttpReadData(req, &r.body[at], avail, &got)) { r.body.resize(at); break; }
                r.body.resize(at + got);
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return r;
}

bool available(std::string *) { return true; }

#elif defined(__ANDROID__)   /* the system's own client, through the app's Java side */

HttpResult request(const std::string &url, const std::string &post, const std::string &ctype, const std::string &ua)
{
    HttpResult r;
    r.status = android_http(url, post, ctype, ua, TIMEOUT_MS, &r.body);
    if (!r.status) { r.error = r.body; r.body.clear(); }
    return r;
}

bool available(std::string *) { return true; }

#else  /* Linux: libcurl at run time */

/* the few libcurl entry points and constants we use (curl.h's values, stable across libcurl 7 and 8) */
typedef void CURL;
struct curl_slist;
enum {
    O_WRITEDATA = 10001, O_URL = 10002, O_POSTFIELDS = 10015, O_USERAGENT = 10018, O_HTTPHEADER = 10023,
    O_WRITEFUNCTION = 20011, O_TIMEOUT = 13, O_FOLLOWLOCATION = 52, O_POSTFIELDSIZE = 60, O_CONNECTTIMEOUT = 78,
    O_NOSIGNAL = 99, I_RESPONSE_CODE = 0x200002, GLOBAL_DEFAULT = 3
};
struct Curl {
    void *lib = nullptr;
    int (*global_init)(long);
    CURL *(*init)(void);
    int (*setopt)(CURL *, int, ...);
    int (*perform)(CURL *);
    int (*getinfo)(CURL *, int, ...);
    void (*cleanup)(CURL *);
    curl_slist *(*slist_append)(curl_slist *, const char *);
    void (*slist_free_all)(curl_slist *);
    const char *(*strerror)(int);
    std::string why;
} s_curl;

bool load_curl(void)
{
    static bool tried, ok;
    if (tried) return ok;
    tried = true;
    for (const char *n : { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so" })
        if ((s_curl.lib = dlopen(n, RTLD_NOW | RTLD_LOCAL))) break;
    if (!s_curl.lib) { s_curl.why = "no libcurl on this system (Debian/Ubuntu: sudo apt install libcurl4)"; return false; }
    auto sym = [](const char *n) { return dlsym(s_curl.lib, n); };
    s_curl.global_init = (int (*)(long))sym("curl_global_init");
    s_curl.init = (CURL * (*)(void)) sym("curl_easy_init");
    s_curl.setopt = (int (*)(CURL *, int, ...))sym("curl_easy_setopt");
    s_curl.perform = (int (*)(CURL *))sym("curl_easy_perform");
    s_curl.getinfo = (int (*)(CURL *, int, ...))sym("curl_easy_getinfo");
    s_curl.cleanup = (void (*)(CURL *))sym("curl_easy_cleanup");
    s_curl.slist_append = (curl_slist * (*)(curl_slist *, const char *)) sym("curl_slist_append");
    s_curl.slist_free_all = (void (*)(curl_slist *))sym("curl_slist_free_all");
    s_curl.strerror = (const char *(*)(int))sym("curl_easy_strerror");
    ok = s_curl.global_init && s_curl.init && s_curl.setopt && s_curl.perform && s_curl.getinfo && s_curl.cleanup
         && s_curl.slist_append && s_curl.slist_free_all && s_curl.strerror;
    if (!ok) { s_curl.why = "libcurl is missing functions we need"; return false; }
    s_curl.global_init(GLOBAL_DEFAULT);   /* once, before any thread uses it */
    return true;
}

size_t on_data(char *p, size_t size, size_t n, void *body)
{
    ((std::string *)body)->append(p, size * n);
    return size * n;
}

HttpResult request(const std::string &url, const std::string &post, const std::string &ctype, const std::string &ua)
{
    HttpResult r;
    if (!load_curl()) { r.error = s_curl.why; return r; }
    CURL *c = s_curl.init();
    if (!c) { r.error = "curl_easy_init failed"; return r; }
    curl_slist *hdr = nullptr;
    s_curl.setopt(c, O_URL, url.c_str());
    s_curl.setopt(c, O_USERAGENT, ua.c_str());
    s_curl.setopt(c, O_NOSIGNAL, 1L);
    s_curl.setopt(c, O_FOLLOWLOCATION, 1L);
    s_curl.setopt(c, O_TIMEOUT, (long)(TIMEOUT_MS / 1000));
    s_curl.setopt(c, O_CONNECTTIMEOUT, 15L);
    s_curl.setopt(c, O_WRITEFUNCTION, &on_data);
    s_curl.setopt(c, O_WRITEDATA, &r.body);
    if (!post.empty()) {
        std::string h = "Content-Type: " + ctype;
        hdr = s_curl.slist_append(nullptr, h.c_str());
        s_curl.setopt(c, O_HTTPHEADER, hdr);
        s_curl.setopt(c, O_POSTFIELDSIZE, (long)post.size());
        s_curl.setopt(c, O_POSTFIELDS, post.c_str());
    }
    int rc = s_curl.perform(c);
    if (rc) r.error = s_curl.strerror(rc);
    else {
        long status = 0;
        s_curl.getinfo(c, I_RESPONSE_CODE, &status);
        r.status = (int)status;
    }
    if (hdr) s_curl.slist_free_all(hdr);
    s_curl.cleanup(c);
    return r;
}

bool available(std::string *why)
{
    if (load_curl()) return true;
    if (why) *why = s_curl.why;
    return false;
}

#endif

}  // namespace

bool http_available(std::string *why) { return available(why); }

HttpResult http_request(const std::string &url, const std::string &post_data, const std::string &content_type,
                        const std::string &user_agent)
{
    return request(url, post_data, content_type, user_agent);
}

void http_request_async(const std::string &url, const std::string &post_data, const std::string &content_type,
                        const std::string &user_agent, std::function<void(HttpResult)> done)
{
#if !defined(_WIN32) && !defined(__ANDROID__)
    load_curl();   /* curl_global_init on this thread, before the request's */
#endif
    s_in_flight++;
    std::thread([=]() {
        HttpResult r = request(url, post_data, content_type, user_agent);
        done(std::move(r));
        s_in_flight--;
    }).detach();
}

int http_in_flight(void) { return s_in_flight.load(); }
