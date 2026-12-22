/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Qualcomm GENI serial engine as a polled UART in FIFO mode, for the Surface controller's link (UR23 in this board's ACPI table:
 * QUP 2, engine 6, 0x00898000, 4 Mbaud with hardware flow control). Register meanings from Linux's geni-se.h and
 * qcom_geni_serial.c; no code copied. Hardware independent: the kernel and tests/surface-sam.c compile the same file. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct geni_uart_io {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t offset);
    void (*wr)(void *ctx, uint32_t offset, uint32_t value);
    void (*delay_us)(void *ctx, uint32_t us);
};

enum { GENI_UART_OK = 0, GENI_UART_NOT_UART = -1, GENI_UART_STUCK = -2, GENI_UART_TX_TIMEOUT = -3, GENI_UART_ERROR = -4 };

struct geni_uart {
    struct geni_uart_io io;
    uint32_t protocol, version, tx_words, rx_words;
    uint32_t found[8];                  /* status, M clock, S clock, DMA mode, byte granularity, TX packing, TX trans cfg, word length */
    uint32_t last_irq, last_rx;
    uint64_t sent, received, errors;
};

/* Reads what the firmware left and sets the engine up: 8 data bits, no parity, one stop bit, flow control, four bytes a FIFO word,
 * `divider` of a source clock that is 16 times the baud rate. Starts the receiver. `version` is the wrapper's QUPV3_HW_VER_REG. */
int geni_uart_start(struct geni_uart *u, const struct geni_uart_io *io, uint32_t version, uint32_t divider);
int geni_uart_send(struct geni_uart *u, const uint8_t *bytes, uint32_t length);
/* What has arrived, at most `room` bytes rounded down to whole FIFO words. */
uint32_t geni_uart_receive(struct geni_uart *u, uint8_t *bytes, uint32_t room);
void geni_uart_stop(struct geni_uart *u);

#ifdef __cplusplus
}
#endif
