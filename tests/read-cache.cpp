// SPDX-License-Identifier: MIT
// c++ -std=c++20 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I package/yoga-usb tests/read-cache.cpp -o /tmp/read-cache && /tmp/read-cache
// The system disk's read cache (package/yoga-usb/YogaReadCache.h) with commands of 16 blocks, as ever, and of up to 32, for a transport that
// reads that long (YogaUsbTransport.cpp, surface-read=2).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "YogaReadCache.h"

static uint8_t cache[4096 * YogaReadCache::slots], dma[131072], out[40 * 4096];
static unsigned asked[16], calls;

int main()
{
    auto fetch = [](uint64_t at, unsigned n) {
        assert(n && n <= 32 && calls < 16);
        asked[calls++] = n;
        for (unsigned i = 0; i < n; ++i) memset(dma + 4096 * i, int(at + i), 4096);
        return at != 7000;
    };
    auto right = [](uint64_t at, unsigned n) { for (unsigned i = 0; i < n; ++i) assert(out[i * 4096] == uint8_t(at + i) && out[i * 4096 + 4095] == uint8_t(at + i)); };

    // As ever: 16 blocks a command at most, also for a caller that asks for more.
    YogaReadCache c = {};
    c.data = cache;
    assert(c.read(5000, 32, 9000, out, dma, fetch) == 32 && calls == 2 && asked[0] == 16 && asked[1] == 16 && c.full == 2 && c.longs == 0);
    right(5000, 32);

    // Up to 32: a caller's 32 come in one command, 40 in one of 32 and one that reads ahead to 16.
    YogaReadCache w = {};
    w.data = cache;
    memset(cache, 0, sizeof cache);
    calls = 0;
    assert(w.read(1000, 32, 9000, out, dma, fetch, 32) == 32 && calls == 1 && asked[0] == 32 && w.longs == 1 && w.full == 0 && w.fetched == 32);
    right(1000, 32);
    assert(w.read(1032, 40, 9000, out, dma, fetch, 32) == 40 && calls == 3 && asked[1] == 32 && asked[2] == 16 && w.speculative == 8);
    right(1032, 40);
    // Reading ahead of a small demand stops at 16 as before, and what it brought is found by the next read.
    assert(w.read(3000, 2, 9000, out, dma, fetch, 32) == 2 && calls == 4 && asked[3] == 2);          // no stream yet: what was asked
    assert(w.read(3002, 2, 9000, out, dma, fetch, 32) == 2 && calls == 5 && asked[4] == 16);         // a stream: ahead to 16, not to 32
    assert(w.read(3004, 14, 9000, out, dma, fetch, 32) == 14 && calls == 5 && w.hits == 14);
    right(3004, 14);
    // Around blocks that are cached: nothing of them is fetched again.
    assert(w.read(4000, 3, 9000, out, dma, fetch, 32) == 3 && calls == 6);
    assert(w.read(3990, 32, 9000, out, dma, fetch, 32) == 32 && calls == 8 && asked[6] == 10 && asked[7] == 19);
    right(3990, 32);
    // The extent's end, and a command that fails: what came before it is counted, nothing after.
    assert(w.read(8990, 32, 9000, out, dma, fetch, 32) == 0 && w.read(8990, 10, 9000, out, dma, fetch, 32) == 10);
    calls = 0;
    assert(w.read(6968, 40, 9000, out, dma, fetch, 32) == 32 && calls == 2 && asked[1] == 8);        // the second command is the one at 7000
    puts("The read cache with commands of 16 and of 32 blocks: passed");
    return 0;
}
