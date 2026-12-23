/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The host side of MHI, the bus protocol of Qualcomm's PCIe modems, for one that starts by itself: contexts and rings in shared memory, the control
 * messages (MBIM) on channels 12 and 13, the packets on 100 and 101. Register and structure facts from Linux drivers/bus/mhi (common.h, host/), channel
 * and ring numbers from its entry for PCI 17cb:0308. Polled; one caller at a time. Hardware independent: SurfaceModem.cpp has the registers. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { MHI_CONTROL_OUT, MHI_CONTROL_IN, MHI_DATA_OUT, MHI_DATA_IN, MHI_CHANNELS };
enum { MHI_CONTROL_BYTES = 4096, MHI_OUT_BYTES = 2048, MHI_IN_BYTES = 32768 };

struct mhi_ring { uint32_t at, count, bytes, buffers; uint32_t read, write; };      /* buffers: offset of the first, `bytes` each; 0: none */

struct mhi {
    void *ctx;
    int (*rd)(void *ctx, uint32_t offset, uint32_t *value);         /* not 0: the access faulted */
    void (*wr)(void *ctx, uint32_t offset, uint32_t value);
    void (*wait_ms)(void *ctx, uint32_t ms);
    void (*say)(void *ctx, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
    void (*barrier)(void *ctx);
    void (*received)(void *ctx, unsigned channel, const uint8_t *data, uint32_t bytes, int more);     /* more: the rest is in the next buffer */
    uint8_t *memory;                                                /* shared, readable and writable at any alignment, zero or not */
    uint64_t address;                                               /* its first byte, for the modem */
    uint32_t bytes, window;                                         /* of the memory; of the registers */
    /* from here on private, but good to print */
    uint32_t doorbells, event_doorbells, bhi, stage, state, faults, dead;
    struct mhi_ring event[6], channel[MHI_CHANNELS], command;
    uint8_t running[MHI_CHANNELS], bell[MHI_CHANNELS];
    uint32_t command_code, events, odd, errors;
};

enum { MHI_OK = 0, MHI_NO_ROOM = 1, MHI_SILENT, MHI_LAYOUT, MHI_NOT_READY, MHI_NOT_M0, MHI_NOT_RUNNING, MHI_REFUSED, MHI_BUSY, MHI_DEAD };

uint32_t mhi_memory_needed(void);
uint32_t mhi_interrupt_page(void);                                  /* offset of the page its interrupts may be written to */
int mhi_open(struct mhi *m);                                        /* up to the modem's own software running */
int mhi_start(struct mhi *m, unsigned pair);                        /* 0: control, 1: data */
int mhi_send(struct mhi *m, unsigned channel, const uint8_t *data, uint32_t bytes);     /* copied; MHI_BUSY: no room now */
unsigned mhi_poll(struct mhi *m);                                   /* handles what came; how many events */
/* For the host's sleep (Linux mhi_pm_suspend, mhi_pm_resume and mhi_pm_m0_transition): the modem is told to rest (M3) and keeps what
 * it has; it sends nothing until it is brought back. mhi_suspend: MHI_OK it rests; MHI_BUSY something is still on its way to it,
 * nothing was changed; MHI_NOT_M0 it would not within 8 s and was told to stay awake again; MHI_DEAD. mhi_resume: MHI_OK it runs
 * again (also when it was found awake) and every ring's bell has been rung; anything else: start from the beginning (mhi_open). */
int mhi_suspend(struct mhi *m);
int mhi_resume(struct mhi *m);
const char *mhi_step(int result);

#ifdef __cplusplus
}
#endif
