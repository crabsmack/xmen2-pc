/* problem_report.h - the launcher's "Report a problem" button (problem_report.cpp; docs/NOTES.md "Report a problem"). */
#pragma once

#include <string>
#include <vector>

struct ProblemReport {
    bool saved = false;           /* the zip was written ... */
    std::string path;             /* ... here */
    std::string error;            /* or why not */
    bool page_opened = false;     /* the browser was asked for the new issue, without an error */
};

/* The logs, the recent crash reports and the settings in one zip, personal details taken out; its folder and a new
   GitHub issue opened. Nothing is sent. Headless, the folder and the address are printed instead of opened. */
ProblemReport problem_report_make(void);

extern const char *const PROBLEM_REPORT_PAGE;   /* the new issue's address, for a browser that didn't open */

/* what is taken out of a text (tests aside, problem_report.cpp's own) */
struct Redactions {
    std::vector<std::string> folders;                          /* known folders, whole */
    std::vector<std::pair<std::string, std::string>> words;    /* a name, what stands for it */
    std::vector<std::string> addresses;                        /* met so far: the same one keeps its number */
    int count = 0;
};
std::string problem_report_redact(const std::string &text, Redactions &r);
