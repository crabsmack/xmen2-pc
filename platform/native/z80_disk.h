/* z80_disk.h - the Z80 core's state in a saved file (state.h state_section_disk; diskstate.cpp).
 *
 * The core's struct (superzazu z80.h) has five host pointers and an `unsigned long` count: 4 bytes on
 * Windows, 8 on Linux and Android, at other offsets. In a file its bytes give way to these fields, one by
 * one, little-endian, so a file is the same on each. Only differences of `cyc` are read, so 32 bits do.
 */
#pragma once

#include <stdint.h>
#include <string.h>
#include <type_traits>
#include <vector>

extern "C" {
#include "z80.h"
}

const size_t Z80_DISK = 40;

/* the struct at v[at] (to: as the machine has it -> the file's form; else back). false: too short */
inline bool z80_disk(std::vector<uint8_t> &v, size_t at, bool to)
{
    if (v.size() < at + (to ? sizeof(z80) : Z80_DISK)) return false;
    uint8_t d[Z80_DISK] = {};
    z80 z;
    memset(&z, 0, sizeof z);
    if (to) memcpy(&z, v.data() + at, sizeof z);
    else memcpy(d, v.data() + at, sizeof d);
    size_t k = 0;
    auto num = [&](auto &f, size_t n) {
        if (to) for (size_t i = 0; i < n; i++) d[k + i] = (uint8_t)((uint64_t)f >> (8 * i));
        else {
            uint64_t x = 0;
            for (size_t i = 0; i < n; i++) x |= (uint64_t)d[k + i] << (8 * i);
            f = (std::remove_reference_t<decltype(f)>)x;
        }
        k += n;
    };
    num(z.cyc, 4);
    for (uint16_t *r : { &z.pc, &z.sp, &z.ix, &z.iy, &z.mem_ptr }) num(*r, 2);
    for (uint8_t *r : { &z.a, &z.b, &z.c, &z.d, &z.e, &z.h, &z.l, &z.a_, &z.b_, &z.c_, &z.d_, &z.e_, &z.h_, &z.l_, &z.f_, &z.i, &z.r,
                        &z.iff_delay, &z.interrupt_mode, &z.int_data })
        num(*r, 1);
    unsigned f = to ? (unsigned)z.sf | z.zf << 1 | z.yf << 2 | z.hf << 3 | z.xf << 4 | z.pf << 5 | z.nf << 6 | z.cf << 7 : 0;
    unsigned g = to ? (unsigned)z.iff1 | z.iff2 << 1 | z.halted << 2 | z.int_pending << 3 | z.nmi_pending << 4 : 0;
    num(f, 1);
    num(g, 1);
    static_assert(4 + 10 + 20 + 2 <= Z80_DISK, "the fields fit");
    if (!to) {
        z.sf = f & 1; z.zf = f >> 1 & 1; z.yf = f >> 2 & 1; z.hf = f >> 3 & 1; z.xf = f >> 4 & 1; z.pf = f >> 5 & 1; z.nf = f >> 6 & 1; z.cf = f >> 7 & 1;
        z.iff1 = g & 1; z.iff2 = g >> 1 & 1; z.halted = g >> 2 & 1; z.int_pending = g >> 3 & 1; z.nmi_pending = g >> 4 & 1;
    }
    std::vector<uint8_t> o(v.begin(), v.begin() + (long)at);
    const uint8_t *m = to ? d : (const uint8_t *)&z;
    o.insert(o.end(), m, m + (to ? sizeof d : sizeof z));
    o.insert(o.end(), v.begin() + (long)(at + (to ? sizeof z : sizeof d)), v.end());
    v.swap(o);
    return true;
}
