// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SurfaceFirmware.h"

uint32_t surface_firmware_sum(uint32_t sum, const uint8_t *data, size_t size)
{
    sum = ~sum;
    for (size_t i = 0; i < size; ++i) {
        sum ^= data[i];
        for (unsigned n = 0; n < 8; ++n) sum = sum >> 1 ^ (0xedb88320u & (0u - (sum & 1u)));
    }
    return ~sum;
}

int surface_firmware_find(const uint8_t *block, const char *name, SurfaceFirmwareEntry *entry)
{
    const auto word = [&](uint32_t at) { return uint32_t(block[at]) | uint32_t(block[at + 1]) << 8 | uint32_t(block[at + 2]) << 16 | uint32_t(block[at + 3]) << 24; };
    static const char magic[] = "SURFFW01";
    for (unsigned i = 0; i < 8; ++i) if (block[i] != uint8_t(magic[i])) return -3;
    const uint32_t count = word(8), blocks = word(12);
    if (!count || count > (4096 - 20) / 60 || blocks > kSurfaceFirmwareBlocks || surface_firmware_sum(0, block + 20, count * 60u) != word(16)) return -3;
    for (uint32_t n = 0; n < count; ++n) {
        const uint32_t at = 20 + 60 * n;
        unsigned i = 0;
        while (i < 47 && name[i] && uint8_t(name[i]) == block[at + i]) ++i;
        if (name[i] || block[at + i]) continue;
        *entry = {word(at + 48), word(at + 52), word(at + 56)};
        const uint32_t needs = entry->bytes / 4096 + (entry->bytes % 4096 != 0);
        return entry->bytes && entry->block && entry->block < blocks && needs <= blocks - entry->block ? 0 : -3;
    }
    return -4;
}
