/* http.h - HTTPS requests for RetroAchievements and the launcher (achievements.cpp, launcher.cpp, updates.cpp): the
 * system's own HTTPS, WinHTTP on Windows and libcurl loaded at run time on Linux, so the program
 * needs nothing new to start and a system without libcurl plays without achievements. */
#ifndef DK_HTTP_H
#define DK_HTTP_H

#include <functional>
#include <string>

struct HttpResult {
    int status = 0;        /* the HTTP status; 0: no answer (error says why) */
    std::string body;
    std::string error;
};

/* false (and why) when this system has no HTTPS for us (Linux: no libcurl) */
bool http_available(std::string *why);

/* POST (post_data non-empty) or GET, with the given User-Agent; blocks (a 30 s timeout) */
HttpResult http_request(const std::string &url, const std::string &post_data, const std::string &content_type,
                        const std::string &user_agent);

/* the same on a thread of its own; done runs on that thread */
void http_request_async(const std::string &url, const std::string &post_data, const std::string &content_type,
                        const std::string &user_agent, std::function<void(HttpResult)> done);

/* requests still running (achievements.cpp waits for them, briefly, at exit) */
int http_in_flight(void);

#endif
