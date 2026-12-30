// SPDX-License-Identifier: MIT
// Host-only test. The wrapper substitutes a clock and masks the ARM-only IRQ hook.
#include "yoga-worker-mock.h"
// For a sleep of the system (surface_disk_rest), not exercised here: tests/usb-link-rest.sh has the link.
typedef int boolean_t;
extern "C" int IOLog(const char *, ...);
#include "transport.cpp"
extern "C" unsigned yoga_paced_opens(void) { return 23; }
#include "YogaBootLog.cpp"

static unsigned displayReports, powerReports, pulses;
extern "C" {
void yoga_display_report() { ++displayReports; }
void yoga_gpu_power_report() { ++powerReports; }
void yoga_gpu_cx_probe() { assert(progress == ((2ULL << 8) | 21)); ++pulses; }
static unsigned surfaceProbes;
void surface_gpu_probe() { ++surfaceProbes; }
static unsigned surfaceGmuBoots;
void surface_gpu_gmu_boot() { ++surfaceGmuBoots; }
static unsigned surfaceLiveBringups;
bool surface_gpu_live_bringup() { ++surfaceLiveBringups; return false; }
void surface_gpu_live_report() {}
void surface_gpu_rows_report() {}
void surface_vm_report() {}
void surface_usb_input_report() {}
void surface_input_report() {}
void surface_perf_report() {}
void surface_sleep_report() {}
void surface_busy_report(unsigned) {}
unsigned surface_usb3_wanted(void) { return 0; }
void surface_usb3_describe(unsigned, const char *) {}
int surface_usb3_start(unsigned, unsigned) { abort(); }
void surface_usb3_stop(unsigned) { abort(); }
unsigned surface_usb3_orientation(unsigned) { abort(); }
void xhci_stop(struct xhci *) { abort(); }
uint16_t xhci_link_seen[4];
struct xhci_link_event xhci_link_events[XHCI_LINK_EVENTS];
uint32_t xhci_link_event_count;
void (*xhci_wait_second)(uint32_t);
unsigned surface_usb3_plug_seconds(void) { return 0; }
void yoga_cdc_start(void) {}
uint32_t xhci_portsc(struct xhci *, uint32_t) { abort(); }
uint32_t yoga_usb_msc_fast_ms;
volatile uint64_t native_data_io_reads, native_data_io_writes, native_ram_block_failures;
volatile uint64_t native_ram_block_resident_bytes, native_data_persist_present, native_data_flushes;
volatile uint32_t native_data_persist_state;
volatile uint64_t ml_cpu_up_processors = 4095;
volatile uint32_t armcpu_core_timer[12], armcpu_core_sgi[12], armcpu_cpu_init_completed;
// Surface: yogaUsbStart probes the two controllers through the guarded read; this test never starts USB.
bool yoga_safe_mmio_rd32(const volatile uint32_t *, uint32_t *, uint64_t *) { abort(); }
}
static uint8_t media[kFileBlocks * 4096], dma[kChunkBytes];
static unsigned ticks, syncs, sampled;
static bool fail;
void unlockDMA() { releaseBus(); }
bool PE_parse_boot_argn(const char *, void *, unsigned) { return false; }
bool PE_parse_boot_arg_str(const char *, char *, unsigned) { return false; }
int kernel_thread_start(void (*)(void *, int), void *, void **) { return 1; }
void thread_deallocate(void *) { abort(); }
int yoga_usb_msc_start(yoga_usb_msc *, uintptr_t, uint8_t *, uint64_t, uint64_t) { return 1; }
int yoga_usb_msc_read(yoga_usb_msc *, uint32_t, uint32_t) { abort(); }
int yoga_usb_msc_write(yoga_usb_msc *, uint32_t lba, uint32_t sectors) {
    assert(busy && lba >= 8 && sectors <= 128 && lba + sectors <= sizeof(media) / 512);
    if (fail) return 1;
    memcpy(media + lba * 512, dma, sectors * 512);
    return 0;
}
int yoga_usb_msc_rest(yoga_usb_msc *) { abort(); }
int yoga_usb_msc_wake(yoga_usb_msc *) { abort(); }
extern "C" boolean_t ml_get_interrupts_enabled(void) { return 1; }
extern "C" int IOLog(const char *, ...) { return 0; }
int yoga_usb_msc_sync(yoga_usb_msc *) { ++syncs; return 0; }
void yoga_usb_msc_clear(yoga_usb_msc *) { abort(); }

struct Finished {};
void IOSleep(unsigned ms) {
    if (ms != 2000) {
        ++sampled;
        assert(ms == (sampled < 46 ? 4000u : 20000u));
        assert(progress == (uint64_t(sampled) << 8));
        if (sampled == 46) assert(!collecting && maps == 0 && reads == 0);
        if (sampled == 61) throw Finished{};
        return;
    }
    assert(ms == 2000 && !busy);
    if (ticks == 90) {
        // Simulate a sampler stuck inside the first slow CPU0 print.
        yogaSampleProgress(46, 11);
        yoga_critical_stage(173, 1);
        assert(queued == 91 && syncs == 182);
    }
    if (ticks == 94) {
        assert(queued == 95 && syncs == 190);
        yoga_critical_stage(173, 2);
    }
    if (ticks == 112) yoga_critical_stage(173, 3);
    if (++ticks == 241) throw Finished{};
    yoga_bootlog_putc('x');
}

void surfacePowerInstall() {}
void surfaceIdleInstall() {}                                   // SurfaceIdle.cpp: not part of this test
// The internal disk (SurfaceInner.h) has no part in this test: a start from the USB disk.
extern "C" int ufs_read(ufs *, uint8_t, uint32_t, uint16_t, uint32_t) { abort(); }
extern "C" int ufs_read_far(ufs *, uint8_t, uint32_t, uint16_t, uint32_t) { abort(); }
extern "C" int ufs_write(ufs *, uint8_t, uint32_t, uint16_t, uint32_t) { abort(); }
extern "C" int ufs_flush(ufs *) { abort(); }
extern "C" int inner_find(const inner_io *, uint64_t, uint8_t *, inner_place *) { abort(); }
extern "C" int inner_open(const inner_io *, const inner_place *, uint8_t *, inner_store *) { abort(); }
ufs *surface_ufs_open(uint32_t *) { abort(); }
void surface_ufs_close(ufs *) { abort(); }
inner_io surface_inner_io(ufs *) { abort(); }
bool surface_inner_gate(ufs *, const inner_place *, const inner_store *, surface_gate) { abort(); }
int main(int argc, char **argv) {
    assert(argc == 2);
    disk.buffer = dma;
    logBlocks = kFileBlocks;
    ready = true;
    static uint8_t stage[kChunkBytes];
    transfer = stage;
    uint32_t blocks = kFileBlocks;
    memcpy(media, "YOGALOG1", 8);
    memcpy(media + 24, &blocks, 4);
    deny = true; // Simulate constant contention on the opportunistic path.
    yoga_bootlog_putc('x');
    try { worker(nullptr, 0); } catch (Finished &) {}
    assert(yogaWriterProgress() == (240ull << 8));
    assert(ticks == 241 && sampled == 0 && reads == 0);
    assert(yogaCriticalPending());
    yoga_critical_stage(0,0);
    assert(!yogaCriticalPending());
    try { sampler(nullptr, 0); } catch (Finished &) {}
    assert(ticks == 241 && !collecting && maps == 0 && reads == 0);
    assert(displayReports == 34 && powerReports == 11 && pulses == 1);
    assert(surfaceProbes == 1 && surfaceGmuBoots == 1 && surfaceLiveBringups == 1);
    assert(queued == 145 && tries == 0 && syncs == 290);
    assert(!yogaUsbLogLock(false) && tries == 1);
    assert(claimBus() && !yoga_bootlog_panic());
    assert(busy && pauses == 100 && tries == 1);
    unlockAt = pauses + 3;
    fail = true;
    assert(!yoga_bootlog_panic() && !busy && pauses == unlockAt);
    fail = false;
    for (char ch : "\nYoga first panic: host sample\n") yoga_bootlog_putc(ch);
    assert(yoga_bootlog_panic() && yoga_bootlog_panic());
    assert(syncs == 292 && !busy && panicSaved);
    FILE *out = fopen(argv[1], "wb");
    assert(out && fwrite(media, 1, sizeof(media), out) == sizeof(media));
    assert(fclose(out) == 0);
}
