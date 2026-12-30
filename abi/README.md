# Tables of Apple's kernel collection

Where the kernel collection of the macOS release this port runs has the classes, methods and functions its drivers bind to. No code of
Apple's: names, addresses, sizes and the authentication numbers of method pointers.

- `26C91/` (macOS 27.3.1): `tools/read-new-system.py` made them on the owner's Mac. It takes the tables of 26C5035r (UniXNU-sheng's
  `scripts/*-26C5035r.json`, BSD-2-Clause-Patent; the framework's `ioaccelerator-base-abi-26C5035r.json`) and finds each address again by its
  name in the new collection. It ends when a name is missing, a class has another number of methods, a method is declared otherwise or
  an accessor's code differs. Run with the old collection on both sides it gives back the tables it started from, value for value.
- `26C91/fileset-26C91-symbols.json`: three pointers of Apple's extensions that the prelink step (UniXNU/XnuPrelink) binds one by one, from the
  framework's list for 26C5035r (`fixtures/`), found again by what they point to. `tools/add-os-profile.py --pointers` puts the list into the
  component. Without two of them (FairPlay's) the step ends; without the third (AMFI's) the system panics as it starts launchd.
- `26C91/hid-event-26C91.json`: IOHIDFamily's `IOHIDEventService`, the class the light sensor's service for macOS stands on (`package/yoga-usb/SurfaceLight.cpp`):
  its 326 methods with their authentication numbers, four names of its own and the two of a light event. `tools/hid-event-table.py` makes it from the
  collection's names and pointers (on the owner's Mac, 2026-12-29); there is no older table to carry over, and `tools/read-new-system.py` makes it anew.
- `26C91/usb-xhci-26C91.json`: `AppleUSBXHCI`, the class macOS's own driver on the second USB-C port stands on (`package/yoga-usb/SurfaceUsbApple.cpp`):
  its 427 methods with their authentication numbers, the collection's names for them, made-up names that sign alike for the 155 above IOService's, the
  instance size. Taken whole from yzddmr6/onepluspad-2pro-macos (`drivers/soc/usb/host/data/usb-xhci/abi-26C91-mac17j.json` at 4c19514f,
  BSD-2-Clause-Patent), which made it for this same collection (the file's `kernelcache_sha256` is checked at every build); `slot_names` holds what was
  that file's third column, and the second name for slot 397 is this port's addition. `scripts/surface-usb-xhci-abi.py` makes the declarations from it.
- `26C91/bluetooth-adapter.json`: the places UniXNU/QcaBluetooth names in macOS's Bluetooth daemon, for the daemon of 26C91; made by
  `tools/carry-bluetooth-adapter.py` from the daemons of 26C5035r and 26C91, neither of which is in this repository. Numbers alone.
