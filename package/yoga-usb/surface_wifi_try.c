/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Wi-Fi component's start file (UniXNU/Ath12kWifi, src/nw_wifi.c, as it is) and, behind it in the same unit because the radio's handle is
 * private there, one thing for this machine: why nothing that is sent after joining arrived, and what is done about it (rounds 86 to 89).
 *
 * Every connection went the same way: joining is answered, frames come in, no data frame of macOS is acknowledged, and the access point ends
 * the connection for inactivity. The start of build 1a1971e found the difference. Test frames made here were acknowledged, in either class, for
 * the access point and for everyone, by the ordinary queue and in a command; macOS's frames were not, in the same seconds on the same
 * way (this card takes no Ethernet frames: the driver writes every header, so the "ways" of round 87 were one and the same). In a
 * command the firmware sends a frame as it is, and round 87's were not acknowledged there either: so it is the frame. The test frames and the keys'
 * frames carry the radio's own address as the sender; macOS's carry the one macOS thinks the interface has, and it makes a private one for each
 * network. A frame with another sender is answered to that other address, which this card does not listen for. So:
 *   - SurfaceWifiStack.cpp gives the interface its real address back when a join begins, so that what macOS sends and asks for is the radio's;
 *   - every data frame is looked at here before it goes, and a sender or a receiver that is not right is put right and counted; the first
 *     few of a connection are described in the log, without an address;
 *   - the connection is made with all rates again; only when nothing macOS sent is acknowledged come the test frames, which now also take macOS's
 *     last frame apart (its header, its content, both); and only when none of those arrives either, one more connection with plain rates.
 * Round 88 also fixed a rate and freed it again; the card started over three seconds later. Nothing here touches the rate now.
 * The test frames carry a protocol number set aside for experiments and zeroes. For every kind the card's own report of what went out is
 * counted: format, rate, width, streams, class, tries and answer. No name, address or content is logged.
 * scripts/build-surface-wifi.py makes the places that read the settings below. */
#include "nw_wifi.c"
#include "hal_desc.h"
#include "dp_peer.h"
#include "dp_htt.h"
#include "reg.h"
#include "mac.h"

/* The words of this file lie with the data: the kernel's own constant text is full (round 85). */
#define lx_log(level, words, ...) do { static char say[] __attribute__((section("__DATA,__data"))) = words; (lx_log)(level, say, ##__VA_ARGS__); } while (0)

int nw_tx_command;                                          /* 1: data frames go in a command, not through the queue */
int nw_tx_class;                                            /* 0: the frame's own class, n: class n - 1 for every frame */
int nw_join_plain;                                      /* 1: the next connection is made without 802.11n and up */
static struct { u32 data[2], other[2]; } nw_command;        /* sent in a command, data and not: acknowledged, not */
void nw_try_command_done(const u8 *frame, u32 length, u32 status) {
  if (length < 2) return;
  if ((frame[0] & 0x0c) == 0x08) nw_command.data[status != 0]++; else nw_command.other[status != 0]++; }

/* What went out, by kind, as the card reports it (HTT's statistics of each transmission, which the driver asks for anyway). */
#define NW_KINDS 10
static struct { u32 kind, sent, tried, answered; } nw_air[NW_KINDS];
static u32 nw_air_seen[8], nw_air_at, nw_air_more;
void nw_try_ppdu(const struct htt_ppdu_stats_info *p) {
  const struct htt_ppdu_user_stats *u = &p->ppdu_stats.user_stats[0];
  const u32 need = BIT(HTT_PPDU_STATS_TAG_USR_RATE) | BIT(HTT_PPDU_STATS_TAG_USR_COMPLTN_COMMON);
  if ((u->tlv_flags & need) != need) return;
  for (int i = 0; i < 8; i++) if (nw_air_seen[i] == p->ppdu_id + 1) return;
  nw_air_seen[nw_air_at++ % 8] = p->ppdu_id + 1;
  const u32 f = le32_to_cpu(u->rate.rate_flags);
  const u32 kind = (f & (HTT_PPDU_STATS_USER_RATE_FLAGS_PREAMBLE_M | HTT_PPDU_STATS_USER_RATE_FLAGS_MCS_M | HTT_PPDU_STATS_USER_RATE_FLAGS_NSS_M |
                         HTT_PPDU_STATS_USER_RATE_FLAGS_BW_M | HTT_PPDU_STATS_USER_RATE_FLAGS_STBC_M)) |
                   (f & HTT_PPDU_STATS_USER_RATE_FLAGS_LDPC_M ? 1u : 0) | (u->cmpltn_cmn.tid_num & 31u) << 24 | (u->cmpltn_cmn.status & 7u) << 29;
  int i = 0;
  while (i < NW_KINDS && nw_air[i].sent && nw_air[i].kind != kind) i++;
  if (i == NW_KINDS) { nw_air_more++; return; }
  nw_air[i].kind = kind; nw_air[i].sent++; nw_air[i].tried += le16_to_cpu(u->cmpltn_cmn.mpdu_tried); nw_air[i].answered += le16_to_cpu(u->cmpltn_cmn.mpdu_success); }
static void nw_air_tell(const char *of) {
  static char form[][6] = {"plain", "11b", "11n", "11ac", "11ax", "11be"};
  static char end[][13] = {"answered", "filtered", "no answer", "wrong answer", "given up"};
  for (int i = 0; i < NW_KINDS && nw_air[i].sent; i++) {
    const u32 k = nw_air[i].kind, p = (k >> 20) & 15, s = k >> 29, w = (k >> 8) & 7;
    lx_log(6, "wifi: air: %s: %s rate %u, %u stream, width code %u%s%s, class %u, %s: %u sent, %u of %u frames", of, p < 6 ? form[p] : "?", (k >> 16) & 15, ((k >> 12) & 15) + 1, w,
           k & 1 ? ", LDPC" : "", k & 4 ? ", STBC" : "", (k >> 24) & 31, s < 5 ? end[s] : "?", nw_air[i].sent, nw_air[i].answered, nw_air[i].tried); }
  if (nw_air_more) lx_log(6, "wifi: air: %s: %u more of other kinds", of, nw_air_more);
  memset(nw_air, 0, sizeof nw_air); nw_air_more = 0; }

/* Every data frame of the connection, before it goes. */
static struct { u32 frames, sender, receiver, told; } nw_seen;
static struct { u32 len, header; u8 class, bytes[200]; } nw_last;      /* the last one as macOS made it, for the tests below; kept in memory, never told */
void nw_frame_check(struct sk_buff *skb, const u8 *access, const u8 *own) {
  struct ieee80211_hdr *h = (struct ieee80211_hdr *)skb->data;
  if (skb->protocol == htons(0x88b5)) return;               /* one of the test frames below: as it is */
  if (skb->len < 26 || !ieee80211_is_data(h->frame_control) || !ieee80211_has_tods(h->frame_control) || ieee80211_has_fromds(h->frame_control)) return;
  const bool sender = ether_addr_equal(h->addr2, own), receiver = ether_addr_equal(h->addr1, access);
  nw_seen.frames++; nw_seen.sender += !sender; nw_seen.receiver += !receiver;
  if (nw_seen.told < 8) {
    nw_seen.told++;
    lx_log(6, "wifi: frame %u: control %x, %u bytes, class %u, sender %s, receiver %s, for %s, number %u, protocol %x, sums left %d, at %lx", nw_seen.frames, le16_to_cpu(h->frame_control), skb->len, skb->priority,
           sender ? "the radio" : "another", receiver ? "the access point" : "another", is_multicast_ether_addr(h->addr3) ? "everyone" : ether_addr_equal(h->addr3, access) ? "the access point" : "one",
           le16_to_cpu(h->seq_ctrl) >> 4, ntohs(skb->protocol), skb->ip_summed == CHECKSUM_PARTIAL, (unsigned long)skb->data & 127); }
  nw_last.len = min_t(u32, skb_headlen(skb), sizeof nw_last.bytes); nw_last.header = ieee80211_hdrlen(h->frame_control); nw_last.class = skb->priority & 7;
  if (nw_last.header > nw_last.len) nw_last.len = 0;
  memcpy(nw_last.bytes, skb->data, nw_last.len);
  if (!sender) memcpy(h->addr2, own, ETH_ALEN);
  if (!receiver) memcpy(h->addr1, access, ETH_ALEN); }

/* The test frames. */
enum { NW_COMMAND = 1, NW_ASK = 2, NW_ALL = 4, NW_HEAD = 8, NW_BODY = 16 };
static struct nw_test { char name[48]; u8 class, how, command, keep_class; } nw_tests[] = {
  {"a question to the access point, in a command", 0, NW_ASK, 0, 0},
  {"class 0, to the access point", 0, 0, 0, 0},
  {"class 0, for everyone", 0, NW_ALL, 0, 0},
  {"class 7, to the access point", 7, 0, 0, 8},
  {"in a command", 0, NW_COMMAND, 1, 0},
  /* What macOS's own frames have that these have not: its header, its content, and both, from the last one that went out. */
  {"macOS's header, zeroes", 0, NW_HEAD, 0, 0},
  {"macOS's content behind a header made here", 0, NW_BODY, 0, 0},
  {"macOS's frame again", 0, NW_HEAD | NW_BODY, 0, 0},
};
#define NW_TESTS ((int)(sizeof nw_tests / sizeof *nw_tests))
#define NW_EACH 3                                           /* frames of one kind */

static struct sk_buff *nw_test_frame(struct ath12k_link_vif *arvif, const struct nw_test *t, u32 mhz) {
  static const u8 snap[8] = {0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0xb5};   /* 0x88b5: IEEE 802's number for local experiments */
  const u8 *own = arvif->ahvif->vif->addr, *ap = arvif->bssid;
  struct sk_buff *skb = dev_alloc_skb(512); if (!skb) return NULL;
  skb_reserve(skb, 128);
  {
    const bool ask = t->how & NW_ASK;
    struct ieee80211_hdr_3addr *h = skb_put(skb, sizeof *h); memset(h, 0, sizeof *h);
    h->frame_control = ask ? cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ) : cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA | IEEE80211_FCTL_TODS);
    if (t->how & NW_HEAD && nw_last.len) {                   /* as macOS made it, its sender too */
      skb_trim(skb, 0); memcpy(skb_put(skb, nw_last.header), nw_last.bytes, nw_last.header);
      const u32 rest = nw_last.len - nw_last.header; void *to = skb_put(skb, rest);
      if (t->how & NW_BODY) memcpy(to, nw_last.bytes + nw_last.header, rest); else memset(to, 0, rest);
      skb->protocol = htons(0x88b5); goto made; }
    memcpy(h->addr1, ap, 6); memcpy(h->addr2, own, 6);
    if (!ask && (t->how & NW_ALL)) memset(h->addr3, 0xff, 6); else memcpy(h->addr3, ap, 6);
    if (ask) { static const u8 body[] = {0, 0, 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24}; memcpy(skb_put(skb, sizeof body), body, sizeof body); }
    else {
      u8 *q = skb_put(skb, 2); q[0] = t->class; q[1] = 0;
      const u32 rest = nw_last.len - min(nw_last.len, nw_last.header);
      if (t->how & NW_BODY && rest) memcpy(skb_put(skb, rest), nw_last.bytes + nw_last.header, rest);
      else { memcpy(skb_put(skb, 8), snap, 8); memset(skb_put(skb, 48), 0, 48); }
      skb->protocol = htons(0x88b5); }
  }
made:
  skb->priority = t->how & NW_HEAD && nw_last.len ? nw_last.class : t->class;
  skb_set_queue_mapping(skb, t->class == 7 ? IEEE80211_AC_VO : IEEE80211_AC_BE);
  struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb); memset(info, 0, sizeof *info);
  info->control.vif = arvif->ahvif->vif; info->band = mhz < 3000 ? NL80211_BAND_2GHZ : mhz < 5925 ? NL80211_BAND_5GHZ : NL80211_BAND_6GHZ;
  info->hw_queue = arvif->ahvif->vif->hw_queue[skb_get_queue_mapping(skb)];
  return skb; }

static void nw_test_send(struct ath12k *ar, struct ath12k_link_vif *arvif, const struct nw_test *t, u32 mhz) {
  const struct ieee80211_ops *ops = ar->ab->ath12k_ops;
  const int command = nw_tx_command;
  for (int i = 0; ops && i < NW_EACH; i++) {
    struct sk_buff *skb = nw_test_frame(arvif, t, mhz); if (!skb) return;
    rcu_read_lock();
    struct ieee80211_tx_control control = {.sta = ieee80211_find_sta(arvif->ahvif->vif, arvif->bssid)};
    nw_tx_command = t->how & NW_COMMAND ? 1 : 0;
    if (control.sta) ops->tx(ath12k_ar_to_hw(ar), &control, skb); else kfree_skb(skb);
    nw_tx_command = command;
    rcu_read_unlock(); } }

/* What the driver knows of its peers: is the entry the frames point at the access point's? */
static void nw_try_tell(struct ath12k *ar, struct ath12k_link_vif *sta) {
  struct ath12k_dp *dp = ath12k_ab_to_dp(ar->ab); struct ath12k_dp_link_peer *peer;
  const struct ath12k_dp_link_vif *v = ath12k_dp_vif_to_dp_link_vif(&sta->ahvif->dp_vif, sta->link_id);
  lx_log(6, "wifi: sending: device %u, data %x, bank %d (%x), format %u, entry %u/%x, search %u/%x; power %d, limits %u to %u; antennas %x/%x; saves power %d", sta->vdev_id, v->tcl_metadata, v->bank_id,
         v->bank_id >= 0 && v->bank_id < dp->num_bank_profiles ? dp->bank_profiles[v->bank_id].bank_config : 0, sta->ahvif->dp_vif.tx_encap_type, v->ast_idx, v->ast_hash,
         v->search_type, v->hal_addr_search_flags, sta->txpower, ar->min_tx_power, ar->max_tx_power, ar->cfg_tx_chainmask, ar->pdev->cap.tx_chain_mask, sta->ahvif->ps);
  int n = 0, access = 0, allowed = 0;
  spin_lock_bh(&dp->dp_lock);
  list_for_each_entry(peer, &dp->peers, list) { n++; if (ether_addr_equal(peer->addr, sta->bssid)) { access++; allowed += peer->is_authorized; } }
  spin_unlock_bh(&dp->dp_lock);
  lx_log(6, "wifi: sending: %d peers, %d the access point, %d allowed", n, access, allowed);
}

/* The course of one connection. Kinds of joining: 0 all rates, as the component does it; 1 plain rates only. */
static char nw_join_name[][20] = {"all rates", "plain rates only"};
static struct { int join, joined, done, test, best, asked_anew; u32 since, step_at, acked, given, command[2], other[2]; } nw_try;

static void nw_counts(struct ath12k *ar, u32 *acked, u32 *given) {
  const struct ath12k_device_dp_stats *st = &ath12k_ab_to_dp(ar->ab)->device_stats;
  *acked = st->tqm_rel_reason[HAL_WBM_TQM_REL_REASON_FRAME_ACKED]; *given = 0;
  for (int i = 0; i < MAX_TQM_RELEASE_REASON; i++) *given += st->tqm_rel_reason[i]; }
static void nw_mark(struct ath12k *ar) {
  nw_counts(ar, &nw_try.acked, &nw_try.given);
  memcpy(nw_try.command, nw_command.data, sizeof nw_command.data); memcpy(nw_try.other, nw_command.other, sizeof nw_command.other); }

/* The next connection's kind. A place for the setting the mainline part reads when a connection is made. */
void nw_wifi_try_setup(int kind) { nw_try.join = kind; nw_join_plain = kind; }

/* About twice a second from the board's thread, the one that calls nw_wifi_step. `allowed` 0: only watch. */
void nw_wifi_tx_follow(u32 now, int allowed) {
  struct nw_wifi_status state; nw_wifi_status_get(&state);
  if (!g_hw || state.state != NW_STA_UP) {
    if (nw_try.joined) {
      nw_try.joined = 0;
      lx_log(6, "wifi: sending: the connection ended after %u ms: %u data frames, %u with another sender, %u with another receiver, put right", now - nw_try.since, nw_seen.frames, nw_seen.sender, nw_seen.receiver);
      memset(&nw_seen, 0, sizeof nw_seen); nw_air_tell("until the end"); }
    return; }
  struct ath12k *ar = ath12k_ah_to_ar(g_hw->priv, 0);
  struct ath12k_link_vif *arvif, *sta = NULL;
  list_for_each_entry(arvif, &ar->arvifs, list) if (arvif->ahvif->vdev_type == WMI_VDEV_TYPE_STA && arvif->is_up) { sta = arvif; break; }
  if (!sta) return;
  if (!nw_try.joined) {
    nw_try.joined = 1; nw_try.done = 0; nw_try.test = -1; nw_try.best = -1; nw_try.since = now; nw_try.step_at = now;
    lx_log(6, "wifi: sending: joined, %s, command %d, class %d", nw_join_name[nw_try.join], nw_tx_command, nw_tx_class - 1);
    nw_try_tell(ar, sta); nw_mark(ar); return; }
  u32 acked, given; nw_counts(ar, &acked, &given);
  const u32 commands = nw_command.data[0] - nw_try.command[0];
  if (nw_try.done) return;
  if (nw_try.test < 0) {                                    /* what macOS sends by itself, for three seconds */
    if (now - nw_try.since < 3000) return;
    if (given == nw_try.given && !commands && now - nw_try.since < 20000) return;      /* nothing was sent yet: nothing to judge */
    if (given == nw_try.given) allowed = 0;
    lx_log(6, "wifi: sending: %u of %u acknowledged in %u ms with \"%s\"; %u frames of data, %u with another sender, %u with another receiver, put right", acked - nw_try.acked + commands, given - nw_try.given,
           now - nw_try.since, nw_join_name[nw_try.join], nw_seen.frames, nw_seen.sender, nw_seen.receiver);
    nw_air_tell("what macOS sent");
    if (acked != nw_try.acked || commands || !allowed) { nw_try.done = 1; return; }
    nw_try.test = 0; nw_mark(ar); nw_try.step_at = now; nw_test_send(ar, sta, &nw_tests[0], state.freq_mhz); return; }
  if (now - nw_try.step_at < 600) return;
  /* The result of the test that ran. */
  const struct nw_test *t = &nw_tests[nw_try.test];
  const u32 good = t->how & NW_ASK ? nw_command.other[0] - nw_try.other[0] : acked - nw_try.acked + commands;
  const u32 all = t->how & NW_ASK ? good + nw_command.other[1] - nw_try.other[1] : given - nw_try.given + commands + nw_command.data[1] - nw_try.command[1];
  lx_log(6, "wifi: test: %s: %u of %u acknowledged", t->name, good, all);
  nw_air_tell("this test");
  if (good && !(t->how & (NW_ASK | NW_HEAD | NW_BODY)) && nw_try.best < 0) nw_try.best = nw_try.test;
  const int next = nw_try.test + 1;
  if (next < NW_TESTS) { nw_try.test = next; nw_mark(ar); nw_try.step_at = now; nw_test_send(ar, sta, &nw_tests[next], state.freq_mhz); return; }
  nw_try.done = 1;
  if (nw_try.best >= 0) {                                   /* something arrived: everything goes that way from now on */
    t = &nw_tests[nw_try.best]; nw_tx_command = t->command; nw_tx_class = t->keep_class;
    lx_log(6, "wifi: sending: frames made here arrive (\"%s\"), macOS's did not: command %d, class %d from now on", t->name, nw_tx_command, nw_tx_class - 1); }
  if (nw_try.best < 0 && !nw_try.asked_anew) {                                 /* nothing arrives, not even these: the other kind of joining, once a start; macOS joins a network it knows by itself */
    nw_try.asked_anew = 1; nw_wifi_try_setup(!nw_try.join);
    lx_log(6, "wifi: sending: the connection is ended, the next is made with \"%s\"", nw_join_name[nw_try.join]);
    ieee80211_connection_loss(sta->ahvif->vif); }
}
