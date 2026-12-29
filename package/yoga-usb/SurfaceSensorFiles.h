// SPDX-License-Identifier: BSD-2-Clause-Patent
// The files the audio processor's sensor part asks this side for, 2026-12-29 (switch sens). The sensors hang on that processor, and its
// sensor part finds none of them until somebody serves it two things: the machine's sensor settings (which sensor is on which bus, which
// way round it is built in), and a place where it can write its own register of them. On Windows that is Qualcomm's sensor driver with
// the files of the package "surfacepro_snscfgcrd8480"; boot 46 of 2026-12-28 had neither and the service named no sensor.
//
// The way: the processor's channel "fastrpcglink-apps-dsp" (FastRPC). This side attaches to the sensor part, switches its listener on and
// then only ever asks one question, "what do you want next?"; each answer is a file call (open, read, write, rename, list ...), whose
// result goes out with the next question. All of it is a machine of steps without waiting, on the sound driver's thread.
//
// Where it is from: the messages' form is Linux's (drivers/misc/fastrpc.c, facts only), the calls' numbers and arguments are those of
// UniXNU-sheng's QcomFastrpcProto.h and QcomFastrpcListener.h and of yzddmr6/onepluspad-2pro-macos's SensorsRpc.c (both
// BSD-2-Clause-Patent; both have it running on their devices); that a register which cannot be written ends the processor, that an empty
// colour calibration does too, and that its extended call 36 is to be refused without ending the listener is what Omarchy's package for the
// Surface Laptop 8 found (omacom-io/omarchy-pkgs, read as facts). This chip generation takes the stream's number at bit 56 of an
// address, where the others take it at bit 32 (Linux: qcom,kaanapali-fastrpc). tests/surface-sensor-files.cpp
//
// The settings are Microsoft's and Qualcomm's: tools/fetch-wireless-fw.py packs them from the owner's own drivers at his build. What the
// processor writes stays in memory here and is kept on this port's own partition of the system disk (SurfaceAudio.cpp), never elsewhere.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace surfaceSensorFiles {
inline uint32_t get32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline uint64_t get64(const uint8_t *p) { return get32(p) | uint64_t(get32(p + 4)) << 32; }
inline void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> 8 * i); }
inline void put64(uint8_t *p, uint64_t v) { put32(p, static_cast<uint32_t>(v)); put32(p + 4, static_cast<uint32_t>(v >> 32)); }
inline char small(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
inline bool same(const char *a, const char *b)              // whatever the case: the settings' list says _SAE where the file is called _sae
{
    while (*a && small(*a) == small(*b)) ++a, ++b;
    return !*a && !*b;
}

// ---- the files -------------------------------------------------------------------------------------------------------------------------
constexpr unsigned kFiles = 1024, kName = 120;
constexpr uint32_t kLargest = 1u << 20, kAll = 4u << 20;     // one written file at most, all of them together
constexpr uint8_t kMark[8] = {'S', 'U', 'R', 'F', 'S', 'N', 'S', '1'};
constexpr char kWritten[] = "persist/";                      // the one place it writes to

struct Memory { void *(*take)(size_t); void (*give)(void *, size_t); };
struct File { char name[kName]; const uint8_t *bytes; uint32_t size, room; bool used, own; };   // own: written here, `room` bytes taken for it

// A name as the files are kept under: no slash in front or doubled, . and .. gone, and Android's other word for the same place.
inline bool plain(const char *in, char (&out)[kName])
{
    size_t n = 0;
    while (*in) {
        while (*in == '/' || *in == '\\') ++in;
        const char *part = in;
        while (*in && *in != '/' && *in != '\\') ++in;
        const size_t length = static_cast<size_t>(in - part);
        if (!length || (length == 1 && part[0] == '.')) continue;
        if (length == 2 && part[0] == '.' && part[1] == '.') {
            while (n && out[--n] != '/') {}
            continue;
        }
        if (n + (n != 0) + length + 1 > sizeof(out)) return false;
        if (n) out[n++] = '/';
        for (size_t i = 0; i < length; ++i) out[n++] = part[i];
    }
    out[n] = 0;
    static const char other[] = "mnt/vendor/";
    size_t k = 0;
    while (other[k] && out[k] == other[k]) ++k;
    if (!other[k]) for (size_t i = 0; (out[i] = out[i + k]); ++i) {}
    return true;
}

struct Store {
    Memory memory;
    File file[kFiles];
    uint32_t taken, changes;                                // bytes written files take; every change counts
    uint64_t changed;                                       // when the last one was

    int find(const char *name) const
    {
        for (unsigned i = 0; i < kFiles; ++i) if (file[i].used && same(file[i].name, name)) return static_cast<int>(i);
        return -1;
    }
    int make(const char *name)
    {
        for (unsigned i = 0; i < kFiles; ++i) {
            if (file[i].used) continue;
            size_t n = 0;
            for (; name[n] && n + 1 < kName; ++n) file[i].name[n] = name[n];
            file[i].name[n] = 0;
            file[i].bytes = nullptr;
            file[i].size = file[i].room = 0;
            file[i].used = true;
            file[i].own = false;
            return static_cast<int>(i);
        }
        return -1;
    }
    bool fixed(const char *name, const uint8_t *bytes, uint32_t size)      // given: the bytes stay the caller's
    {
        int i = find(name);
        if (i >= 0) drop(static_cast<unsigned>(i));
        if ((i = make(name)) < 0) return false;
        file[i].bytes = bytes;
        file[i].size = size;
        return true;
    }
    bool grow(File &f, uint32_t size)
    {
        if (size <= f.room) return true;
        uint32_t room = f.room ? f.room : 256;
        while (room < size) room *= 2;
        if (size > kLargest || room > kAll - taken) return false;
        uint8_t *more = static_cast<uint8_t *>(memory.take(room));
        if (!more) return false;
        for (uint32_t i = 0; i < f.size; ++i) more[i] = f.bytes[i];
        for (uint32_t i = f.size; i < room; ++i) more[i] = 0;
        if (f.own) memory.give(const_cast<uint8_t *>(f.bytes), f.room), taken -= f.room;
        f.bytes = more;
        f.room = room;
        f.own = true;
        taken += room;
        return true;
    }
    bool write(unsigned i, uint32_t at, const uint8_t *bytes, uint32_t length, uint64_t now)
    {
        File &f = file[i];
        if (at > kLargest || length > kLargest - at || (length && !grow(f, at + length))) return false;
        for (uint32_t k = 0; k < length; ++k) const_cast<uint8_t *>(f.bytes)[at + k] = bytes[k];
        if (at + length > f.size) f.size = at + length;
        touch(now);
        return true;
    }
    void drop(unsigned i)
    {
        File &f = file[i];
        if (f.own) memory.give(const_cast<uint8_t *>(f.bytes), f.room), taken -= f.room;
        f = {};
    }
    void touch(uint64_t now) { ++changes; changed = now; }
    static bool written(const char *name)
    {
        size_t k = 0;
        while (kWritten[k] && small(name[k]) == kWritten[k]) ++k;
        return !kWritten[k];
    }
    // A directory is there if something is in it; the places it writes to always are.
    bool folder(const char *name) const
    {
        static const char register_[] = "persist/sensors/registry/registry";
        const auto inside = [name](const char *what) {
            size_t k = 0;
            while (name[k] && small(what[k]) == small(name[k])) ++k;
            return !name[k] && (what[k] == '/' || !what[k]);
        };
        if (!*name || inside(register_)) return true;
        for (const File &f : file) if (f.used && inside(f.name) && !same(f.name, name)) return true;
        return false;
    }
    // The next file directly in `name` from place `from` on; its last part, or null.
    const char *entry(const char *name, unsigned *from) const
    {
        for (unsigned i = *from; i < kFiles; ++i) {
            if (!file[i].used) continue;
            const char *a = file[i].name, *b = name;
            while (*b && small(*a) == small(*b)) ++a, ++b;
            if (*b || (*name && *a++ != '/')) continue;
            const char *s = a;
            while (*s && *s != '/') ++s;
            if (*s || !*a) continue;                        // further down
            *from = i + 1;
            return a;
        }
        *from = kFiles;
        return nullptr;
    }

    // A pack: the mark, a key, how many, how many bytes behind the head, their sum, zero; then for each file its name's length, its size, the name, the
    // bytes, padded to four. The settings come in one (tools/fetch-wireless-fw.py) and what the processor has written is kept in one.
    static constexpr uint32_t kHead = 32;
    static uint32_t sum(const uint8_t *p, size_t n) { uint32_t h = 2166136261u; for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u; return h; }
    // how many files were taken, or -1: not a pack, not whole. Nothing is taken then. copy: the bytes are copied (a written file); else they are pointed to.
    int unpack(const uint8_t *p, size_t size, bool copy)
    {
        if (size < kHead) return -1;
        for (unsigned i = 0; i < 8; ++i) if (p[i] != kMark[i]) return -1;
        const uint32_t count = get32(p + 12), length = get32(p + 16);
        if (length > size - kHead || count > kFiles || sum(p + kHead, length) != get32(p + 20)) return -1;
        for (unsigned round = 0; round < 2; ++round) {      // looked through whole before anything is taken
            const uint8_t *at = p + kHead, *end = at + length;
            for (uint32_t n = 0; n < count; ++n) {
                if (end - at < 8) return -1;
                const uint32_t name = get32(at), bytes = get32(at + 4);
                if (!name || name >= kName || bytes > kLargest || static_cast<uint64_t>(end - at) < 8 + uint64_t(name) + bytes) return -1;
                if (round) {
                    char text[kName], real[kName];
                    for (uint32_t i = 0; i < name; ++i) text[i] = static_cast<char>(at[8 + i]);
                    text[name] = 0;
                    if (!plain(text, real)) return -1;
                    if (!copy) { if (!fixed(real, at + 8 + name, bytes)) return -1; }
                    else if (written(real) && find(real) < 0) {
                        const int i = make(real);
                        if (i < 0 || !write(static_cast<unsigned>(i), 0, at + 8 + name, bytes, 0)) return -1;
                    }
                }
                const uint64_t step = (8 + uint64_t(name) + bytes + 3) & ~3ull;
                at = step > static_cast<uint64_t>(end - at) ? end : at + step;
            }
        }
        return static_cast<int>(count);
    }
    // The written files as a pack into `p`; its size, or 0 when it does not fit.
    uint32_t pack(uint8_t *p, uint32_t room, uint32_t key) const
    {
        uint32_t at = kHead, count = 0;
        if (room < kHead) return 0;
        for (const File &f : file) {
            if (!f.used || !written(f.name)) continue;
            uint32_t name = 0;
            while (f.name[name]) ++name;
            const uint32_t step = (8 + name + f.size + 3) & ~3u;
            if (step > room - at) return 0;
            put32(p + at, name);
            put32(p + at + 4, f.size);
            for (uint32_t i = 0; i < name; ++i) p[at + 8 + i] = static_cast<uint8_t>(f.name[i]);
            for (uint32_t i = 0; i < f.size; ++i) p[at + 8 + name + i] = f.bytes[i];
            for (uint32_t i = 8 + name + f.size; i < step; ++i) p[at + i] = 0;
            at += step;
            ++count;
        }
        for (unsigned i = 0; i < 8; ++i) p[i] = kMark[i];
        put32(p + 8, key);
        put32(p + 12, count);
        put32(p + 16, at - kHead);
        put32(p + 20, sum(p + kHead, at - kHead));
        put64(p + 24, 0);
        return at;
    }
};

// ---- the calls -------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kPage = 4096, kIn = 0x10000, kInRoom = 0x30000, kOut = 0x40000, kOutRoom = 0x40000, kArena = 0x80000;
constexpr uint64_t kStreamBit = 56, kStream = 3;            // compute-cb@3 of the audio processor (glymur.dtsi: 0x1003, 0x1063)
constexpr uint32_t kPart = 2, kClient = 0x5e45, kOpens = 32, kDirs = 8, kArguments = 16;
constexpr uint32_t kPatience = 5000, kUntilListening = 15000, kAgain = 500, kTries = 40;
constexpr int kFolder = -1;                                 // in place of a file's number: a directory, asked after
constexpr int32_t kFailed = 1, kNoMemory = 2, kBad = 14, kNotHere = 20;            // the processor's own error numbers (AEE)
constexpr uint32_t kStd = 0x10;                             // the handle its file interface gets from this side
enum Stage : uint8_t { Off, Attach, Open, Register, Close, Listen, Serve, Release, Over };
constexpr const char *kStages[] = {"off", "attach", "open the listener", "register", "close", "listen", "serve", "release", "over"};

struct Session {
    typedef bool (*Send)(void *context, const uint8_t *bytes, uint32_t length);         // false: not now, ask again
    typedef void (*Say)(const char *what, const char *name, int64_t a, int64_t b);
    Store *files;
    volatile uint8_t *arena;                                // kArena bytes the processor can reach
    uint64_t place;                                         // their address
    Say say;
    Stage stage, failedAt;
    bool up, waiting, unsent;
    int32_t failure;
    uint8_t message[40];
    uint64_t context, began, sent, attached, last;
    uint32_t sequence, tries, listener;
    uint32_t calls, opened, missing, wrote, unknown, renamed;
    uint32_t replyTo, replyBytes;
    int32_t reply;
    struct { bool used, writes; int file; uint32_t at; } open[kOpens];
    struct { bool used; unsigned at; char name[kName]; } dir[kDirs];

    void begin(Store *store, volatile uint8_t *memory, uint64_t address, Say tell, uint64_t now)
    {
        *this = {};
        files = store; arena = memory; place = address; say = tell;
        stage = Attach;
        began = last = now;
    }
    bool serving() const { return stage == Serve; }
    // Something went over the link within the last moment: the thread looks again at once instead of resting.
    bool lively(uint64_t now) const { return up && stage != Off && stage != Over && now - last < 30; }

    void channel(bool there, uint64_t now)
    {
        if (up == there) return;
        up = there;
        last = now;
        if (there || stage == Off || stage == Over) return;
        if (stage != Attach) { failure = -1; failedAt = stage; stage = Over; say("the channel went away", kStages[failedAt], 0, 0); }
        waiting = unsent = false;
    }
    // The processor's answer to the message that is out.
    void packet(uint64_t now, const uint8_t *bytes, uint32_t length)
    {
        if (length < 12 || !waiting) return;
        if (get64(bytes) != context) return;                // a notice, or an answer nobody waits for any more
        waiting = false;
        last = now;
        answer(now, static_cast<int32_t>(get32(bytes + 8)));
    }
    void turn(uint64_t now, Send send, void *context_)
    {
        if (!up || stage == Off || stage == Over) return;
        if (!waiting && !unsent) {
            if (stage == Attach && tries && now - sent < kAgain) return;
            build();
        }
        if (unsent) {
            if (!send(context_, message, sizeof(message))) return;
            unsent = false;
            waiting = true;
            sent = last = now;
            return;
        }
        if (stage == Serve) return;                         // the question waits over there until it wants something
        if (now - sent > kPatience) { waiting = false; answer(now, -2); }
        else if (stage > Attach && stage < Serve && now - attached > kUntilListening) fail(-3);
    }

private:
    // Handle, method and the buffers' places: a page of this side's that says where each buffer is (Linux's fastrpc_get_args).
    struct Buffer { uint32_t at, length, room; };
    void put(uint32_t at, uint32_t v) { *reinterpret_cast<volatile uint32_t *>(arena + at) = v; }
    void put8(uint32_t at, uint64_t v) { put(at, static_cast<uint32_t>(v)); put(at + 4, static_cast<uint32_t>(v >> 32)); }
    uint32_t get(uint32_t at) const { return *reinterpret_cast<volatile uint32_t *>(arena + at); }
    uint64_t address(uint32_t at) const { return kStream << kStreamBit | (place + at); }
    void invoke(int32_t client, uint32_t handle, uint32_t method, uint32_t in, uint32_t out, const Buffer *buffer)
    {
        const uint32_t n = in + out;
        for (uint32_t i = 0; i < 0x800; i += 4) put(i, 0);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t length = buffer[i].length;
            put8(16 * i, length ? buffer[i].at : 0);
            put8(16 * i + 8, length);
            put(16 * n + 8 * i, length ? 1 : 0);
            put(16 * n + 8 * i + 4, i);
            put8(24 * n + 16 * i, length ? address(buffer[i].at & ~(kPage - 1)) : 0);
            put8(24 * n + 16 * i + 8, length ? (buffer[i].room + kPage - 1) & ~uint64_t(kPage - 1) : 0);
        }
        context = uint64_t(++sequence) << 16 | 1u << 8 | kPart;
        put32(message, static_cast<uint32_t>(client));
        put32(message + 4, client ? kClient + 1 : 1);
        put64(message + 8, context);
        put32(message + 16, handle);
        put32(message + 20, method << 24 | in << 16 | out << 8);
        put64(message + 24, address(0));
        put64(message + 32, kPage);
        unsent = true;
    }
    void build()
    {
        constexpr uint32_t a = 0x800, b = 0x880, c = 0x900, d = 0x980;   // small buffers on the same page
        static const char name[] = "adsp_default_listener";
        switch (stage) {
        case Attach:
        case Release: {
            put(a, kClient);
            const Buffer one[] = {{a, 4, 4}};
            invoke(0, 1, stage == Attach ? 0 : 1, 1, 0, one);
            break; }
        case Open: {
            put(a, sizeof(name));
            put(a + 4, 64);
            for (uint32_t i = 0; i < sizeof(name); ++i) arena[b + i] = static_cast<uint8_t>(name[i]);
            for (uint32_t i = 0; i < 128; i += 4) { put(c + i, 0); put(d + i, 0); }
            const Buffer four[] = {{a, 8, 8}, {b, sizeof(name), sizeof(name)}, {c, 8, 8}, {d, 64, 64}};
            invoke(kClient, 0, 0, 2, 2, four);
            break; }
        case Register: invoke(kClient, listener, 0, 0, 0, nullptr); break;
        case Close: {
            put(a, listener);
            put(a + 4, 0);
            const Buffer three[] = {{a, 8, 8}, {c, 4, 4}, {d, 0, 0}};
            invoke(kClient, 0, 1, 1, 2, three);
            break; }
        case Listen: invoke(kClient, 3, 3, 0, 0, nullptr); break;
        case Serve: {
            put(a, replyTo);
            put(a + 4, static_cast<uint32_t>(reply));
            put(a + 8, replyBytes);
            put(a + 12, kInRoom);
            for (uint32_t i = 0; i < 16; i += 4) put(c + i, 0);
            const Buffer four[] = {{a, 16, 16}, {kOut, replyBytes, replyBytes}, {c, 16, 16}, {kIn, kInRoom, kInRoom}};
            invoke(kClient, 3, 4, 2, 2, four);
            break; }
        default: break;
        }
    }
    void fail(int32_t why)
    {
        failure = why;
        failedAt = stage;
        waiting = unsent = false;
        say("failed", kStages[stage], why, tries);
        // Never left between the attach and the listening: the processor's own watch ends its sensor part, and with it the sound, when
        // nobody listens for about a minute. The release tells it that nobody will.
        stage = stage == Release || (stage == Attach && why != -2) ? Over : Release;      // an attach without an answer may still have been taken
    }
    void answer(uint64_t now, int32_t result)
    {
        switch (stage) {
        case Attach:
            if (result) {                                   // not up yet: asked again for a while
                if (++tries >= kTries || result == -2) fail(result);
                return;
            }
            attached = now;
            say("attached", "", static_cast<int64_t>(now - began), tries);
            stage = Open;
            return;
        case Open: {
            const int32_t inner = static_cast<int32_t>(get(0x904));
            if (result || inner) return fail(result ? result : inner);
            listener = get(0x900);
            stage = Register;
            return; }
        case Register:
            if (result) return fail(result);
            stage = Close;
            return;
        case Close: stage = Listen; return;                 // whether it closed changes nothing
        case Listen:
            if (result) return fail(result);
            stage = Serve;
            replyTo = replyBytes = 0;
            reply = -1;
            say("listening", "", static_cast<int64_t>(now - attached), 0);
            return;
        case Serve: {
            if (result) return fail(result);
            replyTo = get(0x900);
            const uint32_t handle = get(0x904), scalars = get(0x908), length = get(0x90c);
            ++calls;
            replyBytes = 0;
            reply = call(now, handle, scalars, length);
            if (calls <= 80) {                              // the call, what it names if it names something, its result, and how much goes back (the answer itself of "exists", the number of a later call)
                const uint32_t method = scalars >> 24 & 0x1f, at = handle != kStd ? (handle ? kArguments : 1u) : method == 19 || method == 25 ? 3u : kNamed >> method & 1u ? 1u : kArguments;
                char about[kName] = "";
                for (uint32_t i = 0; text(at) && i + 1 < kName && string(at)[i]; ++i) { about[i] = string(at)[i]; about[i + 1] = 0; }
                say(callName(handle, scalars), about, reply, handle != kStd ? replyBytes : method == 31 ? get32(const_cast<uint8_t *>(arena) + kIn + 8) : method == 22 && !reply && out ? wanted[0].at[0] : replyBytes);
            }
            if (reply) replyBytes = 0;                      // an error has no answer beside its number
            return; }
        case Release:
            say("released", "", result, 0);
            stage = Over;
            return;
        default: return;
        }
    }

    // One call: its buffers lie one behind the other, each with its length in front and its bytes on the next multiple of eight.
    struct Argument { uint8_t *at; uint32_t length; };
    Argument given[kArguments], wanted[kArguments];
    uint32_t in, out;
    int32_t call(uint64_t now, uint32_t handle, uint32_t scalars, uint32_t length)
    {
        uint8_t *base = const_cast<uint8_t *>(arena);
        const uint32_t method = scalars >> 24 & 0x1f;
        in = scalars >> 16 & 0xff;
        out = scalars >> 8 & 0xff;
        if (in > kArguments || out > kArguments || scalars & 0xff || length > kInRoom) return kBad;
        uint32_t at = 0, to = 0;
        for (uint32_t i = 0; i < in; ++i) {
            if (length - at < 4) return kBad;
            const uint32_t n = get32(base + kIn + at);
            at += 4;
            given[i] = {nullptr, n};
            if (!n) continue;
            at = (at + 7) & ~7u;
            if (at > length || n > length - at) return kBad;
            given[i].at = base + kIn + at;
            at += n;
            if (at > length) return kBad;
        }
        for (uint32_t i = 0; i < out; ++i) {
            if (at > length || length - at < 4) return kBad;
            const uint32_t n = get32(base + kIn + at);
            at += 4;
            if (kOutRoom - to < 4) return kNoMemory;
            put32(base + kOut + to, n);
            to += 4;
            wanted[i] = {nullptr, n};
            if (!n) continue;
            to = (to + 7) & ~7u;
            if (to > kOutRoom || n > kOutRoom - to) return kNoMemory;
            wanted[i].at = base + kOut + to;
            for (uint32_t k = 0; k < n; ++k) wanted[i].at[k] = 0;
            to += n;
        }
        replyBytes = to;
        if (!handle) return interfaces(method);
        if (handle == kStd) return standard(now, method);
        return strange(handle, scalars);
    }
    // The call's name for the log, by its number; the first eighty are told (on 2026-12-29 nine calls and three lines left open where it stopped).
    // kNamed: the calls whose second buffer is a name: open, getenv, exists, remove, opendir, mkdir, rmdir, and the later ones.
    static constexpr uint32_t kNamed = 1u << 0 | 1u << 16 | 1u << 22 | 1u << 24 | 1u << 26 | 1u << 29 | 1u << 30 | 1u << 31;
    static const char *callName(uint32_t handle, uint32_t scalars)
    {
        static const char *const names[] = {"open", "open_fd", "flush", "close", "read", "write", "getpos", "setpos", "tell", "seek", "length", "rewind", "eof", "error", "clearerr", "print",
                                            "getenv", "setenv", "unsetenv", "open with a variable", "gets", "paths", "exists", "sync", "remove", "open_fd with a variable", "opendir", "closedir",
                                            "readdir", "mkdir", "rmdir", "a later call"};
        return handle == kStd ? names[scalars >> 24 & 0x1f] : handle ? "another interface" : (scalars >> 24 & 0x1f) == 1 ? "interface closed" : "interface";
    }
    int32_t strange(uint32_t handle, uint32_t scalars) { if (++unknown <= 12) say("a call not served", "", handle, scalars); return kNotHere; }
    bool text(uint32_t i) const { return i < in && given[i].length && !given[i].at[given[i].length - 1]; }
    const char *string(uint32_t i) const { return reinterpret_cast<const char *>(given[i].at); }
    bool name(uint32_t i, char (&real)[kName]) const { return text(i) && plain(string(i), real); }

    int32_t interfaces(uint32_t method)
    {
        if (method == 1) return 0;
        if (method || !text(1) || !out || wanted[0].length < 8) return kNotHere;
        const bool known = same(string(1), "apps_std");
        if (!known && ++unknown <= 12) say("an interface not here", string(1), 0, 0);
        if (!known) return -5;                              // Android's answer for a name it does not have
        put32(wanted[0].at, kStd);
        return 0;
    }
    int32_t start(uint64_t now, const char *real, const char *mode, uint32_t *handle)
    {
        bool writes = false, fresh = false, behind = false;
        for (const char *m = mode; *m; ++m) {
            if (*m == 'w') writes = fresh = true;
            else if (*m == 'a') writes = behind = true;
            else if (*m == '+') writes = true;
        }
        // "<directory>/DIR": is the directory there (found by the uke project's sensor driver, MIT, read as a fact; without a yes the register is given up).
        char above[kName];
        size_t end = 0;
        while ((above[end] = real[end])) ++end;
        if (end > 4 && same(above + end - 4, "/DIR")) {
            above[end - 4] = 0;
            if (!files->folder(above)) { say("no such directory", above, 0, 0); return kFailed; }
            for (uint32_t h = 0; h < kOpens; ++h) {
                if (open[h].used) continue;
                open[h] = {true, false, kFolder, 0};
                *handle = h + 1;
                say("the directory is there", above, 0, 0);
                return 0;
            }
            return kNoMemory;
        }
        int i = files->find(real);
        if (writes && !Store::written(real)) { say("not written", real, 0, 0); return kFailed; }
        if (i >= 0 && !writes && !files->file[i].size && calibration(real)) i = -1;      // an empty one ends the sensor part
        if (i < 0 && (!writes || !(fresh || behind))) {
            if (++missing <= 40) say("not there", real, 0, 0);
            return kFailed;
        }
        for (uint32_t h = 0; h < kOpens; ++h) {
            if (open[h].used) continue;
            if (i < 0 && (i = files->make(real)) < 0) return kNoMemory;
            if (fresh) { files->file[i].size = 0; files->touch(now); }
            open[h] = {true, writes, i, behind ? files->file[i].size : 0};
            *handle = h + 1;
            if (++opened <= 12) say(writes ? "writes" : "reads", real, files->file[i].size, 0);
            return 0;
        }
        return kNoMemory;
    }
    static bool calibration(const char *real)
    {
        const char *last = real;
        for (const char *s = real; *s; ++s) if (*s == '/') last = s + 1;
        return same(last, "color_calibration.bin");
    }
    int32_t standard(uint64_t now, uint32_t method)
    {
        char real[kName], other[kName];
        const auto number = [this](uint32_t i, uint32_t word) { return given[i].length >= 4 * word + 4 ? get32(given[i].at + 4 * word) : 0u; };
        uint32_t handle = in && given[0].length >= 4 ? number(0, 0) : 0;
        auto *o = handle && handle <= kOpens && open[handle - 1].used ? &open[handle - 1] : nullptr;
        File *f = o && o->file != kFolder ? &files->file[o->file] : nullptr;
        const uint32_t size = f ? f->size : 0;
        const auto room = [this](uint32_t i, uint32_t bytes) { return i < out && wanted[i].length >= bytes; };
        switch (method) {
        case 0:                                             // open (name, how)
        case 19: {                                          // open, looked for in the places a variable names (variable, separator, name, how)
            const uint32_t at = method ? 3 : 1;
            if (!text(at) || !text(at + 1) || !room(0, 4)) return kBad;
            if (!name(at, real)) return kFailed;
            uint32_t h = 0;
            const int32_t r = start(now, real, string(at + 1), &h);
            if (!r) put32(wanted[0].at, h);
            return r; }
        case 2: case 14: case 17: case 18: case 23: return 0;                   // flush, clear the error, set and unset a variable, sync
        case 3: if (!o) return kBad; *o = {}; return 0;
        case 4: {                                           // read
            if (!o || !room(0, 8) || out < 2) return kBad;
            const uint32_t want = number(0, 1), left = o->at < size ? size - o->at : 0;
            uint32_t n = want < left ? want : left;
            if (n > wanted[1].length) n = wanted[1].length;
            for (uint32_t i = 0; i < n; ++i) wanted[1].at[i] = f->bytes[o->at + i];
            o->at += n;
            put32(wanted[0].at, n);
            put32(wanted[0].at + 4, n < want);
            return 0; }
        case 5: {                                           // write
            if (!o || in < 2 || !room(0, 8)) return kBad;
            uint32_t n = number(0, 1);
            if (n > given[1].length) n = given[1].length;
            if (!f || !o->writes || !files->write(static_cast<unsigned>(o->file), o->at, given[1].at, n, now)) { say("could not be written", f ? f->name : "", o->at, n); return kFailed; }
            o->at += n;
            wrote += n;
            put32(wanted[0].at, n);
            return 0; }
        case 8: if (!o || !room(0, 4)) return kBad; put32(wanted[0].at, o->at); return 0;
        case 9: {
            if (!o || given[0].length < 12) return kBad;
            const int64_t to = static_cast<int32_t>(number(0, 1)) + (number(0, 2) == 1 ? int64_t(o->at) : number(0, 2) == 2 ? int64_t(size) : 0);
            if (to < 0 || to > kLargest) return kFailed;
            o->at = static_cast<uint32_t>(to);
            return 0; }
        case 10: if (!o || !room(0, 8)) return kBad; put64(wanted[0].at, size); return 0;
        case 11: if (!o) return kBad; o->at = 0; return 0;
        case 12: if (!o || !room(0, 4)) return kBad; put32(wanted[0].at, o->at >= size); return 0;
        case 13: return room(0, 4) ? 0 : kBad;
        case 15: if (text(1)) say("says", string(1), 0, 0); return 0;
        case 16: {                                          // a variable's value
            if (!text(1) || !room(0, 4) || out < 2) return kBad;
            static const char paths[] = "/vendor/dsp/adsp;/vendor/dsp;/vendor/lib/rfsa/adsp";
            if (!same(string(1), "ADSP_LIBRARY_PATH") && !same(string(1), "DSP_LIBRARY_PATH")) return -1;
            put32(wanted[0].at, sizeof(paths));
            for (uint32_t i = 0; i < sizeof(paths) && i < wanted[1].length; ++i) wanted[1].at[i] = static_cast<uint8_t>(i + 1 == wanted[1].length ? 0 : paths[i]);
            return 0; }
        case 20: {                                          // a line
            if (!o || !room(0, 4) || out < 2) return kBad;
            uint32_t most = number(0, 1), n = 0;
            if (most > wanted[1].length) most = wanted[1].length;
            if (o->at >= size || most < 2) { put32(wanted[0].at, 1); return 0; }
            while (n + 1 < most && o->at < size) {
                const uint8_t c = f->bytes[o->at++];
                wanted[1].at[n++] = c;
                if (c == '\n') break;
            }
            return 0; }
        case 22: {                                          // is it there
            if (!room(0, 1) || !text(1)) return kBad;
            wanted[0].at[0] = name(1, real) && (files->find(real) >= 0 || files->folder(real));
            return 0; }
        case 24: {                                          // away with it
            if (!name(1, real)) return kFailed;
            const int i = files->find(real);
            if (i < 0 || !Store::written(real)) return kFailed;
            for (auto &h : open) if (h.used && h.file == i) h = {};
            files->drop(static_cast<unsigned>(i));
            files->touch(now);
            return 0; }
        case 26: {                                          // the files of a directory
            if (!room(0, 8) || !name(1, real) || !files->folder(real)) return kFailed;
            for (uint32_t h = 0; h < kDirs; ++h) {
                if (dir[h].used) continue;
                dir[h].used = true;
                dir[h].at = 0;
                for (unsigned i = 0; i < kName; ++i) dir[h].name[i] = real[i];
                put64(wanted[0].at, h + 1);
                return 0;
            }
            return kNoMemory; }
        case 27: case 28: {
            const uint64_t h = in && given[0].length >= 8 ? get64(given[0].at) : 0;
            if (!h || h > kDirs || !dir[h - 1].used) return kBad;
            if (method == 27) { dir[h - 1].used = false; return 0; }
            if (!room(0, 264)) return kBad;
            const char *n = files->entry(dir[h - 1].name, &dir[h - 1].at);
            if (!n) { put32(wanted[0].at + 260, 1); return 0; }
            put32(wanted[0].at, dir[h - 1].at);
            for (uint32_t i = 0; n[i] && i < 254; ++i) wanted[0].at[4 + i] = static_cast<uint8_t>(n[i]);
            return 0; }
        case 29: return name(1, real) && Store::written(real) ? 0 : kFailed;     // a directory: there as soon as something is in it
        case 30: return 0;
        case 31:                                            // the later calls, by the number in front
            if (handle == 31) {                             // what kind of file, how long
                if (!name(1, real) || !room(0, 96)) return kBad;
                const int i = files->find(real);
                if (i < 0 && !files->folder(real)) return kFailed;
                put64(wanted[0].at + 8, 1);
                put64(wanted[0].at + 16, i < 0 ? kFiles + 1 : static_cast<uint32_t>(i) + 1);
                put32(wanted[0].at + 24, i < 0 ? 040755 : 0100644);
                put32(wanted[0].at + 28, 1);
                put64(wanted[0].at + 40, i < 0 ? 0 : files->file[i].size);
                for (unsigned t = 48; t < 96; t += 16) put64(wanted[0].at + t, 1230768000);     // one time for all, as the packages have it
                return 0;
            }
            if (handle == 32) {                             // cut to a length
                const uint32_t h = number(0, 1), length = number(0, 2);
                if (!h || h > kOpens || !open[h - 1].used || !open[h - 1].writes || files->file[open[h - 1].file].size < length) return kFailed;
                files->file[open[h - 1].file].size = length;
                files->touch(now);
                return 0;
            }
            if (handle == 33) {                             // another name
                if (!name(1, real) || !name(2, other)) return kBad;
                const int i = files->find(real);
                if (i < 0 || !Store::written(real) || !Store::written(other)) return kFailed;
                const int was = files->find(other);
                if (was >= 0 && was != i) {
                    for (auto &h : open) if (h.used && h.file == was) h = {};
                    files->drop(static_cast<unsigned>(was));
                }
                for (unsigned k = 0; k < kName; ++k) files->file[i].name[k] = other[k];
                files->touch(now);
                ++renamed;
                return 0;
            }
            return strange(kStd, handle);                   // 36 among them: refused, and the listener goes on
        default: return strange(kStd, method);
        }
    }
};
}  // namespace surfaceSensorFiles
