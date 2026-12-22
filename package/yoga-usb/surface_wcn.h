/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Starting the Wi-Fi firmware in the WCN7850: the chip's own power-up order, the MHI rings it wants to see, then its boot loader and the whole image
 * (package/wcn/MhiBoot.c). After UniXNU-sheng's WifiProbe.cpp, which runs this chip; that file is the source of the register values. Hardware independent:
 * SurfaceWifi.cpp has the registers and the memory, tests/surface-wcn.c a simulated chip. No network yet: Ath12kWifi does all this itself later. */
#pragma once
#include "../wcn/MhiBoot.h"
#ifdef __cplusplus
extern "C" {
#endif

struct wcn {
    void *ctx;
    int (*rd)(void *ctx, uint32_t offset, uint32_t *value);         /* of the register window; not 0: the access faulted */
    void (*wr)(void *ctx, uint32_t offset, uint32_t value);
    void (*wait_ms)(void *ctx, uint32_t ms);
    void (*say)(void *ctx, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
    void (*publish)(void *ctx);                                     /* what was written to memory is there for the chip */
    uint8_t *memory;                                                /* shared with the chip, plain memory without caching (device memory would refuse unaligned access), or coherent */
    uint64_t address;                                               /* of its first byte, for the chip */
    uint32_t bytes, window;                                         /* of the memory; of the registers */
    uint32_t selected, faults, events;
    MhiBoot boot;
};

enum { WCN_OK = 0, WCN_NO_ROOM = 1, WCN_SILENT, WCN_LAYOUT, WCN_BOOT, WCN_FAULT };
/* Memory layout: the image from 0 on, then the table, the rings, the page interrupts are written to. */
uint32_t wcn_memory_needed(uint32_t image_bytes);
/* The page the card's MSI address has to name, as an offset; call it before wcn_start and set the card's MSI up with it. */
uint32_t wcn_interrupt_page(uint32_t image_bytes);
int wcn_start(struct wcn *w, const uint8_t *image, uint32_t image_bytes);

#ifdef __cplusplus
}
#endif
