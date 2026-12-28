#!/usr/bin/env python3
"""Compile minimal kernel link stubs required for Yoga Slim 7x Stage 1 bring-up."""
import json
import subprocess
from pathlib import Path

from kernel_target import TRIPLE, check_object

ROOT = Path(__file__).resolve().parents[1]
RECIPE = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
OUT = ROOT / 'build/yoga-stage1-stubs'

STUB_SOURCE = """#include <stdint.h>

extern "C" {

/* arm64_platform_sleep_hook, which ArmCpu names, was a slot here until the kernel got its own (patches/xnu/surface-platform-sleep.patch). */

/* ArmCpu 13a27d4 names these behind weak_import; the kernel link cannot leave a weak import undefined, so each has a slot here.
 * All of them belong to the driver's own way of powering idle cores down (armcpu-psci-idle, off unless asked for), which also needs a
 * kernel patch this port does not carry: the two hooks are the kernel's side of it, so with the slots here nothing ever calls them.
 * The rest is what that path asks before it powers a core down. native_legacy_panel_off is the display driver's from GopFramebuffer
 * a9a9503 on; with the older revision this port also builds (2bb3503) the slot here is its only definition, with the framework's
 * present one main() leaves the slot out (PANEL_OFF_SLOT below): two definitions do not link. */
int (*arm64_platform_idle_enter_hook)(void *cpu_id, int no_local_timer, int (*migrate_local_timers)(void)) = nullptr;
void (*arm64_platform_idle_resume_hook)(void *cpu_id) = nullptr;
volatile uint32_t native_legacy_panel_off = 0;
volatile uint32_t native_external_display_active = 0;
volatile uint32_t sheng_system_sleeping = 0;
bool sheng_sched_has_active_gpu_render(void) { return false; }

/* macos-droidvm-k27-parity.patch checks if native_exit_trace is non-null on exit(). */
void native_exit_trace(int pid, const char *name, int status) {
    (void)pid;
    (void)name;
    (void)status;
}

}
"""


PANEL_OFF_SLOT = 'volatile uint32_t native_legacy_panel_off = 0;\n'


def main():
    if not RECIPE.is_file():
        raise SystemExit(f'Missing XNU compile recipe: {RECIPE}')
    record = json.loads(RECIPE.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / 'stage1_stubs.cpp'
    destination = OUT / 'stage1_stubs.o'
    stubs = STUB_SOURCE
    display = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    if display.is_file() and 'volatile uint32_t native_legacy_panel_off=0;' in display.read_text():
        if stubs.count(PANEL_OFF_SLOT) != 1:
            raise SystemExit('The placeholder for native_legacy_panel_off is not where it was')
        stubs = stubs.replace(PANEL_OFF_SLOT, '/* native_legacy_panel_off: defined by this build\'s display driver */\n')
        print('Stage 1 stubs: native_legacy_panel_off is the display driver\'s own in this build, no placeholder', flush=True)
    source.write_text(stubs)

    arguments = record['arguments']
    command = []
    index = 0
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command.extend(['-o', str(destination)])
            index += 1
        elif value in ('-MF', '-MT'):
            index += 1
        elif value in ('-MMD', '-MD'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1

    command.extend(['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter'])
    (OUT / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
    result = subprocess.run(command, cwd=record['directory'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (OUT / 'compile.log').write_text(result.stdout)
    if result.returncode:
        raise SystemExit(result.stdout[-3500:])

    check_object(destination.read_bytes(), 'YogaStage1Stubs')
    archive = OUT / 'libYogaStage1Stubs.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), str(destination)], check=True)
    subprocess.run(['xcrun', 'nm', '-g', str(archive)], check=True)
    print(f'YogaStage1Stubs: built {archive} ({TRIPLE})')


if __name__ == '__main__':
    main()
