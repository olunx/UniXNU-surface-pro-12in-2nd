/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Wi-Fi component's start file (UniXNU/Ath12kWifi, src/nw_wifi.c, as it is) and, behind it in the same unit because the radio's handle is
 * private there, one thing for this machine: what to do when nothing that is sent after joining arrives (rounds 86 and 87).
 *
 * Every connection so far (open networks, 5180 to 5745 MHz, -46 to -67 dBm, with two sets of board data) went the same way: joining is
 * answered, frames come in, and not one data frame is acknowledged; after a minute the access point ends the connection for
 * inactivity, so it does not see them either. Round 86 tried other rates (plain OFDM at 6 Mb/s among them), one stream without LDPC and
 * STBC, and each antenna alone: the same (build e08db67). So it is not how the frames are modulated. What is left is the way they take. The frames of joining go
 * to the firmware in a command, complete with their header; data frames go through the hardware queue as Ethernet frames, and the
 * hardware writes the header, the receiver's address included. This tries the ways in between, a few seconds each, stops at the first
 * with which a frame is acknowledged, and starts the next connection with it:
 *   1  the header written by the driver (mac80211), the frame in the same queue;
 *   2  the same, handed to the firmware instead of the hardware, the way Linux sends the frames of a key exchange;
 *   3  the same frame in a command, the way the frames of joining went; slow, but that way is known to arrive;
 *   4  normal, at the most transmit power the card allows.
 * nw_tx_form is read by the three places scripts/build-surface-wifi.py changes. Counts, settings and table numbers are logged, no name and no address. */
#include "nw_wifi.c"
#include "hal_desc.h"
#include "dp_peer.h"

int nw_tx_form;                                             /* 0 as the component does it, 1 to 3 as above */
static u32 nw_command_done[2];                              /* data frames sent in a command: acknowledged, not */
void nw_try_command_done(const u8 *frame, u32 length, u32 status) {
  if (length >= 2 && (frame[0] & 0x0c) == 0x08) nw_command_done[status != 0]++; }

#define NW_TRY_STEPS 5
static const char *const nw_try_name[NW_TRY_STEPS] = {"normal", "header by the driver", "header by the driver, through the firmware", "in a command, as joining", "most power"};
static struct { int step, joined, done; u32 since, acked, given; } nw_try;

static void nw_try_apply(struct ath12k *ar, int from, int to) {
  int r = 0;
  nw_tx_form = to >= 1 && to <= 3 ? to : 0;
  if (to == 4 || from == 4) {
    const u32 dbm = to == 4 ? ar->max_tx_power : ar->txpower_limit_5g / 2;
    r |= ath12k_wmi_pdev_set_param(ar, WMI_PDEV_PARAM_TXPOWER_LIMIT5G, 2 * dbm, ar->pdev->pdev_id);
    r |= ath12k_wmi_pdev_set_param(ar, WMI_PDEV_PARAM_TXPOWER_LIMIT2G, 2 * dbm, ar->pdev->pdev_id); }
  lx_log(6, "wifi: sending: now \"%s\" (%d)", nw_try_name[to], r);
}

/* What the driver knows of its peers: is the entry the frames point at the access point's? */
static void nw_try_tell(struct ath12k *ar, struct ath12k_link_vif *sta) {
  struct ath12k_dp *dp = ath12k_ab_to_dp(ar->ab); struct ath12k_dp_link_peer *peer;
  const struct ath12k_dp_link_vif *v = ath12k_dp_vif_to_dp_link_vif(&sta->ahvif->dp_vif, sta->link_id);
  lx_log(6, "wifi: sending: device %u, data %x, bank %d (%x), format %u, entry %u/%x, search %u/%x, radio %u", sta->vdev_id, v->tcl_metadata, v->bank_id,
         v->bank_id >= 0 && v->bank_id < dp->num_bank_profiles ? dp->bank_profiles[v->bank_id].bank_config : 0, sta->ahvif->dp_vif.tx_encap_type, v->ast_idx, v->ast_hash,
         v->search_type, v->hal_addr_search_flags, v->lmac_id);
  lx_log(6, "wifi: sending: power %d, limits %u to %u, set %u/%u; antennas %x/%x", sta->txpower, ar->min_tx_power, ar->max_tx_power, ar->txpower_limit_2g / 2, ar->txpower_limit_5g / 2,
         ar->cfg_tx_chainmask, ar->pdev->cap.tx_chain_mask);
  struct { int device, id, access, own, allowed; u32 entry, hash; } seen[6]; int n = 0;
  spin_lock_bh(&dp->dp_lock);
  list_for_each_entry(peer, &dp->peers, list) {
    if (n == 6) break;
    seen[n].device = peer->vdev_id; seen[n].id = peer->peer_id; seen[n].entry = peer->hw_peer_id; seen[n].hash = peer->ast_hash; seen[n].allowed = peer->is_authorized;
    seen[n].access = ether_addr_equal(peer->addr, sta->bssid); seen[n].own = ether_addr_equal(peer->addr, sta->ahvif->vif->addr); n++; }
  spin_unlock_bh(&dp->dp_lock);
  for (int i = 0; i < n; i++)
    lx_log(6, "wifi: sending: peer %d: device %d, id %d, entry %u/%x, %s, allowed %d", i, seen[i].device, seen[i].id, seen[i].entry, seen[i].hash,
           seen[i].access ? "the access point" : seen[i].own ? "this machine" : "another", seen[i].allowed);
}

/* About once a second from the board's thread, the one that calls nw_wifi_step. `allowed` 0: only watch. */
void nw_wifi_tx_follow(u32 now, int allowed) {
  struct nw_wifi_status state; nw_wifi_status_get(&state);
  if (!g_hw || state.state != NW_STA_UP) { nw_try.joined = 0; return; }
  struct ath12k *ar = ath12k_ah_to_ar(g_hw->priv, 0);
  struct ath12k_link_vif *arvif, *sta = NULL;
  list_for_each_entry(arvif, &ar->arvifs, list) if (arvif->ahvif->vdev_type == WMI_VDEV_TYPE_STA && arvif->is_up) { sta = arvif; break; }
  if (!sta) return;
  const struct ath12k_device_dp_stats *st = &ath12k_ab_to_dp(ar->ab)->device_stats;
  const u32 acked = st->tqm_rel_reason[HAL_WBM_TQM_REL_REASON_FRAME_ACKED] + nw_command_done[0];
  u32 given = nw_command_done[0] + nw_command_done[1]; for (int i = 0; i < MAX_TQM_RELEASE_REASON; i++) given += st->tqm_rel_reason[i];
  if (!nw_try.joined) {
    nw_try.joined = 1; nw_try.done = 0; nw_try.since = now; nw_try.acked = acked; nw_try.given = given;
    lx_log(6, "wifi: sending: joined, \"%s\"", nw_try_name[nw_try.step]);
    nw_try_tell(ar, sta);
    if (nw_try.step == 4) nw_try_apply(ar, 0, 4);                   /* the power is set anew with every connection, the way is not */
    return; }
  if (nw_try.done) return;
  if (acked != nw_try.acked) {
    nw_try.done = 1;
    lx_log(6, "wifi: sending: acknowledged with \"%s\": %u of %u after %u ms", nw_try_name[nw_try.step], acked - nw_try.acked, given - nw_try.given, now - nw_try.since);
    return; }
  if (given - nw_try.given < 2 || now - nw_try.since < 5000) return;
  lx_log(6, "wifi: sending: none of %u frames acknowledged in %u ms with \"%s\"", given - nw_try.given, now - nw_try.since, nw_try_name[nw_try.step]);
  if (!allowed) { nw_try.done = 1; return; }
  const int next = (nw_try.step + 1) % NW_TRY_STEPS;
  nw_try_apply(ar, nw_try.step, next);
  nw_try.step = next; nw_try.since = now; nw_try.acked = acked; nw_try.given = given;
  if (!next) { nw_try.done = 1; lx_log(6, "wifi: sending: no way helped"); }
}
