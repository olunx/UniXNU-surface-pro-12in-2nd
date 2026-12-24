/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* DisplayPort's side channel ("AUX") on the SoC's DisplayPort controller: one request and its answer, with the retries the standard
 * asks for, and on top of it reading a display's registers (DPCD) and its identity block (EDID, by I2C carried over the channel).
 *
 * Polled: the controller's status word is read until it says how the request ended; no interrupt is enabled (the interrupt line is
 * shared with the built-in panel's controller). Registers and the order of the steps: the Qualcomm controller as Linux's
 * drivers/gpu/drm/msm/dp (dp_aux.c, dp_reg.h) and the OPPO Pad Mini port (Opd2515Dp.cpp, BSD-2-Clause-Patent) drive it. The flags
 * of an I2C request are Linux's: every read ends with a stop, so the place to read from is sent again before each piece.
 *
 * Offsets are from the controller's first register (its "ahb" block; the "aux" block is 0x200 behind it). tests/surface-dp-aux.c */
#ifndef SURFACE_DP_AUX_H
#define SURFACE_DP_AUX_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct surface_dp_aux_io {
    void *ctx;
    uint32_t (*read)(void *ctx, uint32_t at);
    void (*write)(void *ctx, uint32_t at, uint32_t value);
    void (*wait_us)(void *ctx, uint32_t microseconds);
};
struct surface_dp_aux_count { uint32_t requests, done, timeouts, deferred, refused, faults, silent, short_answers, resets; };

/* How a request ended. Zero: done. Otherwise the controller's status bits (SURFACE_DP_AUX_*), or one of the two words below. */
#define SURFACE_DP_AUX_DONE (1u << 3)
#define SURFACE_DP_AUX_WRONG_ADDRESS (1u << 6)
#define SURFACE_DP_AUX_TIMEOUT (1u << 9)             /* nobody answered */
#define SURFACE_DP_AUX_REFUSED_OR_LATER (1u << 12)   /* a register request was refused or put off */
#define SURFACE_DP_AUX_WRONG_COUNT (1u << 15)
#define SURFACE_DP_AUX_I2C_REFUSED (1u << 18)
#define SURFACE_DP_AUX_I2C_LATER (1u << 21)
#define SURFACE_DP_AUX_FAULT (1u << 27)              /* the line itself: the PHY saw a malformed answer */
#define SURFACE_DP_AUX_SILENT (1u << 31)             /* the controller reported nothing at all within 100 ms */
#define SURFACE_DP_AUX_SHORT (1u << 30)              /* done, but fewer bytes came back than asked for */

/* The controller and its channel out of reset, the channel switched on. The clocks and the PHY's side are the caller's. */
void surface_dp_aux_start(const struct surface_dp_aux_io *io);
/* The controller's part of the PHY reset (before the PHY is set up). */
void surface_dp_aux_phy_reset(const struct surface_dp_aux_io *io);
/* One request, once. length 1..16. display_register: 1 a DPCD register at `address`, 0 I2C to the device `address`. */
uint32_t surface_dp_aux_once(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count, int display_register, int reading,
                             uint32_t address, uint8_t *bytes, uint32_t length);
/* The same with up to `tries` attempts while the answer is "later", a timeout or a fault, 600 microseconds apart. */
uint32_t surface_dp_aux(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count, int display_register, int reading,
                        uint32_t address, uint8_t *bytes, uint32_t length, unsigned tries);
/* Block 0 or 1 of the display's identity, 128 bytes. Returns 0 or how the failing request ended. */
uint32_t surface_dp_aux_identity(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count, unsigned block, uint8_t out[128]);

#ifdef __cplusplus
}
#endif
#endif
