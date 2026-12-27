// SPDX-License-Identifier: GPL-2.0-only
// The chip's system cache (last-level cache controller) as the GPU would use it: a look and nothing else. Linux gives the GPU two
// slices of that cache on this chip family and names them to the GPU's bus interface; this port does neither, so the GPU's data never
// rests in the system cache. Before anything is written, this reads what the firmware left: the controller's generation, whether the
// two slices have their share set as Linux would set it, and whether they are in use. Where the registers are and what Linux sets is
// SurfaceLlccTables.h, generated from Linux (drivers/soc/qcom/llcc-qcom.c), whose licence this file follows. The region read is the
// one this machine's own ACPI tables give the controller (SurfaceLlcc.cpp); the region a request is written to is in Linux's
// description of the chip family alone, and only surface_llcc_start below (switch gc, 2026-12-27) touches it.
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

/*
 * The two slices' share, then the request for each: Linux's order (every slice is programmed when its driver starts; the GPU's driver
 * asks for its data slice and then for the page-table one when the GPU is powered). Every word of a share is read back through the
 * region that and-s all instances before anything is asked for: a word that did not arrive everywhere stops it there, with the
 * slices still out of use, which is how the firmware left them.
 */
static int
stop(struct surface_llcc_done *done, int step, uint32_t slice, uint32_t at, uint32_t wanted, uint32_t got)
{
    done->step = step;
    done->slice = slice;
    done->at = at;
    done->wanted = wanted;
    done->got = got;
    return step;
}

int
surface_llcc_start(const struct surface_llcc_io *io, struct surface_llcc_done *done)
{
    uint32_t value = 0;
    *done = (struct surface_llcc_done){ 0 };
    if (io->read_all(io->context, SURFACE_LLCC_HW_INFO, &value) != 0) {
        return stop(done, 2, 0, SURFACE_LLCC_HW_INFO, 0, 0);
    }
    if (value < SURFACE_LLCC_VERSION_6 || value == 0xffffffffu) {
        return stop(done, 1, 0, SURFACE_LLCC_HW_INFO, SURFACE_LLCC_VERSION_6, value);
    }
    /* The region writes go to is in Linux's description alone: before the first write it must answer, and with the same generation
     * (every instance's, or-ed, is the same word when the region is what Linux says it is). */
    const uint32_t generation = value;
    if (io->read_any(io->context, SURFACE_LLCC_HW_INFO, &value) != 0) {
        return stop(done, 2, 0, SURFACE_LLCC_HW_INFO, generation, 0);
    }
    if (value != generation) {
        return stop(done, 1, 0, SURFACE_LLCC_HW_INFO, generation, value);
    }
    if (io->read_all(io->context, SURFACE_LLCC_STATUS0, &value) != 0) {
        return stop(done, 2, 0, SURFACE_LLCC_STATUS0, 0, 0);
    }
    done->banks = SURFACE_LLCC_BANKS(value);
    if (done->banks == 0) {
        return stop(done, 1, 0, SURFACE_LLCC_STATUS0, 1, value);
    }
    for (unsigned i = 0; i < 2; ++i) {
        const struct surface_llcc_slice *s = &surface_llcc_gpu[i];
        const uint32_t n = s->slice, bit = 1u << n;
        const uint32_t word[4][2] = {
            { SURFACE_LLCC_ATTR0(n), s->attr0 }, { SURFACE_LLCC_ATTR1(n), s->attr1 }, { SURFACE_LLCC_ATTR2(n), s->attr2 },
            { SURFACE_LLCC_ATTR3(n), SURFACE_LLCC_ATTR3_OF(s->max_kib, done->banks) },
        };
        for (unsigned k = 0; k < 4; ++k) {
            if (io->write(io->context, word[k][0], word[k][1]) != 0) {
                return stop(done, 2, n, word[k][0], word[k][1], 0);
            }
            done->writes++;
        }
        for (unsigned k = 0; k < SURFACE_LLCC_BIT_REGISTERS; ++k) {
            const uint32_t at = surface_llcc_bit_register[k], wanted = s->bits >> k & 1u ? bit : 0u;
            if (io->read_any(io->context, at, &value) != 0) {
                return stop(done, 2, n, at, wanted, 0);
            }
            if ((value & bit) != wanted) {                  /* regmap_update_bits: written only when it changes */
                if (io->write(io->context, at, (value & ~bit) | wanted) != 0) {
                    return stop(done, 2, n, at, wanted, value);
                }
                done->writes++;
            }
        }
        for (unsigned k = 0; k < 4; ++k) {
            if (io->read_all(io->context, word[k][0], &value) != 0) {
                return stop(done, 2, n, word[k][0], word[k][1], 0);
            }
            if (value != word[k][1]) {
                return stop(done, 3, n, word[k][0], word[k][1], value);
            }
        }
        for (unsigned k = 0; k < SURFACE_LLCC_BIT_REGISTERS; ++k) {
            const uint32_t at = surface_llcc_bit_register[k], wanted = s->bits >> k & 1u ? bit : 0u;
            if (io->read_all(io->context, at, &value) != 0) {
                return stop(done, 2, n, at, wanted, 0);
            }
            if (wanted && !(value & bit)) {                 /* and-ed: a set bit must be set in every instance */
                return stop(done, 3, n, at, wanted, value & bit);
            }
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t n = surface_llcc_gpu[i].slice;
        if (io->read_all(io->context, SURFACE_LLCC_ACT_STATUS(n), &value) != 0) {
            return stop(done, 2, n, SURFACE_LLCC_ACT_STATUS(n), 0, 0);
        }
        if ((value & SURFACE_LLCC_ACTIVE) && !(value & SURFACE_LLCC_INACTIVE)) {
            done->asked++;                                  /* in use already */
            continue;
        }
        if (io->write(io->context, SURFACE_LLCC_ACT_CTRL(n), SURFACE_LLCC_ASK | SURFACE_LLCC_ASK_TRIGGER) != 0 ||
            io->write(io->context, SURFACE_LLCC_ACT_CTRL(n), SURFACE_LLCC_ASK) != 0) {
            return stop(done, 2, n, SURFACE_LLCC_ACT_CTRL(n), SURFACE_LLCC_ASK, 0);
        }
        done->writes += 2;
        /* Linux gives each wait 100 microseconds without a pause; here ten times that, in steps, for a slower answer to show. */
        int complete = 0, in_use = 0;
        for (unsigned t = 0; t < 10u * SURFACE_LLCC_WAIT_US / 10u && !complete; ++t) {
            if (io->read_all(io->context, SURFACE_LLCC_ACT_STATUS(n), &value) != 0) {
                return stop(done, 2, n, SURFACE_LLCC_ACT_STATUS(n), SURFACE_LLCC_ACT_COMPLETE, 0);
            }
            done->polls++;
            complete = (value & SURFACE_LLCC_ACT_COMPLETE) != 0;
            if (!complete) {
                io->wait(io->context, 10);
            }
        }
        if (!complete) {
            return stop(done, 4, n, SURFACE_LLCC_ACT_STATUS(n), SURFACE_LLCC_ACT_COMPLETE, value);
        }
        for (unsigned t = 0; t < 10u * SURFACE_LLCC_WAIT_US / 10u && !in_use; ++t) {
            if (io->read_any(io->context, SURFACE_LLCC_ACT_STATUS(n), &value) != 0) {
                return stop(done, 2, n, SURFACE_LLCC_ACT_STATUS(n), 0, 0);
            }
            done->polls++;
            in_use = !(value & SURFACE_LLCC_INACTIVE);
            if (!in_use) {
                io->wait(io->context, 10);
            }
        }
        if (!in_use) {
            return stop(done, 5, n, SURFACE_LLCC_ACT_STATUS(n), 0, value);
        }
        if (io->write(io->context, SURFACE_LLCC_ACT_CLEAR(n), SURFACE_LLCC_ASK_CLEAR) != 0) {
            return stop(done, 2, n, SURFACE_LLCC_ACT_CLEAR(n), SURFACE_LLCC_ASK_CLEAR, 0);
        }
        done->writes++;
        done->asked++;
    }
    return 0;
}
