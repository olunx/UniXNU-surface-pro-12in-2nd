/* SPDX-License-Identifier: MIT */
/* From Snapintosh-X1E a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8 q1n1/platform/uefi. See xhci.h. Ported from tools/a16xhci.py; the register order, ring
 * arithmetic and command sequence deliberately match it line for line. */
#include "xhci.h"

/* Operational registers, offsets from `op`. */
#define USBCMD 0x00
#define USBSTS 0x04
#define PAGESIZE 0x08
#define CRCR 0x18
#define DCBAAP 0x30
#define CONFIG 0x38
#define PORTSC(n) (0x400 + 0x10 * ((n) - 1))

#define CMD_RS (1u << 0)
#define CMD_HCRST (1u << 1)
#define STS_HCH (1u << 0)
#define STS_CNR (1u << 11)

/* Interrupter 0, offsets from `ir0`. */
#define IMOD 0x04
#define ERSTSZ 0x08
#define ERSTBA 0x10
#define ERDP 0x18

#define P_CCS (1u << 0)
#define P_PED (1u << 1)
#define P_PR (1u << 4)
#define P_PP (1u << 9)
#define P_LWS (1u << 16)
#define P_CSC (1u << 17)
#define P_PEC (1u << 18)
#define P_WRC (1u << 19)
#define P_OCC (1u << 20)
#define P_PRC (1u << 21)
#define P_PLC (1u << 22)
#define P_CEC (1u << 23)
#define P_WPR (1u << 31)
#define PORTSC_CHANGE (P_CSC | P_PEC | P_WRC | P_OCC | P_PRC | P_PLC | P_CEC)
/* PED is write-1-to-disable and the change bits are write-1-to-clear, so every
 * read-modify-write of PORTSC has to mask all of them out. */
#define PORTSC_RW (~(P_PED | P_PR | P_WPR | PORTSC_CHANGE))

#define TRB_NORMAL 1
#define TRB_SETUP 2
#define TRB_DATA 3
#define TRB_STATUS 4
#define TRB_LINK 6
#define TRB_ENABLE_SLOT 9
#define TRB_DISABLE_SLOT 10
#define TRB_ADDRESS_DEVICE 11
#define TRB_CONFIGURE_ENDPOINT 12
#define TRB_EVALUATE_CONTEXT 13
#define TRB_RESET_ENDPOINT 14
#define TRB_STOP_ENDPOINT 15
#define TRB_SET_TR_DEQUEUE 16
#define EP_INTERRUPT_IN 7
#define TRB_TRANSFER_EVENT 32
#define TRB_COMMAND_COMPLETION 33
#define TRB_PORT_STATUS_CHANGE 34

static void barrier(void) { __asm__ volatile("dsb sy" ::: "memory"); }

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int value, size_t n);

static void write_trb(uint8_t *slot, uint64_t parameter, uint32_t status, uint32_t control)
{
    volatile uint32_t *word = (volatile uint32_t *)slot;
    word[0] = (uint32_t)parameter;
    word[1] = (uint32_t)(parameter >> 32);
    word[2] = status;
    barrier();
    /* The cycle bit lives in the control word, so it must land last: the
     * controller may be looking at this TRB the instant it flips. */
    word[3] = control;
    barrier();
}

static uint64_t dma_address(const struct xhci *x, const void *pointer)
{
    const uint8_t *p = (const uint8_t *)pointer;
    if (x->far && p >= x->far && (uint64_t)(p - x->far) < x->far_size) return x->far_bus + (uint64_t)(p - x->far);
    return x->dma_bus_base + (uint64_t)(p - x->dma);
}

uint8_t *xhci_alloc(struct xhci *x, uint64_t size, uint64_t alignment)
{
    uint64_t offset = (x->dma_used + alignment - 1) & ~(alignment - 1);
    if (offset > x->dma_size || size > x->dma_size - offset) return NULL;
    x->dma_used = offset + size;
    memset(x->dma + offset, 0, (size_t)size);
    return x->dma + offset;
}

static void ring_init(struct xhci *x, struct xhci_ring *ring, uint8_t *base, uint32_t count)
{
    ring->base = base;
    ring->count = count;
    ring->index = 0;
    ring->cycle = 1;
    memset(base, 0, count * XHCI_TRB_SIZE);
    /* Close the ring with a Link TRB that toggles the cycle each lap. */
    write_trb(base + (count - 1) * XHCI_TRB_SIZE, dma_address(x, base), 0,
              (TRB_LINK << 10) | (1u << 1) | 1u);
}

static uint8_t *ring_push(struct xhci *x, struct xhci_ring *ring, uint64_t parameter, uint32_t status,
                          uint32_t control)
{
    uint8_t *slot = ring->base + ring->index * XHCI_TRB_SIZE;
    write_trb(slot, parameter, status, (control & ~1u) | ring->cycle);
    ring->index++;
    if (ring->index == ring->count - 1) {
        write_trb(ring->base + (ring->count - 1) * XHCI_TRB_SIZE,
                  dma_address(x, ring->base), 0,
                  (TRB_LINK << 10) | (1u << 1) | ring->cycle);
        ring->index = 0;
        ring->cycle ^= 1;
    }
    return slot;
}

int xhci_poll(struct xhci *x, struct xhci_event *event)
{
    volatile uint32_t *trb = (volatile uint32_t *)(x->event + x->event_index * XHCI_TRB_SIZE);
    uint32_t control = trb[3];
    if ((control & 1u) != x->event_cycle) return 0;
    event->parameter = (uint64_t)trb[0] | ((uint64_t)trb[1] << 32);
    event->status = trb[2];
    event->control = control;
    event->type = (control >> 10) & 0x3f;
    event->code = (event->status >> 24) & 0xff;

    x->event_index++;
    if (x->event_index == XHCI_EVENT_TRBS) {
        x->event_index = 0;
        x->event_cycle ^= 1;
    }
    /* EHB (bit 3) clears the Event Handler Busy flag as the pointer advances. */
    xhci_wr64(x->ir0 + ERDP,
              dma_address(x, x->event + x->event_index * XHCI_TRB_SIZE) | (1u << 3));
    x->stats.events++;
    x->stats.last_completion = event->code;
    if (event->type == TRB_PORT_STATUS_CHANGE) {
        x->stats.port_changes++;
        x->stats.last_port = (uint32_t)((event->parameter >> 24) & 0xff);
    }
    return 1;
}

/* Waiting for one specific completion must not throw away the others: a bulk
 * transfer can finish while a command is outstanding. Unmatched events go to a
 * small cache that the next waiter checks before it polls. */
static void defer(struct xhci *x, const struct xhci_event *event)
{
    if (x->deferred_count < XHCI_DEFERRED) {
        x->deferred[x->deferred_count++] = *event;
        return;
    }
    for (uint32_t n = 1; n < XHCI_DEFERRED; n++) x->deferred[n - 1] = x->deferred[n];
    x->deferred[XHCI_DEFERRED - 1] = *event;
}

static int take_deferred(struct xhci *x, uint32_t type, uint64_t trb, struct xhci_event *out)
{
    for (uint32_t n = 0; n < x->deferred_count; n++) {
        if (x->deferred[n].type != type || x->deferred[n].parameter != trb) continue;
        *out = x->deferred[n];
        for (uint32_t k = n + 1; k < x->deferred_count; k++) x->deferred[k - 1] = x->deferred[k];
        x->deferred_count--;
        return 1;
    }
    return 0;
}

/* A ring slot written again makes any cached event naming it stale: whoever
 * waited for the old TRB there gave up on it (a timed-out or abandoned
 * transfer, or a send started without waiting), and matching the new TRB
 * against that event would report a completion that has not happened. Every
 * ring_push is followed by this, before the doorbell. */
static void forget(struct xhci *x, const uint8_t *slot)
{
    uint64_t trb = dma_address(x, slot);
    uint32_t kept = 0;
    for (uint32_t n = 0; n < x->deferred_count; n++) {
        const struct xhci_event *e = &x->deferred[n];
        if (e->parameter == trb &&
            (e->type == TRB_TRANSFER_EVENT || e->type == TRB_COMMAND_COMPLETION)) continue;
        x->deferred[kept++] = *e;
    }
    x->deferred_count = kept;
}

/* Wait for the event that belongs to `trb`. 0 = it never arrived. */
static int await_event(struct xhci *x, uint32_t type, uint64_t trb,
                       struct xhci_event *out, uint32_t timeout_ms)
{
    if (take_deferred(x, type, trb, out)) return 1;
    uint64_t deadline = xhci_now_us() + (uint64_t)timeout_ms * 1000;
    struct xhci_event event;
    do {
        while (xhci_poll(x, &event)) {
            if (event.type == type && event.parameter == trb) {
                *out = event;
                return 1;
            }
            defer(x, &event);
        }
        // A zero-timeout reap is a poll. BOT supplies its own deadline and
        // pacing, including for short command and status transactions.
        if (!timeout_ms) break;
        xhci_delay_us(50);
    } while (xhci_now_us() < deadline);
    return 0;
}

static int command(struct xhci *x, uint64_t parameter, uint32_t control,
                   struct xhci_event *out, uint32_t timeout_ms)
{
    uint8_t *slot = ring_push(x, &x->cmd, parameter, 0, control);
    forget(x, slot);
    barrier();
    xhci_wr32(x->db, 0);
    x->stats.commands++;
    if (!await_event(x, TRB_COMMAND_COMPLETION, dma_address(x, slot), out, timeout_ms)) {
        x->stats.command_failures++;
        return -1;
    }
    if (out->code != XHCI_SUCCESS) {
        x->stats.command_failures++;
        return -2;
    }
    return 0;
}

static int wait_bits(struct xhci *x, uint32_t offset, uint32_t mask, uint32_t want,
                     uint32_t timeout_ms)
{
    uint64_t deadline = xhci_now_us() + (uint64_t)timeout_ms * 1000;
    do {
        if ((xhci_rd32(x->op + offset) & mask) == want) return 0;
        xhci_delay_us(100);
    } while (xhci_now_us() < deadline);
    return -1;
}

int xhci_running(struct xhci *x)
{
    if (!x->base || !x->op) return 0;
    return !(xhci_rd32(x->op + USBSTS) & STS_HCH);
}

void xhci_stop(struct xhci *x)
{
    if (!(xhci_rd32(x->op + USBSTS) & STS_HCH)) {
        xhci_wr32(x->op + USBCMD, xhci_rd32(x->op + USBCMD) & ~CMD_RS);
        wait_bits(x, USBSTS, STS_HCH, STS_HCH, 2000);
    }
}

int xhci_init(struct xhci *x, uintptr_t base, uint8_t *dma, uint64_t dma_bus_base, uint64_t dma_size)
{
    memset(x, 0, sizeof(*x));
    x->base = base;
    x->dma = dma;
    x->dma_bus_base = dma_bus_base;
    x->dma_size = dma_size;

    uint32_t cap = xhci_rd32(base);
    x->caplength = cap & 0xff;
    x->hciversion = (cap >> 16) & 0xffff;
    uint32_t hcs1 = xhci_rd32(base + 0x04);
    uint32_t hcs2 = xhci_rd32(base + 0x08);
    uint32_t hcc1 = xhci_rd32(base + 0x10);
    x->op = base + x->caplength;
    x->runtime = base + (xhci_rd32(base + 0x18) & ~0x1fu);
    x->db = base + (xhci_rd32(base + 0x14) & ~0x3u);
    x->ir0 = x->runtime + 0x20;
    x->max_slots = hcs1 & 0xff;
    x->max_ports = (hcs1 >> 24) & 0xff;
    x->context_size = (hcc1 >> 2) & 1 ? 64 : 32;
    x->ac64 = hcc1 & 1;
    x->scratchpads = (((hcs2 >> 21) & 0x1f) << 5) | ((hcs2 >> 27) & 0x1f);
    if (x->caplength < 0x20 || !x->max_slots || !x->max_ports ||
        x->runtime - base > 0x7fc0 || x->db - base + 4 * x->max_slots > 0x7ffc ||
        x->op - base + PORTSC(x->max_ports) > 0x7ffc || !dma || !dma_size ||
        (dma_bus_base & 4095u) || dma_bus_base > UINT64_MAX - dma_size ||
        (!x->ac64 && dma_bus_base + dma_size > UINT64_C(0x100000000))) return -1;
    x->stats.init_step = 1;

    xhci_stop(x);
    if (xhci_running(x)) return -1;
    xhci_wr32(x->op + USBCMD, CMD_HCRST);
    if (wait_bits(x, USBCMD, CMD_HCRST, 0, 2000)) return -2;
    if (wait_bits(x, USBSTS, STS_CNR, 0, 2000)) return -3;
    if (!(xhci_rd32(x->op + PAGESIZE) & 1u)) return -3;
    x->page_size = 4096;
    x->stats.init_step = 2;

    /* The reset cleared the controller's view of memory, so the arena starts
     * over too and every structure below is freshly zeroed. */
    x->dma_used = 0;
    x->dcbaa = (uint64_t *)xhci_alloc(x, (x->max_slots + 1) * 8, 64);
    uint8_t *cmd_ring = xhci_alloc(x, XHCI_CMD_TRBS * XHCI_TRB_SIZE, 64);
    x->event = xhci_alloc(x, XHCI_EVENT_TRBS * XHCI_TRB_SIZE, 64);
    x->erst = xhci_alloc(x, 16, 64);
    if (!x->dcbaa || !cmd_ring || !x->event || !x->erst) return -4;

    if (x->scratchpads) {
        x->scratch_array = xhci_alloc(x, x->scratchpads * 8, 64);
        if (!x->scratch_array) return -4;
        for (uint32_t n = 0; n < x->scratchpads; n++) {
            uint8_t *page = xhci_alloc(x, x->page_size, x->page_size);
            if (!page) return -4;
            ((uint64_t *)x->scratch_array)[n] = dma_address(x, page);
        }
        x->dcbaa[0] = dma_address(x, x->scratch_array);
    }

    ring_init(x, &x->cmd, cmd_ring, XHCI_CMD_TRBS);
    x->event_index = 0;
    x->event_cycle = 1;
    x->deferred_count = 0;

    /* ERST entry: segment base, then the segment size in TRBs. */
    ((volatile uint64_t *)x->erst)[0] = dma_address(x, x->event);
    ((volatile uint32_t *)x->erst)[2] = XHCI_EVENT_TRBS;
    ((volatile uint32_t *)x->erst)[3] = 0;
    barrier();

    xhci_wr64(x->op + DCBAAP, dma_address(x, x->dcbaa));
    xhci_wr32(x->op + CONFIG, x->max_slots);
    xhci_wr64(x->op + CRCR, dma_address(x, x->cmd.base) | 1u);

    /* ERSTSZ and ERDP before ERSTBA: writing ERSTBA is what makes the
     * controller load the table. */
    xhci_wr32(x->ir0 + ERSTSZ, 1);
    xhci_wr64(x->ir0 + ERDP, dma_address(x, x->event));
    xhci_wr64(x->ir0 + ERSTBA, dma_address(x, x->erst));
    xhci_wr32(x->ir0 + IMOD, 0);
    barrier();
    x->stats.init_step = 3;

    xhci_wr32(x->op + USBCMD, xhci_rd32(x->op + USBCMD) | CMD_RS);
    if (wait_bits(x, USBSTS, STS_HCH, 0, 2000)) return -5;
    x->stats.init_step = 4;
    return 0;
}

uint32_t xhci_portsc(struct xhci *x, uint32_t port)
{
    return xhci_rd32(x->op + PORTSC(port));
}

static void portsc_write(struct xhci *x, uint32_t port, uint32_t bits)
{
    xhci_wr32(x->op + PORTSC(port), (xhci_portsc(x, port) & PORTSC_RW) | bits);
}

/* Connected and usable as it is, on the fast lanes. */
static int superspeed_up(struct xhci *x, uint32_t port)
{
    const uint32_t status = xhci_portsc(x, port);
    return (status & (P_CCS | P_PED)) == (P_CCS | P_PED) && ((status >> 10) & 15) >= 4;
}

/* yield: given up as soon as another port has a SuperSpeed link (xhci_wait_port). */
static int reset_port_or(struct xhci *x, uint32_t port, uint32_t reset, uint32_t complete, int yield)
{
    portsc_write(x, port, PORTSC_CHANGE);
    portsc_write(x, port, reset);
    const uint64_t deadline = xhci_now_us() + 1500000;
    while (xhci_now_us() < deadline) {
        const uint32_t status = xhci_portsc(x, port);
        const uint32_t ready = complete | P_CCS | P_PED;
        if ((status & (reset | ready)) == ready) return 1;
        for (uint32_t n = 1; yield && n <= x->max_ports; n++)
            if (n != port && superspeed_up(x, n)) return 0;
        xhci_delay_us(1000);
    }
    return 0;
}

static int reset_port(struct xhci *x, uint32_t port, uint32_t reset, uint32_t complete)
{
    return reset_port_or(x, port, reset, complete, 0);
}

/* Bit n: link state n was seen on that root port during the last wait (5 RxDetect: no receiver found; 7 Polling: one found, training;
 * 10 compliance: training gave up; 0 U0: link). Tells a cable without the fast wires from lanes that do not train. */
uint16_t xhci_link_seen[4];
struct xhci_link_event xhci_link_events[XHCI_LINK_EVENTS];
uint32_t xhci_link_event_count;
void (*xhci_wait_second)(uint32_t left);

/* What of a port's status tells a change: connected, enabled, link state, speed. */
#define P_TELLS (P_CCS | P_PED | (15u << 5) | (15u << 10))
#define NEVER (~(uint64_t)0)

uint32_t xhci_wait_superspeed(struct xhci *x, uint32_t timeout_ms)
{
    for (uint32_t n = 0; n < 4; n++) xhci_link_seen[n] = 0;
    xhci_link_event_count = 0;
    const uint64_t start = xhci_now_us(), length = (uint64_t)timeout_ms * 1000;
    struct xhci_event event;
    int nudged = 0;
    uint32_t last[4] = {0, 0, 0, 0}, second = 0;
    /* A device that arrives during the wait and comes up on USB 2 gets its USB 2 reset a second and a half later. */
    uint64_t reset_at[4] = {NEVER, NEVER, NEVER, NEVER};
    for (uint32_t n = 1; n <= x->max_ports; n++) {
        if (!(xhci_portsc(x, n) & P_PP)) portsc_write(x, n, P_PP);
        if (n <= 4) last[n - 1] = xhci_portsc(x, n) & P_TELLS;
    }
    for (;;) {
        while (xhci_poll(x, &event)) defer(x, &event);
        const uint64_t passed = xhci_now_us() - start;
        for (uint32_t n = 1; n <= x->max_ports; n++) {
            const uint32_t status = xhci_portsc(x, n);
            if (n <= 4) {
                xhci_link_seen[n - 1] |= (uint16_t)(1u << ((status >> 5) & 15));
                if ((status & P_TELLS) != last[n - 1]) {
                    if (xhci_link_event_count < XHCI_LINK_EVENTS) {
                        struct xhci_link_event *e = &xhci_link_events[xhci_link_event_count];
                        e->ms = (uint32_t)(passed / 1000), e->port = n, e->status = status;
                    }
                    xhci_link_event_count++;
                    if ((status & P_CCS) && !(last[n - 1] & P_CCS)) reset_at[n - 1] = passed + 1500000;
                    if (!(status & P_CCS)) reset_at[n - 1] = NEVER;
                    last[n - 1] = status & P_TELLS;
                }
            }
            if (((status >> 10) & 15) >= 4 && (status & P_CCS) && (status & P_PED)) return n;
        }
        if (passed >= length) return 0;
        if (xhci_wait_second && passed / 1000000 >= second) {
            second = (uint32_t)(passed / 1000000) + 1;
            xhci_wait_second((uint32_t)((length - passed) / 1000000));
        }
        if (!nudged && passed >= length / 3) {
            nudged = 1;
            for (uint32_t n = 1; n <= x->max_ports; n++) {
                const uint32_t status = xhci_portsc(x, n), speed = (status >> 10) & 15, link = (status >> 5) & 15;
                if ((status & P_CCS) && speed && speed < 4) reset_port(x, n, P_PR, P_PRC);
                else if (link == 6 || link == 10) portsc_write(x, n, P_WPR);     /* SS.Inactive, compliance mode */
            }
        }
        for (uint32_t n = 1; n <= x->max_ports && n <= 4; n++) {
            if (passed < reset_at[n - 1]) continue;
            reset_at[n - 1] = NEVER;
            const uint32_t status = xhci_portsc(x, n), speed = (status >> 10) & 15;
            if ((status & P_CCS) && speed && speed < 4) reset_port(x, n, P_PR, P_PRC);
        }
        xhci_delay_us(1000);
    }
}

uint32_t xhci_wait_port(struct xhci *x, uint32_t timeout_ms)
{
    uint64_t deadline = xhci_now_us() + (uint64_t)timeout_ms * 1000;
    struct xhci_event event;
    uint32_t port = 0;
    for (uint32_t n = 1; n <= x->max_ports; n++) {
        if (!(xhci_portsc(x, n) & P_PP)) portsc_write(x, n, P_PP);
    }
    /* 2026-12-29: a disk is on the slow port first and moves to the fast one while its lanes train. In four of the 47 starts read back
     * from the D500 (19, 28, 32, 33) the slow port was taken in between, its reset waited 1.5 s for a disk that had gone, and the start
     * was given up with the link up on port 2 (ports 0x2202a0 0x2a1203); a second start of the controller found it. So a reset that
     * fails is no end now: the ports are looked at again until the time is up, and a reset is left as soon as the fast port is there. */
    for (;;) {
        port = 0;
        while (xhci_poll(x, &event)) defer(x, &event);
        for (uint32_t n = 1; n <= x->max_ports; n++) {
            if (!(xhci_portsc(x, n) & P_CCS)) continue;
            if (!port) port = n;
            if (superspeed_up(x, n)) {
                port = n;
                break;
            }
        }
        if (port) {
            const uint32_t status = xhci_portsc(x, port);
            const int superspeed = ((status >> 10) & 15) >= 4;
            /* Snapintosh's right-port path can address a SuperSpeed link in U0
             * immediately after HCRST. An extra hot reset can drop that link. */
            const int ready = superspeed && (status & P_PED) && !(status & (15u << 5));
            if (ready || reset_port_or(x, port, P_PR, P_PRC, !superspeed) ||
                ((superspeed || port >= 2) && reset_port(x, port, P_WPR, P_WRC))) {
                portsc_write(x, port, PORTSC_CHANGE);
                while (xhci_poll(x, &event)) defer(x, &event);
                if (xhci_portsc(x, port) & P_PED) {
                    if (!ready) xhci_delay_us(50 * 1000);
                    return port;
                }
            }
        }
        if (xhci_now_us() >= deadline) return 0;
        xhci_delay_us(1000);
    }
}

/* Surface: a SuperSpeed link put to rest (U3) and back (U0), for a sleep of the system. xHCI 4.15: the endpoints are stopped first, told that it
 * is for a suspend; ringing an endpoint's bell starts it again where it was. Nothing may be on its way to the device or from it. */
static uint32_t link_state(struct xhci *x, uint32_t port) { return (xhci_portsc(x, port) >> 5) & 15; }
static int link_to(struct xhci *x, uint32_t port, uint32_t state, uint32_t timeout_ms)
{
    xhci_wr32(x->op + PORTSC(port), (xhci_portsc(x, port) & PORTSC_RW & ~(15u << 5)) | state << 5 | P_LWS);
    const uint64_t deadline = xhci_now_us() + (uint64_t)timeout_ms * 1000;
    while (link_state(x, port) != state) {
        if (xhci_now_us() >= deadline) return -1;
        xhci_delay_us(100);
    }
    portsc_write(x, port, P_PLC);
    return 0;
}

int xhci_link_rest(struct xhci *x, struct xhci_device *d, const uint32_t *dci, uint32_t count)
{
    struct xhci_event event;
    if (!superspeed_up(x, d->port) || link_state(x, d->port) > 2) return -1;       /* U0 to U2 */
    /* An endpoint that has not run since the last rest is stopped still, and the controller says so (19, context state error): that is
     * what is wanted. Build 9366261: the first rest of a start went well, and every later one ended here, "left on (-2)": nothing had
     * used the control endpoint in between. */
    for (uint32_t n = 0; n < count; n++) {
        const int r = command(x, 0, (TRB_STOP_ENDPOINT << 10) | (1u << 23) | (dci[n] << 16) | (d->slot << 24), &event, 500);
        if (r && !(r == -2 && event.code == 19)) return -2;
    }
    return link_to(x, d->port, 3, 500) ? -3 : 0;
}

int xhci_link_wake(struct xhci *x, struct xhci_device *d)
{
    struct xhci_event event;
    if (link_state(x, d->port) && link_to(x, d->port, 0, 1000)) return -1;
    while (xhci_poll(x, &event)) defer(x, &event);
    return superspeed_up(x, d->port) ? 0 : -2;
}

/* Input contexts are shifted by one: the input control context sits at 0, so
 * the slot context is at 1 and endpoint DCI n is at n + 1. */
static uint8_t *input_slot(struct xhci *x, struct xhci_device *d, uint32_t dci)
{
    return d->input_context + x->context_size * (dci + 1);
}

int xhci_address_device(struct xhci *x, struct xhci_device *d, uint32_t port)
{
    return xhci_address_child(x, d, port, (xhci_portsc(x, port) >> 10) & 0xf, 0, 0, 0);
}

int xhci_reset_usb2_port(struct xhci *x, uint32_t port)
{
    struct xhci_event event;
    if (!reset_port(x, port, P_PR, P_PRC)) return 0;
    portsc_write(x, port, PORTSC_CHANGE);
    while (xhci_poll(x, &event)) defer(x, &event);
    xhci_delay_us(50 * 1000);
    return (xhci_portsc(x, port) & (P_CCS | P_PED)) == (P_CCS | P_PED);
}

int xhci_set_packet0(struct xhci *x, struct xhci_device *d, uint32_t packet)
{
    struct xhci_event event;
    if (packet == d->packet0) return 0;
    memset(d->input_context, 0, x->context_size * 33);
    volatile uint32_t *control = (volatile uint32_t *)d->input_context;
    control[1] = 0x2;                          /* A1: EP0 */
    volatile uint32_t *endpoint = (volatile uint32_t *)input_slot(x, d, 1);
    const volatile uint32_t *now = (const volatile uint32_t *)(d->device_context + x->context_size);
    for (unsigned n = 0; n < 5; n++) endpoint[n] = now[n];
    endpoint[1] = (endpoint[1] & 0xffffu) | (packet << 16);
    barrier();
    if (command(x, dma_address(x, d->input_context),
                (TRB_EVALUATE_CONTEXT << 10) | (d->slot << 24), &event, 1000)) return -1;
    d->packet0 = packet;
    return 0;
}

int xhci_address_child(struct xhci *x, struct xhci_device *d, uint32_t port, uint32_t speed,
                       uint32_t route, uint32_t tt_slot, uint32_t tt_port)
{
    struct xhci_event event;
    memset(d, 0, sizeof(*d));
    d->port = port;
    d->speed = speed;
    d->route = route;
    d->tt_slot = tt_slot;
    d->tt_port = tt_port;

    if (command(x, 0, TRB_ENABLE_SLOT << 10, &event, 1000)) return -1;
    d->slot = (event.control >> 24) & 0xff;
    if (!d->slot || d->slot > x->max_slots) return -2;

    d->device_context = xhci_alloc(x, x->context_size * 32, 64);
    d->input_context = xhci_alloc(x, x->context_size * 33, 64);
    uint8_t *ep0 = xhci_alloc(x, XHCI_EP_TRBS * XHCI_TRB_SIZE, 64);
    if (!d->device_context || !d->input_context || !ep0) return -3;
    ring_init(x, &d->ep[1], ep0, XHCI_EP_TRBS);

    /* Low and full speed devices report their real EP0 size in the descriptor;
     * 8 is the only size guaranteed to work before that is known. */
    d->packet0 = d->speed == 4 || d->speed == 5 ? 512 : (d->speed == 3 ? 64 : 8);

    volatile uint32_t *control = (volatile uint32_t *)d->input_context;
    control[0] = 0;
    control[1] = 0x3;                          /* A0: slot context, A1: EP0 */

    volatile uint32_t *slot = (volatile uint32_t *)input_slot(x, d, 0);
    slot[0] = (route & 0xfffff) | ((d->speed & 0xf) << 20) | (1u << 27);   /* route, speed, one context entry */
    slot[1] = (port & 0xff) << 16;                     /* root hub port number */
    slot[2] = (tt_slot & 0xff) | ((tt_port & 0xff) << 8);
    slot[3] = 0;

    volatile uint32_t *endpoint = (volatile uint32_t *)input_slot(x, d, 1);
    endpoint[0] = 0;
    endpoint[1] = (3u << 1) | (4u << 3) | (d->packet0 << 16);   /* CErr 3, control */
    endpoint[2] = (uint32_t)dma_address(x, d->ep[1].base) | 1u;      /* dequeue + DCS */
    endpoint[3] = (uint32_t)(dma_address(x, d->ep[1].base) >> 32);
    endpoint[4] = 8;                                            /* average TRB length */
    barrier();

    x->dcbaa[d->slot] = dma_address(x, d->device_context);
    barrier();

    if (command(x, dma_address(x, d->input_context),
                (TRB_ADDRESS_DEVICE << 10) | (d->slot << 24), &event, 2000)) {
        command(x, 0, (TRB_DISABLE_SLOT << 10) | (d->slot << 24), &event, 1000);
        d->slot = 0;
        return -4;
    }
    return 0;
}

int xhci_configure_endpoints(struct xhci *x, struct xhci_device *d, const uint32_t *dci,
                             const uint32_t *type, const uint32_t *packet, const uint32_t *burst, uint32_t count)
{
    struct xhci_event event;
    uint32_t add = 1;               /* A0: the slot context changes too */
    uint32_t highest = 1;

    memset(d->input_context, 0, x->context_size * 33);
    for (uint32_t n = 0; n < count; n++) {
        if (dci[n] >= XHCI_MAX_DCI) return -1;
        add |= 1u << dci[n];
        if (dci[n] > highest) highest = dci[n];
        uint8_t *ring = xhci_alloc(x, XHCI_EP_TRBS * XHCI_TRB_SIZE, 64);
        if (!ring) return -2;
        ring_init(x, &d->ep[dci[n]], ring, XHCI_EP_TRBS);
        d->pending[dci[n]] = 0;
        d->packet[dci[n]] = packet[n];

        volatile uint32_t *endpoint = (volatile uint32_t *)input_slot(x, d, dci[n]);
        endpoint[0] = (d->interval[dci[n]] & 0xffu) << 16;
        endpoint[1] = (3u << 1) | (type[n] << 3) | ((burst[n] & 15u) << 8) | (packet[n] << 16);
        endpoint[2] = (uint32_t)dma_address(x, ring) | 1u;
        endpoint[3] = (uint32_t)(dma_address(x, ring) >> 32);
        endpoint[4] = packet[n];
        /* A periodic endpoint also states the most it moves in one service interval. */
        if (type[n] == EP_INTERRUPT_IN) endpoint[4] |= (packet[n] * ((burst[n] & 15u) + 1)) << 16;
    }

    volatile uint32_t *control = (volatile uint32_t *)d->input_context;
    control[0] = 0;
    control[1] = add;

    /* Carry the addressed slot context forward, raising Context Entries. */
    memcpy(input_slot(x, d, 0), d->device_context, 32);
    volatile uint32_t *slot = (volatile uint32_t *)input_slot(x, d, 0);
    slot[0] = (slot[0] & 0x07ffffffu) | (highest << 27);
    if (d->hub_ports) {
        slot[0] |= 1u << 26;
        slot[1] = (slot[1] & 0x00ffffffu) | (d->hub_ports << 24);
        slot[2] = (slot[2] & ~(3u << 16)) | ((d->hub_think & 3u) << 16);
    }
    barrier();

    return command(x, dma_address(x, d->input_context),
                   (TRB_CONFIGURE_ENDPOINT << 10) | (d->slot << 24), &event, 2000);
}

/* A stall halts the endpoint until it is reset, and the controller then starts at the ring's next free slot. EP0 stalls for
 * every optional request a device does not know (SET_IDLE, a string), so the next control transfer needs this. */
static void recover_control(struct xhci *x, struct xhci_device *d)
{
    struct xhci_event event;
    if (command(x, 0, (TRB_RESET_ENDPOINT << 10) | (1u << 16) | (d->slot << 24), &event, 500)) return;
    command(x, (dma_address(x, d->ep[1].base) + d->ep[1].index * XHCI_TRB_SIZE) | d->ep[1].cycle,
            (TRB_SET_TR_DEQUEUE << 10) | (1u << 16) | (d->slot << 24), &event, 500);
}

int xhci_control(struct xhci *x, struct xhci_device *d, uint32_t request_type,
                 uint32_t request, uint32_t value, uint32_t index,
                 uint8_t *buffer, uint32_t length, uint32_t timeout_ms)
{
    struct xhci_event event;
    uint32_t incoming = request_type & 0x80;
    uint32_t trt = length ? (incoming ? 3 : 2) : 0;
    uint64_t setup = (uint64_t)(request_type & 0xff) | ((uint64_t)(request & 0xff) << 8) |
                     ((uint64_t)(value & 0xffff) << 16) | ((uint64_t)(index & 0xffff) << 32) |
                     ((uint64_t)(length & 0xffff) << 48);

    forget(x, ring_push(x, &d->ep[1], setup, 8, (TRB_SETUP << 10) | (trt << 16) | (1u << 6)));
    if (length)
        forget(x, ring_push(x, &d->ep[1], dma_address(x, buffer), length,
                            (TRB_DATA << 10) | (incoming ? (1u << 16) : 0)));
    uint8_t *last = ring_push(x, &d->ep[1], 0, 0,
                              (TRB_STATUS << 10) | (incoming ? 0 : (1u << 16)) | (1u << 5));
    forget(x, last);
    barrier();
    xhci_wr32(x->db + 4 * d->slot, 1);
    x->stats.transfers++;

    if (!await_event(x, TRB_TRANSFER_EVENT, dma_address(x, last), &event, timeout_ms)) {
        x->stats.transfer_failures++;
        return -1;
    }
    if (event.code != XHCI_SUCCESS && event.code != XHCI_SHORT_PACKET) {
        x->stats.transfer_failures++;
        if (event.code == 6) x->stats.stalls++;
        const int result = -2 - (int)event.code;
        recover_control(x, d);
        return result;
    }
    return (int)(length - (event.status & 0xffffff));
}

/* How much of a transfer that begins at bus address `at` one TRB may carry. */
static uint32_t piece_of(uint64_t at, uint32_t left)
{
    const uint32_t room = 0x10000u - (uint32_t)(at & 0xffffu);
    return left < room ? left : room;
}

/* The ring slot `step` TRBs after `first`; the Link TRB in the last slot is not one of them. */
static uint8_t *ring_slot(const struct xhci_ring *ring, uint32_t first, uint32_t step)
{
    return ring->base + (first + step) % (ring->count - 1) * XHCI_TRB_SIZE;
}

int xhci_post(struct xhci *x, struct xhci_device *d, uint32_t dci,
              uint8_t *buffer, uint32_t length)
{
    if (dci >= XHCI_MAX_DCI || !d->ep[dci].base) return -1;
    if (d->pending[dci]) return 0;      /* one outstanding transfer per endpoint */
    struct xhci_ring *ring = &d->ep[dci];
    const uint64_t data = dma_address(x, buffer);
    uint32_t pieces = 1;
    for (uint32_t done = piece_of(data, length); done < length; done += piece_of(data + done, length - done)) ++pieces;
    d->pieces[dci] = pieces;
    if (pieces == 1) {
        uint8_t *slot = ring_push(x, ring, data, length,
                                  (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));  /* IOC, ISP */
        forget(x, slot);
        barrier();
        xhci_wr32(x->db + 4 * d->slot, dci);
        d->pending[dci] = dma_address(x, slot);
        x->stats.transfers++;
        return 1;
    }
    /* One transfer descriptor of chained TRBs. Every TRB but the last has the chain bit, and so has the Link TRB when the chain runs
     * across it; only the last asks for an event when all went well, every one for an event if the device sent less. The first TRB
     * is given to the controller last: until then its cycle bit says it is not there, so no part of the chain can be taken alone. */
    if (pieces >= ring->count - 1) return -1;
    const uint32_t first = ring->index, cycle = ring->cycle;
    const uint32_t packet = d->packet[dci] ? d->packet[dci] : 512u;
    d->first[dci] = first;
    d->data[dci] = data;
    uint8_t *slot = ring->base;
    for (uint32_t n = 0, done = 0; n < pieces; ++n) {
        const uint32_t part = piece_of(data + done, length - done);
        const uint32_t more = n + 1 < pieces;
        slot = ring->base + ring->index * XHCI_TRB_SIZE;
        const uint32_t control = (TRB_NORMAL << 10) | (1u << 2) | (more ? 1u << 4 : 1u << 5);
        /* The packets of the transfer still to come after this TRB (the specification's TD Size, 4.11.2.4; 31 stands for more). */
        uint32_t after = more ? (length + packet - 1) / packet - (done + part) / packet : 0;
        if (after > 31) after = 31;
        write_trb(slot, data + done, part | after << 17, control | (n ? ring->cycle : cycle ^ 1u));
        forget(x, slot);
        ring->index++;
        if (ring->index == ring->count - 1) {
            write_trb(ring->base + (ring->count - 1) * XHCI_TRB_SIZE, dma_address(x, ring->base), 0,
                      (TRB_LINK << 10) | (1u << 1) | (more ? 1u << 4 : 0u) | ring->cycle);
            ring->index = 0;
            ring->cycle ^= 1;
        }
        done += part;
    }
    volatile uint32_t *word = (volatile uint32_t *)(ring->base + first * XHCI_TRB_SIZE);
    barrier();
    word[3] = (word[3] & ~1u) | cycle;
    barrier();
    xhci_wr32(x->db + 4 * d->slot, dci);
    d->pending[dci] = dma_address(x, slot);
    x->stats.transfers++;
    return 1;
}

/* A chained transfer whose last TRB has not reported: did an earlier one? The controller reports there when the device sent less than
 * that TRB holds, or failed; it is then done with the whole transfer. 0: no. Else *moved is the bytes that came, or -1. */
static int reap_early(struct xhci *x, struct xhci_device *d, uint32_t dci, uint32_t length, int *moved)
{
    const struct xhci_ring *ring = &d->ep[dci];
    for (uint32_t n = 0, done = 0; n + 1 < d->pieces[dci]; ++n) {
        const uint32_t part = piece_of(d->data[dci] + done, length - done);
        struct xhci_event event;
        if (take_deferred(x, TRB_TRANSFER_EVENT, dma_address(x, ring_slot(ring, d->first[dci], n)), &event)) {
            x->stats.last_reaped = event.code;
            const uint32_t left = event.status & 0xffffff;
            if (event.code != XHCI_SHORT_PACKET || left > part) {
                x->stats.transfer_failures++;
                if (event.code == 6) x->stats.stalls++;
                *moved = -1;
            } else {
                *moved = (int)(done + part - left);
                x->stats.rx_bytes += (uint32_t)*moved;
            }
            return 1;
        }
        done += part;
    }
    return 0;
}

int xhci_reap(struct xhci *x, struct xhci_device *d, uint32_t dci, uint32_t length)
{
    if (dci >= XHCI_MAX_DCI || !d->pending[dci]) return 0;
    struct xhci_event event;
    if (!await_event(x, TRB_TRANSFER_EVENT, d->pending[dci], &event, 0)) {
        int moved = 0;
        if (d->pieces[dci] < 2 || !reap_early(x, d, dci, length, &moved)) return 0;
        /* A controller of version 1.0 or later reports at the last TRB as well; that event waits in the cache until its slot is
         * written again (forget). */
        d->pending[dci] = 0;
        return moved;
    }
    d->pending[dci] = 0;
    x->stats.last_reaped = event.code;
    if (event.code != XHCI_SUCCESS && event.code != XHCI_SHORT_PACKET) {
        x->stats.transfer_failures++;
        if (event.code == 6) x->stats.stalls++;
        return -1;
    }
    uint32_t left = event.status & 0xffffff;
    if (d->pieces[dci] > 1) {
        /* The event of the last TRB counts what was left of that TRB alone. If an earlier one came short, its own event says how
         * much arrived; it lies in the cache, since the controller wrote it first. */
        int moved = 0;
        if (reap_early(x, d, dci, length, &moved)) return moved;
    }
    if (left > length) return -1;
    uint32_t moved = length - left;
    x->stats.rx_bytes += moved;
    return (int)moved;
}

int xhci_clear_stall(struct xhci *x, struct xhci_device *d, uint32_t dci)
{
    struct xhci_event event;
    if (dci < 2 || dci >= XHCI_MAX_DCI || !d->ep[dci].base) return -1;
    if (command(x, 0, (TRB_RESET_ENDPOINT << 10) | (dci << 16) | (d->slot << 24), &event, 500)) return -2;
    if (xhci_control(x, d, 0x02, 1, 0, (dci >> 1) | (dci & 1 ? 0x80u : 0u), NULL, 0, 1000) < 0) return -3;
    return command(x, (dma_address(x, d->ep[dci].base) + d->ep[dci].index * XHCI_TRB_SIZE) | d->ep[dci].cycle,
                   (TRB_SET_TR_DEQUEUE << 10) | (dci << 16) | (d->slot << 24), &event, 500) ? -4 : 0;
}

int xhci_send(struct xhci *x, struct xhci_device *d, uint32_t dci,
              uint8_t *buffer, uint32_t length, uint32_t timeout_ms)
{
    struct xhci_event event;
    if (dci >= XHCI_MAX_DCI || !d->ep[dci].base) return -1;
    uint8_t *slot = ring_push(x, &d->ep[dci], dma_address(x, buffer), length,
                              (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    forget(x, slot);
    barrier();
    xhci_wr32(x->db + 4 * d->slot, dci);
    x->stats.transfers++;
    if (!await_event(x, TRB_TRANSFER_EVENT, dma_address(x, slot), &event, timeout_ms)) {
        x->stats.transfer_failures++;
        return -2;
    }
    if (event.code != XHCI_SUCCESS && event.code != XHCI_SHORT_PACKET) {
        x->stats.transfer_failures++;
        return -3;
    }
    x->stats.tx_bytes += length;

    /* A block that is an exact multiple of the packet size needs a zero-length
     * packet, or the far end keeps waiting for more of it. */
    if (length && (length % 512) == 0) {
        slot = ring_push(x, &d->ep[dci], 0, 0, (TRB_NORMAL << 10) | (1u << 5));
        forget(x, slot);
        barrier();
        xhci_wr32(x->db + 4 * d->slot, dci);
        if (!await_event(x, TRB_TRANSFER_EVENT, dma_address(x, slot), &event, timeout_ms))
            return -4;
    }
    return (int)length;
}

uint8_t *xhci_send_start(struct xhci *x, struct xhci_device *d, uint32_t dci,
                         uint8_t *buffer, uint32_t length)
{
    /* A whole number of packets would need the zero-length packet xhci_send
     * follows it with -- a second transfer to wait for. The caller pads. */
    if (dci >= XHCI_MAX_DCI || !d->ep[dci].base || !length || (length % 512) == 0) return NULL;
    uint8_t *slot = ring_push(x, &d->ep[dci], dma_address(x, buffer), length,
                              (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    forget(x, slot);
    barrier();
    xhci_wr32(x->db + 4 * d->slot, dci);
    x->stats.transfers++;
    return slot;
}

int xhci_sent(struct xhci *x, const uint8_t *slot)
{
    struct xhci_event event;
    uint64_t trb = dma_address(x, slot);
    int found = take_deferred(x, TRB_TRANSFER_EVENT, trb, &event);
    /* One pass over what is already on the event ring, no waiting. */
    for (uint32_t n = 0; !found && n < XHCI_EVENT_TRBS && xhci_poll(x, &event); n++) {
        if (event.type == TRB_TRANSFER_EVENT && event.parameter == trb) found = 1;
        else defer(x, &event);
    }
    if (!found) return 0;
    if (event.code != XHCI_SUCCESS && event.code != XHCI_SHORT_PACKET) {
        x->stats.transfer_failures++;
        return -1;
    }
    return 1;
}

/* A device that is already gone: only the controller's side is undone. */
void xhci_drop(struct xhci *x, struct xhci_device *d)
{
    struct xhci_event event;
    if (!d->slot) return;
    command(x, 0, (TRB_DISABLE_SLOT << 10) | (d->slot << 24), &event, 500);
    x->dcbaa[d->slot] = 0;
    d->slot = 0;
}

void xhci_release(struct xhci *x, struct xhci_device *d)
{
    struct xhci_event event;
    if (!d->slot || !d->ep[1].base) return;
    /* Unwind before letting go: a device left configured when the controller is
     * reset under it can refuse to enumerate again until it is replugged. */
    xhci_control(x, d, 0x00, 9, 0, 0, NULL, 0, 500);
    command(x, 0, (TRB_DISABLE_SLOT << 10) | (d->slot << 24), &event, 500);
    x->dcbaa[d->slot] = 0;
    d->slot = 0;
}
