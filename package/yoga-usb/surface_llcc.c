// SPDX-License-Identifier: GPL-2.0-only
// The chip's system cache (last-level cache controller) as the GPU would use it: a look and nothing else. Linux gives the GPU two
// slices of that cache on this chip family and names them to the GPU's bus interface; this port does neither, so the GPU's data never
// rests in the system cache. Before anything is written, this reads what the firmware left: the controller's generation, whether the
// two slices have their share set as Linux would set it, and whether they are in use. Where the registers are and what Linux sets is
// SurfaceLlccTables.h, generated from Linux (drivers/soc/qcom/llcc-qcom.c), whose licence this file follows. The region read is the
// one this machine's own ACPI tables give the controller (SurfaceLlcc.cpp); the region a request would be written to is in Linux's
// description of the 18-core chip alone and is not touched.
#include "surface_llcc.h"
#include "SurfaceLlccTables.h"

#ifdef KERNEL
// Declared here and not taken from a kernel header: this file is compiled as one of the kernel's machine-level sources, whose own
// <sys/types.h> is not the one <libkern/libkern.h> brings, and the two cannot be in one file (the owner's build, 2026-12-27).
#include <stddef.h>
extern int snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4)));
#else
#include <stdio.h>
#endif

static uint32_t
take(surface_llcc_read read, void *context, struct surface_llcc_seen *seen, uint32_t offset)
{
    uint32_t value = 0;
    if (read(context, offset, &value) != 0) {
        seen->faults++;
        return 0;
    }
    return value;
}

void
surface_llcc_look(surface_llcc_read read, void *context, struct surface_llcc_seen *seen)
{
    *seen = (struct surface_llcc_seen){ 0 };
    seen->version = take(read, context, seen, SURFACE_LLCC_HW_INFO);
    /* An unanswered first read, or an older generation with its registers elsewhere: nothing more is read. */
    seen->fits = seen->faults == 0 && seen->version >= SURFACE_LLCC_VERSION_6 && seen->version != 0xffffffffu;
    if (!seen->fits) {
        return;
    }
    seen->status0 = take(read, context, seen, SURFACE_LLCC_STATUS0);
    for (unsigned i = 0; i < 2 && seen->faults == 0; ++i) {
        const uint32_t n = surface_llcc_gpu[i].slice;
        seen->slice[i].state = take(read, context, seen, SURFACE_LLCC_ACT_STATUS(n));
        seen->slice[i].attr[0] = take(read, context, seen, SURFACE_LLCC_ATTR0(n));
        seen->slice[i].attr[1] = take(read, context, seen, SURFACE_LLCC_ATTR1(n));
        seen->slice[i].attr[2] = take(read, context, seen, SURFACE_LLCC_ATTR2(n));
        seen->slice[i].attr[3] = take(read, context, seen, SURFACE_LLCC_ATTR3(n));
        seen->slice[i].write_en = take(read, context, seen, SURFACE_LLCC_WRS_EN) >> n & 1u;
        seen->slice[i].write_cacheable = take(read, context, seen, SURFACE_LLCC_WRS_CACHEABLE) >> n & 1u;
        seen->slice[i].stale = take(read, context, seen, SURFACE_LLCC_STALE_EN) >> n & 1u;
    }
}

unsigned
surface_llcc_row(const struct surface_llcc_seen *seen, unsigned index, char *row, unsigned size)
{
    if (index == 0) {
        if (seen->fits) {
            snprintf(row, size, "controller generation %x, state %x: the layout known for this chip family fits", seen->version, seen->status0);
        } else if (seen->faults) {
            snprintf(row, size, "the controller did not answer the first read: nothing more is read");
        } else {
            snprintf(row, size, "controller generation %x: not the layout known for this chip family, nothing more is read", seen->version);
        }
        return seen->fits ? 1 : 0;
    }
    if (index > 2 || !seen->fits) {
        return 0;
    }
    if (seen->faults) {
        snprintf(row, size, "%u reads were not answered: the slices' words below that point are not known", seen->faults);
        return 0;
    }
    const unsigned i = index - 1;
    const struct surface_llcc_slice *wanted = &surface_llcc_gpu[i];
    const int share = seen->slice[i].attr[0] == wanted->attr0 && seen->slice[i].attr[1] == wanted->attr1 && seen->slice[i].attr[2] == wanted->attr2;
    const int bits = seen->slice[i].write_en == wanted->write_en && seen->slice[i].write_cacheable == wanted->write_cacheable &&
        seen->slice[i].stale == wanted->stale;
    snprintf(row, size, "slice %u (%s): state %x, %s; share %x %x %x %x, Linux would set %x %x %x: %s; write %u, write cacheable %u, stale %u: %s",
        wanted->slice, wanted->name, seen->slice[i].state, seen->slice[i].state & SURFACE_LLCC_ACTIVE ? "in use" : "not in use",
        seen->slice[i].attr[0], seen->slice[i].attr[1], seen->slice[i].attr[2], seen->slice[i].attr[3], wanted->attr0, wanted->attr1, wanted->attr2,
        share ? "the same" : "not the same", seen->slice[i].write_en, seen->slice[i].write_cacheable, seen->slice[i].stale,
        bits ? "as Linux" : "not as Linux");
    return index < 2 ? index + 1 : 0;
}
