/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See surface_typec.h. */
#include "surface_typec.h"

enum { kOwner = 32780, kRequest = 1, kNotice = 2, kWrite = 0x15, kReport = 0x16, kSwitchOn = 0x10, kAcknowledge = 0x11, kDisplayPort = 0xff01,
       kReportBytes = 32 };

static void put32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
    at[2] = (uint8_t)(value >> 16);
    at[3] = (uint8_t)(value >> 24);
}
static uint32_t get32(const uint8_t *at) { return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24; }

static uint32_t request(uint8_t *out, uint32_t command, uint32_t argument)
{
    put32(out, kOwner);
    put32(out + 4, kRequest);
    put32(out + 8, kWrite);
    put32(out + 12, command);
    put32(out + 16, argument);
    put32(out + 20, 0);
    return SURFACE_TYPEC_REQUEST_BYTES;
}
uint32_t surface_typec_enable(uint8_t out[SURFACE_TYPEC_REQUEST_BYTES]) { return request(out, kSwitchOn, 0); }
uint32_t surface_typec_acknowledge(uint8_t out[SURFACE_TYPEC_REQUEST_BYTES], uint8_t port) { return request(out, kAcknowledge, port); }

int surface_typec_read(const uint8_t *bytes, uint32_t length, struct surface_typec_report *out)
{
    struct surface_typec_report r = {0};
    /* The code's lowest byte is what counts (Linux's pmic_glink_altmode.c reads it with & 0xff). This machine's control processor sends
     * ff000016: builds 7e8f5b8 to ff69f2d compared the whole word and took every report for "another message" (build ff69f2d on the
     * device, 2026-12-31: three of them of 32 bytes, the report's length, and "reports 0 and 0"); none was acknowledged either. */
    if (length < 12 || get32(bytes) != kOwner || (get32(bytes + 8) & 0xffu) != kReport) return 0;
    if (length != kReportBytes || bytes[12] >= SURFACE_TYPEC_PORTS) return -1;
    r.port = bytes[12];
    r.orientation = bytes[13] > SURFACE_TYPEC_NO_PLUG ? SURFACE_TYPEC_NO_PLUG : bytes[13];
    r.lanes_use = bytes[14];
    r.mode = (uint16_t)(bytes[18] | bytes[19] << 8);
    r.display = r.mode == kDisplayPort;
    if (r.display) {
        const uint8_t pin = bytes[20] & 0x3f;               /* 0 none, 1 'A' ... 6 'F' */
        r.pin = pin >= 1 && pin <= 6 ? (uint8_t)('A' + pin - 1) : 0;
        r.sink = bytes[20] >> 6 & 1;
        r.attention = bytes[20] >> 7 & 1;
    }
    *out = r;
    return 1;
}

struct surface_typec_plan surface_typec_plan(const struct surface_typec_report *report)
{
    struct surface_typec_plan plan = {0, 0};
    if (!report->display || !report->sink || report->orientation == SURFACE_TYPEC_NO_PLUG) return plan;
    if (report->lanes_use == SURFACE_TYPEC_DP4) plan.lanes = 4;
    else if (report->lanes_use == SURFACE_TYPEC_USB3_DP2) plan.lanes = 2;
    plan.reversed = report->orientation == SURFACE_TYPEC_REVERSED;
    return plan;
}
