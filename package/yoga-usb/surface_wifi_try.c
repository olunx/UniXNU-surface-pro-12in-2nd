/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Wi-Fi component's start file (UniXNU/Ath12kWifi, src/nw_wifi.c, as it is) and, behind it in the same unit because the radio's handle is
 * private there, one thing for this machine: what to do when nothing that is sent after joining arrives (round 86).
 *
 * Every connection so far (four networks, 5180 to 5745 MHz, -46 to -67 dBm, with two sets of board data) went the same way: joining is
 * answered, frames come in, and not one data frame is acknowledged. The firmware's counts say that they do go out, at 802.11ac
 * rates from the fifth down to the lowest, nearly all with LDPC and STBC, while the frames of joining went out as plain OFDM.
 * scripts/build-surface-wifi.py takes over Linux's fix for one possible reason (fdea4d44e4b9). Should it be another, this tries
 * the others by itself, a few seconds each, stops at the first with which a frame is acknowledged, and starts the next connection with it.
 * All of it goes back to the normal setting when none helps. Counts and settings are logged, no name and no address. */
#include "nw_wifi.c"
#include "hal_desc.h"

#define NW_TRY_STEPS 5
static const char *const nw_try_name[NW_TRY_STEPS] = {"normal", "plain OFDM, 6 Mb/s", "one stream, no LDPC, no STBC", "first antenna only", "second antenna only"};
static struct { int step, joined, done; u32 since, acked, given; } nw_try;

static void nw_try_apply(struct ath12k *ar, struct ath12k_link_vif *arvif, int from, int to) {
  const u32 all = ar->pdev->cap.tx_chain_mask ? ar->pdev->cap.tx_chain_mask : 3;
  int r = 0;
  /* What the last step changed goes back first. */
  if (from == 1) r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_FIXED_RATE, WMI_FIXED_RATE_NONE);
  if (from == 2) {
    r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_NSS, hweight32(all) < 1 ? 1 : hweight32(all));
    r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_LDPC, 1);
    r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_TX_STBC, 1); }
  if (from >= 3 && to < 3) r |= ath12k_wmi_pdev_set_param(ar, WMI_PDEV_PARAM_TX_CHAIN_MASK, all, ar->pdev->pdev_id);
  if (to == 1) r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_FIXED_RATE, ATH12K_HW_RATE_CODE(ATH12K_HW_RATE_OFDM_6M, 0, WMI_RATE_PREAMBLE_OFDM));
  if (to == 2) {
    r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_NSS, 1);
    r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_LDPC, 0);
    r |= ath12k_wmi_vdev_set_param_cmd(ar, arvif->vdev_id, WMI_VDEV_PARAM_TX_STBC, 0); }
  if (to >= 3) r |= ath12k_wmi_pdev_set_param(ar, WMI_PDEV_PARAM_TX_CHAIN_MASK, to == 3 ? 1 : 2, ar->pdev->pdev_id);
  lx_log(6, "wifi: sending: now \"%s\" (%d)", nw_try_name[to], r);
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
  const u32 acked = st->tqm_rel_reason[HAL_WBM_TQM_REL_REASON_FRAME_ACKED];
  u32 given = 0; for (int i = 0; i < MAX_TQM_RELEASE_REASON; i++) given += st->tqm_rel_reason[i];
  if (!nw_try.joined) {
    nw_try.joined = 1; nw_try.done = 0; nw_try.since = now; nw_try.acked = acked; nw_try.given = given;
    lx_log(6, "wifi: sending: joined, virtual device %u, descriptor data %x, setting \"%s\"", sta->vdev_id,
           ath12k_dp_vif_to_dp_link_vif(&sta->ahvif->dp_vif, sta->link_id)->tcl_metadata, nw_try_name[nw_try.step]);
    if (nw_try.step) nw_try_apply(ar, sta, 0, nw_try.step);        /* what helped the last time; a new connection starts out normal */
    return; }
  if (nw_try.done) return;
  if (acked != nw_try.acked) {
    nw_try.done = 1;
    lx_log(6, "wifi: sending: acknowledged with \"%s\": %u of %u after %u ms", nw_try_name[nw_try.step], acked - nw_try.acked, given - nw_try.given, now - nw_try.since);
    return; }
  if (given - nw_try.given < 3 || now - nw_try.since < 7000) return;
  lx_log(6, "wifi: sending: none of %u frames acknowledged in %u ms with \"%s\"", given - nw_try.given, now - nw_try.since, nw_try_name[nw_try.step]);
  if (!allowed) { nw_try.done = 1; return; }
  const int next = (nw_try.step + 1) % NW_TRY_STEPS;
  nw_try_apply(ar, sta, nw_try.step, next);
  nw_try.step = next; nw_try.since = now; nw_try.acked = acked; nw_try.given = given;
  if (!next) { nw_try.done = 1; lx_log(6, "wifi: sending: no setting helped"); }
}
