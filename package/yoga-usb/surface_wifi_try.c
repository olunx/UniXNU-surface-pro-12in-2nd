/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Wi-Fi component's start file (UniXNU/Ath12kWifi, src/nw_wifi.c, as it is) and, behind it in the same unit because the radio's handle is
 * private there, one thing for this machine: what to do when nothing that is sent after joining arrives (rounds 86 to 88).
 *
 * Every connection so far went the same way: joining is answered, frames come in, and no data frame is acknowledged; the access point then
 * ends the connection for inactivity, so it does not see them either. Boot of build 35cfc12 brought the first two exceptions: with the owner's
 * phone as the access point, the machine's two frames of the key exchange were acknowledged, and nothing after them, not even the next frame
 * 35 ms later on the same way. Those two differ from the others in three things: the firmware sends them at a plain rate, in the highest
 * class, before the card is told that data is allowed; and they are for the access point itself, where the first frames of every other
 * connection are for everyone. So this round
 *   - joins with plain rates only (802.11a/g, no 802.11n and up) the first time: slow, but the kind of frame that is known to arrive;
 *   - when that does not help either, sends a few test frames of its own of each kind, half a second each, and says which are acknowledged;
 *   - joins anew with everything on, and sends the test frames before and after the card is told that data is allowed;
 *   - keeps what helped, in this connection and the next.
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

int nw_tx_form;                                             /* a data frame's way: 0 as the component does it, 1 header by the driver, 2 the same through the firmware, 3 in a command */
int nw_tx_class;                                            /* 0: the frame's own class, n: class n - 1 for every frame */
int nw_join_plain = 1;                                      /* 1: the next connection is made without 802.11n and up */
int nw_join_wait;                                           /* 1: the card is not told by the driver that data is allowed; this file does it */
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

/* The test frames. */
enum { NW_ETHER = 1, NW_KEYWAY = 2, NW_QUEUE = 4, NW_COMMAND = 8, NW_ASK = 16, NW_ALL = 32, NW_PLAIN = 64 };
static struct nw_test { char name[44]; u8 class; u16 how; u8 keep_form, keep_class; } nw_tests[] = {
  {"a question to the access point, in a command", 0, NW_ASK, 0, 0},
  {"as data goes, class 0", 0, NW_ETHER, 0, 0},
  {"as keys go, class 7", 7, NW_KEYWAY, 2, 8},
  {"as data goes, class 7", 7, NW_ETHER, 0, 8},
  {"as data goes, class 0, for everyone", 0, NW_ETHER | NW_ALL, 0, 0},
  {"as keys go, class 0", 0, NW_KEYWAY, 2, 0},
  {"as keys go, class 7, for everyone", 7, NW_KEYWAY | NW_ALL, 2, 8},
  {"header by the driver, class 7", 7, NW_QUEUE, 1, 8},
  {"in a command, class 7", 7, NW_COMMAND, 3, 0},
  {"as data goes, class 0, plain rate", 0, NW_ETHER | NW_PLAIN, 0, 0},
  {"as data goes, class 7, plain rate", 7, NW_ETHER | NW_PLAIN, 0, 8},
};
#define NW_TESTS ((int)(sizeof nw_tests / sizeof *nw_tests))
#define NW_EACH 3                                           /* frames of one kind */
#define NW_PLAIN_CODE ATH12K_HW_RATE_CODE(ATH12K_HW_RATE_OFDM_6M, 0, WMI_RATE_PREAMBLE_OFDM)

static struct sk_buff *nw_test_frame(struct ath12k_link_vif *arvif, const struct nw_test *t, u32 mhz) {
  static const u8 snap[8] = {0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0xb5};   /* 0x88b5: IEEE 802's number for local experiments */
  const u8 *own = arvif->ahvif->vif->addr, *ap = arvif->bssid;
  struct sk_buff *skb = dev_alloc_skb(256); if (!skb) return NULL;
  skb_reserve(skb, 128);
  if (t->how & NW_ETHER) {
    struct ethhdr *e = skb_put(skb, sizeof *e);
    if (t->how & NW_ALL) memset(e->h_dest, 0xff, 6); else memcpy(e->h_dest, ap, 6);
    memcpy(e->h_source, own, 6); e->h_proto = htons(0x88b5); skb->protocol = htons(0x88b5);
    memset(skb_put(skb, 50), 0, 50);
  } else {
    const bool ask = t->how & NW_ASK;
    struct ieee80211_hdr_3addr *h = skb_put(skb, sizeof *h); memset(h, 0, sizeof *h);
    h->frame_control = ask ? cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ) : cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA | IEEE80211_FCTL_TODS);
    memcpy(h->addr1, ap, 6); memcpy(h->addr2, own, 6);
    if (!ask && (t->how & NW_ALL)) memset(h->addr3, 0xff, 6); else memcpy(h->addr3, ap, 6);
    if (ask) { static const u8 body[] = {0, 0, 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24}; memcpy(skb_put(skb, sizeof body), body, sizeof body); }
    else {
      u8 *q = skb_put(skb, 2); q[0] = t->class; q[1] = 0;
      memcpy(skb_put(skb, 8), snap, 8); memset(skb_put(skb, 48), 0, 48);
      skb->protocol = t->how & NW_KEYWAY ? htons(ETH_P_PAE) : htons(0x88b5); }   /* the word that makes the driver take the keys' way; nothing in the frame */
  }
  skb->priority = t->class;
  skb_set_queue_mapping(skb, t->class == 7 ? IEEE80211_AC_VO : IEEE80211_AC_BE);
  struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb); memset(info, 0, sizeof *info);
  info->control.vif = arvif->ahvif->vif; info->band = mhz < 3000 ? NL80211_BAND_2GHZ : mhz < 5925 ? NL80211_BAND_5GHZ : NL80211_BAND_6GHZ;
  info->hw_queue = arvif->ahvif->vif->hw_queue[skb_get_queue_mapping(skb)];
  if (t->how & NW_ETHER) info->flags |= IEEE80211_TX_CTL_HW_80211_ENCAP;
  return skb; }

static void nw_test_send(struct ath12k *ar, struct ath12k_link_vif *arvif, const struct nw_test *t, u32 mhz) {
  const struct ieee80211_ops *ops = ar->ab->ath12k_ops;
  const int form = nw_tx_form;
  for (int i = 0; ops && i < NW_EACH; i++) {
    struct sk_buff *skb = nw_test_frame(arvif, t, mhz); if (!skb) return;
    rcu_read_lock();
    struct ieee80211_tx_control control = {.sta = ieee80211_find_sta(arvif->ahvif->vif, arvif->bssid)};
    nw_tx_form = t->how & NW_COMMAND ? 3 : 0;
    if (control.sta) ops->tx(ath12k_ar_to_hw(ar), &control, skb); else kfree_skb(skb);
    nw_tx_form = form;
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

/* The course of one connection. Kinds of joining: 0 plain rates only, 1 everything, data allowed in steps (this file tells the card), 2 everything as the component does it. */
static char nw_join_name[][32] = {"plain rates only", "all rates, data allowed in steps", "all rates"};
static struct {
  int join, joined, done, test, phase, asked_anew, kept; u32 since, step_at; u32 acked, given, command[2], other[2];
  int plain_set, best; } nw_try;

static void nw_counts(struct ath12k *ar, u32 *acked, u32 *given) {
  const struct ath12k_device_dp_stats *st = &ath12k_ab_to_dp(ar->ab)->device_stats;
  *acked = st->tqm_rel_reason[HAL_WBM_TQM_REL_REASON_FRAME_ACKED]; *given = 0;
  for (int i = 0; i < MAX_TQM_RELEASE_REASON; i++) *given += st->tqm_rel_reason[i]; }
static void nw_mark(struct ath12k *ar) {
  nw_counts(ar, &nw_try.acked, &nw_try.given);
  memcpy(nw_try.command, nw_command.data, sizeof nw_command.data); memcpy(nw_try.other, nw_command.other, sizeof nw_command.other); }
static void nw_plain_rate(struct ath12k *ar, struct ath12k_link_vif *sta, int on) {
  if (nw_try.plain_set == on) return;
  nw_try.plain_set = on;
  const int r = ath12k_wmi_set_peer_param(ar, sta->bssid, sta->vdev_id, WMI_PEER_PARAM_FIXED_RATE, on ? NW_PLAIN_CODE : WMI_FIXED_RATE_NONE);
  lx_log(6, "wifi: sending: plain rate %s (%d)", on ? "fixed" : "free again", r); }

/* The next connection's kind. A place for the settings the mainline parts read when a connection is made. */
static void nw_next_join(int kind) { nw_try.join = kind; nw_join_plain = kind == 0; nw_join_wait = kind == 1; }
void nw_wifi_try_setup(int kind) { nw_next_join(kind); }

/* Steps of the second kind: 0 nothing said yet, 1 the card is told that data is allowed, 2 the country's list is sent again, as the driver does it then. */
static void nw_allow(struct ath12k *ar, struct ath12k_link_vif *sta, int phase) {
  int r = 0;
  if (phase == 1) r = ath12k_wmi_set_peer_param(ar, sta->bssid, sta->vdev_id, WMI_PEER_AUTHORIZE, 1);
  else if (ath12k_wmi_supports_6ghz_cc_ext(ar) && ar->ab->reg_info[ar->pdev_idx]) {
    ath12k_ar_to_ah(ar)->regd_updated = false;
    r = ath12k_reg_handle_chan_list(ar->ab, ar->ab->reg_info[ar->pdev_idx], sta->ahvif->vdev_type, sta->ahvif->vif->bss_conf.power_type); }
  else r = 1;
  lx_log(6, "wifi: sending: %s (%d)", phase == 1 ? "the card is told that data is allowed" : "the country's list again", r); }

/* About twice a second from the board's thread, the one that calls nw_wifi_step. `allowed` 0: only watch. */
void nw_wifi_tx_follow(u32 now, int allowed) {
  struct nw_wifi_status state; nw_wifi_status_get(&state);
  if (!g_hw || state.state != NW_STA_UP) {
    if (nw_try.joined) { nw_try.joined = 0; nw_try.plain_set = 0; if (!nw_try.kept) { nw_tx_form = 0; nw_tx_class = 0; } nw_air_tell("until the end"); }
    return; }
  struct ath12k *ar = ath12k_ah_to_ar(g_hw->priv, 0);
  struct ath12k_link_vif *arvif, *sta = NULL;
  list_for_each_entry(arvif, &ar->arvifs, list) if (arvif->ahvif->vdev_type == WMI_VDEV_TYPE_STA && arvif->is_up) { sta = arvif; break; }
  if (!sta) return;
  if (!nw_try.joined) {
    nw_try.joined = 1; nw_try.done = 0; nw_try.test = -1; nw_try.phase = 0; nw_try.best = -1; nw_try.since = now; nw_try.step_at = now;
    lx_log(6, "wifi: sending: joined, %s, form %d, class %d", nw_join_name[nw_try.join], nw_tx_form, nw_tx_class - 1);
    nw_try_tell(ar, sta); nw_mark(ar); return; }
  u32 acked, given; nw_counts(ar, &acked, &given);
  const u32 commands = nw_command.data[0] - nw_try.command[0];
  if (nw_try.done) return;
  if (nw_try.test < 0) {                                    /* what macOS sends by itself, for three seconds */
    if (acked != nw_try.acked || commands) {
      if (nw_try.join == 1 && !nw_try.phase) { nw_allow(ar, sta, 1); nw_allow(ar, sta, 2); nw_try.phase = 2; }
      if (now - nw_try.since < 3000) return;
      nw_try.done = 1; nw_try.kept = 1;
      lx_log(6, "wifi: sending: acknowledged with \"%s\": %u of %u after %u ms; kept", nw_join_name[nw_try.join], acked - nw_try.acked + commands, given - nw_try.given, now - nw_try.since);
      nw_air_tell("what macOS sent"); return; }
    if (now - nw_try.since < (nw_try.join == 1 ? 1000u : 3000u)) return;
    lx_log(6, "wifi: sending: none of %u frames acknowledged in %u ms with \"%s\"", given - nw_try.given, now - nw_try.since, nw_join_name[nw_try.join]);
    nw_air_tell("what macOS sent");
    if (!allowed) { nw_try.done = 1; return; }
    nw_try.test = 0; nw_mark(ar); nw_try.step_at = now; nw_test_send(ar, sta, &nw_tests[0], state.freq_mhz); return; }
  if (now - nw_try.step_at < 600) return;
  /* The result of the test that ran. */
  const struct nw_test *t = &nw_tests[nw_try.test];
  const u32 good = t->how & NW_ASK ? nw_command.other[0] - nw_try.other[0] : acked - nw_try.acked + commands;
  const u32 all = t->how & NW_ASK ? good + nw_command.other[1] - nw_try.other[1] : given - nw_try.given + commands + nw_command.data[1] - nw_try.command[1];
  lx_log(6, "wifi: test: %s%s: %u of %u acknowledged", nw_try.join == 1 ? nw_try.phase == 0 ? "[not allowed yet] " : nw_try.phase == 1 ? "[allowed] " : "[allowed, list sent] " : "", t->name, good, all);
  nw_air_tell("this test");
  if (good && !(t->how & NW_ASK) && nw_try.best < 0) nw_try.best = nw_try.test;
  int next = nw_try.test + 1;
  if (nw_try.join == 1 && nw_try.phase < 2 && next == 3) { nw_allow(ar, sta, ++nw_try.phase); next = 0; }   /* the first three once more after each step */
  if (next < NW_TESTS) {
    nw_plain_rate(ar, sta, (nw_tests[next].how & NW_PLAIN) != 0);
    nw_try.test = next; nw_mark(ar); nw_try.step_at = now; nw_test_send(ar, sta, &nw_tests[next], state.freq_mhz); return; }
  nw_try.done = 1;
  if (nw_try.best >= 0) {                                   /* something arrived: everything goes that way from now on */
    t = &nw_tests[nw_try.best]; nw_try.kept = 1;
    nw_plain_rate(ar, sta, (t->how & NW_PLAIN) != 0); nw_tx_form = t->keep_form; nw_tx_class = t->keep_class;
    lx_log(6, "wifi: sending: from now on \"%s\"", t->name); return; }
  nw_plain_rate(ar, sta, 0);
  if (nw_try.asked_anew < 2) {                              /* the next kind of joining, twice a start at most; macOS joins a network it knows by itself */
    nw_try.asked_anew++; nw_next_join((nw_try.join + 1) % 3);
    lx_log(6, "wifi: sending: nothing arrived; the connection is ended, the next is made with \"%s\"", nw_join_name[nw_try.join]);
    ieee80211_connection_loss(sta->ahvif->vif); }
  else lx_log(6, "wifi: sending: nothing arrived");
}
