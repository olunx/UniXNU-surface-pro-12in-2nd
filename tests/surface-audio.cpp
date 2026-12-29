// SPDX-License-Identifier: BSD-2-Clause-Patent
// SurfaceAudio.cpp against a simulated chip: shared memory, power mailbox, rail controller, secure world and an audio processor that comes up, asks
// where its services are and only then opens its audio channel. Run by tests/surface-audio.sh.
#include "surface-audio.h"
#include <algorithm>
#include <assert.h>
#include <map>
#include <set>
#include <stdarg.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "../package/yoga-usb/SurfaceAudio.cpp"

void *const kernel_task = nullptr;
kmod_info_t g_kernel_kmod_info = {"kernel"};
extern "C" { volatile int32_t native_audio_service[8]; }
static unsigned classesRegistered;
void *OSMetaClass::preModLoad(const char *name) { assert(!strcmp(name, "kernel")); static int handle; return &handle; }
int OSMetaClass::postModLoad(void *) { return classesRegistered == 1 ? 0 : 5; }
extern "C" void native_audio_service_static_init(void) { ++classesRegistered; }
static bool noService;                                      // the service's start fails
extern "C" void sheng_audio_service_start(void) { native_audio_service[0] = noService ? -2 : 1; }
uint64_t max_mem = 6ull << 30;
static std::map<uint64_t, std::vector<uint8_t>> chip;
static std::map<uint64_t, uint64_t> shared;                 // handle -> address
static std::vector<std::string> calls;
static std::string log_;
static uint64_t now, nextHandle = 100, headerAt[2], headerSize[2];
static std::map<uint64_t, IOBufferMemoryDescriptor *> made;  // every buffer by its address
static uint64_t kLowBuffer = 0x928f0000ull;                  // the end of the AV1 encoder's region; the video firmware's if that one is the kernel's
static bool stuck;                                           // that memory takes no write
static bool started, wantBridges, refuse, blocked, crash, noFirmware, silent, lite, plain;
static unsigned level;
static std::vector<uint8_t> file[2];

struct Ended {};
static uint32_t *words(uint64_t base) { return reinterpret_cast<uint32_t *>(chip[base].data()); }
extern "C" {
void (IOLog)(const char *f, ...) { char b[600]; va_list v; va_start(v, f); vsnprintf(b, sizeof b, f, v); va_end(v); log_ += b; if (getenv("SHOW")) fputs(b, stdout); }
void *IOMallocZero(size_t n) { return calloc(1, n); }
void *IOMallocData(size_t n) { return malloc(n); }
void IOFree(void *p, size_t) { free(p); }
void IOFreeData(void *p, size_t) { free(p); }
static unsigned loudest;                                    // surface-audio-max, 0: not given
static unsigned lingerSeconds;                              // surface-audio-linger; 0 here unless a case sets it: down at once
static unsigned peek, sensorAsked;                          // surface-peek (4: the sensors' look); requests that came to the model's sensor service
static unsigned sens;                                       // surface-sens: the sensors' files served, their values used
static std::vector<uint8_t> settings, registerDisk(1u << 20);          // sensors.pak; the register's place on the system disk
static std::vector<uint32_t> lights;                        // what macOS was told of the light
void surface_light_set(uint32_t v) { lights.push_back(v); }
bool PE_parse_boot_argn(const char *n, void *v, int)
{
    if (!strcmp(n, "surface-sens")) { *static_cast<unsigned *>(v) = sens; return true; }
    if (!strcmp(n, "surface-peek")) { *static_cast<unsigned *>(v) = peek; return true; }
    if (!strcmp(n, "surface-audio-max") && loudest) { *static_cast<unsigned *>(v) = loudest; return true; }
    if (!strcmp(n, "surface-audio-linger")) { *static_cast<unsigned *>(v) = lingerSeconds; return true; }
    if (strcmp(n, "surface-audio")) return false;
    *static_cast<unsigned *>(v) = level;
    return true;
}
bool PE_parse_boot_arg_str(const char *, char *, int) { return false; }
static uint32_t kernelsPage;                                // a page of the kernel's among the processor's own memory
extern "C" boolean_t pmap_valid_page(ppnum_t p) { return p == kernelsPage; }
static bool clockCreeps;                                    // every reading a little later than the one before, as on the machine
uint64_t mach_absolute_time(void) { if (clockCreeps) now += 400000; return now; }
void clock_timebase_info(mach_timebase_info_data_t *b) { *b = {1, 1}; }                 // this model's tick is a nanosecond
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
int kernel_thread_start(thread_continue_t f, void *c, thread_t *) { f(c, 0); return 0; }
void thread_deallocate(thread_t) {}
void thread_terminate(thread_t) { throw Ended(); }
thread_t current_thread(void) { return nullptr; }
bool yoga_safe_mmio_rd32(const volatile uint32_t *a, uint32_t *v, uint64_t *) { *v = *a; return true; }
// A write to the I/O memory unit's context registers: a context's fault status (+0x58) is cleared by the ones written to it.
bool yoga_safe_mmio_wr32(volatile uint32_t *a, uint32_t v, uint64_t *)
{
    const uint8_t *unit = chip.count(kSmmu) ? chip[kSmmu].data() : nullptr;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(const_cast<uint32_t *>(a));
    if (unit && p >= unit + 0x10000 && p < unit + chip[kSmmu].size() && ((p - unit) & 0xfff) == 0x58) *a = *a & ~v;
    else if (stuck && ((p >= chip[0x928f0000ull].data() && p < chip[0x928f0000ull].data() + 0x10000) || (p >= chip[0x934f0000ull].data() && p < chip[0x934f0000ull].data() + 0x10000))) {}   // memory that takes no write
    else *a = v;
    return true;
}
}
IOMemoryMap *IODeviceMemory::map(IOOptionBits)
{
    assert(chip.count(at) && chip[at].size() >= bytes);
    return new IOMemoryMap{chip[at].data()};
}
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(void *, IOOptionBits, uint64_t n, uint64_t)
{
    static uint64_t next = 0x900000000;
    auto *d = new IOBufferMemoryDescriptor();
    d->at = next; d->size = n;
    next += n + 0x10000;
    d->bytes = static_cast<uint8_t *>(calloc(1, n));
    chip[d->at] = {};
    headerAt[calls.size() && calls.back() == "start 36"] = d->at;
    headerSize[0] = n;
    made[d->at] = d;
    return d;
}
uint64_t IOBufferMemoryDescriptor::getPhysicalSegment(uint64_t, IOByteCount *n, IOOptionBits) { *n = size; return at; }
static bool noStage, busy, named;                                      // the unit cannot translate; every context is on; the highest is somebody's
// What the unit's context `bank` makes of an address: a walk through the tables it was given (4 KiB pages, a 32-bit address).
static uint64_t walked(unsigned bank, uint32_t address)
{
    const uint8_t *unit = chip[kSmmu].data();
    uint64_t table; memcpy(&table, unit + 0x10000 + 0x1000 * bank + 0x20, 8);
    table &= 0x0000fffffffff000ull;
    for (unsigned level = 1; level <= 3; ++level) {
        auto it = made.upper_bound(table); assert(it != made.begin()); --it;
        assert(table - it->first + 4096 <= it->second->size);
        const unsigned index = level == 1 ? address >> 30 : address >> (level == 2 ? 21 : 12) & 0x1ff;
        uint64_t entry; memcpy(&entry, it->second->bytes + (table - it->first) + 8 * index, 8);
        if ((entry & 3) != 3) return 0;
        table = entry & 0x0000fffffffff000ull;
    }
    return table;
}
bool yogaUsbSensorsRead(uint32_t b, uint8_t *to, uint32_t n) { assert(b + n <= 256 && n <= 16); memcpy(to, &registerDisk[b * 4096ul], n * 4096ul); return true; }
bool yogaUsbSensorsWrite(uint32_t b, const uint8_t *from, uint32_t n) { assert(b + n <= 256 && n <= 16); memcpy(&registerDisk[b * 4096ul], from, n * 4096ul); return true; }
int surface_firmware_get(const char *name, uint8_t **data, size_t *size)
{
    if (noFirmware) return -4;
    if (!strcmp(name, "sensors.pak") && settings.empty()) return -3;
    const auto &f = !strcmp(name, "sensors.pak") ? settings : file[!strcmp(name, "adsp.mbn")];
    *data = static_cast<uint8_t *>(malloc((f.size() + 4095) & ~size_t(4095)));
    memcpy(*data, f.data(), f.size());
    *size = f.size();
    return 0;
}

// ---- the secure world ----
void surface_audio_test_secure(uint64_t *x0, uint64_t *x1, uint64_t *x2, uint64_t x3, uint64_t x4, uint64_t x5)
{
    static unsigned resumes;
    if (*x0 != 1) { if (rand() % 3 == 0) { resumes = 1 + rand() % 3; } }
    static uint64_t f, a, b, c;
    if (*x0 != 1) { f = *x0; a = *x2; b = x3; c = x4; }
    if (resumes) { --resumes; *x0 = 1; return; }
    const uint32_t command = f & 0xffff;
    *x0 = 0; *x1 = 0;
    const bool held = [&] { for (auto &s : shared) if (s.second == b) return true; return false; }();
    switch (command) {
    case 0x0207: *x1 = 1; break;
    case 0x0601: assert(a == 0x02000c1c); *x1 = wantBridges; break;
    case 0x0c1c: assert(wantBridges); calls.push_back("bridges"); break;
    case 0x0c1e: assert((a & 0xfff) == 6 && a == b && (c & 0xfff) == 0x200 && x5 == 3); shared[++nextHandle] = a & ~0xfffull; *x2 = nextHandle; break;
    case 0x0c1d: assert(shared.erase(a) == 1); break;
    case 0x0201: assert(!wantBridges || held); calls.push_back("header " + std::to_string(a)); if (refuse) *x1 = 3; break;
    case 0x0202: assert(b == (a == 1 ? 0x89e00000u : 0x8d800000u)); break;
    case 0x0205: {
        const uint64_t base = a == 1 ? 0x89e00000 : 0x8d800000;
        if (wantBridges) { bool ok = false; for (auto &s : shared) ok |= s.second == base; assert(ok); }
        const auto &image = file[a == 1];
        if (a == 1) { assert(!memcmp(chip[base].data(), image.data() + 0x400, 0x100) && !memcmp(chip[base].data() + 0x1000, image.data() + 0x600, 0x80)); for (unsigned i = 0x80; i < 0x200; ++i) assert(!chip[base][0x1000 + i]); }
        calls.push_back("start " + std::to_string(a));
        if (a == 1) started = true;
        break; }
    case 0x0206: calls.push_back("stop " + std::to_string(a)); break;
    default: assert(!"unknown call");
    }
}

// ---- the other processors ----
static bool twoThere;                                                  // the speaker link makes frames and two devices are on it
static uint32_t refuseAt;                                               // which of the tone's requests the model refuses, counted from 1
static unsigned toneBuffers;                                // buffers of the tone's size the processor got, and their largest sample
static int tonePeak;
static std::vector<int16_t> played;                                     // the sound device's periods as the processor got them, in order
static std::vector<uint32_t> playedAt;                                  // and the buffer each came in
// The microphones: empty buffers the processor was handed, in order; it fills one every 10 ms with both channels (the left a
// count of frames folded, the right four more), and gives back what it still holds, empty, when the stream is stopped.
struct Asked { uint32_t token, low; uint16_t from, to; };
static std::vector<Asked> reads;
static uint64_t captured, captureDue;
static bool micTest, micDeaf;                                // somebody records in the middle of the first sound; the processor never fills a buffer
static int16_t heardWave(uint64_t k) { return static_cast<int16_t>(k % 15000 + 10); }
static struct Peer {
    QcomSmem memory; QcomSmemPartition part; QcomGlink link; QcomQrtr names; QcomGlinkChannel *router, *audio; bool up, linked, asked, told, open; uint32_t queries;
    uint8_t a[8 * 1200], b[20 * 512]; std::vector<std::vector<uint8_t>> out; std::vector<uint32_t> clocks;
    std::vector<uint32_t> graph; uint64_t mapped;   // the tone's requests in order; one to refuse; the address made known
} dsp;
static uint8_t *peerItem(uint16_t id, uint32_t *n = nullptr) { uint32_t at, k; if (qcom_smem_find(&dsp.memory, &dsp.part, id, &at, &k)) return nullptr; if (n) *n = k; return chip[kSmem].data() + at; }
static void answers(void *, QcomQrtr *, uint32_t, uint32_t, uint32_t, const uint8_t *d, uint32_t n) { const std::string s(reinterpret_cast<const char *>(d), n); dsp.told = s.find("msm/adsp/audio_pd") != std::string::npos; assert(dsp.told); }
static void audioIn(void *, QcomGlinkChannel *, const uint8_t *d, uint32_t n)
{
    GprPacket p; assert(gpr_decode(d, n, &p) == GprOk);
    uint8_t out[512], body[80] = {}; uint32_t op = 0, bytes = 4;
    if (p.opcode == GPR_OP_APM_GET_SPF_STATE) { op = GPR_OP_APM_SPF_STATE; body[0] = ++dsp.queries > 3; }
    else if (p.opcode == AR_OP_PRM_REQUEST) { op = AR_OP_PRM_REQUEST_DONE; uint32_t v; memcpy(&v, p.payload + p.payload_bytes - 4, 4); dsp.clocks.push_back(p.payload_bytes); }
    else if (p.opcode == AR_OP_GET_CFG) { op = GPR_OP_BASIC_RESULT; memcpy(body, &p.opcode, 4); body[4] = 1; bytes = 8; }
    else if (p.opcode == AR_OP_GRAPH_OPEN || p.opcode == AR_OP_SET_CFG || p.opcode == AR_OP_GRAPH_PREPARE || p.opcode == AR_OP_GRAPH_START || p.opcode == AR_OP_GRAPH_STOP ||
             p.opcode == AR_OP_GRAPH_CLOSE || p.opcode == AR_OP_MEM_MAP || p.opcode == AR_OP_MEM_UNMAP || p.opcode == AR_OP_WRITE) {
        dsp.graph.push_back(p.opcode);
        const bool refused = refuseAt && dsp.graph.size() == refuseAt;
        if (p.opcode == AR_OP_WRITE && !refused) {                      // a period of the sound device: 1920 bytes in one of its eight buffers
            uint32_t low, high, handle, count; memcpy(&low, p.payload, 4); memcpy(&high, p.payload + 4, 4); memcpy(&handle, p.payload + 8, 4); memcpy(&count, p.payload + 12, 4);
            assert(high == 1 && handle == 0x44);
            if (count == 65536 && low == kLowBuffer) {
                ++toneBuffers;
                const int16_t *from = reinterpret_cast<const int16_t *>(chip[kLowBuffer].data());
                for (unsigned i = 0; i < 32768; ++i) if (from[i] > tonePeak) tonePeak = from[i];
            }
            if (count == 1920) {
                assert(low >= kLowBuffer && (low - kLowBuffer) % 4096 == 0 && (low - kLowBuffer) / 4096 < 8);
                const int16_t *from = reinterpret_cast<const int16_t *>(chip[kLowBuffer].data() + (low - kLowBuffer));
                played.insert(played.end(), from, from + 960);
                playedAt.push_back((low - kLowBuffer) / 4096);
            }
        }
        if (p.opcode == AR_OP_MEM_MAP && !refused) { op = AR_OP_MEM_MAP_DONE; body[0] = 0x44; memcpy(&dsp.mapped, p.payload + 8, 8); }
        else if (p.opcode == AR_OP_WRITE && !refused) { op = AR_OP_WRITE_DONE; memcpy(body, p.payload, 8); body[8] = 0x44; bytes = 16; }
        else { op = GPR_OP_BASIC_RESULT; memcpy(body, &p.opcode, 4); body[4] = refused ? 2 : 0; bytes = 8; }
    }
    else if (p.opcode == AR_OP_READ) {                      // an empty buffer for the microphones: answered when it is filled (processor())
        uint32_t low, high, handle, count; memcpy(&low, p.payload, 4); memcpy(&high, p.payload + 4, 4); memcpy(&handle, p.payload + 8, 4); memcpy(&count, p.payload + 12, 4);
        assert(high == 1 && handle == 0x44 && count == 1920 && p.dst_port == AR_IID_CAP_SHMEM && low >= kLowBuffer + 8 * 4096 && (low - kLowBuffer) % 4096 == 0 && (low - kLowBuffer) / 4096 < 16);
        for (auto &r : reads) assert(r.low != low);
        if (reads.empty()) captureDue = now + 10000000ull;
        reads.push_back({p.token, low, static_cast<uint16_t>(p.src_port), static_cast<uint16_t>(p.dst_port)});
        return;
    }
    else assert(!"unexpected request");
    if (p.opcode == AR_OP_GRAPH_STOP) for (; !reads.empty(); reads.erase(reads.begin())) {     // what it holds comes back empty, before the stop's answer
        uint8_t done[36] = {}, o2[512];
        memcpy(done + 4, &reads[0].low, 4); done[8] = 1; done[12] = 0x44;
        const GprPacket r2 = {0, 0, 0, p.src_domain, p.dst_domain, reads[0].to, reads[0].from, reads[0].token, AR_OP_READ_DONE, nullptr, 0};
        const uint32_t k2 = gpr_encode(o2, sizeof o2, &r2, done, sizeof done);
        assert(k2); dsp.out.push_back({o2, o2 + k2});
    }
    const GprPacket r = {0, 0, 0, p.src_domain, p.dst_domain, p.dst_port, p.src_port, p.token, op, nullptr, 0};
    const uint32_t k = gpr_encode(out, sizeof out, &r, body, bytes);
    assert(k); dsp.out.push_back({out, out + k});
}
static std::vector<std::vector<uint8_t>> routerQueue;
// The sensor part: takes the session, then asks for the chip's number, for its register of last time, and writes one. The test of
// SurfaceSensorFiles.h has every call; this one shows that they arrive. After that its service names a light sensor that says 100 lux.
static struct { QcomGlinkChannel *c; uint8_t store[8 * 256]; std::vector<std::vector<uint8_t>> out; unsigned call; std::string number, before; uint32_t hold; bool done, end; } part;
static uint8_t *reached(uint64_t a) { assert(a >> 56 == 3 && uint32_t(a) >= 0x92870000u && uint32_t(a) < 0x928f0000u); return chip[0x92870000ull].data() + (uint32_t(a) - 0x92870000u); }
static void partIn(void *, QcomGlinkChannel *, const uint8_t *d, uint32_t n)
{
    using namespace surfaceSensorFiles;
    assert(n == 40);
    const uint32_t handle = get32(d + 16), sc = get32(d + 20), count = (sc >> 16 & 255) + (sc >> 8 & 255);
    uint8_t *page = reached(get64(d + 24));
    int32_t r = 0;
    const auto buffer = [&](unsigned i) { return reached(get64(page + 24 * count + 16 * i)) + (get64(page + 16 * i) & 4095); };
    if (!handle && !(sc >> 24)) put32(buffer(2), 0x31);
    if (handle == 3 && sc >> 24 == 4) {                     // what next? The result of the call before is in it
        const uint32_t result = get32(buffer(0) + 4);
        uint8_t *out = get32(buffer(0) + 8) ? buffer(1) : nullptr, *to = buffer(2), *in = buffer(3);
        std::vector<uint8_t> b;
        const auto length = [&](uint32_t v) { b.resize(b.size() + 4); put32(&b[b.size() - 4], v); };
        const auto give = [&](const void *p, uint32_t k) { length(k); b.resize((b.size() + 7) & ~size_t(7)); b.insert(b.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + k); };
        const auto two = [&](uint32_t x, uint32_t y) { const uint32_t v[2] = {x, y}; give(v, 8); };
        const auto name = [&](const char *t, const char *how) { two(uint32_t(strlen(t) + 1), 2); give(t, uint32_t(strlen(t) + 1)); give(how, 2); length(4); };
        static const char reg[] = "/persist/sensors/registry/registry/one";
        uint32_t whom = 0x10, code = 3u << 16 | 1u << 8;
        switch (part.call++) {
        case 0: two(9, 64); give("apps_std", 9); length(8); length(64); whom = 0; code = 2u << 16 | 2u << 8; break;
        case 1: assert(!result); name("/sys/devices/soc0/soc_id", "r"); break;
        case 2: assert(!result); part.hold = get32(out + 8); two(part.hold, 16); length(8); length(16); code = 4u << 24 | 1u << 16 | 2u << 8; break;
        case 3: assert(!result && get32(out + 8) == 5); part.number.assign(reinterpret_cast<char *>(out + 24), 5); name(reg, "r"); break;
        case 4: part.before = result ? "none" : "there"; name(reg, "w"); break;
        case 5: { assert(!result); part.hold = get32(out + 8); const std::vector<uint8_t> body(9000, 'r'); two(part.hold, 9000); give(body.data(), 9000); length(8); code = 5u << 24 | 2u << 16 | 1u << 8; break; }
        case 6: assert(!result); give(&part.hold, 4); code = 3u << 24 | 1u << 16; break;
        default: part.done = true; if (!part.end) return;   // nothing more to ask: the question stays over there
            r = 39; part.end = false; break;
        }
        if (!b.empty()) memcpy(in, b.data(), b.size()); put32(to, part.call); put32(to + 4, whom); put32(to + 8, code); put32(to + 12, uint32_t(b.size()));
    }
    uint8_t o[12]; memcpy(o, d + 8, 8); put32(o + 8, uint32_t(r)); part.out.push_back({o, o + 12});
}
static void sensorService(void *, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *d, uint32_t k)
{
    assert(port == 33 && from == surfaceSensors::kDataPort && k > 40 && !d[0] && d[3] == 0x20);
    const uint8_t taken[] = {2, d[1], d[2], 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0}; (void)qcom_qrtr_send_data(q, port, node, from, taken, sizeof taken);
    if (!part.done) return;                                 // no sensor before its files are served
    const std::string text(reinterpret_cast<const char *>(d), k);
    const uint32_t id = qsh_rd32(d + 12 + 2 + 18 + 1);      // behind the sensor's number, 2 + 2 * 9 bytes, and the field's key
    uint8_t b[200], e[64]; qshpb_writer w, v; size_t m; qshpb_writer_init(&v, e, sizeof e); uint32_t kind = 0; QshSuid whose = {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH};
    if (id == 512 && text.find("ambient_light") != std::string::npos) { kind = 768; qshpb_put_bytes(&v, 1, reinterpret_cast<const uint8_t *>("ambient_light"), 13); qshpb_submsg_begin(&v, 2, &m); qshpb_put_fixed64(&v, 1, 7); qshpb_put_fixed64(&v, 2, 8); qshpb_submsg_end(&v, m); }
    else if (id == 514) { kind = 1025; whose = {7, 8}; const float lux = 100; uint8_t p[4]; memcpy(p, &lux, 4); qshpb_put_bytes(&v, 1, p, 4); }
    else return;
    qshpb_writer_init(&w, b, sizeof b); qshpb_submsg_begin(&w, 1, &m); qshpb_put_fixed64(&w, 1, whose.low); qshpb_put_fixed64(&w, 2, whose.high); qshpb_submsg_end(&w, m);
    qshpb_submsg_begin(&w, 2, &m); qshpb_put_fixed32(&w, 1, kind); qshpb_put_bytes(&w, 3, e, v.pos); qshpb_submsg_end(&w, m);
    std::vector<uint8_t> o = {4, 0, 0, 0x21, 0, 0, 0, 1, 8, 0, 9, 9, 9, 9, 9, 9, 9, 9, 2, 0, 0, 0, 0}; assert(w.pos < 200); o[5] = uint8_t(16 + w.pos); o[19] = uint8_t(2 + w.pos); o[21] = uint8_t(w.pos); o.insert(o.end(), b, b + w.pos);
    (void)qcom_qrtr_send_data(q, port, node, from, o.data(), o.size());
}
static void processor()
{
    if (!started || silent) return;
    while (!micDeaf && !reads.empty() && now >= captureDue) {             // a period heard: the oldest buffer filled and given back
        int16_t *to = reinterpret_cast<int16_t *>(chip[kLowBuffer].data() + (reads[0].low - kLowBuffer));
        for (unsigned i = 0; i < 480; ++i, ++captured) { to[2 * i] = heardWave(captured); to[2 * i + 1] = static_cast<int16_t>(heardWave(captured) + 4); }
        uint8_t done[36] = {}, o2[512];
        const uint32_t bytes = 1920;
        memcpy(done + 4, &reads[0].low, 4); done[8] = 1; done[12] = 0x44; memcpy(done + 16, &bytes, 4);
        const GprPacket r2 = {0, 0, 0, 2, 1, reads[0].to, reads[0].from, reads[0].token, AR_OP_READ_DONE, nullptr, 0};
        const uint32_t k2 = gpr_encode(o2, sizeof o2, &r2, done, sizeof done);
        assert(k2); dsp.out.push_back({o2, o2 + k2});
        reads.erase(reads.begin());
        captureDue += 10000000ull;
    }
    if (!dsp.up) {
        dsp.memory = {chip[kSmem].data(), uint32_t(kSmemBytes)};
        assert(!qcom_smem_partition(&dsp.memory, 2, 0, &dsp.part));
        assert(peerItem(429) && !strncmp(reinterpret_cast<char *>(peerItem(429)) + 20, "master-kernel", 13));
        assert(!qcom_smem_alloc(&dsp.memory, &dsp.part, 443, QCOM_SMP2P_ITEM_BYTES));
        QcomSmp2p s = {}; qcom_smp2p_init_out(&s, reinterpret_cast<uint32_t *>(peerItem(443)), 2, 0);
        const int e = qcom_smp2p_add_entry(&s, "slave-kernel"); qcom_smp2p_update(&s, e, 7, crash ? 1 : 2);
        dsp.up = true;
        return;
    }
    if (!dsp.linked) {
        uint32_t n; auto *w = reinterpret_cast<uint32_t *>(peerItem(478)); uint8_t *in = peerItem(479, &n);
        if (!w || !in) return;
        assert(!qcom_smem_alloc(&dsp.memory, &dsp.part, 480, 0x4000));
        const QcomGlinkFifo tx = {&w[3], &w[2], peerItem(480), 0x4000}, rx = {&w[1], &w[0], in, n};
        qcom_glink_init(&dsp.link, tx, rx, nullptr, nullptr);
        qcom_qrtr_init(&dsp.names, 5, [](void *, const uint8_t *d, uint32_t k) { routerQueue.push_back({d, d + k}); return 0; }, nullptr);
        qcom_qrtr_add_service(&dsp.names, 0x42, 1, 9, answers, nullptr);
        sensorAsked = 0;                                    // the sensor service: takes a request, says so, and names no sensor
        if (peek) qcom_qrtr_add_service(&dsp.names, 400, 1, 33, [](void *, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *d, uint32_t k) {
            assert(port == 33 && from == surfaceSensors::kPort && k > 20 && !d[0] && d[3] == 0x20); ++sensorAsked;
            const uint8_t taken[] = {2, d[1], d[2], 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0}; (void)qcom_qrtr_send_data(q, port, node, from, taken, sizeof taken); }, nullptr);
        if (sens) {
            qcom_qrtr_add_service(&dsp.names, 400, 1, 33, sensorService, nullptr);
            static const QcomGlinkClient f = {[](void *, QcomGlinkChannel *, int) {}, partIn};
            part.c = qcom_glink_channel(&dsp.link, "fastrpcglink-apps-dsp", 256, 8, part.store, &f, nullptr, 1);
        }
        static const QcomGlinkClient r = {[](void *, QcomGlinkChannel *, int up) { if (up) qcom_qrtr_start(&dsp.names); }, [](void *, QcomGlinkChannel *, const uint8_t *d, uint32_t k) { qcom_qrtr_receive(&dsp.names, d, k); }};
        dsp.router = qcom_glink_channel(&dsp.link, "IPCRTR", 1200, 8, dsp.a, &r, nullptr, 1);
        dsp.linked = true;
    }
    assert(qcom_glink_poll(&dsp.link) >= 0);
    const int where = qcom_qrtr_find_remote(&dsp.names, QCOM_SERVLOC_SERVICE);
    if (where >= 0 && !dsp.asked) {
        static const char name[] = "avs/audio";
        uint8_t q[7 + 3 + sizeof name - 1] = {0, 1, 0, 0x21, 0, 3 + sizeof name - 1, 0, 1, sizeof name - 1, 0}; memcpy(q + 10, name, sizeof name - 1);
        dsp.asked = !qcom_qrtr_send_data(&dsp.names, 9, dsp.names.remote[where].node, dsp.names.remote[where].port, q, sizeof q);
    }
    if (dsp.told && !dsp.open) { static const QcomGlinkClient c2 = {[](void *, QcomGlinkChannel *, int) {}, audioIn}; dsp.audio = qcom_glink_channel(&dsp.link, "adsp_apps", 512, 20, dsp.b, &c2, nullptr, 1); dsp.open = true; }
    while (!routerQueue.empty() && qcom_glink_send(&dsp.link, dsp.router, routerQueue[0].data(), routerQueue[0].size()) == 0) routerQueue.erase(routerQueue.begin());
    while (!part.out.empty() && qcom_glink_send(&dsp.link, part.c, part.out[0].data(), part.out[0].size()) == 0) part.out.erase(part.out.begin());
    while (!dsp.out.empty() && qcom_glink_send(&dsp.link, dsp.audio, dsp.out[0].data(), dsp.out[0].size()) == 0) dsp.out.erase(dsp.out.begin());
}
static unsigned budget;
// The audio server and UniXNU-sheng's plug-in, as far as this driver sees them: once the device is there it asks for the memory,
// starts, writes every frame a lead ahead of its time (the frame's own sample time, folded, so what is played can be checked),
// stops, and does both once more.
static unsigned serverTurns;
static uint64_t serverWritten, firstWritten[2];
extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type);
extern "C" int sheng_audio_request(uint32_t selector);
static int16_t tune(uint64_t t) { return static_cast<int16_t>(t % 20000 + 1); }
extern "C" void surface_audio_sleep(int sleeping);
extern "C" int surface_sound_ceiling(int percent);
extern "C" int surface_tone_ask(int percent);

static bool noTone;
static int checkTest;                                       // the step-by-step check of the start is asked for after the second sound
extern "C" int surface_sound_check(int which);
extern "C" int surface_mic_setting(int setting);
static std::vector<int16_t> heard;                          // what the audio server read from the input ring, frame by frame; 0 where nothing was there
static uint64_t serverRead;
static bool sleepTest;                                      // the system sleeps in the middle of the first sound and comes back
static size_t playedAsleep[2];
static void audioServer()
{
    static bool inside;
    if (inside || !gSound || native_audio_service[0] != 1) return;
    const unsigned turn = ++serverTurns;
    if (sleepTest && (turn == 700 || turn == 705 || turn == 900)) {
        inside = true;                                      // the announcement waits on another thread in the machine; here the driver's own turn does the stopping afterwards
        if (turn == 700) surface_audio_sleep(1);
        if (turn == 705) { assert(!gSound->running); playedAsleep[0] = played.size(); }
        if (turn == 900) { assert(!gSound->running); playedAsleep[1] = played.size(); surface_audio_sleep(0); }
        inside = false;
    }
    ShengAudioControl *c = gSound->c;
    if (turn == 1) {
        assert(sheng_audio_memory(ShengAudioMemoryControl)->getBytesNoCopy() == c && sheng_audio_memory(ShengAudioMemoryOutput) && sheng_audio_memory(ShengAudioMemoryInput) && !sheng_audio_memory(3));
        assert(gSound->control->retains == 1 && c->magic == SHENG_AUDIO_MAGIC && c->version == SHENG_AUDIO_VERSION && c->rate == 48000 && c->ring_frames == 65536 && c->period_frames == 480);
        assert(c->lead_frames == 1440 && c->zero_period_frames == 65536 && c->ticks_per_frame_q32 == (1000000000ull << 32) / 48000 && c->out_anchor_host && !c->state);
        assert(sheng_audio_request(9) == -1 && !sheng_audio_request(ShengAudioStartInput) && !sheng_audio_request(ShengAudioStopInput) && !gSound->want);
    }
    if (turn == 2100 && !sleepTest && !noTone) {                       // between the two sounds: the tone once more, twice as loud as at the start; and not at a level out of range
        assert(surface_tone_ask(0) == -1 && surface_tone_ask(31) == -1 && surface_tone_ask(20) == 0);
        toneBuffers = 0; tonePeak = 0;
    }
    if (turn == 600 && !sleepTest) assert(surface_tone_ask(10) == 0);       // while sound plays: refused with a line
    if (checkTest && (turn == 700 || turn == 3400)) assert(surface_sound_check(checkTest) == 0);     // while sound plays: a line; later: done
    if (micTest && turn >= 400 && turn < 1000) {            // somebody records: the plug-in reads the input ring up to its safety offset behind now, and notes it
        ShengAudioDiag *d = reinterpret_cast<ShengAudioDiag *>(reinterpret_cast<uint8_t *>(c) + SHENG_AUDIO_DIAG_OFFSET);
        const uint64_t t = surfaceSound::framesAt(now, c->out_anchor_host, c->ticks_per_frame_q32), to = t - c->in_lead_frames;
        uint64_t from = serverRead > to - 512 ? serverRead : to - 512;
        const int32_t behind = static_cast<int32_t>(t - from);
        if (!d->behind_max || behind < d->behind_min) d->behind_min = behind;
        if (behind > d->behind_max) d->behind_max = behind;
        const int16_t *ring = static_cast<const int16_t *>(gSound->in->getBytesNoCopy());
        const bool ready = c->state & ShengAudioInputReady;
        if (!ready || to > c->in_written) d->in_misses = d->in_misses + 1;
        for (; from < to; ++from) heard.push_back(ready && from < c->in_written ? ring[from % 65536] : 0);
        serverRead = to;
    }
    const bool playing = (turn >= 5 && turn < 1505) || (turn >= 2600 && turn < 3100);
    if (turn == 5 || turn == 2600) { assert(!sheng_audio_request(ShengAudioStartOutput)); serverWritten = 0; }
    if (turn == 1505 || turn == 3100) assert(!sheng_audio_request(ShengAudioStopOutput));
    if (!playing || !gSound->running) return;               // the audio server's start returns when sound runs (round 82), and it writes from then on
    const uint64_t at = surfaceSound::framesAt(now, c->out_anchor_host, c->ticks_per_frame_q32) + c->lead_frames, to = at + 512;
    uint64_t t = serverWritten > at ? serverWritten : at;
    if (!serverWritten) firstWritten[turn >= 2600] = t;
    int16_t *ring = static_cast<int16_t *>(gSound->out->getBytesNoCopy());
    for (; t < to; ++t) {
        if (t < c->out_consumed) continue;
        ring[2 * (t % 65536)] = static_cast<int16_t>(ring[2 * (t % 65536)] + tune(t));
        ring[2 * (t % 65536) + 1] = static_cast<int16_t>(ring[2 * (t % 65536) + 1] + tune(t));
    }
    serverWritten = to;
    c->out_written = to;
}
void IOSleep(unsigned ms)
{
    now += ms * 1000000ull;
    if (twoThere) {                                         // the link changes bank when all its devices are told to
        uint32_t *l = words(kSpeakerLink);
        const uint32_t told = l[0x5020 / 4];
        if ((told >> 20 & 0xf) == 15) l[0x104c / 4] = (told & 0xffff) == 0x70;
    }
    uint32_t *a = words(kAoss);                             // the always-on processor answers a little later
    if (a[9] == 0xffff) { a[10] = 0xffff; a[3] = 0xffff; }
    if (a[11] == 0xffff) { a[12] = 0xffff; a[5] = 0xffff; }
    if (a[0x100 / 4]) { assert(!strncmp(reinterpret_cast<char *>(a) + 0x104, "{class: image, res: load_state, name: adsp, val: on}", 52)); a[0x100 / 4] = 0; calls.push_back("told"); }
    uint32_t *r = words(kRsc) + kTcs / 4;
    if (r[(672 + 0x24) / 4] == (1u << 16 | 1u << 24)) {
        if (r[(672 + 0x38) / 4] == 0x50000) { const uint32_t v = r[(672 + 0x3c) / 4]; assert(v == 0x60003fff || v == 0x40000000); calls.push_back(v >> 29 & 1 ? "bus" : "bus off"); }   // the bus voter: no average, the highest peak; or taken back
        else { assert(r[(672 + 0x3c) / 4] == 2 && r[(672 + 24 + 0x3c) / 4] == 1 && r[(672 + 0x38) / 4] == 0x30010); calls.push_back("rails"); }
        r[1] = 2; r[(672 + 0x24) / 4] = 0;
    }
    for (unsigned i = 0; i < (ms < 5 ? ms : 5); ++i) processor();
    audioServer();
    if (!budget--) throw Ended();
}
void IODelay(unsigned) {}

static std::vector<uint8_t> image(uint32_t base)
{
    std::vector<uint8_t> f(0x680);
    auto p16 = [&](size_t a, uint16_t v) { memcpy(&f[a], &v, 2); }; auto p32 = [&](size_t a, uint32_t v) { memcpy(&f[a], &v, 4); };
    memcpy(f.data(), "\x7f" "ELF", 4); f[4] = f[5] = f[6] = 1; p16(16, 2); p16(18, 164); p32(28, 52); p16(40, 52); p16(42, 32); p16(44, 4);
    const uint32_t ph[4][6] = {{0, 0, 0, 180, 0, 7u << 24}, {0, 0x200, 0, 0x40, 0x40, 2u << 24}, {1, 0x400, base, 0x100, 0x100, 1u << 27 | 5}, {1, 0x600, base + 0x1000, 0x80, 0x200, 1u << 27 | 6}};
    for (unsigned i = 0; i < 4; ++i) { const size_t o = 52 + 32 * i; p32(o, ph[i][0]); p32(o + 4, ph[i][1]); p32(o + 8, ph[i][2]); p32(o + 12, ph[i][2]); p32(o + 16, ph[i][3]); p32(o + 20, ph[i][4]); p32(o + 24, ph[i][5]); p32(o + 28, 0x1000); }
    for (size_t i = 0x200; i < f.size(); ++i) f[i] = uint8_t(rand());
    return f;
}
constexpr uint64_t kResetPin = 0x0f100000ull + 204ull * 0x1000ull;      // the amplifiers' two control lines, a page each
constexpr uint64_t kBusPins = 0x07760000ull + 10ull * 0x1000ull;        // the speaker link's clock and data pins, a page each
static uint32_t linkVersion;
extern "C" int surface_rail_on(const char *name, unsigned millivolt) { calls.push_back(std::string("rail ") + name + " " + std::to_string(millivolt)); return 0; }
static void reset()
{
    chip.clear(); shared.clear(); calls.clear(); log_.clear(); routerQueue.clear(); dsp = Peer(); started = false; budget = 60000; g = nullptr; gState = 0; gTranslated = nullptr; gSound = nullptr; gTonePlayed = false; gGraphQuiet = false;
    part.c = nullptr; part.out.clear(); part.call = 0; part.number.clear(); part.before.clear(); part.done = false; lights.clear(); gSensorRest = 0; gSide = -1; gSideAsked = 0;
    played.clear(); playedAt.clear(); serverTurns = 0; serverWritten = 0; reads.clear(); captured = 0; captureDue = 0; heard.clear(); serverRead = 0; classesRegistered = 0; for (auto &word : native_audio_service) word = 0;
    for (auto r : {std::pair<uint64_t, uint64_t>{kSmem, kSmemBytes}, {kMutex, 0x1000}, {kIpcc, 0x1000}, {kAoss, 0x1000}, {kRsc, 0x10000}, {kCommands, kCommandsBytes}, {kSmmu, 0x20000}, {kCode, kCodeBytes}, {kTree, kTreeBytes}, {kSpeakerLink, 0x6000}, {kSpeakerBlock, 0x1000}, {kResetPin, 0x2000}, {kBusPins, 0x2000}, {kMicPins, 0x2000}, {0x07660000ull, 0x1000}, {0x92870000ull, 0x80000}, {0x928f0000ull, 0x10000}, {0x934f0000ull, 0x10000}})
        chip[r.first].assign(r.second, r.first == kCode || r.first == kTree ? 0xee : 0);
    uint32_t *m = words(kSmem); const uint32_t toc = (kSmemBytes - 0x1000) / 4;
    m[toc] = 0x434f5424; m[toc + 1] = 1; m[toc + 2] = 2;
    const uint32_t parts[2][3] = {{0x1000, 0x8000, 0xfffefffe}, {0x10000, 0x20000, 0u | 2u << 16}};
    for (unsigned i = 0; i < 2; ++i) { uint32_t *e = m + toc + 8 + 12 * i; e[0] = parts[i][0]; e[1] = parts[i][1]; e[3] = parts[i][2]; e[4] = 64; uint32_t *p = m + parts[i][0] / 4; p[0] = 0x54525024; p[1] = parts[i][2]; p[2] = parts[i][1]; p[3] = 32; p[4] = parts[i][1]; }
    if (sens) { QcomSmem q = {chip[kSmem].data(), uint32_t(kSmemBytes)}; QcomSmemPartition c; uint32_t at, n; assert(!qcom_smem_partition(&q, 0xfffe, 0xfffe, &c) && !qcom_smem_alloc(&q, &c, 137, 200) && !qcom_smem_find(&q, &c, 137, &at, &n)); m[at / 4 + 1] = 728; m[at / 4 + 2] = 2u << 16 | 1; }
    uint32_t *a = words(kAoss); a[0] = 0x4d41494c; a[1] = 1; a[13] = 0x80; a[14] = 0x100;
    words(kSpeakerLink)[0] = linkVersion; words(kResetPin)[0] = 0x1c3; words(kResetPin)[1] = 0; words(kResetPin)[0x400] = 0x1c1; words(kResetPin)[0x401] = 1;
    words(kBusPins)[0] = 0x1c5; words(kBusPins)[0x400] = 0x3c1;
    words(kMicPins)[0] = 0x101; words(kMicPins)[1] = 0; words(kMicPins)[0x400] = 0x001; words(kMicPins)[0x401] = 1;
    words(0x07660000ull)[0x094 / 4] = 0x80; words(0x07660000ull)[0x400 / 4] = 0x10; words(0x07660000ull)[0x480 / 4] = 0x10;
    if (twoThere) { uint32_t *l = words(kSpeakerLink); l[0x5064 / 4] = 1; l[0x1090 / 4] = 1u << 2 | 2u << 4; l[0x5050 / 4] = 1u << 16; l[0x5040 / 4] = 0xf45;
                    l[0x538 / 4] = 0x02170221; l[0x540 / 4] = 0x02170220; }
    dsp.graph.clear(); dsp.mapped = 0;
    uint32_t *r = words(kRsc); r[0] = 0x00030001; r[(kTcs + 672 + 0x28) / 4] = 1;
    uint8_t *db = chip[kCommands].data(); auto p16 = [&](size_t o, uint16_t v) { memcpy(db + o, &v, 2); }; auto p32 = [&](size_t o, uint32_t v) { memcpy(db + o, &v, 4); };
    p32(0, 1); p32(4, 0x0c0330db); p16(8, 3); p16(10, 0); p16(12, 72); p16(14, 3);
    memcpy(db + 144, "lcx.lvl", 7); p32(144 + 16, 0x30010); p16(144 + 20, 6); p16(144 + 22, 0); memcpy(db + 168, "lmx.lvl", 7); p32(168 + 16, 0x30020); p16(168 + 20, 4); p16(168 + 22, 6);
    memcpy(db + 192, "LP0", 3); p32(192 + 16, 0x50000);     // the audio subsystem's bus voter
    p16(216, 16); p16(218, 64); p16(220, 256); p16(222, 16); p16(224, 256);
    // The unit: 128 stream entries, 8 contexts after 16 pages of 4 KiB, 4 KiB tables, 36 bits out.
    made.clear();
    uint32_t *u = words(kSmmu); u[8] = 0x80 | (plain ? 0 : 1u << 27) | (noStage ? 0 : 1u << 30); u[9] = 3u << 28 | 8; u[10] = 1u << 12 | 5u << 8 | 1u << 4;
    if (busy) for (unsigned b = 0; b < 8; ++b) u[(0x10000 + 0x1000 * b) / 4] = 1;
    if (named) { u[0x200 + 5] = 1u << 31 | 0x2000; u[0x300 + 5] = 7; }
    if (blocked) u[0] = 1u << 10; else { u[0x200 + 3] = 1u << 31 | 0x80u << 16 | 0x1000; u[0x300 + 3] = 1u << 16; }
    if (lite) { QcomSmem s = {chip[kSmem].data(), uint32_t(kSmemBytes)}; QcomSmemPartition p; assert(!qcom_smem_partition(&s, 0, 2, &p)); uint32_t at, n; assert(!qcom_smem_alloc(&s, &p, 443, QCOM_SMP2P_ITEM_BYTES) && !qcom_smem_find(&s, &p, 443, &at, &n)); QcomSmp2p q = {}; qcom_smp2p_init_out(&q, m + at / 4, 2, 0); qcom_smp2p_update(&q, qcom_smp2p_add_entry(&q, "slave-kernel"), 7, 6); }
}
static int run(unsigned l) { level = l; reset(); try { surface_audio_probe(); } catch (Ended &) {} return gState; }
static bool said(const char *t) { return log_.find(t) != std::string::npos; }
static size_t at(const char *c) { for (size_t i = 0; i < calls.size(); ++i) if (calls[i] == c) return i; assert(!"not called"); return 0; }

int main()
{
    file[0] = image(0x8d800000); file[1] = image(0x89e00000);
    for (unsigned round = 0; round < 40; ++round) {
        wantBridges = round & 1;
        assert(run(2) == 1);
        assert(dsp.told && dsp.queries == 4 && dsp.clocks.size() == 3 && said("the processor answers") && said("speaker link:") && shared.empty());
        assert(at("told") < at("rails") && at("rails") < at("bus") && at("bus") < at("header 36") && at("header 36") < at("start 36") && at("start 36") < at("header 1") && at("header 1") < at("start 1"));
        assert(!wantBridges || at("bridges") < at("header 36"));
    }
    assert(run(1) == 0 && calls.empty() && said("passes=1"));                               // looking changes nothing
    assert(run(0) == 0 && log_.empty());
    noFirmware = true;  assert(run(2) == -45 && calls.empty()); noFirmware = false;
    blocked = true;     assert(run(2) == -44 && calls.empty()); blocked = false;
    // Level 3: the unit that lets no unknown stream through gets an entry for this processor, in its highest free place, and the start goes on.
    blocked = true;     assert(run(3) == 1 && said("place 127 of 128, looks right 1") && said(": made") && words(kSmmu)[0x200 + 127] == (1u << 31 | 0x1000) && words(kSmmu)[0x300 + 127] == 1u << 16);
    plain = true;       assert(run(3) == -44 && calls.empty() && said("not made") && !words(kSmmu)[0x200 + 127]); plain = false; blocked = false;
    assert(run(3) == 1 && !said("entry for stream"));                                       // open already: nothing is written
    // Level 4: one look at the speaker bus. The model's link never makes frames, so nobody answers; everything is put back as found.
    linkVersion = 0x03010000;
    assert(run(4) == 1 && said("speaker bus: supplies 0/0, reset pin 1c3/0") && said("link -2: version=3010000 frames=0") && said("who answers"));
    assert(said("speaker bus: its pins 1c5 3c1 now 808 80a, control lines 1c3/0 1c1/1") && !said("amplifier 1"));   // the link gets its two pins
    assert(std::count(calls.begin(), calls.end(), "rail L15B_E0 1800") == 1 && std::count(calls.begin(), calls.end(), "rail L18B_E0 1200") == 1);
    assert(words(kResetPin)[0] == 0x1c3 && words(kResetPin)[1] == 0 && !words(kSpeakerBlock)[0] && !words(kSpeakerBlock)[1] && !words(kSpeakerBlock)[2] && !words(kSpeakerLink)[1]);
    assert(words(kResetPin)[0x400] == 0x1c1 && words(kResetPin)[0x401] == 1 && words(kBusPins)[0] == 0x1c5 && words(kBusPins)[0x400] == 0x3c1);
    // Frames run and two devices are there (one attached, one with an alert): each is asked for its six registers. The model's link is
    // plain memory and answers with a wrong command number, so none is read, and that is what the line says.
    twoThere = true;
    assert(run(4) == 1);
    assert(said("link 0: version=3010000 frames=1 devices=24 (2 attached after 0 ms)") && said("amplifier 1 (state 1): chip 00 00 00 00, bus 00, kind 00; 6 of 6 not read"));
    assert(said("amplifier 2 (state 2)") && !said("amplifier 3") && words(kBusPins)[0] == 0x1c5 && words(kResetPin)[0x401] == 1);
    // Level 5: each amplifier is also set up. The model's link answers no read, so the set-up stops before its first write.
    assert(run(5) == 1 && said("amplifier 1 (state 1)") && !said("set up"));
    // ... and the speaker block's path is switched on, read back and put back: the block's registers are as before.
    assert(said("speaker path: 32 words, 0 read back otherwise") && said("inputs were 0 0; paths 24 24") && said("speaker path: 20 ms on: paths 24 24"));
    for (unsigned i = 3; i < 0x400; ++i) assert(!words(kSpeakerBlock)[i]);
    // Both amplifiers get a stream (the right one, identity ending in 1, on the master's port 4; the left on port 1); the model's
    // devices answer no read, so the output stages say -1. No tone below level 6.
    assert(said("speaker link: 2 streams on: 0, bank 0 to 0, master 1ff0207 1ff0107") && said("amplifier 1 output on: -1") && said("streams off: 0") && !said("tone:"));
    assert(dsp.graph.empty());
    // Level 6, the tone: the device and the stream opened and set, the buffer made known with the stream's number above its address,
    // prepared and started device first, three buffers, stopped and closed stream first, the buffer forgotten. The buffer is the end
    // of the AV1 encoder firmware's region below 4 GiB, tried page by page, and its two streams pass through the unit; no context is touched.
    assert(run(6) == 1);
    assert(said("I/O memory unit: entries: 3:1000/80>10000") && said("1 entries in use of 128: 0 sent to a context, 1 let through, 0 refused"));
    assert(said("tone: buffer in memory kept for a firmware that is not loaded, at 928f0000: opened 1, every page reads and writes 1; stream entries 1 1"));
    assert(said("buffer 3 taken after") && said("buffer 12 taken after") && !said("buffer 7 taken") && said("tone: buffer forgotten: answer 2001005, status 0") && !said("translation") && !said("next:"));
    assert(said("amplifier 1 while the tone plays: -1") && said("amplifier 2 while the tone plays"));                      // read in the middle; the model's devices answer no read
    refuseAt = 13;                                          // the third buffer is refused: the tone ends there, and everything is stopped and closed
    assert(run(6) == 1 && said("buffer 2 taken after") && said("tone: buffer 3 not played: answer 2001005, status 2") && !said("while the tone plays") && said("buffer forgotten"));
    assert(dsp.graph.size() == 18 && dsp.graph[13] == AR_OP_GRAPH_STOP && dsp.graph[17] == AR_OP_MEM_UNMAP);
    refuseAt = 0;
    assert(run(6) == 1);
    const std::vector<uint32_t> whole = {AR_OP_GRAPH_OPEN, AR_OP_SET_CFG, AR_OP_GRAPH_OPEN, AR_OP_SET_CFG, AR_OP_SET_CFG, AR_OP_MEM_MAP, AR_OP_GRAPH_PREPARE, AR_OP_GRAPH_PREPARE,
        AR_OP_GRAPH_START, AR_OP_GRAPH_START, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE,
        AR_OP_WRITE, AR_OP_WRITE, AR_OP_GRAPH_STOP, AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE, AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP};
    assert(dsp.graph == whole && dsp.mapped == (1ull << 32 | kLowBuffer) && said("after the tone") && said("streams off: 0"));
    {
        const uint32_t *u = words(kSmmu);
        assert(u[0x200 + 127] == (1u << 31 | 0x80u << 16 | 0x1001) && u[0x300 + 127] == 1u << 16 && u[0x200 + 126] == (1u << 31 | 0x20u << 16 | 0x1061) && u[0x300 + 126] == 1u << 16);
        for (unsigned b = 0; b < 8; ++b) assert(!u[(0x10000 + 0x1000 * b) / 4] && !u[0x1000 / 4 + b]);                  // no context written
        const int16_t *sound = reinterpret_cast<const int16_t *>(chip[kLowBuffer].data());
        bool loud = false; for (unsigned i = 0; i < 32768; ++i) loud |= sound[i] != 0;
        assert(loud);                                                                                                 // the tone was written into that memory
    }
    assert(said("frame signal: clock 0, was 0 0 0, now 1 1 2") && !words(0x07660000ull)[0] && !words(0x07660000ull)[1] && !words(0x07660000ull)[0x20]);   // on for the tone, put back
    for (unsigned i = 3; i < 0x400; ++i) assert(!words(kSpeakerBlock)[i]);
    // The stream is refused (the third request): the device, which was opened, is closed; nothing else is asked.
    refuseAt = 3;
    assert(run(6) == 1 && said("tone: stream opened: answer 2001005, status 2") && !said("buffer made known") && !said("stream closed") && said("device closed"));
    assert((dsp.graph == std::vector<uint32_t>{AR_OP_GRAPH_OPEN, AR_OP_SET_CFG, AR_OP_GRAPH_OPEN, AR_OP_GRAPH_CLOSE}));
    refuseAt = 6;                                         // the buffer is refused: both are closed, nothing is started or forgotten
    assert(run(6) == 1 && said("buffer made known: answer 2001005, status 2") && !said("prepared") && !said("buffer forgotten"));
    assert(dsp.graph.size() == 8 && dsp.graph[6] == AR_OP_GRAPH_CLOSE && dsp.graph[7] == AR_OP_GRAPH_CLOSE);
    refuseAt = 0;
    stuck = true;                                           // that memory takes no write: no entry is made, the processor is asked nothing
    assert(run(6) == 1 && said("opened 1, every page reads and writes 0; stream entries 0 0") && !said("device opened") && dsp.graph.empty() && said("streams off: 0"));
    assert(!words(kSmmu)[0x200 + 127] && !words(kSmmu)[0x300 + 127]);
    stuck = false;
    kernelsPage = 0x928f3;                                  // one page of the first place is the kernel's: the old one, beside the video firmware
    kLowBuffer = 0x934f0000ull;
    assert(run(6) == 1 && said("at 934f0000: opened 1, every page reads and writes 1; stream entries 1 1") && dsp.graph == whole && surface_audio_buffer() == kLowBuffer);
    kernelsPage = 0;
    kLowBuffer = 0x928f0000ull;
    // Level 7, the translated way (not in the menu since boots 54 and 55): the buffer lies above 4 GiB, as all of this machine's
    // kernel memory does; the unit's highest free context translates the address the processor is told to it, page by page, and
    // both of the buffer's streams are sent to that context. Every step is named before it is taken.
    assert(run(7) == 1);
    assert(said("translation: context 7 of 8 (entries read 1), tables 0 (3 pages, 16 leaves), context 0 (phase 5, ") && said("on 1, fault 0)"));
    assert(said("tone: buffer there (65536 bytes in one piece, above 4 GiB), context 7, stream entries 1 1") && said("buffer 3 taken after") && said("tone: buffer forgotten: answer 2001005, status 0"));
    assert(said("next: the whole unit opened") && said("next: a context's control word read; the context, its place (7 17000)") && said("next: a word written at, the word (17000 0)") &&
           said("next: a double word written at, the word (17020 ") && said("next: the first stream sent to the context (7 0)") && said("next: the second stream sent to the context (7 0)"));
    {
        const uint32_t *u = words(kSmmu);
        assert(u[0x200 + 127] == (1u << 31 | 0x80u << 16 | 0x1001) && u[0x300 + 127] == 7 && u[0x200 + 126] == (1u << 31 | 0x20u << 16 | 0x1061) && u[0x300 + 126] == 7);
        assert((u[0x17000 / 4] & 1) && u[0x1000 / 4 + 7] == 0x1f300 && u[0x1800 / 4 + 7] == 1 && !u[(0x17000 + 0x58) / 4]);
        const uint64_t buffer = walked(7, 0x10000000);
        assert(buffer >> 32 && !(buffer & 0xfff) && made.count(buffer) && made[buffer]->size == 65536);
        for (uint32_t page = 0; page < 16; ++page) assert(walked(7, 0x10000000 + 4096 * page) == buffer + 4096 * page);
        assert(!walked(7, 0x10000000 - 4096) && !walked(7, 0x10010000) && !walked(7, 0) && said("I/O memory unit after the tone: context 7: on 1, fault status 0"));
    }
    assert(dsp.graph == whole && dsp.mapped == (1ull << 32 | 0x10000000) && said("streams off: 0"));
    named = true;                                           // the highest context is somebody's (a stream entry names it): the next one is taken
    assert(run(7) == 1 && said("translation: context 6 of 8") && said("context 6, stream entries 1 1") && words(kSmmu)[0x300 + 127] == 6 && words(kSmmu)[0x300 + 5] == 7);
    assert(!(words(kSmmu)[0x17000 / 4] & 1) && (words(kSmmu)[0x16000 / 4] & 1) && walked(6, 0x10000000) && dsp.graph == whole && said("2 entries in use of 128: 1 sent to a context, 1 let through"));
    named = false;
    busy = true;                                            // every context is on already: nothing is written, the processor is asked nothing
    assert(run(7) == 1 && said("translation: context -1 of 8") && said("context -1, stream entries 0 0") && !said("device opened") && dsp.graph.empty() && said("streams off: 0"));
    assert(!words(kSmmu)[0x200 + 127] && !words(kSmmu)[0x300 + 127] && !words(kSmmu)[0x1000 / 4 + 7]);
    busy = false;
    noStage = true;                                         // a unit without first-stage translation: the same
    assert(run(7) == 1 && said("no translation: control=") && said("looks right 0") && !said("device opened") && dsp.graph.empty() && !words(kSmmu)[0x200 + 127]);
    noStage = false;
    // Level 8, the sound device for macOS: after the tone the path stays up, the service is published, and the audio server's starts
    // and stops are followed. What the processor gets: four periods of silence, then every period of the timeline in order, each
    // frame once, from the first the plug-in wrote to the last, in the eight buffers in turn; then the graph is taken down.
    loudest = 100;
    assert(run(8) == 1 && said("buffer 12 taken after") && said("sound: device for macOS published (service state 1): ring of 65536 frames, 30 ms ahead, period 480 frames, 20833 ticks a frame, loudest 100% of full scale"));
    assert(classesRegistered == 1 && gSound && !gSound->running && !gSound->failures && gSound->starts == 2 && !gSound->refused && !gSound->leftOut && !gSound->busy && gSound->requests == 7);
    assert(said("sound: amplifier 1 output on: -1") && said("sound: start 1: playing after") && said("sound: stop 1: ") && said("sound: start 2: playing after") && said("sound: stop 2: "));
    assert(said("sound: device opened: answer 2001005, status 0") && said("sound: buffer forgotten: answer 2001005, status 0") && !said("streams off"));   // the path stays up
    {
        const size_t periods = played.size() / 960;
        assert(periods == gSound->done && periods > 200 && playedAt.size() == periods);
        // Two runs of sound, each: four silent periods first, then the frames the plug-in wrote, each once and in order, to its last.
        size_t at = 0;
        for (unsigned session = 0; session < 2; ++session) {
            const size_t begin = at;
            for (; at < begin + 4 * 480; ++at) assert(!played[2 * at] && !played[2 * at + 1]);
            while (at < played.size() / 2 && !played[2 * at]) ++at;                       // the lead: nothing was written for these times
            assert(at >= begin + 4 * 480 && at < played.size() / 2);                     // since round 82 a period is taken as its time begins: there may be none
            const uint64_t first = firstWritten[session];
            assert(played[2 * at] == tune(first));
            uint64_t t = first;
            for (; at < played.size() / 2 && played[2 * at]; ++at, ++t) assert(played[2 * at] == tune(t) && played[2 * at + 1] == tune(t));
            assert(t - first > (session ? 20000u : 60000u));                              // three seconds and one second of sound, to the last frame written
            while (at < played.size() / 2 && at % 480) { assert(!played[2 * at]); ++at; } // the rest of the last period
        }
        assert(at == played.size() / 2);
        for (size_t i = 1; i < 40; ++i) assert(playedAt[i] < 8);
        const int16_t *ring = static_cast<const int16_t *>(gSound->out->getBytesNoCopy());
        for (unsigned i = 0; i < 2 * 65536; ++i) assert(!ring[i]);                        // nothing left to sound a turn of the ring later
        assert(!(gSound->c->state & (ShengAudioOutputRunning | ShengAudioOutputReady)) && gSound->c->out_consumed == gSound->sent && gSound->c->periods_done == gSound->done);
        const std::vector<uint32_t> last(dsp.graph.end() - 5, dsp.graph.end());
        assert((last == std::vector<uint32_t>{AR_OP_GRAPH_STOP, AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE, AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}));
    }
    assert(said("sound: state=0 processor=") && said("sound: plug-in: loaded 0, opens 0"));   // the line of every minute
    assert(said("tone again: not now, sound is playing") && said("tone again at 20% of full scale: 12 of 12 buffers played") && toneBuffers == 12 && tonePeak > 6500 && tonePeak <= 6554);
    assert(surface_sound_ceiling(-1) == 100 && surface_sound_ceiling(40) == 40 && gSound->ceiling == 13107 && surface_sound_ceiling(3) == 5 && said("sound: loudest now 40% of full scale"));
    // Round 82: the graph stays up after a stop. The tone asked for meanwhile takes it down first; without the tone the second
    // sound finds it up: one start, silence in between, every frame of both sounds once and in order, and down half a minute after the last.
    lingerSeconds = 30;
    assert(run(8) == 1 && gSound->starts == 2 && gSound->kept == 0 && said("tone again at 20% of full scale: 12 of 12 buffers played") && said("sound: stop 1: ") && !gSound->running);
    noTone = true;
    assert(run(8) == 1 && gSound->starts == 1 && gSound->kept == 1 && !gSound->failures && !gSound->refused && !gSound->leftOut && said("sound: stop 1: ") && !said("sound: stop 2: ") && gSound->done > 2000);
    {
        size_t at = 0;
        for (unsigned session = 0; session < 2; ++session) {
            while (at < played.size() / 2 && !played[2 * at]) ++at;
            assert(at < played.size() / 2 && played[2 * at] == tune(firstWritten[session]));
            uint64_t t = firstWritten[session];
            for (; at < played.size() / 2 && played[2 * at]; ++at, ++t) assert(played[2 * at] == tune(t) && played[2 * at + 1] == tune(t));
            assert(t - firstWritten[session] > (session ? 20000u : 60000u));
        }
        for (; at < played.size() / 2; ++at) assert(!played[2 * at]);                     // silence for the half minute it stays up, then down
        assert(said("sound: stays up 30 s, found up 1 times, starts not waited out 0"));
    }
    // Round 84, the microphones. Somebody records from 0.8 s to 2 s into the first sound: reads of the input ring that go on start
    // them (supply, pins, the block's path, the device and the stream, four buffers out), what the processor fills is read in order,
    // each frame once, the mean of both; sound goes on undisturbed meanwhile; three seconds after the last read they are down again
    // (stream and device stopped and closed, path off, pins as they were), with sound's graph still up.
    gMicQuiet = 0;                                          // every frame is compared below: nothing taken from them
    micTest = true;
    clockCreeps = true;                                     // boot 66: a period taken a millisecond after the turn's first look at the time
    assert(run(8) == 1);
    assert(gSound->starts == 1 && gSound->kept == 1 && !gSound->failures && !gSound->refused && !gSound->leftOut && !gSound->busy);
    assert(gMic.starts == 1 && !gMic.failures && !gMic.up && !gMic.refused && !gMic.moved && !gMic.shorts && gMic.periods > 100 && gMic.peak[0] > 5000 && gMic.peak[1] == gMic.peak[0] + 4);
    assert(said("microphones: start 1: supply 0, pins 101/0 1/1 now 244 45, part 0 at 24 dB (clock 1, their clock 3, inputs 10 20, paths 24 24)") && said("microphones: device opened: answer 2001005, status 0"));
    assert(said("microphones: start 1: listening after") && said("microphones: after 2 s: ") && said("microphones: stop 1 (nobody reads): ") && said("part off 0 (0 14 14)") && said("microphones: stream closed: answer 2001005, status 0"));
    assert(calls.end() != std::find(calls.begin(), calls.end(), "rail L1B_E0 1800"));
    assert(words(kMicPins)[0] == 0x101 && words(kMicPins)[1] == 0 && words(kMicPins)[0x400] == 0x001 && words(0x07660000ull)[0x084 / 4] == 0);
    assert(!(gSound->c->state & (ShengAudioInputRunning | ShengAudioInputReady)) && reads.empty());
    {
        size_t at = 0, most = 0, run_ = 0, gaps = 0;
        while (at < heard.size() && !heard[at]) ++at;                               // until they listen: silence
        assert(at > 100 * 48 / 10 && at < heard.size() - 30000);                    // started within a third of a second of reads going on (the first comes 0.8 s in)
        const size_t first = at;
        for (; at + 1 < heard.size(); ++at) {
            if (!heard[at] || !heard[at + 1]) { ++gaps; run_ = 0; continue; }
            const int next = heard[at] == 15011 ? 12 : heard[at] + 1;                          // the mean of n and n + 4 is n + 2; n runs from 10 to 15009
            assert(heard[at + 1] == next);
            if (++run_ > most) most = run_;
        }
        assert(!gaps && most > 30000 && heard[first] >= 12);                        // every frame once and in order, to the last read
    }
    {
        size_t at = 0;
        for (unsigned session = 0; session < 2; ++session) {                        // and sound as without them
            while (at < played.size() / 2 && !played[2 * at]) ++at;
            assert(at < played.size() / 2 && played[2 * at] == tune(firstWritten[session]));
            uint64_t t = firstWritten[session];
            for (; at < played.size() / 2 && played[2 * at]; ++at, ++t) assert(played[2 * at] == tune(t) && played[2 * at + 1] == tune(t));
            assert(t - firstWritten[session] > (session ? 20000u : 60000u));
        }
    }
    assert(surface_mic_mode(-1) == 1 && surface_mic_mode(7) == 1 && surface_mic_gain(-1) == 24 && surface_mic_gain(41) == 24);
    lingerSeconds = 0;                                      // sound stops while they listen: down first, then sound's graph
    assert(run(8) == 1 && gMic.starts == 1 && !gMic.up && said("microphones: stop 1 (nobody reads): ") == false && said("microphones: stop 1 (sound stops): ") && !gSound->failures);
    {
        const auto closed = std::find(dsp.graph.rbegin(), dsp.graph.rend(), AR_OP_MEM_UNMAP);
        assert(closed != dsp.graph.rend() && reads.empty());
    }
    // Round 85, the check of the start: asked for while sound plays it is refused with a line; asked for when nothing plays, sound's
    // graph comes up without the amplifiers, the microphones listen, each stage is switched on and off by itself, the tone
    // plays in between, and the largest sample of every 10 ms is logged with the places of the steps.
    checkTest = 1;
    assert(run(8) == 1 && gSound->starts == 3 && !gSound->failures && gMic.starts == 2 && !gMic.failures && !gMic.up && !gSound->running);     // somebody recorded during the first sound, too
    assert(said("sound check: not now: sound is playing") && said("microphones: stop 2 (the check is over): ") && said("Surface audio: sound check:   0: ") && said("Surface audio: sound check: 140: "));
    assert(gCheck.count > 150 && gCheck.count <= 240 && gCheck.marks == 6 && gCheck.mark[0] > 20 && gCheck.mark[1] > gCheck.mark[0] + 20 && gCheck.mark[2] > gCheck.mark[1] + 20 &&
           gCheck.mark[3] > gCheck.mark[2] + 35 && gCheck.mark[5] > gCheck.mark[4] + 15 && gCheck.mark[5] == gCheck.count);
    for (unsigned i = 0; i < gCheck.count; ++i) assert(gCheck.peak[i] > 400 && gCheck.peak[i] <= 15013);       // what the model's microphones hear, every period
    {
        size_t tone = 0;                                    // the measure went out: 150 ms of the tone at the ceiling, after the two sounds
        for (size_t i = played.size() - 2 * 480 * 200; i < played.size(); i += 2) tone += played[i] == 3277 * 6553 / 32768 * 5 || played[i] == 3277;
        assert(tone >= 100);
    }
    checkTest = 2;                                          // the settings compared: each one's pins and clock, a level for each microphone, and the usual setting after it
    assert(run(8) == 1 && gSound->starts == 3 && !gSound->failures && gMic.starts == 6 && !gMic.failures && !gMic.up && !gSound->running && surface_mic_setting(-1) == 3 && surface_mic_setting(5) == 3);
    assert(said("microphones compared: setting 0 (8 mA, no pull, 2.4 MHz), microphone 0: ") && said("microphones compared: setting 4 (2 mA, data pulled down, 2.4 MHz), microphone 1: ") && !said("did not start"));
    assert(gHiss.of[0].samples > 15000 && gHiss.of[0].whole() > 1000 && gHiss.of[0].level(0) < 10);    // the model's microphones count up: a slow ramp, nothing high
    checkTest = 0;
    micDeaf = true;                                         // the processor never fills a buffer: down after a second and counted as a failure; sound as before
    assert(run(8) == 1 && gMic.starts >= 1 && gMic.failures == gMic.starts && !gMic.up && said("microphones: nothing for ") && said("microphones: stop 1 (nothing came): ") && !gSound->failures && !gSound->leftOut && gSound->done > 200);
    micDeaf = false;
    refuseAt = 0;
    micTest = false;
    clockCreeps = false;
    lingerSeconds = 30;
    // Level 9, for every day: the tone's four seconds go through the graph as silence, and the device is there as at level 8.
    toneBuffers = 0; tonePeak = 0;
    assert(run(9) == 1 && said("buffer 12 taken after") && said("sound: device for macOS published (service state 1)") && toneBuffers == 12 && tonePeak == 0 && gSound->starts == 1);
    noTone = false;
    lingerSeconds = 0;
    sleepTest = true;                                       // a sleep while it plays: stopped the whole way at once, nothing handed over meanwhile, a new start after it
    assert(run(8) == 1 && gSound->starts == 3 && !gSound->failures && !gSound->running && gSound->done > 150);
    assert(said("sound: stopped for the system's sleep; playing 1") && said("sound: the system is awake again; playing 0") && said("sound: start 2: playing after") && said("sound: start 3: playing after"));
    assert(playedAsleep[0] && playedAsleep[0] == playedAsleep[1] && played.size() > playedAsleep[1] + 100 * 960);
    sleepTest = false;
    loudest = 0;                                            // not said: a fifth of full scale, every sample
    assert(run(8) == 1 && said("loudest 20% of full scale") && gSound->done > 200);
    {
        size_t loud = 0;
        for (size_t i = 0; i < played.size(); ++i) { assert(played[i] >= 0 && played[i] <= 20000 * 6553 / 32768 + 1); loud += played[i] != 0; }
        size_t at = 4 * 480;
        while (!played[2 * at]) ++at;
        assert(loud > 100000 && played[2 * at] == tune(firstWritten[0]) * 6553 / 32768);
    }
    loudest = 100;
    refuseAt = 28;                                          // the first request of the first start is refused: taken down, tried again, plays
    assert(run(8) == 1 && said("sound: device opened: answer 2001005, status 2") && said("sound: start 1 failed (graph 0") && said("sound: start 2: playing after") && gSound->failures == 1);
    assert(gSound->starts == 3 && gSound->done > 200);
    // The sensors' look on the same thread and link: every kind asked for by name, and the tone is what it is without it.
    refuseAt = 0; peek = 4;
    assert(run(6) == 1 && dsp.graph == whole && said("service 400 (instance 1) announced at 5:33") && said("0 of 12 kinds found, 0 answers") && sensorAsked == 12 && said("over: 12 requests, 0 refused"));
    peek = 0; assert(run(6) == 1 && dsp.graph == whole && !said("Surface look"));
    // The sensors (switch sens). Without their settings they are left out and nothing else is. With them: the files are served while the sound is
    // being brought up, the light reaches macOS, the register is on the disk after the sound, and the next start hands it back; the sound is what it was.
    sens = 1; blocked = true;
    assert(run(6) == 1 && dsp.graph == whole && said("left out") && !said("Surface sensors: files:") && part.call == 0);
    {
        const std::string name = "sys/devices/soc0/hw_platform", body = "CRD\r\n";
        settings.assign((32 + 8 + name.size() + body.size() + 3) & ~size_t(3), 0);
        memcpy(settings.data(), surfaceSensorFiles::kMark, 8); surfaceSensorFiles::put32(&settings[12], 1); surfaceSensorFiles::put32(&settings[16], uint32_t(settings.size() - 32));
        surfaceSensorFiles::put32(&settings[32], uint32_t(name.size())); surfaceSensorFiles::put32(&settings[36], uint32_t(body.size()));
        memcpy(&settings[40], name.data(), name.size()); memcpy(&settings[40 + name.size()], body.data(), body.size()); surfaceSensorFiles::put32(&settings[20], surfaceSensorFiles::Store::sum(settings.data() + 32, settings.size() - 32));
    }
    assert(run(8) == 1 && said("chip 728, version 2.1") && said("entry for stream 1003: place 126 of 128") && said("entry for stream 1063: place 125 of 128") && said("Surface sensors: files: listening"));
    assert(part.call >= 7 && part.number == "728\r\n" && part.before == "none" && said("ambient_light switched on") && lights == std::vector<uint32_t>{100000} && gSound->done > 150 && gSound->starts >= 1 && !gSound->failures);
    assert(said("kept for the next start: yes") && !memcmp(registerDisk.data(), surfaceSensorFiles::kMark, 8) && surface_side_get() == 0);
    assert(run(8) == 1 && part.before == "there" && said("the register of an earlier start: read 1, 1 files") && gSound->done > 150);
    { const auto kept = registerDisk; registerDisk[5000] ^= 1; assert(run(6) == 1 && part.before == "none" && said("-1 files")); registerDisk = kept; registerDisk[24] = 3; assert(run(6) == 1 && part.before == "none" && said("starts without a sensor 3")); registerDisk = kept; }
    part.end = true; assert(run(8) == 1 && said("failed serve (39") && said("Surface sensors: files: released") && gSound->done > 150);     // the listener ends: released, not tried again
    kernelsPage = 0x92880; assert(run(6) == 1 && dsp.graph == whole && said("left out")); kernelsPage = 0;
    gSide = surfaceSensors::LeftUp; assert(surface_turn_lock(-1) == 0 && surface_side_get() == surfaceSensors::LeftUp && surface_turn_lock(1) == 1 && surface_turn_lock(7) == 1 && surface_side_get() == surfaceSensors::Unknown && surface_turn_lock(0) == 0 && surface_side_get() == surfaceSensors::LeftUp);     // locked: the picture stays
    assert(surface_autoturn_mode(2) == 2 && surface_side_get() == surfaceSensors::RightUp && surface_autoturn_mode(0) == 0 && surface_side_get() == surfaceSensors::Unknown && surface_autoturn_mode(1) == 1);
    assert(run(6) == 1 && surface_autoturn_mode(-1) == 1 && surface_autoturn_mode(3) == 1 && surface_autoturn_mode(0) == 0 && surface_autoturn_mode(1) == 1);
    sens = 0; blocked = false; assert(run(6) == 1 && dsp.graph == whole && !said("Surface sensors") && surface_side_get() == -1 && surface_turn_lock(1) == -1);
    noService = true;                                       // the service cannot be published: nothing is served, the driver goes on as before
    assert(run(8) == 1 && said("sound: device for macOS NOT published (service state -2)") && played.empty() && said("streams off: 0"));
    noService = false;
    refuseAt = 13;                                          // the tone did not play to its end: no device
    assert(run(8) == 1 && said("sound: no device for macOS: the tone did not play to its end") && !gSound && played.empty() && said("streams off: 0"));
    refuseAt = 0;
    assert(run(6) == 1 && !gSound && !said("sound:"));      // below level 8: the tone and nothing more
    twoThere = false;
    linkVersion = 0;
    assert(run(3) == 1 && !said("speaker bus"));                                             // not below level 4
    lite = true;        assert(run(2) == -43 && calls.empty()); lite = false;
    refuse = true;      assert(run(2) == -54); refuse = false;
    max_mem = 14ull << 30; kernelsPage = 0x89e01; assert(run(2) == -40 && calls.empty()); kernelsPage = 0; assert(run(2) == 1 && said("pages of it that are the kernel's: 0")); max_mem = 6ull << 30;
    crash = true;       assert(run(2) == -80 && calls.back() == "bus off" && calls[calls.size() - 2] == "stop 36"); crash = false;   // stopped, and the bus voter taken back
    silent = true;      assert(run(2) == -80); silent = false;
    std::swap(file[0], file[1]); assert(run(2) == -45 && calls.empty()); std::swap(file[0], file[1]);      // made for other memory
    printf("PASS: audio processor: looked, started with and without memory sharing, services found, framework, clocks; refused, blocked, crashed, silent, wrong file; the sound device for macOS: every frame once and in order, stop and start again, a sleep in the middle, a failed start, the ceiling; the microphones: started by reads that go on, every frame once and in order, down when nobody reads or sound stops, left alone when nothing comes; the check of the start; the sensors' files served beside it all, their light passed on, their register kept\n");
    return 0;
}
