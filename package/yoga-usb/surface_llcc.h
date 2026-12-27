/* SPDX-License-Identifier: GPL-2.0-only */
/* The chip's system cache as the GPU would use it: a look, nothing written (surface_llcc.c). */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct surface_llcc_seen {
    uint32_t version, status0;
    int fits;                                   /* the controller is of the generation SurfaceLlccTables.h describes */
    struct {
        uint32_t state, attr[4], write_en, write_cacheable, stale;
    } slice[2];
    unsigned faults;                            /* reads the hardware did not answer */
};

/* One register of the controller's read region; 0 when it was read. */
typedef int (*surface_llcc_read)(void *context, uint32_t offset, uint32_t *value);

void surface_llcc_look(surface_llcc_read read, void *context, struct surface_llcc_seen *seen);
/* The look in words, a row a call: index 0 first; returns the next index, 0 after the last row. */
unsigned surface_llcc_row(const struct surface_llcc_seen *seen, unsigned index, char *row, unsigned size);


/*
 * Since 2026-12-27 (switch gc): the GPU's two slices are given their share and asked for, the way Linux does it
 * (_qcom_llcc_cfg_program_v6, llcc_slice_activate). read_all is the region every instance's answer comes from and-ed, read_any and
 * write the region a write reaches every instance through; each returns 0 when the hardware answered. wait waits so many microseconds.
 */
struct surface_llcc_io {
    surface_llcc_read read_all, read_any;
    int (*write)(void *context, uint32_t offset, uint32_t value);
    void (*wait)(void *context, unsigned microseconds);
    void *context;
};
/* What happened. step: 0 all done; 1 the controller does not fit or names no banks; 2 a read or write was not answered; 3 a word read
 * back differs from what was written; 4 the request was not done in time; 5 the slice stayed out of use. The rest names where. */
struct surface_llcc_done {
    int step;
    uint32_t slice, at, wanted, got, banks;
    unsigned writes, polls, asked;              /* asked: slices that are in use now (2 when all went well) */
};
int surface_llcc_start(const struct surface_llcc_io *io, struct surface_llcc_done *done);

#ifdef __cplusplus
}
#endif
