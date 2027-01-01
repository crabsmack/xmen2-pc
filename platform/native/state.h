/* state.h - the native runner's savestates (state.cpp; xmen2disasm docs/phases/P7-multiplayer.md R2) */
#ifndef XMEN2_STATE_H
#define XMEN2_STATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <string>
#include <utility>
#include <vector>

struct Snapshot {
    std::vector<uint8_t> bytes;                       /* the sections, in table order */
    std::vector<std::pair<size_t, size_t>> spans;     /* each section's offset and length in bytes */
    std::vector<uint8_t> counters;                    /* the host's counters (not state, not hashed) */
};

void        state_save(Snapshot &snap);
void        state_load(const Snapshot &snap, const char *skip);   /* skip: a section left out (the negative control) */
int         state_has_section(const char *name);
int         state_section_index(const char *name);   /* its place in Snapshot::spans, or -1 */
std::vector<size_t> state_reported_spans(void);   /* the section sizes state_sections_json reports (the last save's) */
void        state_set_reported_spans(const std::vector<size_t> &spans);
std::string state_sections_json(size_t bytes);    /* {"sections": [...], "bytes": n  (unterminated: the caller adds fields) */
std::vector<std::string> state_section_names(void);   /* in table order (Snapshot::spans') */
/* a section's bytes from outside this process (diskstate.cpp's files) */
bool        state_section_ok(const char *name, const uint8_t *p, size_t n);   /* its check, when it has one */
bool        state_section_try(const char *name, const uint8_t *p, size_t n);  /* loads this one section: false when its loader refuses */
const uint8_t *state_section_at(const char *name, const void *v, const uint8_t *src);   /* variable v in a section's bytes */
/* ... between this program's form and a file's, where they differ by platform; false: not of this build's shape */
typedef bool (*StateDiskFn)(std::vector<uint8_t> &v, bool to_file);
void        state_section_disk(const char *name, StateDiskFn fn);
bool        state_section_convert(const char *name, std::vector<uint8_t> &v, bool to_file);
std::string state_sha1(const Snapshot &snap);
void        state_serialize(const Snapshot &snap, std::vector<uint8_t> &out);   /* one blob */
bool        state_deserialize(const uint8_t *p, size_t n, Snapshot &snap);
extern "C" {
#endif

/* custom sections: save(nullptr, 0) returns the bytes needed; save(dst, cap) writes them and returns
   the count (0 on failure); load(src, len) returns 1 on success */
typedef size_t (*StateSaveFn)(uint8_t *dst, size_t cap);
typedef int (*StateLoadFn)(const uint8_t *src, size_t len);

void state_section_range(const char *name, void *p, size_t n);    /* a range of memory of a section */
/* ... of n bytes here and `disk` in a file (an `unsigned long` is 4 bytes on Windows, 8 elsewhere) */
void state_section_range_disk(const char *name, void *p, size_t n, size_t disk);
void state_section_custom(const char *name, StateSaveFn save, StateLoadFn load);
/* 1 when every count and index in a file's bytes is one the code can use. A section with no check takes any
   bytes of its length. */
typedef int (*StateCheckFn)(const uint8_t *src, size_t len);
void state_section_check(const char *name, StateCheckFn check);
void state_counters(void *p, size_t n);          /* host counters: restored with a snapshot, not state */
void state_after_load(void (*fn)(void));         /* rebuild derived state after every load */

#define STATE_VAR(section, v) state_section_range((section), (void *)&(v), sizeof(v))

#ifdef __cplusplus
}
#endif

#endif /* XMEN2_STATE_H */
