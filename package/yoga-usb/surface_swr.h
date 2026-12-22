/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
/* The speaker amplifiers' bus: Qualcomm's SoundWire master, version 2 and later (the Surface's is 3.1.0 at 0x06c80000). One look:
 * the master is started the way Linux's drivers/soundwire/qcom.c starts it (qcom_swrm_init: frame shape, automatic enumeration, the
 * clock, the component), then asked which devices answered and who they are, and stopped again. Nothing is played and no device is
 * written to. Register places and the order are from that file; the code is this port's.
 * cc -Ipackage/yoga-usb tests/surface-swr.c package/yoga-usb/surface_swr.c */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct surface_swr_io {
    void *ctx;
    uint32_t (*read)(void *ctx, uint32_t at);
    void (*write)(void *ctx, uint32_t at, uint32_t value);
    void (*sleep)(void *ctx, uint32_t ms);
};
struct surface_swr_found {
    uint32_t version, parameters;
    uint32_t frames;                    /* the frame generator runs */
    uint32_t status, waited_ms;         /* two bits a device number, 1: attached; how long until two were */
    uint32_t attached;                  /* how many device numbers from 1 up are attached */
    uint32_t id1[4], id2[4];            /* the enumerator's two words for device numbers 1 to 4 */
};
enum { SURFACE_SWR_OK = 0, SURFACE_SWR_OLD = -1, SURFACE_SWR_NO_FRAMES = -2 };
int surface_swr_look(const struct surface_swr_io *io, struct surface_swr_found *found);
void surface_swr_stop(const struct surface_swr_io *io);
#ifdef __cplusplus
}
#endif
