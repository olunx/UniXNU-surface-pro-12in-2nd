/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
/* The speaker amplifiers' bus: Qualcomm's SoundWire master, version 2 and later (the Surface's is 3.1.0 at 0x06c80000). One look:
 * the master is reset and started the way Linux's drivers/soundwire/qcom.c starts it (qcom_swrm_init: frame shape, automatic
 * enumeration, the clock, the component), then asked which devices answered and who they are, and stopped again. A device's registers
 * can be read and written (surface_swr_read and surface_swr_write, that file's qcom_swrm_cmd_fifo_rd_cmd and _wr_cmd). The look itself
 * writes to no device and nothing is played. Register places and the order are from that file; the code is this port's.
 * Round 68: whether frames run is read where masters from version 2 on say it (0x5064); until then it was read at 0x014, the place of
 * version 1, so the 'frames=1' of boot 40 said nothing. A device that answers with an alert (2) counts as there, as one attached (1).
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
    uint32_t old_state;                 /* the word at 0x014, for the record */
    uint32_t status, waited_ms;         /* two bits a device number, 1: attached; how long until two were */
    uint32_t attached;                  /* how many device numbers from 1 up are attached */
    uint32_t id1[4], id2[4];            /* the enumerator's two words for device numbers 1 to 4 */
};
enum { SURFACE_SWR_OK = 0, SURFACE_SWR_OLD = -1, SURFACE_SWR_NO_FRAMES = -2 };
int surface_swr_look(const struct surface_swr_io *io, struct surface_swr_found *found);
void surface_swr_stop(const struct surface_swr_io *io);
/* One register of the device with this number; *id is the caller's counter of commands, 0 at first. 0, or -1: no answer in three tries. */
int surface_swr_read(const struct surface_swr_io *io, uint8_t *id, unsigned device, unsigned reg, uint8_t *value);
/* One register of that device written (qcom_swrm_cmd_fifo_wr_cmd): the master says nothing about the outcome, so 0 means the command
 * went into its queue, -1 that the queue stayed full for 16 ms. *id is the caller's counter of write commands, apart from the read one. */
int surface_swr_write(const struct surface_swr_io *io, uint8_t *id, unsigned device, unsigned reg, uint8_t value);

/* Data ports (round 73). One stream of a device's port to a port of the master: where its bits lie in the frame (offset1, offset2,
 * the sample interval less one, block packing; the master's values come from the link's description, glymur.dtsi qcom,ports-*) and
 * which channels. The device's port is a simple one (no word length to set, no prepare step), as the WSA884x's are. */
struct surface_swr_port { uint8_t device, device_port, master_port, offset1, offset2, interval, pack, channels; };
struct surface_swr_ports_report {
    uint32_t bank_before, bank_after;   /* the master's bank */
    uint32_t master_word[4];            /* each master port's word as read back in the bank in use */
    uint8_t device_channels[4];         /* each device port's channel word as read back there */
    uint8_t unread;                     /* device words that could not be read */
};
enum { SURFACE_SWR_BANK = -4, SURFACE_SWR_QUEUE = -5 };
/* Switches up to four streams on or off the way Linux's SoundWire core and qcom.c do for a stream's prepare and enable: the bank not
 * in use gets every port's place with no channel, the link switches to it (the master's frame word for that bank, then the devices'
 * by a broadcast), the other bank gets the same with the channels, and the link switches back. ids: the caller's two command
 * counters (read, write). 0, SURFACE_SWR_BANK (the master did not change bank within 100 ms) or SURFACE_SWR_QUEUE. */
int surface_swr_streams(const struct surface_swr_io *io, uint8_t ids[2], const struct surface_swr_port *ports, unsigned count, int on,
                        struct surface_swr_ports_report *report);
#ifdef __cplusplus
}
#endif
