// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-5g: the Snapdragon X65 modem (PCI 17cb:0308, on the port the firmware's tables call PCI7), 30 s after the kernel.
//   1  its PCIe link is started and its identity read
//   2  then its control channel: SIM, registration and signal are asked for, nothing is changed
//   3  then a data connection, in the home network only, as an Ethernet interface that macOS configures by DHCP
//   4  when roaming, too
// surface-apn=NAME: the access point; without it the ones the modem has stored, then the network's own choice. The modem starts from its own flash
// memory; nothing is loaded into it and its power pins are only looked at (the tables' power sequence is for other boards). A SIM with a PIN has to be unlocked
// elsewhere. Neither numbers of the device or the SIM, nor names, nor addresses are logged. Polled, always awake: it costs battery.
//
// The system's sleep (round 79; written and simulated, not yet run on the device). The machine's sleep leaves this card powered and
// this thread standing where it was, so two things are done about it. The clock this file measures with leaves out the time asleep
// (the disk driver's, xhci_now_us), so no wait for the modem runs out across a sleep. And the modem is told to rest for the sleep:
// when the sleep is announced (SurfaceSleep.cpp calls surface_modem_sleep(1)) this thread takes what has come, puts the modem into
// M3 (mhi_suspend) and stands still; when the system is fully awake again (surface_modem_sleep(0)) it brings the modem back
// (mhi_resume) and goes on. It keeps its registration and its data connection through that. Resting it cannot wake the machine:
// nothing here listens for the modem while the cores are off. If it will not rest it is left awake as before; if it does not come
// back the bus is started from the beginning, as after a restart of the modem. surface-5gsleep=0 leaves the modem alone (clock only).
#include "SurfaceSwitch.h"
#include "surface_cellular.h"
#include "surface_lan.h"
#include "surface_mhi.h"
#include "surface_pcie.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" void surface_pcie_take(void);
extern "C" void surface_pcie_give(void);
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
extern "C" uint64_t xhci_now_us(void);                     // YogaUsbTransport.cpp: the counter, without the time the machine slept
extern "C" void surface_modem_sleep(int sleeping);

namespace {
constexpr struct { uint64_t base; uint32_t bytes; } kBlocks[PCIE_BLOCKS] = {
    {0x00100000, 0x1f0000}, {0x01fd5000, 0x6000}, {0x0f100000, 0x9d000}, {0x00f00000, 0x20000}, {0x01b80000, 0x3000}, {0x74000000, 0x1000},
    {0x74001000, 0x4000}, {0x74100000, 0x1000}, {0x15480000, 0x1000}};

struct Modem {
    volatile uint32_t *at[PCIE_BLOCKS], *registers;
    pcie_port port;
    pcie_window window;
    mhi bus;
    mbim control;
    lan network;
    IOBufferMemoryDescriptor *memory;                       // kept for as long as the system runs
    uint32_t answerBytes, blockBytes, waitingBytes, busy, broken, packetsIn, packetsOut;
    volatile uint64_t bytesIn, bytesOut;                    // of the packets themselves, since the start
    volatile uint32_t data, roam, ready;                    // the owner's two switches (surface_cellular_set); the packet channel runs
    volatile uint32_t sleepAsked, parked, talking;          // the system has announced its sleep; this thread stands still for it; talk() runs
    uint32_t rest, rests, held, parkedAt;                   // surface-5gsleep; sleeps met; ms stood still while awake, left out of the clock; since when
    uint16_t sequence;
    bool answerOdd, blockOdd, attached, given, rested, lost;        // lost: it did not come back from its rest
    uint8_t answer[8192], frame[2048], waiting[MHI_OUT_BYTES], block[65536];
};
Modem *gModem;

uint32_t awake() { return static_cast<uint32_t>(xhci_now_us() / 1000); }
uint32_t milliseconds() { return awake() - (gModem ? gModem->held : 0); }
int read(void *, unsigned block, uint32_t offset, uint32_t *value)
{
    uint64_t esr = 0;
    if (block >= PCIE_BLOCKS || offset + 4 > kBlocks[block].bytes) return 1;
    if (yoga_safe_mmio_rd32(gModem->at[block] + offset / 4, value, &esr)) return 0;
    IOLog("Surface 5G: block %u offset %x faulted, esr=%llx\n", block, offset, esr);
    return 1;
}
void write(void *, unsigned block, uint32_t offset, uint32_t value)
{
    uint64_t esr = 0;
    if (block >= PCIE_BLOCKS || offset + 4 > kBlocks[block].bytes) return;
    if (!yoga_safe_mmio_wr32(gModem->at[block] + offset / 4, value, &esr)) IOLog("Surface 5G: writing block %u offset %x faulted, esr=%llx\n", block, offset, esr);
    __asm__ volatile("dsb sy" ::: "memory");
}
void nap(void *, uint32_t us) { if (us >= 5000) IOSleep(us / 1000); else IODelay(us); }
void note(void *, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { IOLog("Surface 5G: %s: %x %x %x %x\n", what, a, b, c, d); }
void step(void *x, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { note(x, what, a, b, c, d); IOSleep(2200); }      // on the disk before the next one

// A packet of macOS's for the network, in a block of its own.
void toModem(void *, const uint8_t *packet, uint32_t bytes)
{
    Modem &m = *gModem;
    if (bytes + NTB_HEADER > sizeof(m.waiting)) return;
    ntb_header(m.waiting, bytes, m.sequence++);
    memcpy(m.waiting + NTB_HEADER, packet, bytes);
    m.waitingBytes = bytes + NTB_HEADER;
    ++m.packetsOut;
    m.bytesOut = m.bytesOut + bytes;
}
void toHost(void *, const uint8_t header[14], const uint8_t *packet, uint32_t bytes) { surface_cellular_give(header, packet, bytes); gModem->given = true; }
void packetIn(void *, const uint8_t *packet, uint32_t bytes) { ++gModem->packetsIn; gModem->bytesIn = gModem->bytesIn + bytes; lan_from_modem(&gModem->network, packet, bytes); }

// One buffer, or a part of something longer than a buffer: those are put together first.
bool whole(uint8_t *store, uint32_t room, uint32_t &have, bool &odd, const uint8_t *&data, uint32_t &bytes, int more)
{
    if (!more && !have && !odd) return true;
    if (have + bytes > room) odd = true;
    if (!odd) { memcpy(store + have, data, bytes); have += bytes; }
    if (more) return false;
    const bool good = !odd;
    data = store;
    bytes = have;
    have = 0;
    odd = false;
    return good;
}
void received(void *, unsigned channel, const uint8_t *data, uint32_t bytes, int more)
{
    Modem &m = *gModem;
    if (channel == MHI_CONTROL_IN) {
        if (whole(m.answer, sizeof(m.answer), m.answerBytes, m.answerOdd, data, bytes, more)) {
            if (data != m.answer) { if (bytes > sizeof(m.answer)) return; memcpy(m.answer, data, bytes); }     // read once: the modem could still write there
            mbim_message(&m.control, m.answer, bytes, milliseconds());
        }
    } else if (whole(m.block, sizeof(m.block), m.blockBytes, m.blockOdd, data, bytes, more)) {
        if (data != m.block) { if (bytes > sizeof(m.block)) return; memcpy(m.block, data, bytes); }
        if (ntb_packets(m.block, bytes, packetIn, nullptr) < 0) ++m.broken;
    }
}
void link(void *, const mbim_addresses *a)
{
    Modem &m = *gModem;
    lan_link(&m.network, nullptr);
    if (m.attached) surface_cellular_link(0);
    if (!a) { IOLog("Surface 5G: not connected\n"); return; }
    if (!m.attached) {
        const int failed = surface_cellular_attach(m.network.host);
        if (failed) { IOLog("Surface 5G: no interface (%d)\n", failed); return; }
        m.attached = true;
        memcpy(m.network.router, m.network.host, 6);
        m.network.router[5] ^= 1;
    }
    lan_link(&m.network, a);
    surface_cellular_link(1);
    (void)surface_cellular_unit();                          // marks it as costing money as soon as it has its name; the status lines try again
    IOLog("Surface 5G: connected, the interface is up\n");
}

int openWindow()
{
    Modem &m = *gModem;
    constexpr uint32_t kAlign = 0x10000;
    const uint32_t bytes = (mhi_memory_needed() + kAlign - 1) & ~(kAlign - 1);
    // Cached: this port is coherent (_CCA is one in the firmware's tables, dma-coherent in Linux).
    m.memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone), bytes + kAlign, kAlign);
    if (!m.memory || m.memory->prepare() != kIOReturnSuccess) return -20;
    IOByteCount run = 0;
    const uint64_t start = m.memory->getPhysicalSegment(0, &run, kIOMemoryMapperNone), physical = (start + kAlign - 1) & ~uint64_t(kAlign - 1);
    if (!start || run < bytes + (physical - start)) return -21;
    pcie_card card = {};
    surface_pcie_take();
    int r = pcie_card_find(&m.port, &card);                 // the link is up: this only reads it again
    if (!r) r = pcie_card_open(&m.port, &card, physical, bytes, &m.window);
    surface_pcie_give();
    const pcie_window &w = m.window;
    IOLog("Surface 5G: opened: %s (%d): registers=%llx+%x memory=%llx smmu=%x gbpa=%x\n", r ? pcie_step(r) : "yes", r, w.registers, w.bytes, w.memory, w.smmu, w.gbpa);
    if (r) return -30 - r;
    IODeviceMemory *range = IODeviceMemory::withRange(w.registers, w.bytes);
    IOMemoryMap *map = range ? range->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (range) range->release();
    if (!map) return -22;
    m.registers = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (w.msi_cap) {                                        // interrupts as writes to a page of the shared memory that nobody waits on
        const uint64_t page = w.memory + mhi_interrupt_page();
        uint32_t head = 0;
        if (read(nullptr, PCIE_CONFIG, w.msi_cap, &head)) return -23;
        const bool wide = head >> 23 & 1u;
        const uint32_t offered = head >> 17 & 7u, vectors = offered < 3 ? offered : 3;
        write(nullptr, PCIE_CONFIG, w.msi_cap + 4u, static_cast<uint32_t>(page));
        if (wide) write(nullptr, PCIE_CONFIG, w.msi_cap + 8u, static_cast<uint32_t>(page >> 32));
        write(nullptr, PCIE_CONFIG, w.msi_cap + (wide ? 12u : 8u), 0);
        write(nullptr, PCIE_CONFIG, w.msi_cap, (head & ~0x700000u) | vectors << 20 | 0x10000u);
    }
    mhi &b = m.bus;
    b.rd = [](void *, uint32_t at, uint32_t *value) { uint64_t esr = 0; return yoga_safe_mmio_rd32(gModem->registers + at / 4, value, &esr) ? 0 : 1; };
    b.wr = [](void *, uint32_t at, uint32_t value) {
        uint64_t esr = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        (void)yoga_safe_mmio_wr32(gModem->registers + at / 4, value, &esr);
    };
    b.wait_ms = [](void *, uint32_t ms) { IOSleep(ms); };
    b.say = step;
    b.barrier = [](void *) { __asm__ volatile("dsb sy" ::: "memory"); };
    b.received = received;
    b.memory = static_cast<uint8_t *>(m.memory->getBytesNoCopy()) + (physical - start);
    b.address = w.memory;
    b.bytes = bytes;
    b.window = w.bytes;
    return 0;
}

void status()
{
    const Modem &m = *gModem;
    IOLog("Surface 5G: status: SIM=%x radio=%x/%x registered=%x packet=%x session=%x signal=%u classes=%x up=%u name=%d in=%u out=%u kept=%u broken=%u busy=%u events=%u odd=%u errors=%u stage=%u state=%u dead=%u\n",
          m.control.ready, m.control.radio_hardware, m.control.radio_software, m.control.registered, m.control.packet, m.control.active, m.control.signal, m.control.classes,
          m.control.up, m.attached ? surface_cellular_unit() : -2, m.packetsIn, m.packetsOut, m.network.kept, m.broken, m.busy, m.bus.events, m.bus.odd, m.bus.errors, m.bus.stage, m.bus.state, m.bus.dead);
}

// Until the modem stops by itself.
int talk(unsigned level)
{
    Modem &m = *gModem;
    int r = mhi_open(&m.bus);
    IOLog("Surface 5G: its software runs: %s (%d): stage=%u state=%u events=%u faults=%u\n", mhi_step(r), r, m.bus.stage, m.bus.state, m.bus.events, m.bus.faults);
    if (r) return r;
    IOSleep(2200);
    r = mhi_start(&m.bus, 0);
    IOLog("Surface 5G: control channel: %s (%d) code=%x\n", mhi_step(r), r, m.bus.command_code);
    if (r) return r;
    m.control.mode = level < 3 ? MBIM_LOOK : level == 3 ? MBIM_CONNECT : MBIM_CONNECT | MBIM_ROAM;
    if (level > 2) {
        r = mhi_start(&m.bus, 1);
        IOLog("Surface 5G: packet channel: %s (%d) code=%x\n", mhi_step(r), r, m.bus.command_code);
        if (r) m.control.mode = MBIM_LOOK;
    }
    m.data = m.control.mode != MBIM_LOOK;
    m.roam = (m.control.mode & MBIM_ROAM) != 0;
    m.ready = level > 2 && m.control.mode != MBIM_LOOK;
    m.waitingBytes = m.answerBytes = m.blockBytes = 0;
    m.answerOdd = m.blockOdd = false;
    mbim_begin(&m.control);
    uint32_t ticked = 0, told = milliseconds(), active = told, reports = 0;
    m.lost = false;
    m.talking = 1;
    while (!m.bus.dead && m.bus.faults <= 4) {
        if (m.sleepAsked) {                                 // the system's sleep is announced: rest, and stand still until it is fully awake again
            if (!m.parked) {
                (void)mhi_poll(&m.bus);
                if (m.given) { m.given = false; surface_cellular_flush(); }
                const uint32_t began = awake();
                const int r = m.waitingBytes ? MHI_BUSY : mhi_suspend(&m.bus);
                m.rested = r == MHI_OK;
                m.parkedAt = awake();
                ++m.rests;
                IOLog("Surface 5G: sleep %u: %s (%d) after %u ms, state=%u\n", m.rests, r == MHI_OK ? "the modem rests" : r == MHI_BUSY ? "left awake, a packet was on its way" :
                      r == MHI_NOT_M0 ? "it would not rest and is left awake" : mhi_step(r), r, m.parkedAt - began, m.bus.state);
                m.parked = 1;
            }
            IOSleep(20);
            continue;
        }
        if (m.parked) {
            const uint32_t began = awake();
            const int r = m.rested ? mhi_resume(&m.bus) : MHI_OK;
            m.held += awake() - m.parkedAt;                 // this file's clock did not run meanwhile: nothing it waits for has run out
            m.parked = 0;
            IOLog("Surface 5G: back from sleep %u: %s (%d) after %u ms, state=%u events=%u errors=%u\n", m.rests, r ? mhi_step(r) : m.rested ? "the modem runs again" : "it was left awake",
                  r, awake() - began, m.bus.state, m.bus.events, m.bus.errors);
            if (r) { m.lost = true; break; }
        }
        const uint32_t now = milliseconds();
        if (m.ready) {                                  // the two switches, taken up on this thread
            const unsigned mode = !m.data ? MBIM_LOOK : m.roam ? MBIM_CONNECT | MBIM_ROAM : MBIM_CONNECT;
            if (mode != m.control.mode) { m.control.mode = mode; IOLog("Surface 5G: switched: data %u, when roaming %u\n", unsigned(m.data), unsigned(m.roam)); }
        }
        if (now - ticked >= 20) { ticked = now; mbim_tick(&m.control, now); }
        bool moved = mhi_poll(&m.bus) != 0;
        if (m.given) { m.given = false; surface_cellular_flush(); }
        for (unsigned n = 0; n < 64; ++n) {
            if (m.waitingBytes) {
                const int sent = mhi_send(&m.bus, MHI_DATA_OUT, m.waiting, m.waitingBytes);
                if (sent == MHI_BUSY) { ++m.busy; break; }
                m.waitingBytes = 0;
                moved = true;
            }
            const uint32_t bytes = surface_cellular_take(m.frame, sizeof(m.frame));
            if (!bytes) break;
            moved = true;
            lan_from_host(&m.network, m.frame, bytes);
        }
        if (m.given) { m.given = false; surface_cellular_flush(); }
        if (moved) active = now;
        if (now - told >= (reports < 10 ? 10000u : 60000u)) { told = now; ++reports; status(); }
        surface_cellular_sleep(m.waitingBytes || now - active < 1000 ? 500 : 5000);
    }
    m.talking = 0;
    if (m.parked) { m.held += awake() - m.parkedAt; m.parked = 0; }
    status();
    m.ready = 0;
    link(nullptr, nullptr);
    return MHI_DEAD;
}

void body(void *argument, wait_result_t)
{
    const auto level = static_cast<unsigned>(reinterpret_cast<uintptr_t>(argument));
    IOSleep(30000);
    int result = -10;
    gModem = static_cast<Modem *>(IOMallocZero(sizeof(Modem)));
    if (gModem) {
        Modem &m = *gModem;
        result = 0;
        for (unsigned n = 0; n < PCIE_BLOCKS && !result; ++n) {
            IODeviceMemory *memory = IODeviceMemory::withRange(kBlocks[n].base, kBlocks[n].bytes);
            IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;         // kept: the port stays up
            if (memory) memory->release();
            if (map) m.at[n] = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
            else result = -11;
        }
        m.port.layout = &pcie_port_modem;
        m.port.smallest = 0x1000;
        m.port.rd = read;
        m.port.wr = write;
        m.port.wait_us = nap;
        m.port.say = step;
        m.port.drive_pins = 1;
        m.control.send = [](void *, const uint8_t *message, uint32_t bytes) { return mhi_send(&gModem->bus, MHI_CONTROL_OUT, message, bytes); };
        m.control.say = note;
        m.control.link = link;
        m.network.to_host = toHost;
        m.network.to_modem = toModem;
        m.rest = surfaceSwitch("5gsleep", 1);
        // Tell the modem this host knows the 5G data classes, so that a 5G connection is called 5G and not LTE. In every start since build
        // aa133c7 and without a switch since 2026-12-31 (the lists have no room); surface-5gx=0 is without it.
        m.control.extension_wanted = surfaceSwitch("5gx", 1) == 1u;
        char name[48] = {};
        if (PE_parse_boot_arg_str("surface-apn", name, sizeof(name))) mbim_name_from(&m.control.wanted, name);
        pcie_card card = {};
        if (!result) {
            surface_pcie_take();
            const int found = pcie_card_find(&m.port, &card);
            surface_pcie_give();
            IOLog("Surface 5G: %s (%d): id=%x class=%x subsystem=%x link=%x bar=%x/%x pcie=%x msi=%x control=%x\n", pcie_step(found), found, card.id, card.class_revision,
                  card.subsystem, card.link, card.bar0, card.bar1, card.pcie_cap, card.msi_cap, card.msi_control);
            result = found ? found : card.id != 0x030817cb ? -12 : 0;
        }
        IOSleep(2200);
        if (!result && level > 1) {
            result = openWindow();
            for (unsigned attempt = 0; !result && attempt < 3; ++attempt) {
                const uint32_t rests = m.rests;
                result = talk(level);
                if (result == MHI_DEAD && m.rests != rests) attempt = 0;                    // it had worked until a sleep: that is not one of the three
                if (result == MHI_DEAD && attempt < 2) { result = 0; IOSleep(m.lost ? 2000 : 15000); }      // it restarts by itself; then from the beginning
            }
            if (result) write(nullptr, PCIE_CONFIG, 4, 2);  // whatever it does now, not in this machine's memory
        }
    }
    IOLog("Surface 5G: ended (%d)\n", result);
    thread_terminate(current_thread());
}
}  // namespace

// The owner's switches while the system runs (surface_cell_ctl.c: sysctl kern.surface_cell_data and kern.surface_cell_roaming, root only).
// what 0: mobile data on or off; 1: also when roaming. They start as the boot entry says (5g:3 home only, 5g:4 roaming too) and work only
// in a boot whose entry starts the data connection; -1 otherwise. A change is taken up within a few seconds: off lets the connection go.
extern "C" int surface_cellular_set(int what, int value)
{
    Modem *m = gModem;
    if (!m || !m->ready || what < 0 || what > 1) return -1;
    if (what == 0) m->data = value != 0; else m->roam = value != 0;
    return 0;
}

// what 0, 1: the switches. 2: 0 not registered or not known, 1 home network, 2 roaming. 3: connected. 4: signal, 0 to 31 (99 unknown).
// 5, 6: bytes received and sent since the start (the low 31 bits of megabytes would lose too much: these are whole bytes, 64 bits).
// 7: the generation of the connection, 2 to 5 (4 LTE, 5 5G); 0 not known. Without the 5G extension (5gx) the modem calls 5G LTE.
extern "C" uint64_t surface_cellular_get(int what)
{
    const Modem *m = gModem;
    if (!m) return 0;
    switch (what) {
    case 0: return m->data;
    case 1: return m->roam;
    case 2: return m->control.registered == 3 ? 1 : m->control.registered == 4 || m->control.registered == 5 ? 2 : 0;
    case 3: return m->control.up;
    case 4: return m->control.signal;
    case 5: return m->bytesIn;
    case 6: return m->bytesOut;
    case 7: return m->ready ? mbim_generation(&m->control) : 0;
    default: return 0;
    }
}

// The networks around and the owner's choice among them (surface_cell_ctl.c; round 80: when the automatic choice does not connect, the
// owner looks for networks and picks one by hand in the menu bar tool). Like the switches, only in a boot whose entry runs the data
// connection. The protocol's side is surface_mbim.c; these only set a word there and wake the modem's thread. Nothing here is logged:
// the list goes to the menu, not to the log.
// start != 0 asks for a look around. Returns MBIM_SCAN_* (0 none yet, 1 asked, 2 under way, 3 done, 4 failed); -1 without the connection.
extern "C" int surface_cellular_scan(int start)
{
    Modem *m = gModem;
    if (!m || !m->ready) return -1;
    if (start) { mbim_scan(&m->control); surface_cellular_wake(); }
    return static_cast<int>(m->control.scan);
}

// The list of the last look, a network a line: its number, state (1 home, 2 forbidden, 4 preferred, 8 visible, 16 registered here),
// signal (0 to 31, 99 unknown) and name, separated by tabs. Returns the bytes written without the end; nothing until a look is done.
extern "C" int surface_cellular_operators(char *out, int room)
{
    const Modem *m = gModem;
    int at = 0;
    if (room < 1) return 0;
    out[0] = 0;
    if (!m || m->control.scan != MBIM_SCAN_DONE) return 0;
    for (uint32_t n = 0; n < m->control.found && n < MBIM_OPERATORS && at < room - 1; ++n) {
        const mbim_operator &o = m->control.operators[n];
        const int wrote = snprintf(out + at, static_cast<size_t>(room - at), "%s\t%u\t%u\t%s\n", o.id, o.state, o.signal, o.name);
        if (wrote <= 0 || wrote >= room - at) { out[at] = 0; break; }
        at += wrote;
    }
    return at;
}

// Where it is registered and how, and what became of the last choice: "auto 52501 0 0", "manual 52501 3 0", "unknown - 4 15":
// the mode, the network's number, MBIM_CHOICE_* (2 sent, 3 taken, 4 refused) and the modem's status for a refusal.
extern "C" int surface_cellular_operator_now(char *out, int room)
{
    const Modem *m = gModem;
    if (room < 1) return 0;
    out[0] = 0;
    if (!m || !m->ready) return 0;
    const mbim &c = m->control;
    return snprintf(out, static_cast<size_t>(room), "%s %s %u %u", c.register_mode == 2 ? "manual" : c.register_mode == 1 ? "auto" : "unknown",
                    c.operator_now[0] ? c.operator_now : "-", static_cast<unsigned>(c.choice), c.choice_status);
}

// The name of the network it is registered with, as the modem gives it (the menu's title line); empty when not known. Not logged.
extern "C" int surface_cellular_name(char *out, int room)
{
    const Modem *m = gModem;
    if (room < 1) return 0;
    out[0] = 0;
    if (!m || !m->ready) return 0;
    const int wrote = snprintf(out, static_cast<size_t>(room), "%s", m->control.provider_now);
    return wrote < 0 ? 0 : wrote < room ? wrote : room - 1;
}

// The owner's choice: "auto", or a network's number of 5 or 6 digits. 0 taken up; -1 neither, a choice is under way, or no connection.
extern "C" int surface_cellular_operator(const char *id)
{
    Modem *m = gModem;
    if (!m || !m->ready || !id) return -1;
    const bool automatic = id[0] == 'a' && id[1] == 'u' && id[2] == 't' && id[3] == 'o' && !id[4];
    if (mbim_choose(&m->control, automatic ? "" : id)) return -1;
    IOLog("Surface 5G: the owner's choice of network: %s\n", automatic ? "automatic" : "by hand");
    surface_cellular_wake();
    return 0;
}

// From the sleep driver's notifications, on the power management's thread: 1 when the sleep is announced, 0 when the system is fully
// awake again or the sleep was called off. The announcement waits up to a second and a half for the modem's thread to get there; the
// sleep goes on either way, and a thread that arrives later still rests the modem before the cores stop or finds the sleep over.
extern "C" void surface_modem_sleep(int sleeping)
{
    Modem *m = gModem;
    if (!m || !m->rest) return;
    m->sleepAsked = sleeping != 0;
    surface_cellular_wake();
    for (unsigned n = 0; sleeping && n < 150 && m->talking && !m->parked; ++n) IOSleep(10);
}

extern "C" void surface_modem_probe(void)
{
    const unsigned wanted = surfaceSwitch("5g");
    if (wanted < 1 || wanted > 4) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(wanted)), &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
