/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What a display says about itself over DisplayPort's side channel: its link abilities (the first 16 bytes of its DPCD, DisplayPort
 * standard) and its identity and preferred picture (EDID 1.3/1.4 base block, VESA). Reading only; SurfaceDp.cpp fetches the bytes.
 * The display's serial number is in the EDID and is deliberately not taken out. tests/surface-dp-sink.c */
#ifndef SURFACE_DP_SINK_H
#define SURFACE_DP_SINK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct surface_dp_abilities {
    uint8_t valid;                  /* the revision and the rate are ones the standard knows, and the lane count is 1, 2 or 4 */
    uint8_t revision;               /* 0x11 1.1, 0x12 1.2, 0x14 1.4 */
    uint8_t rate;                   /* the highest link rate's code: 0x06 1.62, 0x0a 2.7, 0x14 5.4, 0x1e 8.1 Gbit/s a lane */
    uint8_t lanes;
    uint8_t enhanced_framing, pattern3, pattern4, spread, more;   /* more: a second, longer list of abilities exists at 0x2200 */
};
void surface_dp_abilities(const uint8_t dpcd[16], struct surface_dp_abilities *out);

struct surface_dp_picture {
    uint32_t pixel_khz;
    uint16_t width, height, h_blank, v_blank, h_front, h_sync, v_front, v_sync;
    uint8_t h_positive, v_positive, interlaced;
    uint32_t refresh_mhz;           /* thousandths of a hertz */
};
struct surface_dp_identity {
    uint8_t valid;                  /* header and checksum right */
    char maker[4];                  /* three letters */
    uint16_t product;
    char name[14];                  /* the display's own name, or empty */
    uint8_t version, revision, width_cm, height_cm, more_blocks;
    uint8_t has_picture;
    struct surface_dp_picture picture;   /* the preferred one: the first detailed timing */
};
/* block: the 128 bytes of the base block. */
void surface_dp_identity(const uint8_t block[128], struct surface_dp_identity *out);

/* Every picture a block names in detail, not the preferred one alone: the base block's detailed timings, those of a CTA extension
 * (tag 0x02) and of a DisplayID one (tag 0x70: timings of type I and VII). A laptop's panel names its faster refresh rate there.
 * extension: 0 for the base block, 1 for a later one. Returns how many were put into out (`room` at most); 0 for a wrong checksum. */
unsigned surface_dp_pictures(const uint8_t block[128], int extension, struct surface_dp_picture *out, unsigned room);
/* The pictures a CTA block names by number alone, of those four that a computer's screen is likely to be given: 1920 x 1080 and 1280 x 720
 * at 60 Hz, 3840 x 2160 at 30 and 60 Hz (CTA-861's numbers 16, 4, 95 and 97, with its timings). */
unsigned surface_dp_numbered(const uint8_t block[128], struct surface_dp_picture *out, unsigned room);
/* The base block's range of vertical rates in hertz (its limits descriptor). 1 if it has one. */
int surface_dp_rates(const uint8_t block[128], uint32_t *lowest, uint32_t *highest);

#ifdef __cplusplus
}
#endif
#endif
