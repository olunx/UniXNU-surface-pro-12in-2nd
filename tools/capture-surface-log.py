#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""On the other computer (a Mac): write the Surface's log, as it arrives over the USB cable, to files.

    python3 capture-surface-log.py [--to DIRECTORY] [--port /dev/cu.usbmodem...]

The Surface is started with surface-ulog=1 (menu entry "ulog", or --args surface-ulog=1 of make-surface-usb-disk.py) and connected by its
USB-C port that has no disk in it; this computer must be the host (see package/yoga-cdc/YogaUsbConsole.cpp for the cable). Each time the
cable or the Surface comes back, the Surface sends its log again from the start, into a new file: DIRECTORY/surface-live-TIME.log, by default
in ~/Downloads/surface/live. "latest.txt" there names the newest. The files are the owner's own diagnostics: they stay on this computer.
Runs until Ctrl-C. Needs nothing but Python 3.
"""
import argparse
import fcntl
import glob
import os
from pathlib import Path
import select
import sys
import termios
import time


def find(wanted):
    if wanted:
        return wanted if os.path.exists(wanted) else None
    named = sorted(glob.glob('/dev/cu.usbmodem*SURFACE*') + glob.glob('/dev/cu.usbmodem*UNIXNU*'))
    if named:
        return named[0]
    others = sorted(glob.glob('/dev/cu.usbmodem*'))
    return others[0] if len(others) == 1 else None         # with several unnamed ones it is not guessed: --port


def open_port(path):
    port = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        settings = termios.tcgetattr(port)
        settings[0] = settings[1] = settings[3] = 0        # raw: nothing translated, nothing echoed
        settings[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        settings[6][termios.VMIN], settings[6][termios.VTIME] = 0, 0
        termios.tcsetattr(port, termios.TCSANOW, settings)
        # "Terminal ready": the Surface sends only while this is on.
        fcntl.ioctl(port, termios.TIOCMBIS, (termios.TIOCM_DTR).to_bytes(4, sys.byteorder))
    except (termios.error, OSError):
        pass                                                # not a serial line (the test's stand-in): read it as it is
    return port


def capture(path, directory, quiet_end):
    """One connection, into one file. Returns the bytes written. quiet_end: stop after that many silent seconds (tests), else never."""
    port = open_port(path)
    name = directory / time.strftime('surface-live-%Y%m%d-%H%M%S.log')
    number = 1
    while name.exists():
        number += 1
        name = name.with_name(f'{name.stem.split("_")[0]}_{number}.log')
    written, last = 0, time.monotonic()
    with open(name, 'wb') as out:
        (directory / 'latest.txt').write_text(name.name + '\n')
        print(f'{time.strftime("%H:%M:%S")} connected: {path} -> {name}', flush=True)
        try:
            while True:
                ready, _, _ = select.select([port], [], [], 0.5)
                if ready:
                    data = os.read(port, 65536)
                    if not data:                            # the line is gone
                        break
                    out.write(data)
                    out.flush()
                    written += len(data)
                    last = time.monotonic()
                elif not os.path.exists(path) or (quiet_end and time.monotonic() - last > quiet_end):
                    break
        except OSError:
            pass                                            # unplugged while reading
        finally:
            os.close(port)
    print(f'{time.strftime("%H:%M:%S")} disconnected after {written} bytes', flush=True)
    return written


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--to', type=Path, default=Path.home() / 'Downloads/surface/live')
    parser.add_argument('--port', help='the serial device, if it is not found by its name')
    parser.add_argument('--once', type=float, metavar='SECONDS', help='one connection, ended after this long without data (for tests)')
    args = parser.parse_args()
    args.to.mkdir(parents=True, exist_ok=True)
    print(f'Waiting for the Surface on a USB serial port; files go to {args.to}. Ctrl-C ends.', flush=True)
    told = 0.0
    try:
        while True:
            path = find(args.port)
            if not path:
                if time.monotonic() - told > 30:
                    told = time.monotonic()
                    seen = ', '.join(sorted(glob.glob('/dev/cu.usbmodem*'))) or 'none'
                    print(f'{time.strftime("%H:%M:%S")} not there yet (USB serial ports now: {seen})', flush=True)
                time.sleep(0.5)
                continue
            try:
                capture(path, args.to, args.once)
            except OSError as error:
                print(f'{path}: {error}', flush=True)
                time.sleep(1)
            if args.once:
                return
            time.sleep(0.5)
    except KeyboardInterrupt:
        print('ended')


if __name__ == '__main__':
    main()
