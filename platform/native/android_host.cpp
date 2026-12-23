/* android_host.cpp - android_host.h over JNI: methods of the app's activity (GameActivity.java), by name */
#include "android_host.h"

#ifndef XMEN2_ANDROID_APP   /* the command-line build (tools/android_replay.py): no activity to ask */
bool android_want_launcher(void) { return false; }
std::string android_version(void) { return "0-dev"; }
std::string android_os_name(void) { return "Android"; }
bool android_pick_rom(std::string *, std::string *why) { why->clear(); return false; }
int  android_http(const std::string &, const std::string &, const std::string &, const std::string &, int, std::string *body)
{
    *body = "no app";
    return 0;
}
void android_share_log(void) {}
void android_share_text(const std::string &, const std::string &) {}
void android_low_latency_wifi(bool) {}
bool android_has_touch(void) { return false; }
void android_touch_edges(bool) {}
void android_relaunch(void) {}
void android_leave(void) {}
#else

#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <SDL.h>

#include "native.h"

namespace {

/* a call into the activity: its environment (SDL attaches the thread) and local references, let go at the end */
struct Call {
    JNIEnv *env;
    jobject act = nullptr;
    jclass cls = nullptr;
    bool ok;
    Call() : env((JNIEnv *)SDL_AndroidGetJNIEnv())
    {
        ok = env && env->PushLocalFrame(24) == 0;
        if (!ok) return;
        act = (jobject)SDL_AndroidGetActivity();
        if (act) cls = env->GetObjectClass(act);
        if (!cls) { env->PopLocalFrame(nullptr); ok = false; }
    }
    ~Call() { if (ok) env->PopLocalFrame(nullptr); }
    jmethodID method(const char *name, const char *sig)
    {
        jmethodID m = ok ? env->GetMethodID(cls, name, sig) : nullptr;
        failed(name);
        return m;
    }
    bool failed(const char *what)
    {
        if (!ok || !env->ExceptionCheck()) return !ok;
        env->ExceptionDescribe();
        env->ExceptionClear();
        fprintf(stderr, "[native] android: %s failed\n", what);
        return true;
    }
    /* Java's strings are UTF-16: through bytes, as NewStringUTF aborts on text that isn't its own UTF-8 */
    jstring str(const std::string &s)
    {
        std::vector<jchar> u;
        for (size_t i = 0; i < s.size();) {
            unsigned char c = (unsigned char)s[i];
            int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
            unsigned v = n == 1 ? c : n ? c & (0xFF >> (n + 1)) : 0xFFFD;
            if (n == 0 || i + n > s.size()) { u.push_back(0xFFFD); i++; continue; }
            for (int k = 1; k < n; k++) v = v << 6 | ((unsigned char)s[i + k] & 0x3F);
            if (v >= 0x10000) { v -= 0x10000; u.push_back((jchar)(0xD800 | v >> 10)); u.push_back((jchar)(0xDC00 | (v & 0x3FF))); }
            else u.push_back((jchar)v);
            i += n;
        }
        return env->NewString(u.data(), (jsize)u.size());
    }
    std::string text(jstring s)
    {
        if (!s) return "";
        const char *c = env->GetStringUTFChars(s, nullptr);
        std::string o = c ? c : "";
        if (c) env->ReleaseStringUTFChars(s, c);
        return o;
    }
    std::string string_of(const char *name)
    {
        jmethodID m = method(name, "()Ljava/lang/String;");
        if (!m) return "";
        jstring s = (jstring)env->CallObjectMethod(act, m);
        return failed(name) ? "" : text(s);
    }
    void run(const char *name)
    {
        if (jmethodID m = method(name, "()V")) { env->CallVoidMethod(act, m); failed(name); }
    }
};

/* the last MAX bytes of a file ("" none) */
std::string tail(const std::string &path, size_t max)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return "";
    fseek(f, 0, SEEK_END);
    long n = ftell(f), at = n > (long)max ? n - (long)max : 0;
    fseek(f, at, SEEK_SET);
    std::string s((size_t)(n - at), '\0');
    s.resize(fread(&s[0], 1, s.size(), f));
    fclose(f);
    if (at) s = "[...]\n" + s.substr(std::min(s.size(), s.find('\n') + 1));
    return s;
}

}  // namespace

bool android_want_launcher(void)
{
    Call c;
    jmethodID m = c.method("wantLauncher", "()Z");
    return m && c.env->CallBooleanMethod(c.act, m);
}

std::string android_version(void) { Call c; return c.string_of("versionName"); }
std::string android_os_name(void) { Call c; return c.string_of("osName"); }

bool android_pick_rom(std::string *path, std::string *why)
{
    { Call c; c.run("pickRom"); }
    for (;;) {
        /* the pump waits while the picker covers the app (video up: the launcher's) */
        if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_PumpEvents();
        SDL_Delay(30);
        Call c;
        jmethodID m = c.method("pickResult", "()Ljava/lang/String;");
        if (!m) return false;
        jstring s = (jstring)c.env->CallObjectMethod(c.act, m);
        if (c.failed("pickResult")) return false;
        if (!s) continue;
        std::string r = c.text(s);
        if (r.empty()) return false;
        if (r[0] == '!') { *why = r.substr(1); return false; }
        *path = r;
        return true;
    }
}

int android_http(const std::string &url, const std::string &post, const std::string &type, const std::string &agent,
                 int timeout_ms, std::string *body)
{
    Call c;
    jmethodID m = c.method("http", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;I)[B");
    if (!m) { *body = "no HTTP on this system"; return 0; }
    jbyteArray a = (jbyteArray)c.env->CallObjectMethod(c.act, m, c.str(url), c.str(post), c.str(type), c.str(agent), (jint)timeout_ms);
    if (c.failed("http") || !a || c.env->GetArrayLength(a) < 4) { *body = "the request failed"; return 0; }
    jsize n = c.env->GetArrayLength(a);
    std::string s((size_t)n, '\0');
    c.env->GetByteArrayRegion(a, 0, n, (jbyte *)&s[0]);
    int status = (unsigned char)s[0] << 24 | (unsigned char)s[1] << 16 | (unsigned char)s[2] << 8 | (unsigned char)s[3];
    *body = s.substr(4);
    return status;
}

void android_share_log(void)
{
    /* this run's log (the launcher's), the one before (the game that went wrong), the newest crash report;
       an intent holds well under 1 MB */
    std::string d = options_exe_dir(), t = "X-Men 2 for Android " + android_version() + ", " + android_os_name() + "\n";
    std::string newest;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(d + "/crash-reports", ec)) {
        std::string p = e.path().string();
        if (p > newest) newest = p;
    }
    if (!newest.empty()) t += "\n== the last crash report (" + newest.substr(newest.rfind('/') + 1) + ")\n" + tail(newest + "/report.txt", 24000);
    t += "\n== the run before\n" + tail(d + "/xmen2.prev.log", 60000);
    fflush(stderr);
    t += "\n== this run\n" + tail(d + "/xmen2.log", 24000);
    android_share_text("X-Men 2 log", t);
}

void android_share_text(const std::string &subject, const std::string &text)
{
    Call c;
    jmethodID m = c.method("shareText", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (m) { c.env->CallVoidMethod(c.act, m, c.str(subject), c.str(text)); c.failed("shareText"); }
}

void android_low_latency_wifi(bool on)
{
    Call c;
    jmethodID m = c.method("lowLatencyWifi", "(Z)V");
    if (m) { c.env->CallVoidMethod(c.act, m, (jboolean)on); c.failed("lowLatencyWifi"); }
}

bool android_has_touch(void)
{
    Call c;
    jmethodID m = c.method("hasTouch", "()Z");
    return m && c.env->CallBooleanMethod(c.act, m);
}

void android_touch_edges(bool on)
{
    Call c;
    jmethodID m = c.method("touchEdges", "(Z)V");
    if (m) { c.env->CallVoidMethod(c.act, m, (jboolean)on); c.failed("touchEdges"); }
}

static bool s_relaunched;

void android_relaunch(void) { Call c; c.run("relaunch"); s_relaunched = true; }
void android_leave(void) { if (!s_relaunched) { Call c; c.run("leave"); } }
#endif  /* XMEN2_ANDROID_APP */
