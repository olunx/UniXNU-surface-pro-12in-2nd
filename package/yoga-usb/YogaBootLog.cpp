// SPDX-License-Identifier: MIT
#include "YogaUsbTransport.h"
#include "usb_msc.h"
#include "SurfaceLogArchive.h"

#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" void yoga_bootlog_putc(char);
extern "C" unsigned yoga_paced_opens(void);
static void storeByte(uint64_t index, char value);

namespace {
constexpr unsigned kBlockBytes = 4096;
constexpr unsigned kEarlyBytes = 256 * 1024;
constexpr unsigned kHalfBytes = 1024 * 1024;
constexpr unsigned kLogBytes = 2 * kHalfBytes;
constexpr unsigned kSlotBlocks = 1 + kLogBytes / kBlockBytes;
constexpr unsigned kFileBlocks = 1 + 2 * kSlotBlocks;
constexpr unsigned kChunkBytes = YOGA_USB_READ_BYTES;

struct Snapshot {
    char magic[8];
    uint64_t sequence;
    uint64_t total;
    uint32_t bytes;
    uint32_t crc;
    uint32_t panic;
    uint32_t reserved;
};
static_assert(sizeof(Snapshot) == 40, "USB log snapshot header size changed");

uint8_t earlyCapture[kEarlyBytes];
uint8_t *captureTail;
uint8_t *transfer;
uint64_t total;
uint64_t earlyDropped;
uint64_t nextSequence = 1;
uint64_t lastSaved;
bool ready;
bool panicSaved;
bool lineStart = true;
uint64_t firstUs;

int hexDigit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

uint32_t crcUpdate(uint32_t crc, const uint8_t *data, size_t size)
{
    static constexpr uint32_t table[] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac,
        0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
        0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return crc;
}

bool save(bool panic, bool *acquired = nullptr, bool queue = false)
{
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE) || !yogaUsbLogLock(panic, queue)) return false;
    if (acquired) *acquired = true;
    if (__atomic_load_n(&panicSaved, __ATOMIC_ACQUIRE)) {
        yogaUsbLogUnlock(panic);
        return panic;
    }
    const uint64_t end = __atomic_load_n(&total, __ATOMIC_ACQUIRE);
    const uint32_t bytes = end > kLogBytes ? kLogBytes : static_cast<uint32_t>(end);
    const uint64_t skipped = end - bytes;
    const uint32_t slot = 1 + ((nextSequence - 1) & 1) * kSlotBlocks;
    const uint64_t deadline = xhci_now_us() + 2000000;
    uint32_t crc = UINT32_MAX;
    bool complete = bytes && (panic || end != lastSaved);

    for (uint32_t offset = 0; complete && offset < bytes; offset += kChunkBytes) {
        const uint32_t count = bytes - offset < kChunkBytes ? bytes - offset : kChunkBytes;
        const uint32_t blocks = (count + kBlockBytes - 1) / kBlockBytes;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t output = offset + i;
            const uint64_t index = output < kHalfBytes ? output : output + skipped;
            const uint32_t at = index < kHalfBytes ? static_cast<uint32_t>(index) :
                                kHalfBytes + (index - kHalfBytes) % kHalfBytes;
            const uint8_t *source = at < kEarlyBytes ? earlyCapture + at :
                                    captureTail + at - kEarlyBytes;
            transfer[i] = __atomic_load_n(source, __ATOMIC_RELAXED);
        }
        memset(transfer + count, 0, blocks * kBlockBytes - count);
        crc = crcUpdate(crc, transfer, count);
        complete = xhci_now_us() < deadline &&
                   yogaUsbLogWrite(slot + 1 + offset / kBlockBytes, transfer, blocks);
    }
    bool committed = false;
    if (complete) {
        Snapshot snapshot = {{'Y','O','G','A','S','N','P','1'}, nextSequence, end,
                             bytes, ~crc, static_cast<uint32_t>(panic), 0};
        memset(transfer, 0, kBlockBytes);
        memcpy(transfer, &snapshot, sizeof(snapshot));
        if (yogaUsbLogSync() && yogaUsbLogWrite(slot, transfer, 1) && yogaUsbLogSync()) {
            lastSaved = end;
            ++nextSequence;
            if (panic) __atomic_store_n(&panicSaved, true, __ATOMIC_RELEASE);
            committed = true;
        }
    }
    yogaUsbLogUnlock(panic);
    return committed;
}

bool validSnapshot(uint32_t slot, const Snapshot &old)
{
    if (memcmp(old.magic, "YOGASNP1", 8) || !old.sequence || old.sequence == UINT64_MAX ||
        !old.bytes || old.bytes > kLogBytes || old.bytes > old.total) return false;
    uint32_t crc = UINT32_MAX;
    for (uint32_t offset = 0; offset < old.bytes; offset += kChunkBytes) {
        const uint32_t bytes = old.bytes - offset < kChunkBytes ? old.bytes - offset : kChunkBytes;
        if (!yogaUsbLogRead(slot + 1 + offset / kBlockBytes, transfer, (bytes + kBlockBytes - 1) / kBlockBytes)) {
            return false;
        }
        crc = crcUpdate(crc, transfer, bytes);
    }
    return ~crc == old.crc;
}

// Only the sampler writes progress. A single word keeps report and phase
// coherent even when a reader preempts a stalled printf or registry query.
uint64_t progress;
uint64_t writerState;
uint64_t criticalState;
void writerStage(uint64_t tick, unsigned stage) {
    __atomic_store_n(&writerState, (tick << 8) | stage, __ATOMIC_RELEASE);
}
void sampler(void *, wait_result_t)
{
    for (uint64_t report = 1; ; ++report) {
        yogaSampleReport();
        IOSleep(report < 46 ? 4000 : 20000);
    }
}

void checkpoint(uint64_t tick, unsigned failures, uint64_t elapsed)
{
    // Single reservation. A console producer can interrupt this writer
    // without splitting a heartbeat or disturbing the console timestamp.
    char line[320];
    unsigned used = 0;
    auto literal = [&](const char *s) { while (*s && used < sizeof(line)) line[used++] = *s++; };
    auto decimal = [&](uint64_t v) {
        char digits[20];
        unsigned n = 0;
        do { digits[n++] = '0' + v % 10; v /= 10; } while (v);
        while (n && used < sizeof(line)) line[used++] = digits[--n];
    };
    const uint64_t state = __atomic_load_n(&progress, __ATOMIC_ACQUIRE);
    const uint64_t now = xhci_now_us();
    const uint64_t origin = __atomic_load_n(&firstUs, __ATOMIC_RELAXED);
    literal("\n["); decimal(now >= origin ? now - origin : 0);
    literal("us] Yoga writer: tick="); decimal(tick);
    literal(" report="); decimal(state >> 8);
    literal(" phase="); decimal(state & 255);
    literal(" aks_paced="); decimal(yoga_paced_opens());
    literal(" missed="); decimal(failures);
    literal(" prev_save_us="); decimal(elapsed);
    const uint64_t fatal = __atomic_load_n(&criticalState, __ATOMIC_ACQUIRE);
    literal(" critical_pid="); decimal(fatal >> 8);
    literal(" critical_stage="); decimal(fatal & 255);
    literal("\n");
    const uint64_t pos = __atomic_fetch_add(&total, used, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < used; ++i) storeByte(pos + i, line[i]);
}

void worker(void *, wait_result_t)
{
    unsigned failures = 0;
    uint64_t elapsed = 0;
    for (uint64_t tick = 0; ; ++tick) {
        // Keep two-second coverage through the first two slow reports.
        if (tick <= 112 || tick % 4 == 0) {
            writerStage(tick, 1);
            if (tick >= 60) checkpoint(tick, failures, elapsed);
            const uint64_t start = xhci_now_us();
            writerStage(tick, 2);
            if (!save(false, nullptr, true) && tick >= 60) ++failures;
            elapsed = xhci_now_us() - start;
            writerStage(tick, 0);
        }
        IOSleep(2000);
    }
}
}

bool yogaUsbLogsArgument(uint64_t *first, unsigned *count, uint8_t identity[4])
{
    if (yogaUsbInnerLogs(first, count, identity)) return true;
    char text[48] = {};
    if (!PE_parse_boot_arg_str("surface-logs", text, sizeof(text))) return false;
    uint64_t value[2] = {};
    unsigned part = 0, digits = 0;
    const char *s = text;
    for (; *s && part < 2; ++s) {
        if (*s == ',' && digits) { ++part; digits = 0; continue; }
        if (*s < '0' || *s > '9' || ++digits > 15) return false;
        value[part] = value[part] * 10 + unsigned(*s - '0');
    }
    if (part != 2 || !value[1] || value[1] > 256) return false;
    for (unsigned i = 0; i < 4; ++i, s += 2) {
        const int high = hexDigit(s[0]), low = high < 0 ? -1 : hexDigit(s[1]);
        if (low < 0) return false;
        identity[i] = static_cast<uint8_t>(high << 4 | low);
    }
    if (*s) return false;
    *first = value[0];
    *count = static_cast<unsigned>(value[1]);
    return true;
}

bool yogaCriticalPending()
{
    return __atomic_load_n(&criticalState, __ATOMIC_ACQUIRE) != 0;
}

uint64_t yogaWriterProgress()
{
    return __atomic_load_n(&writerState, __ATOMIC_ACQUIRE);
}

void yogaSampleProgress(uint64_t report, uint8_t phase)
{
    __atomic_store_n(&progress, (report << 8) | phase, __ATOMIC_RELEASE);
}

static void appendByte(char value)
{
    storeByte(__atomic_fetch_add(&total, 1, __ATOMIC_RELAXED), value);
}

static void storeByte(uint64_t index, char value)
{
    const uint32_t at = index < kHalfBytes ? static_cast<uint32_t>(index) :
                        kHalfBytes + (index - kHalfBytes) % kHalfBytes;
    uint8_t *destination = at < kEarlyBytes ? earlyCapture + at : nullptr;
    if (!destination) {
        uint8_t *tail = __atomic_load_n(&captureTail, __ATOMIC_ACQUIRE);
        if (tail) destination = tail + at - kEarlyBytes;
    }
    if (destination) {
        __atomic_store_n(destination, static_cast<uint8_t>(value), __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&earlyDropped, 1, __ATOMIC_RELAXED);
    }
}

// Use the same counter throughout boot, independent of CPU speed. Keep the
// console itself untouched. No formatting calls or allocation on this path.
extern "C" void yoga_bootlog_putc(char value)
{
    if (!value || value == '\r') return;
    if (__atomic_exchange_n(&lineStart, value == '\n', __ATOMIC_RELAXED) && value != '\n') {
        const uint64_t now = xhci_now_us();
        uint64_t origin = 0;
        if (__atomic_compare_exchange_n(&firstUs, &origin, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            origin = now;
        uint64_t delta = now >= origin ? now - origin : 0;
        char reverse[20];
        unsigned count = 0;
        do {
            reverse[count++] = static_cast<char>('0' + delta % 10);
            delta /= 10;
        } while (delta);
        appendByte('[');
        while (count) appendByte(reverse[--count]);
        appendByte('u');
        appendByte('s');
        appendByte(']');
        appendByte(' ');
    }
    appendByte(value);
}

extern "C" void yoga_critical_stage(unsigned pid, unsigned stage);
extern "C" void yoga_critical_stage(unsigned pid, unsigned stage)
{
    __atomic_store_n(&criticalState, (uint64_t(pid) << 8) | stage, __ATOMIC_RELEASE);
}

extern "C" void yoga_bootlog_critical(void)
{
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) return;
    // Still in normal thread context. Retry contention, never loop on a bad disk.
    const uint64_t start = xhci_now_us();
    for (unsigned attempt = 0; attempt < 21; ++attempt) {
        bool acquired = false;
        if (save(false, &acquired) || acquired) return;
        if (xhci_now_us() - start >= 200000) break;
        IOSleep(10);
    }
}

extern "C" size_t yoga_bootlog_read(uint64_t *cursor, uint8_t *out, size_t capacity)
{
    const uint64_t end = __atomic_load_n(&total, __ATOMIC_ACQUIRE);
    const uint8_t *tail = __atomic_load_n(&captureTail, __ATOMIC_ACQUIRE);
    uint64_t position = *cursor;
    uint64_t limit = end;
    if (position < kHalfBytes && limit > kHalfBytes) limit = kHalfBytes;
    if (!tail && limit > kEarlyBytes) limit = kEarlyBytes;
    if (position >= kHalfBytes && end > kLogBytes && position < end - kHalfBytes) {
        position = end - kHalfBytes;
    }
    size_t count = 0;
    while (position < limit && count < capacity) {
        const size_t at = position < kHalfBytes ? static_cast<size_t>(position) :
                          kHalfBytes + (position - kHalfBytes) % kHalfBytes;
        const uint8_t *source = at < kEarlyBytes ? earlyCapture + at : tail + at - kEarlyBytes;
        out[count++] = __atomic_load_n(source, __ATOMIC_RELAXED);
        ++position;
    }
    *cursor = position;
    return count;
}

extern "C" void yoga_bootlog_start(void)
{
    uint64_t lba = 0;
    char id[33] = {};
    uint8_t identity[16];
    uint64_t firstLog = 0;
    unsigned wanted = 0;
    const bool several = yogaUsbLogsArgument(&firstLog, &wanted, identity);
    if (!several) {
        if (!PE_parse_boot_argn("yoga-usb-log-lba", &lba, sizeof(lba)) ||
            !PE_parse_boot_arg_str("yoga-usb-log-id", id, sizeof(id)) ||
            id[32] != '\0') return;
        for (unsigned i = 0; i < sizeof(identity); ++i) {
            const int high = hexDigit(id[2 * i]);
            const int low = hexDigit(id[2 * i + 1]);
            if (high < 0 || low < 0) return;
            identity[i] = static_cast<uint8_t>((high << 4) | low);
        }
    }
    // The native kernel's prelink segment cannot fit a multi-MiB static console buffer.
    transfer = static_cast<uint8_t *>(IOMalloc(kChunkBytes));
    auto *tail = static_cast<uint8_t *>(IOMallocZero(kLogBytes - kEarlyBytes));
    if (!tail || !transfer) {
        if (tail) IOFree(tail, kLogBytes - kEarlyBytes);
        if (transfer) IOFree(transfer, kChunkBytes);
        printf("Yoga boot log: could not allocate log buffers\n");
        return;
    }
    __atomic_store_n(&captureTail, tail, __ATOMIC_RELEASE);
    const uint64_t skipped = __atomic_load_n(&earlyDropped, __ATOMIC_RELAXED);
    if (skipped) printf("Yoga boot log: %llu early bytes exceeded the static buffer\n", (unsigned long long)skipped);
    // The root transport calls here before publishing its first media.
    static constexpr uint32_t slots[] = {1, 1 + kSlotBlocks};
    char entry[24] = "xnu";
    (void)PE_parse_boot_arg_str("surface-entry", entry, sizeof(entry));
    SurfaceLogArchive archive;
    const bool archived = several && archive.choose(firstLog, wanted, kFileBlocks * (4096 / YOGA_USB_SECTOR_BYTES),
        [&](uint64_t at) { return yogaUsbLogOpen(at, kFileBlocks, identity, 4); },
        [&](uint64_t *newest) {
            for (uint32_t slot : slots) {
                Snapshot old;
                if (!yogaUsbLogRead(slot, transfer, 1)) return false;
                memcpy(&old, transfer, sizeof(old));
                if (!memcmp(old.magic, "YOGASNP1", 8) && old.bytes && old.bytes <= kLogBytes && old.sequence < (1ull << 48) && old.sequence > *newest)
                    *newest = old.sequence;
            }
            return true;
        });
    if (archived) {
        nextSequence = archive.sequence;
        printf("Surface boot: entry=%s log=%u of %u\n", entry, archive.chosen + 1, archive.count);
    } else {
        printf("Surface boot: entry=%s log=single\n", entry);
    }
    if (!archived && (several || !yogaUsbLogOpen(lba, kFileBlocks, identity))) {
        printf("Yoga boot log: external save unavailable (invalid log region)\n");
        return;
    }
    // Read the committed headers before writing a new generation.
    if (!archived) for (uint32_t slot : slots) {
        if (!yogaUsbLogRead(slot, transfer, 1)) {
            printf("Yoga boot log: could not read the snapshot headers\n");
            return;
        }
        Snapshot old;
        memcpy(&old, transfer, sizeof(old));
        if (old.sequence >= nextSequence && validSnapshot(slot, old)) {
            nextSequence = old.sequence + 1;
        }
    }
    __atomic_store_n(&ready, true, __ATOMIC_RELEASE);
    printf("Yoga boot log: verified external log region\n");
    thread_t thread;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        printf("Yoga boot log: could not start the snapshot worker\n");
    }
    if (kernel_thread_start(sampler, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        printf("Yoga boot log: could not start the sampler\n");
    }
}

extern "C" bool yoga_bootlog_ready(void)
{
    return __atomic_load_n(&ready, __ATOMIC_ACQUIRE);
}

extern "C" bool yoga_bootlog_panic(void)
{
    return save(true);
}
