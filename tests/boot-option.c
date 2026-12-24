/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipatches/loader -Ipackage/yoga-usb tests/boot-option.c package/yoga-usb/surface_inner.c */
/* BootOption.h: which firmware boot option starts Windows. The first option is the bytes an EDK II firmware stored for one.
 * Notes.h: the note "Windows, once" and the store as the kernel writes them (surface_inner.c), and the boot order with one option put in front or taken out. */
#include "Notes.h"
#include "surface_inner.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define NAME "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"
static unsigned char o[512];
static unsigned long n;
static void u16(unsigned v) { o[n++] = (unsigned char)v; o[n++] = (unsigned char)(v >> 8); }
static void text(const char *s) { for (; *s; ++s) u16((unsigned char)*s); }
static void begin(unsigned attributes, const char *title) { n = 0; u16(attributes); u16(0); u16(0); text(title); u16(0); }
static void hd(void) { o[n++] = 4; o[n++] = 1; u16(42); memset(o + n, 0x5c, 38); n += 38; }
static void file(const char *s, int nul) { o[n++] = 4; o[n++] = 4; u16((unsigned)(4 + 2 * strlen(s) + (nul ? 2 : 0))); text(s); if (nul) u16(0); }
static void end(const char *title) { o[n++] = 0x7f; o[n++] = 0xff; u16(4); const unsigned long l = n - 6 - 2 * (strlen(title) + 1); o[4] = (unsigned char)l; o[5] = (unsigned char)(l >> 8); }

int main(void)
{
    static const char hex[] = "010000006600570069006e0064006f0077007300200042006f006f00740020004d0061006e006100670065007200000001041c009eca7d8374e8824db29a23fe0e23d1e2003c000a00000000040446005c004500460049005c004d006900630072006f0073006f00660074005c0042006f006f0074005c0062006f006f0074006d006700660077002e0065006600690000007fff0400";
    for (n = 0; hex[2 * n]; ++n) { unsigned v; assert(sscanf(hex + 2 * n, "%2x", &v) == 1); o[n] = (unsigned char)v; }
    assert(SurfaceOptionStarts(o, n, NAME));
    for (unsigned long k = 0; k < n; ++k) assert(!SurfaceOptionStarts(o, k, NAME));        /* cut short anywhere */
    o[0] = 0; assert(!SurfaceOptionStarts(o, n, NAME));                                     /* not active */

    begin(1, "Windows Boot Manager"); hd(); file("\\EFI\\MICROSOFT\\BOOT\\BOOTMGFW.EFI", 1); end("Windows Boot Manager");
    memcpy(o + n, "WINDOWS\0\1\0\0\0", 12); n += 12;                                       /* what Windows keeps behind the path */
    assert(SurfaceOptionStarts(o, n, NAME));
    begin(1, "W"); hd(); file("\\EFI\\Microsoft\\", 1); file("\\Boot\\bootmgfw.efi", 0); end("W");   /* in two pieces */
    assert(SurfaceOptionStarts(o, n, NAME));
    begin(1, "Windows Boot Manager"); hd(); file("\\EFI\\Boot\\bootaa64.efi", 1); end("Windows Boot Manager");      /* the name alone says nothing */
    assert(!SurfaceOptionStarts(o, n, NAME));
    begin(1, "x"); hd(); file("\\EFI\\Microsoft\\Boot\\bootmgfw.efi.bak", 1); end("x"); assert(!SurfaceOptionStarts(o, n, NAME));
    begin(1, "x"); hd(); file("\\EFI\\Microsoft\\Boot\\bootmgfw", 1); end("x"); assert(!SurfaceOptionStarts(o, n, NAME));
    begin(1, "USB"); hd(); end("USB"); assert(!SurfaceOptionStarts(o, n, NAME));
    begin(1, "x"); o[n++] = 4; o[n++] = 4; u16(2); end("x"); assert(!SurfaceOptionStarts(o, n, NAME));              /* a node shorter than its head */
    begin(1, "macOS (UniXNU)"); hd(); end("macOS (UniXNU)");
    assert(SurfaceOptionNamed(o, n, "macOS (UniXNU)") && !SurfaceOptionNamed(o, n, "macOS") && !SurfaceOptionNamed(o, n, "macOS (UniXNU) 2") && !SurfaceOptionNamed(o, 9, "macOS (UniXNU)"));

    { static unsigned char b[INNER_BLOCK];
      const uint64_t whole = 30000000, need[INNER_REGIONS] = {5000000, 278528, 17000000};
      uint64_t room[INNER_REGIONS];
      struct inner_store s;
      inner_once_pack(1798000000123456ull, 1, b); assert(SurfaceOnceNumber(b) == 1798000000123456ull);
      for (unsigned k = 0; k < 32; ++k) { b[k] ^= 1; assert(!SurfaceOnceNumber(b)); b[k] ^= 1; }
      inner_once_pack(5, 0, b); assert(!SurfaceOnceNumber(b));                              /* taken back */
      memset(b, 0, sizeof b); assert(!SurfaceOnceNumber(b) && SurfaceLogsAt(b, whole * 4096) == ~0ull);
      assert(!inner_rooms(whole, need, room, 0) && !inner_layout(whole, room, &s));
      inner_pack(&s, b); assert(SurfaceLogsAt(b, whole * 4096) == ~0ull);                   /* not complete yet */
      s.region[INNER_LOGS].state = INNER_COMPLETE; inner_pack(&s, b);
      assert(SurfaceLogsAt(b, whole * 4096) == s.region[INNER_LOGS].first * 4096 && SURFACE_ONCE_AT == INNER_ONCE_AT);
      assert(SurfaceLogsAt(b, 5000000ull * 4096) == ~0ull);                                 /* the partition ends before them */
      b[70] ^= 1; assert(SurfaceLogsAt(b, whole * 4096) == ~0ull);
      memcpy(b, "YOGALOG1", 8); assert(!SurfaceLogsAt(b, 4ull << 30) && SurfaceLogsAt(b, 8u << 20) == ~0ull); }     /* partition 4, and partition 3 */

    { const unsigned short order[4] = {7, 2, 9, 2}; unsigned short out[5];
      assert(SurfaceOrder(order, 4, 5, 1, out) == 5 && out[0] == 5 && out[1] == 7 && out[4] == 2);
      assert(SurfaceOrder(order, 4, 2, 1, out) == 3 && out[0] == 2 && out[1] == 7 && out[2] == 9);
      assert(SurfaceOrder(order, 4, 9, 0, out) == 3 && out[0] == 7 && out[2] == 2 && SurfaceOrder(order, 4, 1, 0, out) == 4 && SurfaceOrder(order, 0, 3, 1, out) == 1); }
    puts("PASS: boot options: a firmware's own bytes, cut short at every byte, inactive, other case, in two pieces, other files, malformed; the note and the store as the kernel writes them; the boot order");
    return 0;
}
