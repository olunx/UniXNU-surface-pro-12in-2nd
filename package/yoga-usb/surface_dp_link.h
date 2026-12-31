/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* DisplayPort's main link, the arithmetic of it: what a display says after a training pattern and what to try next, the pixel clock
 * as a fraction of the PLL's output, the stream's clock words, and the picture's timing as the controller's registers take it.
 * No hardware here; SurfaceDp.cpp writes the registers. tests/surface-dp-link.c
 *
 * The training rules are the DisplayPort standard's (the display's status bytes 0x202 to 0x207). The clock fraction, the stream's
 * clock words and the plain transfer-unit estimate follow the OPPO Pad Mini port, which runs the same controller family polled:
 * GuangYiDing/OPPO-Pad-Mini-macOS-Release, board/opd2515/package/Opd2515DpProto.h, commit a5221464 (BSD-2-Clause-Patent). */
#ifndef SURFACE_DP_LINK_H
#define SURFACE_DP_LINK_H
#include "surface_dp_sink.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* rate everywhere: the link rate in units of 10 MHz a lane: 162, 270, 540, 810. */
/* The display's code for a rate (0x06, 0x0a, 0x14, 0x1e) and back; 0 for a value that is none. */
uint32_t surface_dp_rate_of(uint8_t code);
uint8_t surface_dp_code_of(uint32_t rate);
/* 1 when lanes at this rate carry a picture of this pixel clock at 24 bits a pixel. */
int surface_dp_fits(uint32_t pixel_khz, uint32_t rate, uint32_t lanes);
/* The lowest of the four rates, not above `highest`, that carries it; 0 when none does. */
uint32_t surface_dp_lowest_rate(uint32_t pixel_khz, uint32_t highest, uint32_t lanes);

/* status: the six bytes the display keeps at 0x202: two of lane status, alignment, sink status, two of what it asks for. */
int surface_dp_clock_locked(const uint8_t status[6], unsigned lanes);
int surface_dp_equalized(const uint8_t status[6], unsigned lanes);
/* What the display asks for: the highest swing and emphasis any lane names, emphasis held to what the swing leaves room for. */
void surface_dp_asked_levels(const uint8_t status[6], unsigned lanes, uint8_t *swing, uint8_t *emphasis);
/* The byte written to 0x103 and after for each lane: both levels, with their "this is the highest" marks. */
uint8_t surface_dp_level_byte(uint8_t swing, uint8_t emphasis);
/* After a training that did not end well: a lower rate, or fewer lanes at the highest rate again. 1 when there is something left
 * to try (*rate and *lanes changed), 0 when not. equalizing: the clock was found and the second pattern failed. */
int surface_dp_fall_back(int equalizing, const uint8_t status[6], uint32_t *rate, uint32_t highest, unsigned *lanes);

/* The pixel clock out of the PLL's divided output: source * m / n, with m and n of 16 bits, and the three register values of the
 * clock block's divider for it (divided = 0: the source itself, no divider). */
struct surface_dp_clock { uint32_t m, n, m_reg, n_reg, d_reg; uint8_t divided; };
void surface_dp_pixel_clock(uint32_t pixel_khz, uint32_t source_khz, struct surface_dp_clock *out);
/* The stream's two clock words (Mvid, Nvid): pixel clock over the link's symbol clock. wide: the pixel clock runs at half the
 * picture's rate with two pixels a tick. */
void surface_dp_stream_clock(const struct surface_dp_clock *clock, uint32_t rate, uint32_t source_khz, int wide, uint32_t *mvid, uint32_t *nvid);

/* The transfer unit for a picture and link no table has (SurfaceDpTu.h has Linux's own results for the usual ones): a plain
 * estimate, without the second boundary. */
void surface_dp_transfer_unit(uint32_t pixel_khz, uint32_t width, uint32_t rate, uint32_t lanes, uint32_t *tu, uint32_t *boundary);

/* The picture's timing as the controller takes it: four words of the link block, six of the picture block's own timing generator. */
struct surface_dp_timing { uint32_t total, start, sync, active, hsync_ctl, vsync_period, vsync_pulse, display_hctl, v_start, v_end; };
void surface_dp_timing(const struct surface_dp_picture *picture, struct surface_dp_timing *out);
/* The link's configuration word: lanes, 8 bits a colour, progressive, the clock in step with the link. */
uint32_t surface_dp_link_word(unsigned lanes, int enhanced_framing, int alternate_reset);

#ifdef __cplusplus
}
#endif
#endif
