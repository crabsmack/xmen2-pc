/* android_host.h - what the Android build asks Android for (android_host.cpp; the Java side is the app's
 * GameActivity): the file picker, HTTPS, the share sheet, a restart into the launcher. */
#pragma once
#ifdef __ANDROID__

#include <string>

bool        android_want_launcher(void);   /* started to show the launcher (the in-game menu's) */
std::string android_version(void);         /* the app's version name */
std::string android_os_name(void);         /* "Android 16; MAKER MODEL" */
/* the system's file picker, waited for; the ROM comes back as a copy in the app's folder. false: cancelled,
   or why it failed */
bool        android_pick_rom(std::string *path, std::string *why);
/* one request: the status and the body, or 0 and why in body */
int         android_http(const std::string &url, const std::string &post, const std::string &type,
                         const std::string &agent, int timeout_ms, std::string *body);
void        android_share_log(void);       /* the last logs and crash report, through the share sheet */
void        android_share_text(const std::string &subject, const std::string &text);   /* the share sheet */
void        android_low_latency_wifi(bool on);
bool        android_has_touch(void);       /* a touchscreen */
void        android_touch_edges(bool on);  /* the screen's sides are the game's: a thumb there isn't the Back gesture */
void        android_relaunch(void);        /* the launcher again, in a new process; this one ends */
void        android_leave(void);           /* the app closed (not after a relaunch); the process ends next */

#endif
