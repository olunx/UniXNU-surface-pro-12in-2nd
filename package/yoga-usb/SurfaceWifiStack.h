// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include <stdint.h>
struct surface_wifi_board {
    volatile uint32_t *registers, *config;                  // the card's first BAR and its configuration space, mapped as device memory
    size_t length;
    uint8_t *memory;                                        // what the card sees from `address` on
    uint64_t address;
    size_t bytes;
    uint16_t pcie, msi;                                     // where these capabilities are in the configuration space
};
// Runs the card for good; returns only when it cannot start. On a thread of its own.
extern "C" int surface_wifi_stack(const surface_wifi_board *board);
