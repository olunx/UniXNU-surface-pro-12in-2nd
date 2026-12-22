/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_geni.h"

enum {
    OUTPUT_CTRL = 0x24, CGC_CTRL = 0x28, STATUS = 0x40, M_CLK = 0x48, S_CLK = 0x4c, FORCE_DEFAULT = 0x20, FW_REVISION = 0x68, CLK_SEL = 0x7c,
    LOOPBACK = 0x22c, BYTE_GRAN = 0x254, DMA_MODE = 0x258, TX_TRANS_CFG = 0x25c, TX_PACK0 = 0x260, TX_PACK1 = 0x264, TX_WORD_LEN = 0x268,
    TX_STOP_LEN = 0x26c, TX_TRANS_LEN = 0x270, RX_TRANS_CFG = 0x280, RX_PACK0 = 0x284, RX_PACK1 = 0x288, RX_WORD_LEN = 0x28c,
    RX_STALE = 0x294, TX_PARITY = 0x2a4, RX_PARITY = 0x2a8, MANUAL_RFR = 0x2ac,
    M_CMD0 = 0x600, M_CTRL = 0x604, M_IRQ = 0x610, M_IRQ_EN = 0x614, M_CLEAR = 0x618, S_CMD0 = 0x630, S_CTRL = 0x634, S_IRQ = 0x640,
    S_IRQ_EN = 0x644, S_CLEAR = 0x648, TX_FIFO = 0x700, RX_FIFO = 0x780, TX_STATUS = 0x800, RX_STATUS = 0x804, RX_WM = 0x810,
    RX_RFR_WM = 0x814, HW_PARAM0 = 0xe24, HW_PARAM1 = 0xe28, GSI_EVENT = 0xe18, IRQ_ROUTE = 0xe1c, DMA_CFG = 0xe30,
    DMA_TX_CLEAR = 0xc44, DMA_RX_CLEAR = 0xd44
};
#define M_ACTIVE (1u << 0)
#define S_ACTIVE (1u << 12)
#define CMD_DONE (1u << 0)
#define CMD_CANCELLED (1u << 4)
#define CMD_ABORTED (1u << 5)
#define CTRL_CANCEL (1u << 2)
#define CTRL_ABORT (1u << 1)
#define START (1u << 27)
#define M_FAILED ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 28) | (1u << 29))
#define S_FAILED ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 24) | (1u << 25) | (1u << 9) | (1u << 10))
#define RX_LAST (1u << 31)

static uint32_t rd(struct geni_uart *u, uint32_t at) { return u->io.rd(u->io.ctx, at); }
static void wr(struct geni_uart *u, uint32_t at, uint32_t v) { u->io.wr(u->io.ctx, at, v); }

/* Cancel, then abort, one of the two command engines, each with a bound. */
static int quiet(struct geni_uart *u, uint32_t active, uint32_t control, uint32_t irq, uint32_t clear)
{
    for (unsigned step = 0; step < 2 && (rd(u, STATUS) & active); ++step) {
        wr(u, control, step ? CTRL_ABORT : CTRL_CANCEL);
        for (unsigned n = 0; n < 1000 && !(rd(u, irq) & (step ? CMD_ABORTED : CMD_CANCELLED)); ++n) u->io.delay_us(u->io.ctx, 10);
        wr(u, clear, CMD_CANCELLED | CMD_ABORTED | CMD_DONE);
    }
    return rd(u, STATUS) & active ? GENI_UART_STUCK : GENI_UART_OK;
}

static void drain(struct geni_uart *u)
{
    for (unsigned n = 0; n < 256; ++n) {
        uint32_t words = rd(u, RX_STATUS) & 0x1ffffffu;
        if (!words) break;
        while (words--) (void)rd(u, RX_FIFO);
    }
}

void geni_uart_stop(struct geni_uart *u)
{
    (void)quiet(u, S_ACTIVE, S_CTRL, S_IRQ, S_CLEAR);
    (void)quiet(u, M_ACTIVE, M_CTRL, M_IRQ, M_CLEAR);
}

int geni_uart_start(struct geni_uart *u, const struct geni_uart_io *io, uint32_t version, uint32_t divider)
{
    static const uint32_t look[8] = {STATUS, M_CLK, S_CLK, DMA_MODE, BYTE_GRAN, TX_PACK0, TX_TRANS_CFG, TX_WORD_LEN};
    u->io = *io;
    u->sent = u->received = u->errors = 0;
    u->protocol = rd(u, FW_REVISION) >> 8 & 0xffu;
    u->version = version;
    for (unsigned n = 0; n < 8; ++n) u->found[n] = rd(u, look[n]);
    if (u->protocol != 2) return GENI_UART_NOT_UART;
    const uint32_t p0 = rd(u, HW_PARAM0), p1 = rd(u, HW_PARAM1);
    u->tx_words = p0 >> 16 & 0x3fu;
    u->rx_words = p1 >> 16 & 0x3fu;
    /* Version 3.10 and later count the depth in eight bits (geni_se_get_tx_fifo_depth). */
    if (u->version >= 0x300a0000u) {
        u->tx_words = p0 >> 16 & 0xffu;
        u->rx_words = p1 >> 16 & 0xffu;
    }
    if (u->tx_words < 4 || u->rx_words < 8) return GENI_UART_ERROR;

    if (quiet(u, S_ACTIVE, S_CTRL, S_IRQ, S_CLEAR) || quiet(u, M_ACTIVE, M_CTRL, M_IRQ, M_CLEAR)) return GENI_UART_STUCK;
    drain(u);
    /* No interrupt is used: everything is polled, so the lines stay off. */
    wr(u, GSI_EVENT, 0);
    wr(u, M_IRQ_EN, 0);
    wr(u, S_IRQ_EN, 0);
    wr(u, M_CLEAR, 0xffffffffu);
    wr(u, S_CLEAR, 0xffffffffu);
    wr(u, DMA_TX_CLEAR, 0xffffffffu);
    wr(u, DMA_RX_CLEAR, 0xffffffffu);
    wr(u, CGC_CTRL, rd(u, CGC_CTRL) | 0x7fu);
    wr(u, DMA_CFG, rd(u, DMA_CFG) | 0xfu);
    wr(u, OUTPUT_CTRL, 0x7fu);
    wr(u, FORCE_DEFAULT, 1);
    wr(u, DMA_MODE, rd(u, DMA_MODE) & ~1u);
    wr(u, RX_WM, 2);
    wr(u, RX_RFR_WM, u->rx_words - 2);
    /* Four 8-bit bytes a word, the first in bits 7:0, each sent from its lowest bit on, as a serial line has it. (0x7f8fe and 0xffefe, the values for
     * I2C, send the highest bit first: every byte arrived mirrored, without a single line error.) */
    wr(u, TX_PACK0, 0x0004380eu);
    wr(u, TX_PACK1, 0x000c3e0eu);
    wr(u, RX_PACK0, 0x0004380eu);
    wr(u, RX_PACK1, 0x000c3e0eu);
    wr(u, BYTE_GRAN, 0);
    wr(u, M_CLK, divider << 4 | 1u);
    wr(u, S_CLK, divider << 4 | 1u);
    wr(u, CLK_SEL, 0);
    wr(u, LOOPBACK, 0);
    wr(u, TX_TRANS_CFG, rd(u, TX_TRANS_CFG) & ~3u);         /* no parity; the other side's flow control counts */
    wr(u, RX_TRANS_CFG, rd(u, RX_TRANS_CFG) & ~(1u << 4));
    wr(u, TX_PARITY, rd(u, TX_PARITY) & ~1u);
    wr(u, RX_PARITY, rd(u, RX_PARITY) & ~1u);
    wr(u, TX_WORD_LEN, 8);
    wr(u, RX_WORD_LEN, 8);
    wr(u, TX_STOP_LEN, 0);
    wr(u, RX_STALE, 10 * 16);
    wr(u, MANUAL_RFR, 0);
    wr(u, S_CMD0, START);
    return GENI_UART_OK;
}

int geni_uart_send(struct geni_uart *u, const uint8_t *bytes, uint32_t length)
{
    if (!length) return GENI_UART_OK;
    if (rd(u, STATUS) & M_ACTIVE && quiet(u, M_ACTIVE, M_CTRL, M_IRQ, M_CLEAR)) return GENI_UART_STUCK;
    wr(u, M_CLEAR, 0xffffffffu);
    wr(u, TX_TRANS_LEN, length);
    wr(u, M_CMD0, START);
    uint32_t at = 0, irq = 0;
    /* 4 Mbaud moves 400 bytes a millisecond; the other side may hold its flow control for a while. */
    for (uint32_t waited = 0; waited < 200000; waited += 5) {
        irq = rd(u, M_IRQ);
        if (irq & (M_FAILED | CMD_DONE)) break;
        uint32_t room = u->tx_words - (rd(u, TX_STATUS) & 0xfffffffu);
        if (room > u->tx_words) room = 0;
        while (room-- && at < length) {
            uint32_t word = 0;
            for (unsigned n = 0; n < 4 && at < length; ++n) word |= (uint32_t)bytes[at++] << (8 * n);
            wr(u, TX_FIFO, word);
        }
        u->io.delay_us(u->io.ctx, 5);
    }
    u->last_irq = irq;
    wr(u, M_CLEAR, irq);
    if (irq & CMD_DONE && !(irq & M_FAILED) && at == length) {
        u->sent += length;
        return GENI_UART_OK;
    }
    ++u->errors;
    (void)quiet(u, M_ACTIVE, M_CTRL, M_IRQ, M_CLEAR);
    return irq & M_FAILED ? GENI_UART_ERROR : GENI_UART_TX_TIMEOUT;
}

uint32_t geni_uart_receive(struct geni_uart *u, uint8_t *bytes, uint32_t room)
{
    const uint32_t irq = rd(u, S_IRQ);
    if (irq & S_FAILED) {
        u->last_irq = irq;
        ++u->errors;
    }
    if (irq) wr(u, S_CLEAR, irq);
    if (!(rd(u, STATUS) & S_ACTIVE)) wr(u, S_CMD0, START);  /* a line error can end the receive command */
    const uint32_t status = rd(u, RX_STATUS);
    uint32_t words = status & 0x1ffffffu, at = 0;
    u->last_rx = status;
    for (uint32_t n = 0; n < words && room - at >= 4; ++n) {
        const uint32_t word = rd(u, RX_FIFO);
        const uint32_t valid = n + 1 == words && status & RX_LAST && status >> 28 & 7u ? status >> 28 & 7u : 4u;
        for (uint32_t k = 0; k < valid && k < 4; ++k) bytes[at++] = (uint8_t)(word >> (8 * k));
    }
    u->received += at;
    return at;
}
