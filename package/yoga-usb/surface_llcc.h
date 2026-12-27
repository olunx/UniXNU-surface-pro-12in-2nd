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

#ifdef __cplusplus
}
#endif
