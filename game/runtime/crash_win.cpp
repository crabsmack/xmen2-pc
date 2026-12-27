/* crash_win.cpp - a last word before a runner dies of a host exception (Windows).
 *
 * The 68000 reads address 0 harmlessly where the PC dereferences null, so a C function that
 * misses such a case kills the runner with an access violation and no message. A vectored
 * handler calls the report a runner installs (verify.cpp: the tests open and the C function
 * running), then lets the exception go on as before.
 *
 * Every runner (xm_install_crash_trace) also prints, for an exception nobody handles, where it
 * happened and the host stack above it: `[crash] exception C0000005 at XMen2Verify.exe+0x1234
 * (func_01F578+0x2c)`, then `[crash]  #1 ...` per frame, unwound with the x64 unwind tables (no
 * PDB needed) and named from the linker's map ($XMEN2_CRASH_MAP, else the .map beside the
 * runner). The same lines are kept for the native runner's report (xm_crash_text; platform/native/
 * crash_report.cpp). XMEN2_CRASH_FRAME=N makes the runner fault at runner frame N (xm_crash_test): the test
 * that the report works. A played XMen2Native adds a note after the stack (xm_set_crash_note,
 * diag.cpp: the frame, the screen, the time played). On Linux a fatal signal prints the same three
 * (the C++ runtime's unwinder for the stack). */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the "[crash]" lines, for a report: no path in them, only a module's file name */
static char s_text[16384];
static size_t s_text_n;
extern "C" const char *xm_crash_text(void) { return s_text; }

static void keep_line(const char *fmt, ...)
{
    if (s_text_n + 1 >= sizeof s_text) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_text + s_text_n, sizeof s_text - s_text_n, fmt, ap);
    va_end(ap);
    if (n > 0) s_text_n += (size_t)n < sizeof s_text - s_text_n ? (size_t)n : sizeof s_text - s_text_n - 1;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

static void (*s_report)(unsigned long code, void *addr);

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *e)
{
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (s_report && (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_STACK_OVERFLOW
                     || code == EXCEPTION_INT_DIVIDE_BY_ZERO)) {
        void (*r)(unsigned long, void *) = s_report;
        s_report = nullptr;   /* once */
        r(code, e->ExceptionRecord->ExceptionAddress);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

extern "C" void xm_install_crash_report(void (*report)(unsigned long code, void *addr))
{
    s_report = report;
    AddVectoredExceptionHandler(1, on_exception);
}

/* ---- the stack trace ---------------------------------------------------------------------- */

static std::vector<std::pair<uint64_t, std::string>> s_syms;   /* (rva, name), sorted */
static bool s_syms_read;

static void read_map(void)
{
    s_syms_read = true;
    char path[MAX_PATH * 2] = "";
    if (const char *m = getenv("XMEN2_CRASH_MAP"); m && *m) {
        snprintf(path, sizeof path, "%s", m);
    } else {
        GetModuleFileNameA(nullptr, path, MAX_PATH);
        char *dot = strrchr(path, '.');
        if (dot) strcpy(dot, ".map");
    }
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[2048];
    unsigned long long preferred = 0x140000000ull;
    while (fgets(line, sizeof line, f)) {
        unsigned long long p;
        if (sscanf(line, " Preferred load address is %llx", &p) == 1) { preferred = p; continue; }
        unsigned sec, off;
        char name[1024];
        unsigned long long va;
        if (sscanf(line, " %x:%x %1023s %llx", &sec, &off, name, &va) == 4 && va > preferred)
            s_syms.push_back({ va - preferred, name });
    }
    fclose(f);
    std::sort(s_syms.begin(), s_syms.end());
}

/* "module+0xRVA (symbol+0xoff)" */
static std::string where(uint64_t pc)
{
    HMODULE mod = nullptr;
    char mpath[MAX_PATH] = "?";
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(uintptr_t)pc, &mod) || !mod) {
        char b[64];
        snprintf(b, sizeof b, "0x%llx", (unsigned long long)pc);
        return b;
    }
    GetModuleFileNameA(mod, mpath, sizeof mpath);
    const char *base = strrchr(mpath, '\\');
    base = base ? base + 1 : mpath;
    uint64_t rva = pc - (uint64_t)(uintptr_t)mod;
    char b[1400];
    snprintf(b, sizeof b, "%s+0x%llx", base, (unsigned long long)rva);
    std::string s = b;
    if (mod == GetModuleHandleA(nullptr)) {
        if (!s_syms_read) read_map();
        auto it = std::upper_bound(s_syms.begin(), s_syms.end(), std::make_pair(rva, std::string("\x7f")));
        if (it != s_syms.begin()) {
            --it;
            snprintf(b, sizeof b, " (%s+0x%llx)", it->second.c_str(), (unsigned long long)(rva - it->first));
            s += b;
        }
    }
    return s;
}

static void walk(CONTEXT c)
{
    for (int i = 1; i < 32 && c.Rip; i++) {
        DWORD64 image = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
        if (!fn) {   /* a leaf: its return address is on top of the stack */
            c.Rip = *(DWORD64 *)c.Rsp;
            c.Rsp += 8;
        } else {
            PVOID handler;
            DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler, &frame, nullptr);
        }
        if (!c.Rip) break;
        std::string at = where(c.Rip);
        fprintf(stderr, "[crash]  #%d %s\n", i, at.c_str());
        keep_line("[crash]  #%d %s\n", i, at.c_str());
    }
}

static void walk_guarded(const CONTEXT *c)
{
    __try {
        walk(*c);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fprintf(stderr, "[crash]  (the stack walk stopped: unreadable stack)\n");
    }
}

static void (*s_note)(void);

static void note_guarded(void)
{
    if (!s_note) return;
    __try {
        s_note();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fprintf(stderr, "[crash]  (the note faulted)\n");
    }
}

static LONG WINAPI on_unhandled(EXCEPTION_POINTERS *e)
{
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    std::string at = where((uint64_t)(uintptr_t)e->ExceptionRecord->ExceptionAddress);
    fprintf(stderr, "[crash] exception %08lX at %s\n", (unsigned long)e->ExceptionRecord->ExceptionCode, at.c_str());
    keep_line("[crash] exception %08lX at %s\n", (unsigned long)e->ExceptionRecord->ExceptionCode, at.c_str());
    walk_guarded(e->ContextRecord);
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {   /* no stack left to write a report on */
        HANDLE t = CreateThread(nullptr, 1 << 20, [](void *) -> DWORD { note_guarded(); return 0; }, nullptr, 0, nullptr);
        if (t) { WaitForSingleObject(t, 10000); CloseHandle(t); }
    } else {
        note_guarded();
    }
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

extern "C" void xm_install_crash_trace(void)
{
    static bool done;
    if (done) return;
    done = true;
    SetUnhandledExceptionFilter(on_unhandled);
}

/* fn(arg) at the bottom of a fiber's stack. Windows asks the unhandled-exception filter from the thread's
   first frame, and a fiber's stack has none: a crash in the game's own code ended the program with no line
   and no report. This frame asks it instead; the exception then goes on, and the program dies of it. */
extern "C" void xm_crash_guarded(void (*fn)(void *), void *arg)
{
    __try {
        fn(arg);
    } __except (on_unhandled(GetExceptionInformation())) {
    }
}
#elif defined(__linux__)
/* Linux and Android: a fatal signal prints the signal and where, the stack above it (module+offset, named
   where the module exports the symbol; no folder, which can name the user) and the note, then the program
   dies of the signal as before. */
#include <dlfcn.h>
#include <setjmp.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

static void (*s_note)(void);

/* "[crash] ... module+0xoffset (symbol+0xoff)", to the log and the report */
static void say_at(const char *head, void *pc)
{
    char at[700];
    Dl_info d = {};
    if (!dladdr(pc, &d) || !d.dli_fname) {
        snprintf(at, sizeof at, "0x%llx", (unsigned long long)(uintptr_t)pc);
    } else {
        const char *slash = strrchr(d.dli_fname, '/');
        int n = snprintf(at, sizeof at, "%.200s+0x%llx", slash ? slash + 1 : d.dli_fname,
                         (unsigned long long)((char *)pc - (char *)d.dli_fbase));
        if (d.dli_sname)
            snprintf(at + n, sizeof at - (size_t)n, " (%.400s+0x%llx)", d.dli_sname,
                     (unsigned long long)((char *)pc - (char *)d.dli_saddr));
    }
    fprintf(stderr, "%s%s\n", head, at);
    keep_line("%s%s\n", head, at);
}

struct Walk { void *pcs[48]; int n; };

static _Unwind_Reason_Code walk_frame(struct _Unwind_Context *c, void *arg)
{
    Walk *w = (Walk *)arg;
    void *pc = (void *)_Unwind_GetIP(c);
    if (w->n >= 48 || !pc) return _URC_END_OF_STACK;
    w->pcs[w->n++] = pc;
    return _URC_NO_REASON;
}

static sigjmp_buf s_walk_over;
static void on_walk_fault(int) { siglongjmp(s_walk_over, 1); }

/* The unwinder reads the code at each return address, and the game's fiber begins at one that is none
   (minicoro's 0xdeaddeaddeaddead): every walk of the game's stack ends in a fault, which keeps the frames
   so far, as a broken stack's does (walk_guarded's __try on Windows). glibc's backtrace() died of it, and
   a crash in the game's own code left one line and no report. */
static void walk_guarded(Walk *w)
{
    static const int faults[] = { SIGSEGV, SIGBUS };
    struct sigaction sa = {};
    sa.sa_handler = on_walk_fault;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigset_t open;
    sigemptyset(&open);
    for (int f : faults) {
        sigaction(f, &sa, nullptr);
        sigaddset(&open, f);
    }
    if (!sigsetjmp(s_walk_over, 1)) {   /* 1: the signals blocked now are blocked again after it */
        pthread_sigmask(SIG_UNBLOCK, &open, nullptr);
        _Unwind_Backtrace(walk_frame, w);
        pthread_sigmask(SIG_BLOCK, &open, nullptr);
    }
    for (int f : faults) signal(f, SIG_DFL);
}

static void on_signal(int sig, siginfo_t *, void *context)
{
    /* a lock the crashed code held would keep the report waiting for ever: then the program ends here */
    signal(SIGALRM, SIG_DFL);
    alarm(10);
    void *pc = nullptr;
#if defined(__x86_64__)
    pc = (void *)((ucontext_t *)context)->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    pc = (void *)((ucontext_t *)context)->uc_mcontext.pc;
#endif
    char head[96];
    snprintf(head, sizeof head, "[crash] signal %d (%s) at ", sig, strsignal(sig));
    say_at(head, pc);
    static Walk w;
    walk_guarded(&w);
    int from = 0;
    for (int i = 0; i < w.n; i++)
        if (w.pcs[i] == pc) from = i + 1;   /* past this handler's own frames and the one just said */
    for (int i = from; i < w.n; i++) {
        snprintf(head, sizeof head, "[crash]  #%d ", i - from + 1);
        say_at(head, w.pcs[i]);
    }
    fflush(stderr);
    if (s_note) s_note();
    fflush(stderr);
    alarm(0);
    raise(sig);   /* SA_RESETHAND: the signal's own end, once this returns */
}

extern "C" void xm_install_crash_report(void (*)(unsigned long, void *)) {}
extern "C" void xm_install_crash_trace(void)
{
    static bool done;
    if (done) return;
    done = true;
    static char alt[256 * 1024];   /* a stack overflow's handler needs a stack of its own (the note writes the report on it) */
    stack_t ss = {};
    ss.ss_sp = alt;
    ss.ss_size = sizeof alt;
    sigaltstack(&ss, nullptr);
    struct sigaction sa = {};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_ONSTACK | SA_RESETHAND | SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };
    for (int sig : sigs) sigaction(sig, &sa, nullptr);
}
#else
static void (*s_note)(void);
extern "C" void xm_install_crash_report(void (*)(unsigned long, void *)) {}
extern "C" void xm_install_crash_trace(void) {}
#endif

#ifndef _WIN32   /* (a signal's handler is every stack's) */
extern "C" void xm_crash_guarded(void (*fn)(void *), void *arg) { fn(arg); }
#endif

/* a runner's last word after the stack: diag.cpp's frame, screen and time in a played run */
extern "C" void xm_set_crash_note(void (*note)(void)) { s_note = note; }

/* The crash report's own tests: fault at runner frame N. XMEN2_CRASH_FRAME=N from the runner's loop;
   XMEN2_CRASH_GAME_FRAME=N from the native runner's game, on the fiber's stack the game runs on
   (machine.cpp plat_sync_point), where a crash of the game's own code is. */
static void crash_at(const char *name, uint64_t frame, long long *at)
{
    if (*at == -2) {
        const char *e = getenv(name);
        *at = e && *e ? atoll(e) : -1;
    }
    if ((long long)frame == *at) {
        fprintf(stderr, "[crash] %s=%lld: faulting on purpose\n", name, *at);
        fflush(stderr);
        *(volatile int *)(uintptr_t)0 = 0;
    }
}
extern "C" void xm_crash_test(uint64_t frame) { static long long at = -2; crash_at("XMEN2_CRASH_FRAME", frame, &at); }
extern "C" void xm_crash_test_game(uint64_t frame) { static long long at = -2; crash_at("XMEN2_CRASH_GAME_FRAME", frame, &at); }
