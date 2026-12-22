// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <pexpert/pexpert.h>

// A driver's switch: surface-<name>=N, or its name in the list surface-on=cover,touch,wifi:3 (without a number: 1). 0: off. Named nowhere:
// `otherwise`, which is 1 for the drivers that have shown on the device that they work. The list exists because the
// boot arguments may have 1023 characters in all.
inline unsigned surfaceSwitch(const char *name, unsigned otherwise = 0)
{
    char text[96] = "surface-";
    unsigned n = 8, value = 0;
    for (const char *s = name; *s && n + 1 < sizeof(text); ++s) text[n++] = *s;
    text[n] = 0;
    if (PE_parse_boot_argn(text, &value, sizeof(value))) return value;
    if (!PE_parse_boot_arg_str("surface-on", text, sizeof(text))) return otherwise;
    for (const char *s = text; *s;) {
        const char *w = name;
        while (*w && *s == *w) ++s, ++w;
        if (!*w && (!*s || *s == ',')) return 1;
        if (!*w && *s == ':' && s[1] >= '0' && s[1] <= '9' && (!s[2] || s[2] == ',')) return unsigned(s[1] - '0');
        while (*s && *s != ',') ++s;
        if (*s) ++s;
    }
    return otherwise;
}
