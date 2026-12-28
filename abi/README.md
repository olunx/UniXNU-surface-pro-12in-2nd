# Tables of Apple's kernel collection

Where the kernel collection of the macOS release this port runs has the classes, methods and functions its drivers bind to. No code of
Apple's: names, addresses, sizes and the authentication numbers of method pointers.

- `26C91/` (macOS 27.3.1): `tools/read-new-system.py` made them on the owner's Mac. It takes the tables of 26C5035r (UniXNU-sheng's
  `scripts/*-26C5035r.json`, BSD-2-Clause-Patent; the framework's `ioaccelerator-base-abi-26C5035r.json`) and finds each address again by its
  name in the new collection. It ends when a name is missing, a class has another number of methods, a method is declared otherwise or
  an accessor's code differs. Run with the old collection on both sides it gives back the tables it started from, value for value.
