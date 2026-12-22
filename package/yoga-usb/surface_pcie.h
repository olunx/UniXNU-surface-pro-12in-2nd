/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The PCIe port of the wireless card: its link started and the card's identity read. Hardware independent; SurfaceWifi.cpp has the
 * registers. Order and values: Linux pcie-qcom.c, pcie-designware*.c, phy-qcom-qmp-pcie.c, gcc-glymur.c and glymur.dtsi (pcie4). Linux has no
 * settings for this lane PHY and goes on from those the firmware made; so does this, and it stops where the firmware made none. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { PCIE_GCC, PCIE_TCSR, PCIE_TLMM, PCIE_PHY, PCIE_PARF, PCIE_DBI, PCIE_ATU, PCIE_CONFIG, PCIE_BLOCKS };

struct pcie_port {
    void *ctx;
    int (*rd)(void *ctx, unsigned block, uint32_t offset, uint32_t *value);     /* 0, or not 0 for an access that faulted */
    void (*wr)(void *ctx, unsigned block, uint32_t offset, uint32_t value);
    void (*wait_us)(void *ctx, uint32_t us);
    void (*say)(void *ctx, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
    unsigned drive_pins;            /* drive the reset and power pins even where the firmware did not make them outputs */
    uint32_t faults;
};

struct pcie_card { uint32_t id, class_revision, subsystem, link, bar0, bar1; uint16_t pcie_cap, msi_cap, msi_control; };

enum { PCIE_OK = 0, PCIE_NO_POWER = 1, PCIE_NO_CLOCK, PCIE_NO_PHY_SETUP, PCIE_PINS, PCIE_PHY_NOT_READY, PCIE_NO_LINK, PCIE_NO_CARD, PCIE_FAULT };

/* PCIE_OK with the card, or the step that did not succeed. The port is left as it is at that point; nothing is given bus mastering. */
int pcie_card_find(struct pcie_port *p, struct pcie_card *card);
const char *pcie_step(int result);

#ifdef __cplusplus
}
#endif
