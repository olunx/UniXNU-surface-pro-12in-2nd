/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See usb_hid.h. Port numbers and requests are those of USB 2.0 chapter 11 and the HID 1.11 class definition. */
#include "usb_hid.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int value, size_t n);

#define SCAN_US 500000u            /* between two looks at the ports */
#define POLL_US 2000u              /* between two looks at the reports, with a HID device present */
#define IDLE_US 100000u

#define PORT_CONNECTION 0x0001u
#define PORT_ENABLE 0x0002u
#define PORT_LOW_SPEED 0x0200u
#define PORT_HIGH_SPEED 0x0400u
#define CHANGE_RESET 0x0010u
#define SPEED_FULL 1u
#define SPEED_LOW 2u
#define SPEED_HIGH 3u

/* The DMA arena is mapped uncached: byte loads and stores only, never memcpy's wide or unaligned ones. */
static void take(uint8_t *to, const uint8_t *from, uint32_t length)
{
    const volatile uint8_t *source = from;
    for (uint32_t n = 0; n < length; n++) to[n] = source[n];
}

static uint32_t le16(const uint8_t *p)
{
    const volatile uint8_t *v = p;
    return (uint32_t)v[0] | ((uint32_t)v[1] << 8);
}

uint32_t usb_hid_input_length(const uint8_t *descriptor, uint32_t length)
{
    struct { uint32_t size, count, id; } global = {0, 0, 0}, saved[4];
    struct { uint32_t id, bits; } report[32];
    uint32_t reports = 0, depth = 0, longest = 0, identified = 0;
    for (uint32_t at = 0; at < length;) {
        const uint8_t prefix = descriptor[at++];
        if (prefix == 0xfe) {                       /* long item */
            if (at + 2 > length) break;
            at += 2u + descriptor[at];
            continue;
        }
        const uint32_t bytes = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (bytes > length - at) break;
        uint32_t value = 0;
        for (uint32_t n = 0; n < bytes; n++) value |= (uint32_t)descriptor[at + n] << (8 * n);
        at += bytes;
        switch (prefix & 0xfc) {
        case 0x74: global.size = value; break;
        case 0x94: global.count = value; break;
        case 0x84: global.id = value & 0xff; identified = 1; break;
        case 0xa4: if (depth < 4) saved[depth++] = global; break;
        case 0xb4: if (depth) global = saved[--depth]; break;
        case 0x80: {                                /* Input */
            uint32_t n = 0;
            while (n < reports && report[n].id != global.id) n++;
            if (n == reports) {
                if (reports == 32) break;
                report[reports].id = global.id;
                report[reports++].bits = 0;
            }
            if (global.size <= 256 && global.count <= USB_HID_REPORT * 8u) report[n].bits += global.size * global.count;
            break;
        }
        default: break;
        }
    }
    for (uint32_t n = 0; n < reports; n++) {
        const uint32_t bytes = (report[n].bits + 7) / 8;
        if (bytes > longest) longest = bytes;
    }
    if (!longest) return 0;
    longest += identified;
    return longest > USB_HID_REPORT ? USB_HID_REPORT : longest;
}

void usb_hid_prepare(struct usb_hid *h, uintptr_t base, uint8_t *dma, uint64_t bus, uint64_t bytes)
{
    memset(h, 0, sizeof(*h));
    h->base = base;
    h->dma = dma;
    h->bus = bus;
    h->bytes = bytes;
}

static struct usb_hid_node *new_node(struct usb_hid *h)
{
    for (uint32_t n = 0; n < USB_HID_NODES; n++) {
        if (h->node[n].used) continue;
        memset(&h->node[n], 0, sizeof(h->node[n]));
        h->node[n].used = 1;
        h->node[n].parent = USB_HID_NODES;
        return &h->node[n];
    }
    return NULL;
}

/* A device went away, and with it everything below it. */
static void drop_node(struct usb_hid *h, uint32_t index)
{
    struct usb_hid_node *node = &h->node[index];
    if (!node->used) return;
    for (uint32_t n = 0; n < USB_HID_NODES; n++)
        if (h->node[n].used && h->node[n].parent == index) drop_node(h, n);
    for (uint32_t n = 0; n < node->interfaces; n++) {
        if (node->interface[n].client) usb_hid_detach(node->interface[n].client);
        node->interface[n].client = NULL;
    }
    xhci_drop(&h->controller, &node->device);
    node->used = 0;
}

static int control_in(struct usb_hid *h, struct usb_hid_node *node, uint32_t type, uint32_t request, uint32_t value,
                      uint32_t index, uint32_t length)
{
    return xhci_control(&h->controller, &node->device, type, request, value, index, h->scratch, length, 1000);
}

static int control_out(struct usb_hid *h, struct usb_hid_node *node, uint32_t type, uint32_t request, uint32_t value,
                       uint32_t index)
{
    return xhci_control(&h->controller, &node->device, type, request, value, index, NULL, 0, 1000);
}

static void read_name(struct usb_hid *h, struct usb_hid_node *node, uint32_t index)
{
    if (!index) return;
    const volatile uint8_t *text = h->scratch;
    uint32_t out = 0;
    /* xhci_control reports the length asked for, also when the device sent less: the descriptor's own length counts. */
    if (control_in(h, node, 0x80, 6, 0x0300 | index, 0x0409, 255) < 0 || text[0] < 4 || text[1] != 3) return;
    const int got = text[0];
    for (int at = 2; at + 1 < got && out + 1 < sizeof(node->name); at += 2)
        node->name[out++] = text[at + 1] || text[at] < 0x20 || text[at] > 0x7e ? '?' : (char)text[at];
    node->name[out] = 0;
}

/* A descriptor-described hub: powered ports, looked at from the scan. */
static int start_hub(struct usb_hid *h, struct usb_hid_node *node, uint32_t configuration)
{
    if (control_out(h, node, 0x00, 9, configuration, 0) < 0) return -20;
    if (control_in(h, node, 0xa0, 6, 0x2900, 0, 9) < 7) return -21;
    uint8_t hub[7];
    take(hub, h->scratch, sizeof(hub));
    node->ports = hub[2] > 15 ? 15 : hub[2];
    if (!node->ports) return -22;
    node->device.hub_ports = node->ports;
    node->device.hub_think = (hub[3] >> 5) & 3;
    if (xhci_configure_endpoints(&h->controller, &node->device, NULL, NULL, NULL, NULL, 0)) return -23;
    for (uint32_t port = 1; port <= node->ports; port++) control_out(h, node, 0x23, 3, 8, port);   /* PORT_POWER */
    xhci_delay_us((uint64_t)hub[5] * 2000 + 100000);
    node->hub = 1;
    usb_hid_log("hub: ports, depth, slot, speed", node->ports, node->depth, node->device.slot, node->device.speed);
    return 0;
}

static uint32_t endpoint_interval(uint32_t speed, uint32_t interval)
{
    if (!interval) interval = 1;
    if (speed >= SPEED_HIGH) return (interval > 16 ? 16 : interval) - 1;
    uint32_t exponent = 3;                          /* 1 ms = 8 microframes */
    while (exponent < 10 && (2u << (exponent - 3)) <= interval) exponent++;
    return exponent;
}

static int start_hid(struct usb_hid *h, struct usb_hid_node *node, const uint8_t *config, uint32_t bytes)
{
    struct xhci *x = &h->controller;
    uint32_t dci[USB_HID_INTERFACES], type[USB_HID_INTERFACES], packet[USB_HID_INTERFACES], burst[USB_HID_INTERFACES];
    uint32_t lengths[USB_HID_INTERFACES];
    struct usb_hid_interface *now = NULL;
    uint32_t found = 0;
    for (uint32_t at = 0; at + 2 <= bytes;) {
        const uint32_t size = config[at], kind = config[at + 1];
        if (size < 2 || size > bytes - at) break;
        if (kind == 4 && size >= 9) {
            now = NULL;
            if (config[at + 5] == 3 && !config[at + 3] && found < USB_HID_INTERFACES) {
                now = &node->interface[found];
                memset(now, 0, sizeof(*now));
                now->number = config[at + 2];
                now->subclass = config[at + 6];
                now->protocol = config[at + 7];
                lengths[found] = 0;
            }
        } else if (kind == 0x21 && size >= 9 && now && config[at + 6] == 0x22) {
            lengths[found] = le16(config + at + 7);
        } else if (kind == 5 && size >= 7 && now && !now->dci && (config[at + 3] & 3) == 3 && (config[at + 2] & 0x80)) {
            const uint32_t w = le16(config + at + 4);
            now->dci = (config[at + 2] & 15u) * 2 + 1;
            now->packet = w & 0x7ff;
            if (now->dci > 2 && now->packet && now->packet <= 1024 && lengths[found]) {
                dci[found] = now->dci;
                type[found] = 7;                    /* interrupt IN */
                packet[found] = now->packet;
                burst[found] = node->device.speed == SPEED_HIGH ? (w >> 11) & 3 : 0;
                node->device.interval[now->dci] = endpoint_interval(node->device.speed, config[at + 6]);
                found++;
            }
            now = NULL;
        }
        at += size;
    }
    if (!found) return 1;                           /* nothing for us, not an error */
    if (control_out(h, node, 0x00, 9, config[5], 0) < 0) return -30;
    if (xhci_configure_endpoints(x, &node->device, dci, type, packet, burst, found)) return -31;
    node->interfaces = found;
    for (uint32_t n = 0; n < found; n++) {
        struct usb_hid_interface *i = &node->interface[n];
        if (i->subclass == 1) control_out(h, node, 0x21, 11, 1, i->number);   /* SET_PROTOCOL: report protocol */
        control_out(h, node, 0x21, 10, 0, i->number);                         /* SET_IDLE: only on change; may stall */
        const uint32_t want = lengths[n] > USB_HID_DESCRIPTOR ? USB_HID_DESCRIPTOR : lengths[n];
        const int got = control_in(h, node, 0x81, 6, 0x2200, i->number, want);
        if (got <= 0) {
            usb_hid_log("hid: no report descriptor (interface, length, result)", i->number, want, (uint32_t)-got, 0);
            continue;
        }
        i->length = usb_hid_input_length(h->scratch, (uint32_t)got);
        usb_hid_log("hid: interface, descriptor bytes, input bytes, protocol", i->number, (uint32_t)got, i->length, i->protocol);
        i->buffer = i->length ? xhci_alloc(x, i->length, 64) : NULL;
        if (!i->buffer) continue;
        i->client = usb_hid_attach(node, i, h->scratch, (uint32_t)got);
        if (i->client) xhci_post(x, &node->device, i->dci, i->buffer, i->length);
    }
    return 0;
}

/* The device answers at its default address: find out what it is. 0 = in use, 1 = of no interest, negative = failed. */
static int identify(struct usb_hid *h, struct usb_hid_node *node)
{
    struct xhci *x = &h->controller;
    int got = control_in(h, node, 0x80, 6, 0x0100, 0, 8);
    if (got < 8) return -10;
    const uint32_t packet0 = ((const volatile uint8_t *)h->scratch)[7];
    if (node->device.speed == SPEED_FULL && packet0 >= 8 && packet0 <= 64 && xhci_set_packet0(x, &node->device, packet0))
        return -11;
    got = control_in(h, node, 0x80, 6, 0x0100, 0, 18);
    if (got < 18) return -12;
    uint8_t device[18];
    take(device, h->scratch, sizeof(device));
    node->vendor = le16(device + 8);
    node->product = le16(device + 10);
    usb_hid_log("device: vendor, product, class, speed", node->vendor, node->product, device[4], node->device.speed);

    got = control_in(h, node, 0x80, 6, 0x0200, 0, 9);
    if (got < 9) return -13;
    const uint32_t total = le16(h->scratch + 2);
    if (total < 9 || total > USB_HID_DESCRIPTOR) return -14;
    got = control_in(h, node, 0x80, 6, 0x0200, 0, total);
    if (got != (int)total) return -15;
    if (device[4] == 9) return start_hub(h, node, ((const volatile uint8_t *)h->scratch)[5]);
    /* The configuration moves to the second half of the scratch space: the first half is needed for what follows. */
    uint8_t *config = h->scratch + USB_HID_DESCRIPTOR;
    for (uint32_t n = 0; n < total; n++) ((volatile uint8_t *)config)[n] = ((const volatile uint8_t *)h->scratch)[n];
    read_name(h, node, device[15]);
    return start_hid(h, node, config, total);
}

static void finish_node(struct usb_hid *h, struct usb_hid_node *node, int result, uint8_t *state)
{
    if (!result) {
        if (state) *state = 1;
        return;
    }
    usb_hid_log(result < 0 ? "device failed (step, completion)" : "device not used", result < 0 ? (uint32_t)-result : 0,
                h->controller.stats.last_completion, node->vendor, node->product);
    if (result < 0) h->errors++;
    xhci_drop(&h->controller, &node->device);
    node->used = 0;
    if (state) *state = 2;
}

static void add_root(struct usb_hid *h, uint32_t port)
{
    struct usb_hid_node *node = new_node(h);
    if (!node) return;
    h->root_port = port;
    int result = -1;
    if (xhci_reset_usb2_port(&h->controller, port) && !(result = xhci_address_device(&h->controller, &node->device, port)))
        result = identify(h, node);
    finish_node(h, node, result, NULL);
    if (result) {
        h->root_port = 0;
        h->rejected_port = port;
    }
}

static int port_status(struct usb_hid *h, struct usb_hid_node *hub, uint32_t port, uint32_t *status, uint32_t *change)
{
    if (control_in(h, hub, 0xa3, 0, 0, port, 4) < 4) return -1;
    *status = le16(h->scratch);
    *change = le16(h->scratch + 2);
    return 0;
}

static void add_child(struct usb_hid *h, uint32_t hub_index, uint32_t port)
{
    struct usb_hid_node *hub = &h->node[hub_index];
    uint32_t status = 0, change = 0;
    hub->connected[port] = 2;
    if (hub->depth >= 5) return;
    xhci_delay_us(100000);                                       /* debounce */
    if (control_out(h, hub, 0x23, 3, 4, port) < 0) return;       /* PORT_RESET */
    for (unsigned n = 0; n < 50; n++) {
        xhci_delay_us(10000);
        if (port_status(h, hub, port, &status, &change)) return;
        if (change & CHANGE_RESET) break;
    }
    control_out(h, hub, 0x23, 1, 20, port);                      /* C_PORT_RESET */
    control_out(h, hub, 0x23, 1, 16, port);                      /* C_PORT_CONNECTION */
    if (!(change & CHANGE_RESET) || !(status & PORT_ENABLE)) {
        usb_hid_log("hub port did not come up (port, status, change)", port, status, change, 0);
        h->errors++;
        return;
    }
    xhci_delay_us(20000);

    const uint32_t speed = status & PORT_LOW_SPEED ? SPEED_LOW : status & PORT_HIGH_SPEED ? SPEED_HIGH : SPEED_FULL;
    const uint32_t route = hub->device.route | (port << (4 * hub->depth));
    uint32_t tt_slot = 0, tt_port = 0;
    if (speed != SPEED_HIGH) {
        tt_slot = hub->device.speed == SPEED_HIGH ? hub->device.slot : hub->device.tt_slot;
        tt_port = hub->device.speed == SPEED_HIGH ? port : hub->device.tt_port;
    }
    struct usb_hid_node *node = new_node(h);
    if (!node) return;
    node->parent = hub_index;
    node->parent_port = port;
    node->depth = hub->depth + 1;
    int result = xhci_address_child(&h->controller, &node->device, h->root_port, speed, route, tt_slot, tt_port);
    if (!result) {
        xhci_delay_us(10000);
        result = identify(h, node);
    }
    finish_node(h, node, result, &hub->connected[port]);
}

static void stop_all(struct usb_hid *h)
{
    for (uint32_t n = 0; n < USB_HID_NODES; n++)
        if (h->node[n].used && h->node[n].parent == USB_HID_NODES) drop_node(h, n);
    h->root_port = 0;
}

static void scan(struct usb_hid *h)
{
    struct xhci *x = &h->controller;
    if (h->rejected_port && !(xhci_portsc(x, h->rejected_port) & 1u)) h->rejected_port = 0;
    if (h->root_port && !(xhci_portsc(x, h->root_port) & 1u)) {
        usb_hid_log("root port empty", h->root_port, 0, 0, 0);
        stop_all(h);
        h->running = 0;                                          /* a fresh arena for the next device */
        return;
    }
    if (!h->root_port) {
        for (uint32_t port = 1; port <= x->max_ports; port++) {
            const uint32_t status = xhci_portsc(x, port);
            /* Speeds from 4 on are SuperSpeed ports; mice and keyboards are on the USB 2 side of any hub. */
            if (!(status & 1u) || ((status >> 10) & 15) >= 4 || port == h->rejected_port) continue;
            add_root(h, port);
            break;
        }
        return;
    }
    for (uint32_t n = 0; n < USB_HID_NODES; n++) {
        if (!h->node[n].used) continue;
        if (h->node[n].failed && !h->node[n].hub && h->node[n].parent == USB_HID_NODES) {
            stop_all(h);
            h->running = 0;
            return;
        }
        if (h->node[n].failed && !h->node[n].hub) {
            const uint32_t parent = h->node[n].parent, port = h->node[n].parent_port;
            drop_node(h, n);
            h->node[parent].connected[port] = 0;                 /* tried again below if it is still there */
            continue;
        }
        if (!h->node[n].hub) continue;
        for (uint32_t port = 1; port <= h->node[n].ports; port++) {
            uint32_t status, change;
            if (port_status(h, &h->node[n], port, &status, &change)) {
                if (++h->node[n].failed >= 4) {
                    usb_hid_log("hub stopped answering (slot)", h->node[n].device.slot, 0, 0, 0);
                    stop_all(h);
                    h->running = 0;
                    return;
                }
                break;
            }
            h->node[n].failed = 0;
            const uint32_t there = status & PORT_CONNECTION;
            if (h->node[n].connected[port] && (!there || (change & PORT_CONNECTION))) {
                for (uint32_t c = 0; c < USB_HID_NODES; c++)
                    if (h->node[c].used && h->node[c].parent == n && h->node[c].parent_port == port) drop_node(h, c);
                h->node[n].connected[port] = 0;
                usb_hid_log("unplugged (port)", port, 0, 0, 0);
            }
            if (change & PORT_CONNECTION) control_out(h, &h->node[n], 0x23, 1, 16, port);
            if (there && !h->node[n].connected[port]) add_child(h, n, port);
        }
    }
}

uint32_t usb_hid_service(struct usb_hid *h)
{
    struct xhci *x = &h->controller;
    if (!h->running) {
        h->step = 1;
        h->starts++;
        h->root_port = 0;
        h->rejected_port = 0;
        if (xhci_init(x, h->base, h->dma, h->bus, h->bytes)) return 0;
        h->step = 2;
        h->scratch = xhci_alloc(x, 2 * USB_HID_DESCRIPTOR, 4096);
        if (!h->scratch) return 0;
        h->running = 1;
        h->scanned = 0;
    }
    /* The arena is not reclaimed device by device. Before it runs out, start over. */
    if (x->dma_size - x->dma_used < 64 * 1024) {
        stop_all(h);
        h->running = 0;
        return IDLE_US;
    }
    const uint64_t now = xhci_now_us();
    if (!h->scanned || now - h->scanned >= SCAN_US) {
        scan(h);
        h->scanned = xhci_now_us();
        if (!h->running) return IDLE_US;
    }
    uint32_t busy = 0;
    for (uint32_t n = 0; n < USB_HID_NODES; n++) {
        struct usb_hid_node *node = &h->node[n];
        if (!node->used || node->failed) continue;
        for (uint32_t k = 0; k < node->interfaces; k++) {
            struct usb_hid_interface *i = &node->interface[k];
            if (!i->client) continue;
            busy = 1;
            const int got = xhci_reap(x, &node->device, i->dci, i->length);
            if (got < 0) {
                usb_hid_log("input transfer failed (slot, completion)", node->device.slot, x->stats.last_completion, 0, 0);
                h->errors++;
                node->failed = 1;
                break;
            }
            if (got > 0) {
                take(h->report, i->buffer, (uint32_t)got);
                h->reports++;
                usb_hid_input(i->client, h->report, (uint32_t)got);
            }
            /* Nothing to do while the transfer is still parked. */
            xhci_post(x, &node->device, i->dci, i->buffer, i->length);
        }
    }
    return busy ? POLL_US : IDLE_US;
}

int usb_hid_set_report(struct usb_hid *h, void *client, uint32_t type, uint32_t id, const uint8_t *bytes, uint32_t length)
{
    if (!h->running || !client || !length || length > USB_HID_REPORT) return -1;
    for (uint32_t n = 0; n < USB_HID_NODES; n++) {
        struct usb_hid_node *node = &h->node[n];
        if (!node->used || node->failed) continue;
        for (uint32_t k = 0; k < node->interfaces; k++) {
            if (node->interface[k].client != client) continue;
            for (uint32_t at = 0; at < length; at++) ((volatile uint8_t *)h->scratch)[at] = bytes[at];
            return xhci_control(&h->controller, &node->device, 0x21, 9, (type << 8) | (id & 0xff), node->interface[k].number,
                                h->scratch, length, 200) < 0 ? -2 : 0;
        }
    }
    return -3;
}
