/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The processor's performance level, asked of its power controllers by SCMI (the Arm specification DEN0056, performance protocol 0x13)
 * through shared memory and a doorbell, polled. The channels are those of Linux's glymur.dtsi and qcom-cpucp-mbox.c; that every cluster
 * has a controller and channel of its own was found by Snapintosh (tools/a16-cpu-perf.py, MIT). Hardware independent. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SCMI_DOMAINS 4u
#define SCMI_LEVELS 32u                                     /* of a domain's levels, as many are kept (their number is counted in full) */

struct scmi_channel {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t offset);             /* shared memory, 32-bit words */
    void (*wr)(void *ctx, uint32_t offset, uint32_t value);
    void (*ring)(void *ctx, uint32_t value);                /* the doorbell, after everything before it is visible */
    void (*wait_us)(void *ctx, uint32_t us);
    uint32_t token, failures, last;                         /* last: what the last failure was */
};

struct scmi_fast { uint64_t level, bell; uint32_t attributes, bell_set; };
struct scmi_domain {
    uint32_t flags, sustained_khz, sustained_level, levels, top_mhz, sustained_mhz, limit_low, limit_high, level;
    uint32_t level_index[SCMI_LEVELS], level_mhz[SCMI_LEVELS];   /* what is asked for (the index if the domain is asked by index, else the level), and its MHz */
    uint32_t level_value[SCMI_LEVELS], left;                 /* the level's own number; how many levels the controller still had when the last part was read */
    char name[17];
    struct scmi_fast fast;
};
struct scmi_perf { uint32_t version, count; struct scmi_domain domain[SCMI_DOMAINS]; };

/* 0 = answered with success; negative: the SCMI status, or -100 busy, -101 no answer, -102 another message's answer. */
int scmi_message(struct scmi_channel *c, uint8_t protocol, uint8_t message, const uint32_t *payload, uint32_t words, uint32_t *answer, uint32_t room,
                 uint32_t *got);
int scmi_perf_query(struct scmi_channel *c, struct scmi_perf *out);
int scmi_perf_set(struct scmi_channel *c, uint32_t domain, uint32_t level);
int scmi_perf_get(struct scmi_channel *c, uint32_t domain, uint32_t *level);

#ifdef __cplusplus
}
#endif
