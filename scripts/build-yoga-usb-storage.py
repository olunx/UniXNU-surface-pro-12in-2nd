#!/usr/bin/env python3
"""Build the upstream verified storage runtime with the Yoga USB transport."""
import os
from pathlib import Path
import re
import shutil
import sys


TREE = Path(__file__).resolve().parents[1]
DEVICE = Path(os.environ['UNIXNU_DEVICE'])
REFERENCE = Path(os.environ['YOGA_STORAGE_REFERENCE'])
OUTPUT = TREE / 'build/yoga-usb-sources'
POLICY_LIMIT = 144 * 1024 * 1024


def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f'Expected one upstream source anchor {old!r}')
    return source.replace(old, new, 1)


def body(source, signature, implementation):
    # These definitions start and end at column zero in the pinned component.
    pattern = rf'(?m)^({re.escape(signature)}[^\n]*\n)\{{\n.*?^\}}$'
    result, count = re.subn(pattern, lambda m: m[1] + '{\n' + implementation + '\n}',
                            source, flags=re.S)
    if count != 1:
        raise ValueError(f'Expected one upstream definition of {signature}')
    return result


def adapt_diagnostics(native):
    # Keep failures visible without turning an optional diagnostic into a panic.
    # Only the publisher formats the shared registry buffer, never a read worker.
    native = replace(native, '  panic ("%s", gRootDiagnosticText);',
                     r'  IOLog ("Yoga root: %s\n", gRootDiagnosticText);')
    native = replace(native, '  char label[32] = {};', '''  char label[32] = {};
  uint32_t yogaReadSeen = 0;
  uint32_t yogaReadError = 0;''')
    native = replace(native, '    rootDiagnosticFailure ("root window read failed");',
                     r'''    native_ufs_root_failure = "root window read failed";
    __atomic_store_n (&yogaReadError, static_cast<uint32_t> (result), __ATOMIC_RELAXED);
  }
  if (gRootDiagnosticEnabled && !__atomic_exchange_n (&yogaReadSeen, 1u, __ATOMIC_RELAXED)) {
    IOLog ("Yoga root: %s first completion sector=%llu count=%llu done=%llu status=0x%x\n",
           windowLabel (), static_cast<unsigned long long> (block), static_cast<unsigned long long> (count),
           static_cast<unsigned long long> (done), static_cast<unsigned> (result));''')
    native = replace(native, '  const char *windowLabel () const { return label; }',
                     '''  const char *windowLabel () const { return label; }
  uint32_t lastReadError () const { return __atomic_load_n (&yogaReadError, __ATOMIC_RELAXED); }''')
    native = replace(native, 'static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window)',
                     'static bool mediaWithUuidExists (const char *uuid, NativeUfsBlock *window, unsigned &candidates)')
    native = replace(native, '        if (!media) break;', '''        if (!media) break;
        ++candidates;''')
    native = replace(native, '        ready = mediaWithUuidExists (uuid, device);',
                     r'''        unsigned candidates = 0;
        ready = mediaWithUuidExists (uuid, device, candidates);
        if (gRootDiagnosticEnabled && (ready || tick % 50 == 0)) {
          IOLog ("Yoga root: window=%u %s tick=%u uuid_matches=%u ancestor=%u published=%u "
                 "total_requests=%llu bytes=%llu verified=%llu failures=%llu integrity=%u last_read_error=0x%x\n",
                 index, device->windowLabel (), tick, candidates, ready ? 1u : 0u,
                 static_cast<unsigned> (native_ufs_blocks_published),
                 static_cast<unsigned long long> (__atomic_load_n (&gWindowRequests, __ATOMIC_RELAXED)),
                 static_cast<unsigned long long> (__atomic_load_n (&gWindowBytes, __ATOMIC_RELAXED)),
                 static_cast<unsigned long long> (__atomic_load_n (&native_ufs_verified_blocks, __ATOMIC_RELAXED)),
                 static_cast<unsigned long long> (__atomic_load_n (&native_ufs_block_failures, __ATOMIC_RELAXED)),
                 __atomic_load_n (&native_ufs_integrity_failures, __ATOMIC_RELAXED), device->lastReadError ());
        }''')
    # Properties may be replaced while IOKit matching progresses.
    native = replace(native, '''    OSString *id = OSDynamicCast (OSString, entry->getProperty ("UUID"));
    OSString *bsd = OSDynamicCast (OSString, entry->getProperty (kIOBSDNameKey));''',
                     '''    OSObject *idValue = entry->copyProperty ("UUID");
    OSObject *bsdValue = entry->copyProperty (kIOBSDNameKey);
    OSString *id = OSDynamicCast (OSString, idValue);
    OSString *bsd = OSDynamicCast (OSString, bsdValue);
    IORegistryEntry *parent = entry->copyParentEntry (gIOServicePlane);''')
    native = replace(native, r'uuid=%.36s\n",', r'uuid=%.36s parent=%.32s\n",')
    native = replace(native, '                      id ? id->getCStringNoCopy () : "-");',
                     '''                      id ? id->getCStringNoCopy () : "-",
                      parent ? parent->getMetaClass ()->getClassName () : "-");
    OSSafeReleaseNULL (parent);
    OSSafeReleaseNULL (bsdValue);
    OSSafeReleaseNULL (idValue);''')
    return native


def adapt_isc(native):
    # Keep auxiliary media outside the signed root publication plan. It has
    # no vr_view and cannot satisfy a verified System/App/OS UUID query.
    anchor = 'class NativeUfsBlock : public IOBlockStorageDevice {'
    native = replace(native, anchor, '#include "YogaIsc.h"\n' + anchor)
    native = replace(native, '  char label[32] = {};', '''  char label[32] = {};
  YogaDataOverlay iscStorage;
  YogaDataOverlay *isc = nullptr;
  YogaIscSeed seed;
  bool iscFailed = false;''')
    native = replace(native, '  const char *windowLabel () const', '''  bool configureIsc () {
    if (bytes || online || isc) return false;
    windowLock = IOLockAlloc ();
    if (!windowLock) return false;
    isc = &iscStorage;
    isc->limit = 64ULL << 20;
    bytes = YogaIscSeed::bytes;
    strlcpy (label, "Yoga ISC", sizeof (label));
    return true;
  }
  const char *windowLabel () const''')
    native = replace(native, 'if (!bounceFree || !windowLock || !IOBlockStorageDevice::start (provider))',
                     'if ((!isc && !bounceFree) || !windowLock || !IOBlockStorageDevice::start (provider))')
    native = replace(native, '*value = true; return kIOReturnSuccess; }', '*value = !isc; return kIOReturnSuccess; }')
    native = replace(native, 'return const_cast<char *> ("UFS LUN 0 userdata window, read-only");',
                     'return const_cast<char *> (isc ? "ISC volatile RAM" : "UFS LUN 0 userdata window, read-only");')
    native = replace(native, 'void NativeUfsBlock::free ()\n{', '''void NativeUfsBlock::free ()
{
  if (isc) {
    isc->clear ();
    isc = nullptr;
  }''')
    native = replace(native, '  if (buffer->getDirection () != kIODirectionIn) {', r'''  if (isc) {
    if (!online) return kIOReturnNotReady;
    const bool writing = buffer->getDirection () == kIODirectionOut;
    if (!writing && buffer->getDirection () != kIODirectionIn) return kIOReturnBadArgument;
    if (writing && !seed.writable (block * 512, count * 512)) return kIOReturnNotWritable;
    bool oom = false;
    IOLockLock (windowLock);
    const uint64_t actual = iscFailed ? 0 : isc->transfer (seed, buffer, writing, block * 512, count * 512, oom);
    const IOReturn result = actual == count * 512 ? kIOReturnSuccess : (oom ? kIOReturnNoMemory : kIOReturnIOError);
    if (writing && result) iscFailed = true;
    const bool report = !isc->reported && writing && !result;
    if (report) isc->reported = true;
    IOLockUnlock (windowLock);
    if (report || result)
      IOLog ("Yoga ISC: write=%u lba=%llu actual=%llu status=0x%x\n", (unsigned)writing,
             (unsigned long long)block, (unsigned long long)actual, (unsigned)result);
    completion->action (completion->target, completion->parameter, result, actual);
    return kIOReturnSuccess;
  }
  if (buffer->getDirection () != kIODirectionIn) {''')
    return replace(native, 'static void publishThread (void *, wait_result_t)\n{', r'''static void publishThread (void *, wait_result_t)
{
  NativeUfsBlock *aux = OSTypeAlloc (NativeUfsBlock);
  const bool attached = aux && aux->init (static_cast<OSDictionary *> (nullptr)) &&
                        aux->configureIsc () && aux->attach (gPendingProvider);
  if (attached && aux->start (gPendingProvider)) {
    IOLog ("Yoga ISC: published GPT, %u sparse pages, 64 MiB volatile overlay\n", YogaIscSeed::pages);
  } else {
    if (attached) aux->detach (gPendingProvider);
    IOLog ("Yoga ISC: publication failed\n");
  }
  if (aux) aux->release ();''')


def adapt_transport():
    upstream = TREE / 'drivers/ShengUfs'
    OUTPUT.mkdir(parents=True, exist_ok=True)
    for path in upstream.glob('*.h'):
        shutil.copyfile(path, OUTPUT / path.name)
    native = (upstream / 'NativeUfs.cpp').read_text()
    native = '#include "YogaUsbTransport.h"\n' + native
    native = body(native, 'static bool hostBringUp (', '  return yogaUsbStart (why);')
    native = adapt_store(native)
    native = body(native, 'bool NativeUfs::start (', '''  unsigned enabled = 0;
  if (!PE_parse_boot_argn ("yoga-usb-root", &enabled, sizeof (enabled)) || enabled != 1 ||
      !OSDynamicCast (IOPlatformExpertDevice, provider)) return false;
  unsigned diagnostic = 0;
  PE_parse_boot_argn ("native-ufs-diagnostics", &diagnostic, sizeof (diagnostic));
  gRootDiagnosticEnabled = diagnostic == 1;
  // startRoot owns the single IOService::start call and its failure unwind.
  return startRoot (provider);''')
    shutil.copyfile(os.environ['YOGA_ISC_HEADER'], OUTPUT / 'YogaIscSeed.h')
    shutil.copyfile(os.environ['YOGA_GPU_FW_HEADER'], OUTPUT / 'YogaGen70500Fw.h')
    native = adapt_isc(adapt_diagnostics(native))
    (OUTPUT / 'NativeUfs.cpp').write_text(native + '\n#include "YogaPlatform.h"\n')

    commands = (upstream / 'RootCommands.h').read_text()
    commands = body(commands, 'static IOReturn hostRead4k (', '  return yogaUsbRead4k (lun, lba, blocks, dst);')
    commands = body(commands, 'static IOReturn hostWrite4k (', '  return kIOReturnNotWritable;')
    (OUTPUT / 'RootCommands.h').write_text(commands)

    layout = (upstream / 'RootLayout.h').read_text()
    start = layout.index('  gRootDiagnostic.stage = "GPT header";')
    end = layout.index('  gRootDiagnostic.first = layout->userdataFirst;', start)
    layout = layout[:start] + '''  bzero (layout, sizeof (*layout));
  if (!yogaUsbRootRange (&layout->userdataFirst, &layout->userdataLast, why)) return false;
''' + layout[end:]
    (OUTPUT / 'RootLayout.h').write_text(layout)


def adapt_store(native):
    """The persistent store's window on the USB disk's Data partition (yogaUsbData* in YogaUsbTransport.cpp) instead of on UFS."""
    native = body(native, 'static unsigned storeMode (', '  return yogaUsbDataConfigured () ? 2 : 0;')
    native = body(native, 'extern "C" int native_ufs_store_open (', '''  const char *reason = "";
  const bool ok = yogaUsbDataOpen (blocks, &reason);
  if (ok) {
    gStoreRegionFirst = 0;
    gStoreRegionBlocks = blocks;
    if (firstLba) *firstLba = 0;
  }
  if (why) *why = reason;
  return ok;''')
    native = replace(native, 'if (hostRead4k (0, gStoreRegionFirst + rel, chunk, dst) != kIOReturnSuccess) { ok = 0; break; }',
                     'if (!yogaUsbDataIO (false, rel, static_cast<uint8_t *> (dst), chunk)) { ok = 0; break; }')
    native = replace(native, 'if (hostWrite4k (0, gStoreRegionFirst + rel, chunk, src, fua) != kIOReturnSuccess) { ok = 0; break; }',
                     'if (!yogaUsbDataIO (true, rel, static_cast<uint8_t *> (const_cast<void *> (src)), chunk) ||\n'
                     '        (fua && !yogaUsbDataSync ())) { ok = 0; break; }')
    native = replace(native, '  const int ok = hostSyncCache () == kIOReturnSuccess;\n'
                             '  storeAccount (&native_ufs_store_sync_ops', '  const int ok = yogaUsbDataSync ();\n'
                             '  storeAccount (&native_ufs_store_sync_ops')
    # ShengUfs 1a86531 reads several runs of the store at once by keeping them in flight on the UFS controller (hostReadRuns), and
    # RamBlock e073e06 calls it for long reads. This store is on the USB disk and the UFS controller is never brought up here, so
    # the runs are read one after another through the read above.
    native = body(native, 'extern "C" int native_ufs_store_readv (', '''  if (!gStoreRegionBlocks || !runs || !count || count > 16) return 0;
  for (uint32_t i = 0; i < count; ++i) if (!native_ufs_store_read (runs[i].rel, runs[i].blocks, runs[i].dst)) return 0;
  return 1;''')
    if 'hostReadRuns (' in native:
        raise ValueError('A read of the store still goes to the UFS controller (hostReadRuns)')
    # The partition table of the tablet's UFS, which the store must not have damaged: there is none to compare here.
    return body(native, 'extern "C" unsigned native_ufs_store_gpt_check (', '  return 0;')


def adapt_ram_block(native):
    native = replace(native, '#include "SparseDisk.h"',
                     '#include "SparseDisk.h"\n#include "YogaDataOverlay.h"\n#include "YogaDataJournal.h"')
    native = replace(native, '  bool isBig = false;', '  bool isBig = false;\n  YogaDataOverlay yogaData;\n  YogaDataJournal journal;')
    native = replace(native, '  memcpy(native_ram_block_seed_sha256,seedHash,32);',
                     '''  if (isBig && !journal.open(big, yogaData, seedHash)) {
    printf("Yoga Data: journal rejected at block %u\\n", journal.cursor);
    return false;
  }
  if (isBig) printf("Yoga Data: journal enabled=%u next=%u\\n", (unsigned)journal.enabled, journal.cursor);
  memcpy(native_ram_block_seed_sha256,seedHash,32);''')
    # The store is started over only when the disk tool has marked the partition new (--new-data), not by a boot argument.
    native = replace(native, 'static bool discardRequested() { uint32_t v = 0; return PE_parse_boot_argn("data-reset", &v, sizeof v) && (v == 1 || v == 2); }',
                     'static bool discardRequested() { return yogaUsbDataFresh(); }')
    native = replace(native, '#include "YogaDataJournal.h"', '#include "YogaDataJournal.h"\n#include "YogaUsbTransport.h"')
    start = native.index('  if(isBig && !direct) {')
    end = native.index('  if(sparse.pages||isBig){', start)
    if 'return kIOReturnNotReady;' not in native[start:end]:
        raise ValueError('Unexpected packed seed write policy')
    native = native[:start] + '''  bool firstWrite = false;
  if (isBig && !direct) {
    const bool write = buffer->getDirection() == kIODirectionOut;
    // Until the store is attached, just before Data is mounted, a write would be lost with the memory that took it.
    if (write && !storeAttached && yogaUsbDataConfigured()) { IOLockUnlock(gate); return kIOReturnNotReady; }
    actual = journal.transfer(big, yogaData, seedHash, buffer, write, block * 512, bytes, noMemory);
    firstWrite = write && actual == bytes && !yogaData.reported;
    if (firstWrite) yogaData.reported = true;
    __atomic_fetch_add(write ? &native_ram_block_writes : &native_ram_block_reads, 1, __ATOMIC_RELAXED);
    native_ram_block_resident_bytes = big.resident + yogaData.resident;
  } else ''' + native[end:].lstrip()
    native = replace(native, '  completion->action(completion->target, completion->parameter, status, actual);',
                     '''  if (firstWrite) printf("Yoga Data: first write completed, durable=%u %llu bytes\\n", (unsigned)journal.enabled, (unsigned long long)actual);
  if (status) printf("Yoga Data: block=%llu actual=%llu/%llu status=0x%x\\n",
                     (unsigned long long)block, (unsigned long long)actual, (unsigned long long)bytes, (unsigned)status);
  completion->action(completion->target, completion->parameter, status, actual);''')
    return replace(native, 'void NativeRamBlock::free()\n{', 'void NativeRamBlock::free()\n{\n  journal.clear();\n  yogaData.clear();')


def adapt_runtime():
    runtime = (REFERENCE / 'package/SourceStorage.cpp').read_text()
    start = runtime.index('// Starts the log writer')
    end = runtime.index('static const OSMetaClass *storageParent;', start)
    runtime = runtime[:start] + runtime[end:]
    runtime = runtime[:runtime.index('    // The UFS log area exists from here on')] + '}\n'
    runtime = runtime.replace('"SourceStorage: UFS ', '"SourceStorage: Yoga USB ')
    # Keep the optional notification metaclass separate from mandatory storage.
    runtime = '''extern "C" void yoga_events_init(void) __asm__("__GLOBAL__sub_I_YogaKeyEvents.cpp");
extern "C" void yoga_watchdog_init(void) __asm__("__GLOBAL__sub_I_YogaWatchdog.cpp");
''' + runtime
    runtime = replace(runtime, '    start_data_disk(provider);', r'''    start_data_disk(provider);
    bool events = false;
    const OSSymbol *aks = OSSymbol::withCString("AppleKeyStore");
    if (aks && !OSMetaClass::getMetaClassWithName(aks)) {
        void *optional = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (optional) {
            yoga_events_init();
            events = OSMetaClass::postModLoad(optional) == kOSReturnSuccess;
        }
    }
    if (aks) aks->release();
    bool watchdog = false;
    const OSSymbol *wd = OSSymbol::withCString("IOWatchdog");
    if (wd && !OSMetaClass::getMetaClassWithName(wd)) {
        void *optional = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (optional) {
            yoga_watchdog_init();
            watchdog = OSMetaClass::postModLoad(optional) == kOSReturnSuccess;
        }
    }
    if (wd) wd->release();
    yoga_start_services(provider, events, watchdog);''')
    runtime = replace(runtime, 'static const OSMetaClass *storageParent;',
                      'extern "C" void yoga_start_services(IOService *, bool, bool);\nstatic const OSMetaClass *storageParent;')
    (OUTPUT / 'SourceStorage.cpp').write_text(runtime)

    policy = (REFERENCE / 'package/SourceRootPolicies.cpp').read_text()
    # This profile's 17 GiB of APFS windows require slightly over 128 MiB of
    # signed hashes. The signature, key, UUID and block checks are unchanged.
    policy = replace(policy, '128ULL * 1024 * 1024', f'{POLICY_LIMIT}ULL')
    (OUTPUT / 'SourceRootPolicies.cpp').write_text(policy)


def main():
    adapt_transport()
    ram = (TREE / 'drivers/RamBlock/NativeRamBlock.cpp').read_text()
    (OUTPUT / 'NativeRamBlock.cpp').write_text(adapt_ram_block(ram))
    adapt_runtime()
    reference_builder = TREE / 'scripts/build-sheng-source-storage.py'
    script = reference_builder.read_text()
    script = replace(script, "    boot_log_defaults = out / 'BootLogDefaults.c'\n"
                             "    boot_log_defaults.write_text(weak_defaults(device_source('BootLog.c')))\n", '')
    first = script.index('    sources = [base,')
    last = script.index('    if args.check_inputs:', first)
    script = script[:first] + '''    yoga = device / 'package/yoga-usb'
    cdc = device / 'package/yoga-cdc'
    adapted = tree / 'build/yoga-usb-sources'
    reference = Path(os.environ['YOGA_STORAGE_REFERENCE']) / 'package'
    includes += ['-I', str(adapted), '-I', str(yoga), '-I', str(ROOT / 'drivers/RamBlock')]
    # SurfaceAudio.cpp makes its translating context with the ArmSmmu4K kit; the kit's code is in the kernel through libAdreno740.a.
    includes += ['-I', str(ROOT / 'kits/ArmSmmu4K')]
    # SurfaceVideo.cpp drives the video unit with these headers.
    includes += ['-I', str(yoga.parent / 'video')]
    # The audio processor's protocols: files of the pinned UniXNU-sheng checkout (tools/build-local.sh), not of this repository.
    sheng = Path(os.environ['SURFACE_WIFI_REFERENCE']).resolve() / 'package'
    includes += ['-idirafter', str(sheng)]
    shared = [sheng / f'{name}.c' for name in ('QcomGlink', 'QcomMdt', 'QcomQmp', 'QcomQrtr', 'QcomRpmh', 'QcomSmem', 'QcomSmp2p', 'ShengGpr', 'ShengAudioReach')]
    # The service UniXNU-sheng's sound plug-in opens, unchanged; SurfaceAudio.cpp is the driver behind it (surface-audio=8).
    sources = [base, sheng / 'ShengAudioService.cpp', adapted / 'NativeUfs.cpp', adapted / 'NativeRamBlock.cpp',
               adapted / 'SourceStorage.cpp', adapted / 'SourceRootPolicies.cpp',
               reference / 'SourceRootBinding.cpp', yoga / 'YogaUsbTransport.cpp', yoga / 'YogaBootLog.cpp', yoga / 'YogaKeyEvents.cpp', yoga / 'YogaWatchdog.cpp',
               cdc / 'YogaUsbConsole.cpp', cdc / 'qcom-dwc3.c',
               yoga / 'xhci.c', yoga / 'usb_msc.c', yoga / 'usb_hid.c', yoga / 'usb_storage.c', yoga / 'SurfaceUsbDisk.cpp', yoga / 'SurfaceUsb3.cpp', yoga / 'SurfacePower.cpp', yoga / 'SurfaceInput.cpp', yoga / 'SurfaceTrackpad.cpp', yoga / 'SurfaceClock.cpp', yoga.parent / 'snap-touchpad/hid-ptp.c', yoga.parent / 'snap-touchpad/hid-mt2.c',
               yoga / 'SurfaceBattery.cpp', yoga / 'SurfacePerf.cpp', yoga / 'SurfaceIdle.cpp', yoga / 'SurfaceSave.cpp', yoga / 'surface_idle.c', yoga / 'SurfaceLlcc.cpp', yoga / 'surface_llcc.c', yoga / 'surface_colour.c', yoga / 'SurfaceCameraService.cpp', yoga / 'surface_scmi.c', yoga / 'surface_swr.c', yoga / 'surface_wsa884x.c', yoga / 'surface_wsa_macro.c', yoga / 'surface_va.c', yoga / 'surface_screen.c', yoga / 'SurfaceDp.cpp', yoga / 'SurfaceLook.cpp', yoga / 'SurfaceHz.cpp', yoga / 'SurfaceVideo.cpp', yoga / 'SurfaceCamera.cpp', yoga / 'surface_camera.c', yoga / 'surface_typec.c', yoga / 'surface_dp_aux.c', yoga / 'surface_dp_sink.c', yoga / 'surface_dp_link.c', yoga / 'surface_inner.c', yoga / 'SurfaceInner.cpp', yoga / 'SurfaceInstall.cpp', yoga / 'SurfaceProbe.cpp', yoga / 'SurfaceBusy.cpp', yoga / 'surface_cell_ctl.c', yoga / 'SurfaceBacklight.cpp', yoga / 'surface_backlight.c', yoga / 'surface_backlight_ctl.c', yoga / 'surface_audio_ctl.c', yoga / 'surface_clock_ctl.c', yoga / 'surface_optim_ctl.c', yoga / 'SurfaceFirmware.cpp', yoga / 'surface_firmware_list.cpp', yoga / 'SurfaceWifi.cpp', yoga / 'surface_pcie.c', yoga / 'surface_wcn.c', yoga / 'SurfaceModem.cpp', yoga / 'SurfaceAudio.cpp', yoga / 'SurfaceRails.cpp', yoga / 'SurfaceSleep.cpp', *shared, yoga / 'surface_mhi.c', yoga / 'surface_mbim.c', yoga / 'surface_lan.c', yoga.parent / 'wcn/MhiBoot.c', yoga / 'surface_hci.c', yoga.parent / 'qbt/qbt_tty.c', yoga / 'SurfaceUfs.cpp', yoga / 'surface_ufs.c', yoga / 'surface_geni.c', yoga / 'surface_sam.c', yoga / 'surface_touch.c', yoga.parent / 'snap-i2c/geni-i2c.c',
               yoga.parent / 'snap-i2c/i2c-hid.c', yoga.parent / 'snap-i2c/hid-rdesc.c', ROOT / 'kits/VerifiedRoot/src/verified_root.c',
               ROOT / 'kits/VerifiedRoot/adapters/xnu_crypto.c', anchor]
    latency = None
''' + script[last:]
    script = replace(script, "'NativeRamBlock.cpp'):", "'NativeRamBlock.cpp', 'YogaKeyEvents.cpp', 'YogaWatchdog.cpp', 'SurfaceUsbDisk.cpp', 'SurfaceBattery.cpp', 'SurfaceBacklight.cpp', 'ShengAudioService.cpp', 'SurfaceCameraService.cpp'):")
    # The serial device for macOS's Bluetooth service is BSD kernel code.
    script = replace(script, "'WifiFirmware.c', 'BluetoothFirmware.c'}", "'WifiFirmware.c', 'BluetoothFirmware.c', 'qbt_tty.c', 'surface_cell_ctl.c', 'surface_backlight_ctl.c', 'surface_audio_ctl.c', 'surface_clock_ctl.c', 'surface_optim_ctl.c'}")
    script = replace(script, '        result = subprocess.run(command, cwd=record', "        if source.name == 'qbt_tty.c':\n            command.append('-Wno-sign-compare')\n        if source in shared:\n            command.append('-Wno-error')\n"
                             '        result = subprocess.run(command, cwd=record')
    script = replace(script, '        if source == base:\n',
                     "        if source in (base, adapted / 'NativeUfs.cpp'):\n")
    script = replace(script, "    (out / 'root-policies.bin').write_bytes(bundle)",
                     f"    if len(bundle) > {POLICY_LIMIT}:\n"
                     "        parser.error('Signed bundle exceeds the Yoga handoff limit')\n"
                     "    (out / 'root-policies.bin').write_bytes(bundle)")
    sys.argv = [str(reference_builder), '--device', str(DEVICE), '--policy-dir', os.environ['YOGA_ROOT_POLICIES']]
    exec(compile(script, str(reference_builder), 'exec'),
         {'__name__': '__main__', '__file__': str(reference_builder)})


if __name__ == '__main__':
    main()
