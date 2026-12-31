// SPDX-License-Identifier: BSD-2-Clause-Patent
// The wireless card's whole driver (UniXNU's Ath12kWifi: Linux's ath12k with mac80211, a separate component fetched by the build, not part of this
// repository) on this board. This is what the component asks of a board (nw_abi.h): the card's registers and configuration space, memory it can reach,
// the firmware files, a clock, a log; and the control socket (org.unixnu.wifi.control) over which wpa_supplicant, a service of its own in user space,
// does the authentication. After UniXNU-sheng's WifiProbe.cpp, stage 6 and its control part (BSD-2-Clause-Patent). The network side is that project's own
// WifiNet.cpp and ShengEthernet.cpp, compiled from its pinned checkout: en0 as a Wi-Fi interface with the Apple80211 requests macOS uses, so the Wi-Fi
// menu works. The card is polled every millisecond; its interrupts are not used yet.
#include "SurfaceFirmware.h"
#include "SurfaceSwitch.h"
#include "SurfaceWifiLink.h"
#include "SurfaceWifiStack.h"
#include "nw_abi.h"
#include "nw_control_endpoint.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <net/kpi_interface.h>
#include <stdarg.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/systm.h>

extern "C" void _disable_preemption(void);
extern "C" void _enable_preemption(void);
extern "C" void sheng_wifi_net_start(const uint8_t mac[6]);                 // WifiNet.cpp
extern "C" void sheng_wifi_awdl_start(const uint8_t mac[6]);                // WifiAwdl.cpp: with awdl=1 only
extern "C" int surface_wifi_up;                                           // surface_optim_ctl.c: kern.surface_wifi_up
extern "C" void nw_wifi_try_setup(int kind);
extern "C" void nw_wifi_tx_follow(uint32_t now, int allowed);                // surface_wifi_try.c: is what is sent acknowledged, and what to try if not
extern "C" void nw_wifi_htt_stats(int type);                               // the component's nw_wifi.c: the firmware's statistics, logged as they come
extern "C" void native_wifi_logf(int level, const char *format, ...) __attribute__((format(printf, 2, 3)));

namespace {
surface_wifi_board gBoard;

// Memory the card reaches: one block, handed out in pieces aligned to their size rounded up, as an IOMMU's allocator gives them (the firmware counts on it).
constexpr unsigned kPieces = 32768;
struct Piece { uint32_t at, size; bool used; };
struct { Piece *piece; unsigned count; size_t used, peak; unsigned failed; } gPool;

void logLine(int level, const char *line);
void *poolTake(size_t n, uint64_t *bus)
{
    n = (n + 63) & ~size_t(63);
    if (n >= 4096) n = (n + 4095) & ~size_t(4095);
    uint32_t align = 64;
    if (n >= 4096) for (align = 4096; align < n;) align <<= 1;
    for (unsigned i = 0; i < gPool.count; ++i) {
        const Piece whole = gPool.piece[i];
        if (whole.used) continue;
        const uint32_t start = (whole.at + align - 1) & ~(align - 1), before = start - whole.at;
        if (whole.size < before + n) continue;
        const uint32_t after = whole.size - before - static_cast<uint32_t>(n);
        const unsigned more = (before ? 1u : 0u) + (after ? 1u : 0u);
        if (gPool.count + more > kPieces) break;
        memmove(&gPool.piece[i + more], &gPool.piece[i], (gPool.count - i) * sizeof(Piece));
        gPool.count += more;
        unsigned k = i;
        if (before) gPool.piece[k++] = {whole.at, before, false};
        gPool.piece[k] = {start, static_cast<uint32_t>(n), true};
        if (after) gPool.piece[k + 1] = {start + static_cast<uint32_t>(n), after, false};
        gPool.used += n;
        if (gPool.used > gPool.peak) gPool.peak = gPool.used;
        bzero(gBoard.memory + start, n);
        if (bus) *bus = gBoard.address + start;
        return gBoard.memory + start;
    }
    if (!gPool.failed++) logLine(3, "wifi: no memory left that the card can reach");
    return nullptr;
}
bool ours(const void *p) { return p && static_cast<const uint8_t *>(p) >= gBoard.memory && static_cast<const uint8_t *>(p) < gBoard.memory + gBoard.bytes; }
void poolGive(void *p)
{
    if (!ours(p)) return;
    const auto at = static_cast<uint32_t>(static_cast<uint8_t *>(p) - gBoard.memory);
    unsigned low = 0, high = gPool.count;                    // the pieces are in order
    while (low + 1 < high) { const unsigned mid = (low + high) / 2; if (gPool.piece[mid].at <= at) low = mid; else high = mid; }
    if (low >= gPool.count || gPool.piece[low].at != at || !gPool.piece[low].used) return;
    gPool.used -= gPool.piece[low].size;
    gPool.piece[low].used = false;
    const auto join = [](unsigned i) {
        if (i + 1 >= gPool.count || gPool.piece[i].used || gPool.piece[i + 1].used) return;
        gPool.piece[i].size += gPool.piece[i + 1].size;
        memmove(&gPool.piece[i + 1], &gPool.piece[i + 2], (gPool.count - i - 2) * sizeof(Piece));
        --gPool.count;
    };
    join(low);
    if (low) join(low - 1);
}

uint64_t nowNs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
uint64_t bootNs() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_continuous_time(), &ns); return ns; }
uint64_t nowMs() { return nowNs() / 1000000; }
void sleepMs(unsigned ms) { IOSleep(ms ? ms : 1); }
void busyUs(unsigned us) { IODelay(us); }
void poll() { nw_wifi_irq_mode(0); nw_wifi_poll(); }
void halt() { for (;;) IOSleep(1000); }

bool has(const char *s, const char *what)
{
    const size_t n = strlen(what);
    for (; *s; ++s) if (!strncmp(s, what, n)) return true;
    return false;
}
// Levels up to 6 (information) go to the log, a line that was among the last sixteen only once, and 1500 in all (600 until round 66, when the requests alone came to 265): the log is one for the whole system.
void logLine(int level, const char *line)
{
    static uint32_t recent[16], told;
    // AirDrop's file (upstream's WifiAwdl.cpp, unchanged) has two lines with an address in them: a neighbouring device's, as it comes
    // and goes, and this machine's own as the interface starts. Both are told without the address; neighbours as a count.
    if (has(line, "wifi-awdl: node ")) {
        static uint32_t neighbours;
        if (level <= 6 && (++neighbours <= 3 || neighbours % 50 == 0)) IOLog("Surface Wi-Fi stack: %d AirDrop: a neighbour came or went (%u times so far)\n", level, neighbours);
        return;
    }
    // From here on the Wi-Fi services find a card: kern.surface_wifi_up tells the job that starts the peer-to-peer service anew
    // (tools/build-wifi-log.py), which until build fc58fa2 took the interface's name for it; the name is there 17 s before the card.
    if (has(line, "wifi-awdl: started awdl0")) { surface_wifi_up = 1; line = "wifi-awdl: started awdl0 (AirDrop's interface is up)"; }
    // Names of networks and addresses stay out of it.
    if (level > 6 || has(line, "chan scan list") || has(line, "mac channel [") || has(line, "scan result") || has(line, "address") || has(line, "ssid ")) return;
    uint32_t h = 2166136261u;
    for (const char *c = line; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u;
    // The steps of a join are always told: in build 91cc3ac each access point's "authenticated" but the first was left out as a repetition.
    if (strncmp(line, "wlan0:", 6)) for (const uint32_t r : recent) if (r == h) return;
    memmove(&recent[1], &recent[0], sizeof(recent) - sizeof(recent[0]));
    recent[0] = h;
    // The firmware's own counts (round 85) come as many lines, rarely: they have their own allowance.
    static uint32_t counts;
    const bool own = has(line, "fw stats") || has(line, "firmware statistics");
    // AirDrop's lines too: in build c67f21a the 1500 were used up nine seconds after AirDrop was opened, by the network's own counts.
    static uint32_t airdrop;
    const bool near = !strncmp(line, "awdl", 4) || !strncmp(line, "wifi-awdl", 9);
    if (level > 4 && told >= 1500 && !(own && counts < 600) && !(near && airdrop < 900)) return;
    if (own) ++counts; else if (near) ++airdrop; else
    ++told;
    IOLog("Surface Wi-Fi stack: %d %.150s\n", level, line);
}
void say(int level, const char *format, ...) __attribute__((format(printf, 2, 3)));
void say(int level, const char *format, ...)
{
    char line[160];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof(line), format, list);
    va_end(list);
    logLine(level, line);
}

void *take(size_t n)
{
    auto *p = static_cast<uint8_t *>(IOMallocData(n + 16));
    if (!p) return nullptr;
    *reinterpret_cast<size_t *>(p) = n + 16;
    return p + 16;
}
void give(void *q)
{
    if (!q) return;
    uint8_t *p = static_cast<uint8_t *>(q) - 16;
    IOFreeData(p, *reinterpret_cast<size_t *>(p));
}
void dmaGive(size_t, void *p, uint64_t) { poolGive(p); }
uint64_t dmaMap(void *p, size_t, int) { return ours(p) ? gBoard.address + static_cast<uint64_t>(static_cast<uint8_t *>(p) - gBoard.memory) : 0; }
void dmaSync(uint64_t, size_t, int) {}

// The address of the interface that takes the radio's frames (YogaEthernet.cpp makes en0's the same way): of /chosen/unique-chip-id, locally administered.
int ownAddress(const uint8_t **data, size_t *size)
{
    static char text[40];
    if (!text[0]) {
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
        uint64_t seed = 0, h = 0xcbf29ce484222325ull;
        if (id && id->getLength() >= sizeof(seed)) memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
        if (chosen) chosen->release();
        if (!seed) return -1;
        for (unsigned i = 0; i < 8; ++i) h = (h ^ (seed >> 8 * i & 0xff)) * 0x100000001b3ull;
        snprintf(text, sizeof(text), "address=%02x%02x%02x%02x%02x%02x\n", unsigned((h & 0xfe) | 2) & 0xff, unsigned(h >> 8) & 0xff, unsigned(h >> 16) & 0xff, unsigned(h >> 24) & 0xff,
                 unsigned(h >> 32) & 0xff, unsigned(h >> 40) & 0xff);
    }
    *data = reinterpret_cast<const uint8_t *>(text);
    *size = strlen(text);
    return 0;
}
int firmwareFile(const char *path, const uint8_t **data, size_t *size)
{
    static struct { char name[24]; uint8_t *data; size_t size; bool asked; } kept[8];       // read once, kept
    const char *base = path;
    for (const char *c = path; *c; ++c) if (*c == '/') base = c + 1;
    if (!strcmp(base, "wlan_mac.bin")) return ownAddress(data, size);
    for (auto &k : kept) {
        if (k.asked && strncmp(k.name, base, sizeof(k.name) - 1)) continue;
        if (!k.asked) {
            k.asked = true;
            strlcpy(k.name, base, sizeof(k.name));
            // Round 82: board.bin is this machine's own board data when the owner's export of the Windows drivers had it
            // (tools/fetch-wireless-fw.py); Qualcomm's reference module's is then board-ref.bin. The switch wifi-ref takes that one
            // (surface-wifi-ref=1, or wifi-ref in the list surface-on; round 83, the name of round 82 did not fit the 1023 characters).
            const bool reference = surfaceSwitch("wifi-ref") && !strcmp(k.name, "board.bin");
            int r = reference ? surface_firmware_get("board-ref.bin", &k.data, &k.size) : -1;
            const bool took = reference && !r;
            if (!took) r = surface_firmware_get(k.name, &k.data, &k.size);
            say(6, "wifi: file %s%s: %d, %lu bytes", k.name, took ? " (the reference module's, board-ref.bin)" : "", r, k.size);
            if (r) k.data = nullptr;
        }
        if (!k.data) return -1;
        *data = k.data;
        *size = k.size;
        return 0;
    }
    return -1;
}

uint32_t place(int offset) { const auto o = static_cast<uint32_t>(offset); return o >> 31 ? gBoard.pcie + (o & 0x7fffffffu) : o; }
int configRead(int offset, int size, uint32_t *value)
{
    const uint32_t o = place(offset), w = gBoard.config[o / 4];
    *value = size == 4 ? w : size == 2 ? w >> (o & 2) * 8 & 0xffff : w >> (o & 3) * 8 & 0xff;
    return 0;
}
int configWrite(int offset, int size, uint32_t value)
{
    const uint32_t o = place(offset);
    if (size == 4) { gBoard.config[o / 4] = value; return 0; }
    const uint32_t shift = (size == 2 ? o & 2 : o & 3) * 8, mask = (size == 2 ? 0xffffu : 0xffu) << shift;
    gBoard.config[o / 4] = (gBoard.config[o / 4] & ~mask) | (value << shift & mask);
    return 0;
}
int interruptPlace(uint32_t *low, uint32_t *high, uint32_t *data)
{
    *low = static_cast<uint32_t>(gBoard.address);
    *high = static_cast<uint32_t>(gBoard.address >> 32);
    *data = 0;
    return 0;
}

// ---- the control socket ----
struct Client { uint64_t session; uint32_t unit; int pid; };
kern_ctl_ref gControl;
IOLock *gControlLock;
Client *gClient;
volatile uint32_t gWake;
}
namespace { volatile uint32_t surface_wifi_rest, surface_wifi_rested; }         // the trial switch, and how many longer rests were taken
// For SurfacePerf.cpp's idle look (functions, as every other call between the two parts of this port is).
// The switch list for the adapted copy of UniXNU-sheng's WifiNet.cpp (scripts/surface-wifi-net.py), which has no header of this board.
extern "C" unsigned surface_switch_get(const char *name, unsigned otherwise);
extern "C" unsigned surface_switch_get(const char *name, unsigned otherwise) { return surfaceSwitch(name, otherwise); }
// The peer-to-peer service (wifip2pd) takes AirDrop's interface once, as it starts, and it starts about 5 s before the card has
// answered: refused then, it says "no Wi-Fi" for good, and airportd's first join waits on it. ShengEthernet.cpp (the copy the build
// makes, scripts/build-yoga-display.py) calls this before it refuses a connection: that one program is kept here until the card
// has answered, 45 s at the most, and then finds the interface ready. Every other program is refused at once, as before (airportd
// is told when the card is there). surface-p2pwait=0 is without. kern.surface_wifi_p2p: 1 kept waiting and served, -1 refused.
extern "C" int surface_wifi_p2p;                                          // surface_optim_ctl.c
extern "C" void surface_wifi_wait_for_card(void)
{
    char who[24] = "";
    proc_selfname(who, sizeof who);
    if (strcmp(who, "wifip2pd")) return;
    unsigned waited = 0;
    if (surfaceSwitch("p2pwait", 1)) while (!surface_wifi_up && waited < 45000u) { IOSleep(50); waited += 50u; }
    surface_wifi_p2p = surface_wifi_up ? 1 : -1;
    IOLog("Surface Wi-Fi stack: the peer-to-peer service asked for the interface before the card had answered: kept waiting %u ms, %s\n", waited,
          surface_wifi_up ? "and the card is there" : "and refused, as before");
}

extern "C" void surface_wifi_rest_set(unsigned on) { __atomic_store_n(&surface_wifi_rest, on ? 1u : 0u, __ATOMIC_RELEASE); }
extern "C" unsigned surface_wifi_rest_count(void) { return __atomic_load_n(&surface_wifi_rested, __ATOMIC_RELAXED); }
namespace {

errno_t error(int status)
{
    switch (status) {
    case NW_CONTROL_OK: return 0;
    case NW_CONTROL_INVALID: return EINVAL;
    case NW_CONTROL_BUSY: return EWOULDBLOCK;
    case NW_CONTROL_NOT_READY: return ENXIO;
    case NW_CONTROL_AUTH_FAILED: return EACCES;
    case NW_CONTROL_TIMED_OUT: return ETIMEDOUT;
    case NW_CONTROL_UNSUPPORTED: return EOPNOTSUPP;
    case NW_CONTROL_NO_MEMORY: return ENOBUFS;
    case NW_CONTROL_NOT_FOUND: return ENOENT;
    case NW_CONTROL_STALE: return ESTALE;
    default: return EIO;
    }
}
errno_t controlConnect(kern_ctl_ref, sockaddr_ctl *address, void **information)
{
    auto *c = static_cast<Client *>(IOMalloc(sizeof(Client)));
    if (!c) return ENOMEM;
    const int status = nw_wifi_control_attach(&c->session);
    if (status) { IOFree(c, sizeof(*c)); return error(status); }
    c->unit = address->sc_unit;
    c->pid = proc_selfpid();                                // the helper itself: connect() runs on its thread
    IOLockLock(gControlLock);
    gClient = c;
    IOLockUnlock(gControlLock);
    *information = c;
    return 0;
}
errno_t controlDisconnect(kern_ctl_ref, uint32_t, void *information)
{
    auto *c = static_cast<Client *>(information);
    if (!c) return 0;                                       // after a connect that failed
    nw_wifi_control_detach(c->session);
    IOLockLock(gControlLock);
    if (gClient == c) gClient = nullptr;
    IOLockUnlock(gControlLock);
    IOFree(c, sizeof(*c));
    return 0;
}
errno_t controlTake(kern_ctl_ref, uint32_t, void *information, mbuf_t packet, int)
{
    const int status = nw_wifi_control_receive(static_cast<Client *>(information)->session, mbuf_pkthdr_len(packet),
        [](void *from, void *to, size_t length) -> int { return mbuf_copydata(static_cast<mbuf_t>(from), 0, length, to); }, packet);
    mbuf_freem(packet);
    return error(status);
}
void controlRoom(kern_ctl_ref, uint32_t, void *information, int) { nw_wifi_control_writable(static_cast<Client *>(information)->session); }
errno_t controlOption(kern_ctl_ref, uint32_t, void *information, int option, void *bytes, size_t *length)
{
    if (option != NW_CONTROL_GET_SESSION) return ENOPROTOOPT;
    if (!length) return EINVAL;
    if (!bytes || *length < sizeof(uint64_t)) { *length = sizeof(uint64_t); return EMSGSIZE; }
    memcpy(bytes, &static_cast<Client *>(information)->session, sizeof(uint64_t));
    *length = sizeof(uint64_t);
    return 0;
}
int controlSend(void *, uint64_t session, const void *bytes, size_t length)
{
    IOLockLock(gControlLock);
    const bool there = gClient && gClient->session == session;
    const uint32_t unit = there ? gClient->unit : 0;
    IOLockUnlock(gControlLock);
    if (!there) return NW_CONTROL_SEND_CLOSED;
    const errno_t e = ctl_enqueuedata(gControl, unit, const_cast<void *>(bytes), length, CTL_DATA_EOR);     // with no lock of this file held
    return !e ? NW_CONTROL_SEND_OK : e == ENOBUFS || e == EWOULDBLOCK ? NW_CONTROL_SEND_AGAIN : NW_CONTROL_SEND_CLOSED;
}
void controlWake(void *)
{
    __atomic_store_n(&gWake, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&surface_wifi_rest, __ATOMIC_RELAXED)) thread_wakeup(event_t(&gWake));      // the stack's thread may be in a longer rest
}
int controlStart()
{
    gControlLock = IOLockAlloc();
    if (!gControlLock) return ENOMEM;
    kern_ctl_reg r = {};
    strlcpy(r.ctl_name, NW_CONTROL_NAME, sizeof(r.ctl_name));
    r.ctl_flags = CTL_FLAG_PRIVILEGED | CTL_FLAG_REG_EXTENDED;                              // root only
    r.ctl_sendsize = 256 * 1024;
    r.ctl_recvsize = 2 * 1024 * 1024;                       // what waits for the helper to read: four times boot 45's (see linkLook)
    r.ctl_connect = controlConnect;
    r.ctl_disconnect = controlDisconnect;
    r.ctl_send = controlTake;
    r.ctl_getopt = controlOption;
    r.ctl_rcvd = controlRoom;
    const errno_t e = ctl_register(&r, &gControl);
    if (e) return e;
    const nw_control_transport transport = {nullptr, controlSend, controlWake};
    const int status = nw_wifi_control_transport_set(&transport);
    if (status) { ctl_deregister(gControl); gControl = nullptr; }
    return error(status);
}
// macOS makes a private address for every network of the one a boot loader leaves in the device tree, and gives a join up without it.
// Once a second. The core lets go of the helper when the helper does not take what the core tells it (128 messages or 512 KiB
// waiting); it closes the radio then, and nothing tells the helper, whose socket stays open: Wi-Fi and AirDrop were gone until the
// next start (build 8367275, boot 45, 160 s; SurfaceWifiLink.h). The helper is ended here instead: launchd starts it again, it
// connects anew, and macOS joins its network again. What the core counted is said at that moment, for the cause.
void linkLook()
{
    static surfaceWifiLink::Watch watch;
    if (!gControlLock) return;
    IOLockLock(gControlLock);
    const uint64_t session = gClient ? gClient->session : 0;
    const int pid = gClient ? gClient->pid : 0;
    IOLockUnlock(gControlLock);
    nw_control_stats c = {};
    nw_wifi_control_stats_get(&c);
    const int signal = surfaceWifiLink::next(watch, session, c.active_session, nowMs());
    if (signal == surfaceWifiLink::kNothing || pid <= 1) return;
    IOLog("Surface Wi-Fi stack: the core let go of the password helper (process %d): its queue was full %llu times (the helper's %llu), "
          "%u messages and %lu bytes wait, %llu told, %llu sends put off, %llu closes; the helper is %s so that it starts again\n", pid, c.tx_full, c.rx_full,
          c.tx_items, static_cast<unsigned long>(c.tx_bytes), c.events, c.send_retries, c.disconnections,
          signal == surfaceWifiLink::kAsk ? "asked to end" : "ended by force");
    proc_signal(pid, signal);
}
void publishAddress(const uint8_t mac[6])
{
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        if (!chosen->getProperty("mac-address-wifi0")) chosen->setProperty("mac-address-wifi0", const_cast<uint8_t *>(mac), 6);
        chosen->release();
    }
    if (IORegistryEntry *wlan = IORegistryEntry::fromPath("/arm-io/wlan", gIODTPlane)) {
        if (!wlan->getProperty("local-mac-address")) wlan->setProperty("local-mac-address", const_cast<uint8_t *>(mac), 6);
        wlan->release();
    }
}
// macOS gives the interface a private address of its own for each network before it joins. The radio goes on with its real one (a change would take the
// interface down and up again), so frames went out under a sender the access point does not know and whose answers the card does not hear: joined, and no
// frame acknowledged (rounds 41 to 88; surface_wifi_try.c). From the first step of a join on, the interface has the radio's address again: what
// macOS sends, asks an address for and listens to is the same station. Rounds 41's private address is thereby not in use; surface-wifi-own=0 leaves it.
void ownAddress()
{
    static int wanted = -1;
    static unsigned told;
    if (wanted < 0) {
        uint32_t v = 1;
        PE_parse_boot_argn("surface-wifi-own", &v, sizeof(v));
        wanted = v != 0;
    }
    nw_wifi_status now = {};
    nw_wifi_status_get(&now);
    if (now.state < NW_STA_AUTH) return;
    ifnet_t en0 = nullptr;
    if (ifnet_find_by_name("en0", &en0) || !en0) return;
    uint8_t has[6] = {};
    if (!ifnet_lladdr_copy_bytes(en0, has, sizeof(has)) && memcmp(has, now.mac, sizeof(has))) {
        const errno_t e = wanted ? ifnet_set_lladdr(en0, now.mac, sizeof(now.mac)) : 0;
        if (told++ < 12) IOLog("Surface Wi-Fi stack: macOS gave the interface another address than the radio's: %s (%d)\n", wanted ? "the radio's set again" : "left so", e);
    } else if (!told) {
        ++told;
        IOLog("Surface Wi-Fi stack: the interface has the radio's address\n");
    }
    ifnet_release(en0);
}
uint32_t gRounds;
}  // namespace

// What the network side calls and reads (the names are its own; it takes them for optional, Apple's linker does not).
extern "C" volatile uint32_t sheng_power_mode;
volatile uint32_t sheng_power_mode = 0;                     // automatic
// AirDrop's interface (awdl0) is UniXNU-sheng's WifiAwdl.cpp, built with this file since 2026-12-27 (scripts/build-yoga-display.py); it
// does nothing without the boot argument awdl=1, which is also what lets the framework's kernel start the peer-to-peer daemon.
// That file tells the Bluetooth driver when AirDrop is on channel 6 (upstream's BluetoothProbe.cpp steps aside then); this port's
// Bluetooth has no such step yet, and the statically linked kernel needs the name: it is taken note of and nothing is done.
extern "C" void sheng_bt_set_awdl_coex(int active);
extern "C" void sheng_bt_set_awdl_coex(int active)
{
    static int said = -1;
    if (active != said) { said = active; IOLog("Surface Wi-Fi: AirDrop on channel 6: %d (Bluetooth is not told yet)\n", active); }
}
extern "C" void native_wifi_logf(int level, const char *format, ...)
{
    char line[160];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof(line), format, list);
    va_end(list);
    logLine(level, line);
}
extern "C" int sheng_wifi_file(const char *, const uint8_t **, size_t *) { return -1; }     // its test joins with a stored key: not here
extern "C" void sheng_wifi_wake(void) { controlWake(nullptr); }
extern "C" int boot_kthread_report(const char *, char *out, unsigned size) { if (size) out[0] = 0; return 0; }
extern "C" unsigned boot_cpu_kick(char *out, unsigned size) { if (size) out[0] = 0; return 0; }

// The system's sleep (round 79; not yet run on the device, and Wi-Fi itself does not yet find networks through macOS). The network
// side is UniXNU-sheng's WifiNet.cpp, which has its own way across a platform sleep (sheng_wifi_sleep_radio, switched by a level
// that is 0 there by default): 1 the radio is switched off when the sleep is announced and on again at the wake, and macOS's wireless
// daemon joins again by itself; 2 the card's link is also put to rest (M3) in between. This board uses 1 unless surface-wifi-sleep
// says 0 (nothing: the radio stays on, as that project's default) or 2. Called by SurfaceSleep.cpp; nothing before the interface exists.
extern "C" {
extern volatile uint32_t sheng_wifi_sleep_off_enabled, sheng_wifi_sleep_stats[6];
void sheng_wifi_sleep_radio(int sleeping);
void surface_wifi_sleep(int sleeping);
}
static volatile uint32_t gNetUp;
extern "C" void surface_wifi_sleep(int sleeping)
{
    if (!gNetUp) return;
    static int level = -1;
    if (level < 0) {
        unsigned wanted = 1;
        PE_parse_boot_argn("surface-wifi-sleep", &wanted, sizeof(wanted));
        level = wanted > 2 ? 2 : static_cast<int>(wanted);
        __atomic_store_n(&sheng_wifi_sleep_off_enabled, static_cast<uint32_t>(level), __ATOMIC_RELEASE);
    }
    if (!level) return;
    const uint64_t began = nowMs();
    sheng_wifi_sleep_radio(sleeping);
    // The switching off is queued for the stack's own thread; a second for it to be done before the cores stop.
    for (unsigned n = 0; sleeping && n < 100 && nw_wifi_teardown_pending(); ++n) { controlWake(nullptr); IOSleep(10); }
    IOLog("Surface Wi-Fi stack: %s (level %d) in %llu ms: radio off %u times, on %u, was off already %u, link rested %u (state %u), still switching %d\n",
          sleeping ? "sleep announced" : "awake again", level, nowMs() - began, sheng_wifi_sleep_stats[0], sheng_wifi_sleep_stats[1], sheng_wifi_sleep_stats[2], sheng_wifi_sleep_stats[4],
          sheng_wifi_sleep_stats[5], nw_wifi_teardown_pending());
}

extern "C" int surface_wifi_stack(const surface_wifi_board *board)
{
    gBoard = *board;
    gPool.piece = static_cast<Piece *>(IOMallocData(kPieces * sizeof(Piece)));
    if (!gPool.piece || gBoard.bytes < 0x1000000) return -40;
    gPool.piece[0] = {4096, static_cast<uint32_t>(gBoard.bytes - 4096), false};             // the first page takes the card's interrupt writes
    gPool.count = 1;
    gPool.used = gPool.peak = 4096;
    static const lx_platform platform = {nowMs, sleepMs, poll, logLine, halt, take, give, poolTake, dmaGive, dmaMap, dmaSync, firmwareFile, nowNs, bootNs, busyUs, _disable_preemption,
                                         _enable_preemption};
    static nw_board card;
    card.bar = const_cast<uint32_t *>(gBoard.registers);
    card.bar_len = gBoard.length;
    card.device_id = static_cast<uint16_t>(gBoard.config[0] >> 16);
    card.msi_cap = gBoard.msi;
    card.irq_base = 1000;
    card.cfg_read = configRead;
    card.cfg_write = configWrite;
    card.msi_target = interruptPlace;
    card.pci_mrrs = 512;
    nw_wifi_set_platform(&platform);
    const int control = controlStart();
    if (control) IOLog("Surface Wi-Fi stack: no control socket (%d)\n", control);
    const int started = nw_wifi_start(&platform, &card);
    IOLog("Surface Wi-Fi stack: started: %d stage=%u\n", started, nw_wifi_stats.stage);
    if (started) return started;
    uint32_t stage = 0;
    bool joined = false;
    uint64_t next = 0, look = 0, slice = nowNs();
    for (;; ++gRounds) {
        const int busy = nw_wifi_step();
        if (nowMs() >= look) {
            look = nowMs() + 1000;
            linkLook();
        }
        if (nw_wifi_stats.stage != stage) {
            stage = nw_wifi_stats.stage;
            nw_wifi_status now = {};
            nw_wifi_status_get(&now);
            char country[3] = {};
            nw_wifi_country_get(country);
            IOLog("Surface Wi-Fi stack: stage=%u state=%u channels=%u country=%.2s error=%d\n", stage, now.state, now.channels, country, nw_wifi_stats.last_err);
        }
        if (!joined && nw_wifi_stats.stage >= 4) {
            joined = true;
            nw_wifi_status now = {};
            nw_wifi_status_get(&now);
            publishAddress(now.mac);
            sheng_wifi_net_start(now.mac);
            sheng_wifi_awdl_start(now.mac);                 // after the network side, as upstream's WifiProbe.cpp does
            gNetUp = 1;
        }
        if (__atomic_exchange_n(&gWake, 0u, __ATOMIC_ACQ_REL)) continue;
        // This thread looks at the card every millisecond for as long as the machine is up, with or without traffic: a thousand
        // wake-ups a second of a core (build 3773fda: the cores' idle periods are nearly all under a millisecond). Under trial, off unless
        // surface_wifi_rest is set (the idle look of SurfacePerf.cpp sets it for one of its minutes): after five idle looks it looks every
        // 5 ms, after fifteen every 10 ms; any work, and a request from the system (controlWake), makes it quick again at once.
        static unsigned idle;
        if (!busy) {
            ++idle;
            const unsigned ms = !__atomic_load_n(&surface_wifi_rest, __ATOMIC_RELAXED) || idle <= 5 ? 1 : idle <= 15 ? 5 : 10;
            if (ms == 1) IOSleep(1);
            else {
                __atomic_add_fetch(&surface_wifi_rested, 1u, __ATOMIC_RELAXED);
                assert_wait_timeout(event_t(&gWake), THREAD_UNINT, ms * 1000u, NSEC_PER_USEC);
                if (__atomic_load_n(&gWake, __ATOMIC_ACQUIRE)) (void)clear_wait(current_thread(), THREAD_AWAKENED);
                else (void)thread_block(THREAD_CONTINUE_NULL);
            }
            slice = nowNs();
        } else {
            idle = 0;
            if (nowNs() - slice >= 4000000) { thread_yield_to_preemption(); slice = nowNs(); }
        }
        static uint64_t address;
        if (gNetUp && nowMs() >= address) { address = nowMs() + 20; ownAddress(); }
        static uint64_t follow;
        static unsigned tries = 1;                          // surface-wifi-try=0: only watch, change nothing
        if (nowMs() >= follow) {
            if (!follow) {
                // surface-wifi-join: how the first connection is made: 0 with all rates (round 89's default), 1 with plain rates only.
                unsigned join = 0;
                PE_parse_boot_argn("surface-wifi-try", &tries, sizeof(tries));
                if (PE_parse_boot_argn("surface-wifi-join", &join, sizeof(join)) && join <= 1) nw_wifi_try_setup(static_cast<int>(join));
            }
            follow = nowMs() + 500;
            nw_wifi_tx_follow(static_cast<uint32_t>(nowMs()), tries != 0);
        }
        if (nowMs() >= next) {
            next = nowMs() + 30000;
            IOLog("Surface Wi-Fi stack: rounds=%u stage=%u frames=%u beacons=%u networks=%u error=%d memory=%lu peak=%lu of %lu failed=%u\n", gRounds, nw_wifi_stats.stage, nw_wifi_stats.frames,
                  nw_wifi_stats.beacons, nw_wifi_stats.bss_seen, nw_wifi_stats.last_err, gPool.used, gPool.peak, gBoard.bytes, gPool.failed);
            nw_control_stats c = {};
            nw_wifi_control_stats_get(&c);
            nw_wifi_status now = {};
            nw_wifi_status_get(&now);
            IOLog("Surface Wi-Fi stack: control opened=%llu closed=%llu last=%u/%u told=%llu waiting=%u full=%llu/%llu put off=%llu; station state=%u result=%d MHz=%u signal=%d\n",
                  c.connections, c.disconnections, c.last_operation, c.last_status, c.events, c.tx_items, c.tx_full, c.rx_full, c.send_retries, now.state, now.result,
                  now.freq_mhz, now.signal_dbm);
            // Round 85. Joined, and not one data frame acknowledged (boots 59 and 67: every one given back as "sent, then removed",
            // while the frames of joining were answered and frames come in). What the card itself counts: the rate it sends at, and,
            // half a minute and a minute and a half into a connection, the firmware's transmit counts (1: tried, failed and why;
            // 9: by rate, streams and width). No name or address is in either.
            static uint32_t joined;
            joined = now.state == 6 ? joined + 1 : 0;
            if (joined) {
                char link[160] = "";
                nw_wifi_link_state(link, sizeof(link));
                IOLog("Surface Wi-Fi stack: link: %s\n", link);
            }
            if (joined == 2 || joined == 4) { nw_wifi_htt_stats(1); nw_wifi_htt_stats(9); }
        }
    }
}
