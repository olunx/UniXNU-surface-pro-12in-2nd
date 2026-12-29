/* SPDX-License-Identifier: MIT */
/* Polled xHCI host controller driver from Snapintosh-X1E a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8 q1n1/platform/uefi.
 *
 * Ported from the host-side driver in tools/a16xhci.py, which brought this
 * machine's USB1 controller up and enumerated a Mac over the proxy. The two are
 * deliberately the same shape -- same register order, same ring arithmetic,
 * same command sequence -- so a divergence in behaviour can be found by reading
 * them side by side.
 *
 * No interrupts: the event ring is polled, the way qcom-dwc3.c polls its event
 * buffer, so this can be serviced either from a loop or from the EL2 tick.
 *
 * The platform supplies a coherent DMA arena with separate CPU and bus addresses.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XHCI_CMD_TRBS 64          /* including the Link TRB that closes the ring */
#define XHCI_EVENT_TRBS 64        /* no Link TRB: the ERST segment size wraps it */
#define XHCI_EP_TRBS 64
#define XHCI_TRB_SIZE 16
#define XHCI_MAX_DCI 32           /* endpoint context indices 0 through 31 */
#define XHCI_DEFERRED 32          /* events held aside while another is awaited */

/* Completion codes worth naming. */
#define XHCI_SUCCESS 1
#define XHCI_SHORT_PACKET 13

struct xhci_ring {
    uint8_t *base;
    uint32_t count, index, cycle;
};

struct xhci_device {
    uint32_t slot, packet0, port, speed;
    uint8_t *device_context, *input_context;
    struct xhci_ring ep[XHCI_MAX_DCI];
    uint64_t pending[XHCI_MAX_DCI];   /* outstanding TRB address, 0 = idle */
    /* A transfer of several TRBs (xhci_post, more than 64 KiB or across a 64 KiB line): the ring index of its first TRB, how many
     * there are, and the bus address its data begins at. `pending` is then the last one's address. */
    uint32_t pieces[XHCI_MAX_DCI], first[XHCI_MAX_DCI];
    uint32_t packet[XHCI_MAX_DCI];    /* the endpoint's packet size, as xhci_configure_endpoints was given it */
    uint64_t data[XHCI_MAX_DCI];
    /* Surface: hubs and interrupt endpoints. `interval` is the endpoint context's exponent (2^n * 125 us), set before
     * xhci_configure_endpoints. `hub_ports` nonzero makes the next configure command mark the slot as a hub, with the
     * transaction translator's think time (hub descriptor, 0..3); a multi-TT hub is used in its single-TT setting. */
    uint32_t interval[XHCI_MAX_DCI];
    uint32_t route, tt_slot, tt_port, hub_ports, hub_think;
};

struct xhci_stats {
    uint64_t commands, command_failures, transfers, transfer_failures, events;
    uint64_t rx_bytes, tx_bytes, port_changes, stalls;
    uint32_t last_completion, last_port, init_step;
    uint32_t last_reaped;             /* the completion code of the last xhci_reap that found something */
};

/* An event pulled off the ring that the current waiter did not ask for. */
struct xhci_event {
    uint64_t parameter;
    uint32_t status, control, type, code;
};

struct xhci {
    uintptr_t base, op, runtime, db, ir0;
    uint32_t caplength, hciversion, max_slots, max_ports, context_size;
    uint32_t page_size, scratchpads, ac64;
    uint8_t *dma;
    uint64_t dma_bus_base, dma_size, dma_used;
    /* A second piece of memory the controller may be given addresses in, for data only: the caller's own, set after xhci_init (which
     * clears it). Nothing of the controller's own lies there, and xhci_alloc does not hand it out. */
    uint8_t *far;
    uint64_t far_bus, far_size;
    uint64_t *dcbaa;
    uint8_t *scratch_array;
    struct xhci_ring cmd;
    uint8_t *event;
    uint32_t event_index, event_cycle;
    uint8_t *erst;
    /* Waiting on one completion must not discard the others: a bulk transfer
     * can finish while a command is outstanding. Unmatched events land here
     * and the next waiter checks the cache before it polls again. */
    struct xhci_event deferred[XHCI_DEFERRED];
    uint32_t deferred_count;
    struct xhci_stats stats;
};

/* Bring the controller up: reset, rings, scratchpad, run. The arena must be
 * one coherent DMA region; the bus base is independent of the CPU mapping. */
int xhci_init(struct xhci *x, uintptr_t base, uint8_t *dma, uint64_t dma_bus_base, uint64_t dma_size);
void xhci_stop(struct xhci *x);

/* Poll the event ring. Returns 1 and fills `event` when one was waiting. */
int xhci_poll(struct xhci *x, struct xhci_event *event);

/* Wait for a connected port, reset it, and return its number (0 = none). */
uint32_t xhci_wait_port(struct xhci *x, uint32_t timeout_ms);
/* The port of an enabled SuperSpeed link, or 0. A device that came up on USB 2 tries SuperSpeed again after a USB 2 reset, which it
 * gets halfway; a SuperSpeed port stuck in an error state gets a warm reset. */
uint32_t xhci_wait_superspeed(struct xhci *x, uint32_t timeout_ms);
extern uint16_t xhci_link_seen[4];    /* per root port: the link states of the last such wait, one bit each */
/* The same wait in order: each change of a root port's connection, enabling, link state or speed, with its time. A long wait is for a
 * person taking the cable out and putting it back; this is its record. Beyond XHCI_LINK_EVENTS changes only the count goes on. */
#define XHCI_LINK_EVENTS 32
struct xhci_link_event { uint32_t ms, port, status; };
extern struct xhci_link_event xhci_link_events[XHCI_LINK_EVENTS];
extern uint32_t xhci_link_event_count;
/* Called once a second of such a wait with the seconds left, when set: for a line on the screen. */
extern void (*xhci_wait_second)(uint32_t left);
uint32_t xhci_portsc(struct xhci *x, uint32_t port);
/* The device's SuperSpeed link to rest (U3), its endpoints `dci` stopped first, and back. 0, or the step that failed. */
int xhci_link_rest(struct xhci *x, struct xhci_device *d, const uint32_t *dci, uint32_t count);
int xhci_link_wake(struct xhci *x, struct xhci_device *d);

/* Enable a slot, build the contexts, and address the device on `port`. */
int xhci_address_device(struct xhci *x, struct xhci_device *d, uint32_t port);
/* Address a device behind a hub. `route` holds the hub ports below the root port, four bits a tier; `tt_slot`/`tt_port`
 * name the high-speed hub that translates for a low- or full-speed device (0 for a high-speed one). The caller has reset
 * the hub port. */
int xhci_address_child(struct xhci *x, struct xhci_device *d, uint32_t root_port, uint32_t speed,
                       uint32_t route, uint32_t tt_slot, uint32_t tt_port);
/* The real EP0 packet size of a full-speed device, once its descriptor's first eight bytes are known. */
int xhci_set_packet0(struct xhci *x, struct xhci_device *d, uint32_t packet);
/* Reset a connected USB 2 root port. 1 = enabled. */
int xhci_reset_usb2_port(struct xhci *x, uint32_t port);
int xhci_configure_endpoints(struct xhci *x, struct xhci_device *d,
                             const uint32_t *dci, const uint32_t *type,
                             const uint32_t *packet, const uint32_t *burst, uint32_t count);
void xhci_release(struct xhci *x, struct xhci_device *d);
void xhci_drop(struct xhci *x, struct xhci_device *d);

/* Control transfer on EP0. `length` bytes move through `buffer`, which must be
 * in the coherent DMA arena. Returns the byte count, or negative on failure. */
int xhci_control(struct xhci *x, struct xhci_device *d, uint32_t request_type,
                 uint32_t request, uint32_t value, uint32_t index,
                 uint8_t *buffer, uint32_t length, uint32_t timeout_ms);

/* Bulk endpoints. `xhci_post` queues one transfer; `xhci_reap` returns the byte
 * count when it completes, 0 while it is still outstanding, negative on error.
 * Splitting them is what lets one bulk IN stay parked across poll cycles.
 * A TRB carries at most 64 KiB and may not cross a 64 KiB line of bus addresses, so a longer transfer is one
 * transfer descriptor of chained TRBs; up to 64 KiB within one such line it is the one TRB it always was. */
int xhci_post(struct xhci *x, struct xhci_device *d, uint32_t dci,
              uint8_t *buffer, uint32_t length);
int xhci_reap(struct xhci *x, struct xhci_device *d, uint32_t dci, uint32_t length);
int xhci_send(struct xhci *x, struct xhci_device *d, uint32_t dci,
              uint8_t *buffer, uint32_t length, uint32_t timeout_ms);
/* After a stall (completion 6) of a bulk endpoint: the controller's side and the device's (CLEAR_FEATURE) start over. 0 = done. */
int xhci_clear_stall(struct xhci *x, struct xhci_device *d, uint32_t dci);

/* A bulk OUT for a caller that must not wait (a P_CALL payload servicing the
 * link from its own timer). `xhci_send_start` queues one TRB and returns its
 * address (NULL when refused: a length that is a whole number of 512-byte
 * packets would need a zero-length packet after it, so the caller pads);
 * `xhci_sent` checks it without waiting -- 1 done, 0 still in flight, -1
 * failed. `buffer` must stay untouched until it has returned nonzero. */
uint8_t *xhci_send_start(struct xhci *x, struct xhci_device *d, uint32_t dci,
                         uint8_t *buffer, uint32_t length);
int xhci_sent(struct xhci *x, const uint8_t *slot);

/* Is the controller out of reset and running? Used to decide whether a stage
 * can adopt a link a previous one left up, instead of resetting it. */
int xhci_running(struct xhci *x);

/* Carve coherent DMA out of the arena; returns NULL when it is full. */
uint8_t *xhci_alloc(struct xhci *x, uint64_t size, uint64_t alignment);

/* Platform hooks, supplied by the payload or by the native test harness. */
uint32_t xhci_rd32(uintptr_t address);
void xhci_wr32(uintptr_t address, uint32_t value);
uint64_t xhci_rd64(uintptr_t address);
void xhci_wr64(uintptr_t address, uint64_t value);
void xhci_delay_us(uint64_t microseconds);
uint64_t xhci_now_us(void);

#ifdef __cplusplus
}
#endif
