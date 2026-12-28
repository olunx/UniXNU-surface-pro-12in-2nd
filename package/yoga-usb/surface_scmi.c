/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_scmi.h"
#include <string.h>

enum { STATUS = 0x04, FLAGS = 0x10, LENGTH = 0x14, HEADER = 0x18, PAYLOAD = 0x1c, SHARED = 0x180, FREE = 1, FAILED = 2 };
enum { PERF = 0x13, VERSION = 0, ATTRIBUTES = 1, DOMAIN = 3, LEVELS = 4, LIMITS_GET = 6, LEVEL_SET = 7, LEVEL_GET = 8, FAST = 0xb };

static int fail(struct scmi_channel *c, int why) { ++c->failures; c->last = (uint32_t)why; return why; }

int scmi_message(struct scmi_channel *c, uint8_t protocol, uint8_t message, const uint32_t *payload, uint32_t words, uint32_t *answer, uint32_t room,
                 uint32_t *got)
{
    if (got) *got = 0;
    if (words > (SHARED - PAYLOAD) / 4) return fail(c, -100);
    unsigned n = 0;
    while (!(c->rd(c->ctx, STATUS) & FREE) && n < 1000) { c->wait_us(c->ctx, 20); ++n; }
    if (n == 1000) return fail(c, -100);
    c->token = (c->token + 1) & 0x3ff;
    const uint32_t header = message | (uint32_t)protocol << 10 | c->token << 18;
    c->wr(c->ctx, STATUS, 0);
    c->wr(c->ctx, FLAGS, 0);                                /* no interrupt for the answer */
    c->wr(c->ctx, LENGTH, 4 + 4 * words);
    c->wr(c->ctx, HEADER, header);
    for (n = 0; n < words; ++n) c->wr(c->ctx, PAYLOAD + 4 * n, payload[n]);
    c->ring(c->ctx, c->token);
    for (n = 0; !(c->rd(c->ctx, STATUS) & (FREE | FAILED)) && n < 5000; ++n) c->wait_us(c->ctx, 20);
    if (n == 5000) return fail(c, -101);
    if ((c->rd(c->ctx, HEADER) ^ header) & 0x0fffffffu) return fail(c, -102);
    const uint32_t length = c->rd(c->ctx, LENGTH);
    const int status = (int)c->rd(c->ctx, PAYLOAD);
    if (status) return fail(c, status);
    uint32_t have = length >= 8 && length <= SHARED - HEADER ? (length - 8) / 4 : 0;
    if (have > room) have = room;
    for (n = 0; n < have; ++n) answer[n] = c->rd(c->ctx, PAYLOAD + 4 + 4 * n);
    if (got) *got = have;
    return 0;
}

int scmi_perf_query(struct scmi_channel *c, struct scmi_perf *out)
{
    uint32_t w[88], got = 0;
    memset(out, 0, sizeof(*out));
    int r = scmi_message(c, PERF, VERSION, NULL, 0, &out->version, 1, &got);
    if (r) return r;
    if ((r = scmi_message(c, PERF, ATTRIBUTES, NULL, 0, w, 4, &got))) return r;
    out->count = got ? w[0] & 0xffff : 0;
    for (uint32_t d = 0; d < out->count && d < SCMI_DOMAINS; ++d) {
        struct scmi_domain *o = &out->domain[d];
        if (!scmi_message(c, PERF, DOMAIN, &d, 1, w, 8, &got) && got >= 4) {
            o->flags = w[0];
            o->sustained_khz = w[2];
            o->sustained_level = w[3];
            if (got >= 8) memcpy(o->name, w + 4, 16);
        }
        /* Levels come in parts; from version 4 each has five words, before that three (the frequency is then not given). */
        const uint32_t each = out->version >= 0x40000u ? 5 : 3;
        for (uint32_t turn = 0; turn < 16; ++turn) {
            const uint32_t ask[2] = {d, o->levels};
            if (scmi_message(c, PERF, LEVELS, ask, 2, w, 88, &got) || !got) break;
            const uint32_t returned = w[0] & 0xfff, remaining = w[0] >> 16;
            o->left = remaining;
            if (!returned || 1 + returned * each > got) break;
            for (uint32_t n = 0; n < returned; ++n) {
                const uint32_t *l = w + 1 + n * each, mhz = (each == 5 ? l[3] : l[0]) / 1000u, index = each == 5 && o->flags >> 25 & 1u ? l[4] : l[0];
                if (mhz > o->top_mhz) o->top_mhz = mhz;
                if (o->levels + n < SCMI_LEVELS) { o->level_index[o->levels + n] = index; o->level_mhz[o->levels + n] = mhz; o->level_value[o->levels + n] = l[0]; }
                if (l[0] == o->sustained_level) o->sustained_mhz = mhz;
            }
            o->levels += returned;
            if (!remaining) break;
        }
        if (!scmi_message(c, PERF, LIMITS_GET, &d, 1, w, 2, &got) && got == 2) { o->limit_high = w[0]; o->limit_low = w[1]; }
        (void)scmi_perf_get(c, d, &o->level);
        const uint32_t ask[2] = {d, LEVEL_SET};
        if (o->flags >> 27 & 1u && !scmi_message(c, PERF, FAST, ask, 2, w, 11, &got) && got >= 11) {
            o->fast.attributes = w[0];
            o->fast.level = (uint64_t)w[3] << 32 | w[2];
            o->fast.bell = (uint64_t)w[6] << 32 | w[5];
            o->fast.bell_set = w[7];
        }
    }
    return 0;
}

int scmi_perf_set(struct scmi_channel *c, uint32_t domain, uint32_t level)
{
    const uint32_t ask[2] = {domain, level};
    return scmi_message(c, PERF, LEVEL_SET, ask, 2, NULL, 0, NULL);
}

int scmi_perf_get(struct scmi_channel *c, uint32_t domain, uint32_t *level)
{
    uint32_t got = 0;
    const int r = scmi_message(c, PERF, LEVEL_GET, &domain, 1, level, 1, &got);
    return r ? r : got == 1 ? 0 : -103;
}
