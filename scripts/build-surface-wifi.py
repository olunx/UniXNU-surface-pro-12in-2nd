#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the Wi-Fi component (UniXNU/Ath12kWifi) to kernel objects. Usage: build-surface-wifi.py COMPONENT OUTPUT TRIPLE LLVM_BIN
UniXNU-sheng's scripts/build-ath12k-wifi.py (70a7880) with the target and the tools as arguments. Prints one line "OBJ PATH" per object. The component
fetches its own pinned public sources (Linux, FreeBSD's linuxkpi headers, wpa_supplicant) and lays out its include trees first."""
import hashlib, json, os, shlex, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

module = Path(sys.argv[1]).resolve()
out = Path(sys.argv[2]).resolve()
TRIPLE, llvm = sys.argv[3], Path(sys.argv[4])
out.mkdir(parents=True, exist_ok=True)
(out / 'build-report.json').unlink(missing_ok=True)
raw = out / 'raw'
raw.mkdir(exist_ok=True)
subprocess.run(['bash', str(module / 'tools/fetch-sources.sh')], check=True, stdout=subprocess.DEVNULL)
# The component keeps a source it did not make and stops there: this script's own copy from the last build (change, below) goes first.
own = module / 'out/mac80211/mlme.c'
if own.is_file() and not own.is_symlink() and 'nw_join_plain' in own.read_text():
    own.unlink()
subprocess.run(['bash', str(module / 'tools/prepare.sh')], check=True, stdout=subprocess.DEVNULL)
# Linux's fdea4d44e4b9 ("wifi: ath12k: fix EAPOL TX failure caused by stale tcl_metadata bits", 2026-06-09), not yet in the pinned source: what
# every data frame's descriptor says of the virtual device it belongs to was added to what an earlier connection had left there,
# so frames could go to a device that is not the connection's. One word, and a line when it would have mattered.
dp = module / 'out/ath12k-src/dp.c'
text = dp.read_text()
stale = 'dp_link_vif->tcl_metadata |= u32_encode_bits(1, HTT_TCL_META_DATA_TYPE) |'
after = 'dp_link_vif->tcl_metadata &= ~HTT_TCL_META_DATA_VALID_HTT;\n'
if 'const u16 left = dp_link_vif->tcl_metadata;' not in text:
    if text.count(stale) != 1 or text.count(after) != 1 or dp.is_symlink():
        raise SystemExit('the Wi-Fi component changed: look at the fix for its descriptor data again')
    text = text.replace(stale, 'const u16 left = dp_link_vif->tcl_metadata;\n\tdp_link_vif->tcl_metadata = ' + stale.partition('|= ')[2])
    text = text.replace(after, after + '\tif ((left | dp_link_vif->tcl_metadata) != dp_link_vif->tcl_metadata)\n'
                        '\t\tath12k_info(ab, "sending: descriptor data %x, would have been %x\\n", dp_link_vif->tcl_metadata, left | dp_link_vif->tcl_metadata);\n')
    dp.write_text(text)


def change(name, *pairs):
    """Exact words of a prepared source, once each; done already in a tree prepared once."""
    path = module / 'out' / name
    text = path.read_text()
    for old, new in pairs:
        if new in text:
            continue
        if text.count(old) != 1:
            raise SystemExit(f'the Wi-Fi component changed: look at {name} again')
        text = text.replace(old, new)
    if path.is_symlink():                                   # a link into the fetched Linux source: a copy takes its place, the source stays as it is
        path.unlink()
    path.write_text(text)


# Data frames in a command instead of through the queue (nw_tx_command), and a look at each before it goes (nw_frame_check); package/yoga-usb/surface_wifi_try.c
# says why.
change('ath12k-src/wifi7/hw.c',
       ("static void ath12k_wifi7_mac_op_tx(struct ieee80211_hw *hw,", "extern int nw_tx_command;\nvoid nw_frame_check(struct sk_buff *skb, const u8 *access, const u8 *own);\nstatic void ath12k_wifi7_mac_op_tx(struct ieee80211_hw *hw,"),
       ("\tskb_cb->ar = ar;\n\tis_prb_rsp = ieee80211_is_probe_resp(hdr->frame_control);\n",
        "\tskb_cb->ar = ar;\n\tif (vif->type == NL80211_IFTYPE_STATION && !(info_flags & IEEE80211_TX_CTL_HW_80211_ENCAP) && !ieee80211_vif_is_mld(vif))\n"
        "\t\tnw_frame_check(skb, arvif->bssid, vif->addr);\n\tis_prb_rsp = ieee80211_is_probe_resp(hdr->frame_control);\n"),
       ("} else if (ieee80211_is_mgmt(hdr->frame_control) ||\n\t\t   vif->type == NL80211_IFTYPE_P2P_DEVICE) {\n\t\tif (!ieee80211_is_mgmt(hdr->frame_control)) {",
        "} else if (ieee80211_is_mgmt(hdr->frame_control) || nw_tx_command ||\n\t\t   vif->type == NL80211_IFTYPE_P2P_DEVICE) {\n"
        "\t\tif (!ieee80211_is_mgmt(hdr->frame_control) && vif->type == NL80211_IFTYPE_P2P_DEVICE) {"))
change('ath12k-src/wmi.c',
       ("\tinfo = IEEE80211_SKB_CB(msdu);\n\tmemset(&info->status, 0, sizeof(info->status));\n\n\t/* skip tx rate update from ieee80211_status*/",
        "\t{ extern void nw_try_command_done(const u8 *frame, u32 length, u32 status); nw_try_command_done(msdu->data, msdu->len, status); }\n"
        "\tinfo = IEEE80211_SKB_CB(msdu);\n\tmemset(&info->status, 0, sizeof(info->status));\n\n\t/* skip tx rate update from ieee80211_status*/"))
# The class of every data frame (nw_tx_class), a connection with plain rates only (nw_join_plain), and the card's report of every transmission given
# to that file.
change('ath12k-src/wifi7/dp_tx.c',
       ("\tti.tid = ath12k_dp_tx_get_tid(skb);\n", "\tti.tid = ({ extern int nw_tx_class; nw_tx_class ? nw_tx_class - 1 : ath12k_dp_tx_get_tid(skb); });\n"))
change('mac80211/mlme.c',
       ("\t/* FIXME: no support for 4-addr MLO yet */\n\tif (sdata->u.mgd.use_4addr && req->link_id >= 0)\n\t\treturn -EOPNOTSUPP;\n\n\tassoc_data = kzalloc(",
        "\t{ extern int nw_join_plain;\n\t  if (nw_join_plain && !req->ap_mld_addr && req->bss && req->bss->channel->band != NL80211_BAND_6GHZ)\n"
        "\t\treq->flags |= ASSOC_REQ_DISABLE_HT | ASSOC_REQ_DISABLE_VHT | ASSOC_REQ_DISABLE_HE | ASSOC_REQ_DISABLE_EHT; }\n\n"
        "\t/* FIXME: no support for 4-addr MLO yet */\n\tif (sdata->u.mgd.use_4addr && req->link_id >= 0)\n\t\treturn -EOPNOTSUPP;\n\n\tassoc_data = kzalloc("))
change('ath12k-src/dp_htt.c',
       ("\t\t\tif (peer->delayba_flag)\n\t\t\t\tath12k_copy_to_bar(peer, usr_stats);\n\t\t}\n\t}\n",
        "\t\t\tif (peer->delayba_flag)\n\t\t\t\tath12k_copy_to_bar(peer, usr_stats);\n\t\t}\n\t}\n\t{ extern void nw_try_ppdu(const struct htt_ppdu_stats_info *p); nw_try_ppdu(ppdu_info); }\n"))
# Round 90: an open network after one with a password (build 91cc3ac: the phone's hotspot, then a network with a login page, 5 tries, every access
# point answered the first step and the second never went out). The joining program names the encryption version of the network before
# along with "no encryption"; the component refuses that pair. Without a cipher there is no version: the network is open. A refused
# step is now said in the log, with its number. The changed copy is written beside the prepared sources; the component's own stays.
def open_join(text):
    for old, new in (
        ("    if ((wpa_versions & ~valid_versions) || (pairwise ? !wpa_versions : wpa_versions != 0)) return -EINVAL;\n",
         "    if (!pairwise && !group && !akm && wpa_versions && !(wpa_versions & ~valid_versions)) {\n"
         "      lx_log(6, \"wifi: joining: an open network with encryption version %x of the last one: taken as open\", wpa_versions); wpa_versions = 0; }\n"
         "    if ((wpa_versions & ~valid_versions) || (pairwise ? !wpa_versions : wpa_versions != 0)) {\n"
         "      lx_log(6, \"wifi: joining: versions %x with ciphers %x, %x, %x do not fit\", wpa_versions, pairwise, group, akm); return -EINVAL; }\n"),
        ("  case NW_CONTROL_ASSOCIATE: return common_error(associate(rdev, request));\n",
         "  case NW_CONTROL_ASSOCIATE: {\n    int result = associate(rdev, request);\n"
         "    if (result) lx_log(6, \"wifi: joining: the second step was refused: %d\", result);\n    return common_error(result);\n  }\n"),
        ("    int result = authenticate(rdev, request);\n",
         "    int result = authenticate(rdev, request);\n    if (result) lx_log(6, \"wifi: joining: the first step was refused: %d\", result);\n")):
        if text.count(old) != 1:
            raise SystemExit('the Wi-Fi component changed: look at the join of an open network again')
        text = text.replace(old, new)
    return text


# 2026-12-28, AirDrop with the network on a channel AirDrop does not use (build bbe8316, boot 46: the network on 5260 MHz; not one frame of a
# nearby device in 150 s, where boot 45, with the network on 5745 MHz, one of AirDrop's own three, had found the phone and begun a transfer).
# The radio visits AirDrop's channels in between. The component counts such a visit from the moment it is asked for, 36 ms, and this card
# needed 37 to 39 ms on average to arrive (its own line 'awdl: ua', roc=61/39): the visit was over as it began. So the time to arrive
# is measured and added; and while no device is known a visit is made every half second and lasts its 56 ms, instead of 36 ms once a
# second as soon as the network carries anything at all. A busy network (its own two higher steps) is left alone as before.
# A device near by. Boots 45 to 47 say what AirDrop hears here: with no network joined, or with the network on one of its own channels, everything (276 and
# 109 frames in a minute or two); with the network on another channel (5260 MHz), three frames in six minutes of short visits, each of
# them from the owner's iPhone, and it was forgotten again within five seconds. The component has a second way, which its authors wrote
# for the same chip and left off (dp_mode 4): AirDrop's own interface in the radio's firmware, up on AirDrop's channel while the network
# stays joined on its own, the firmware sharing the time out. They bring it up once files go over; that is too late here, since the
# iPhone has to see this machine first. So: when a device as near as the component asks of one it takes the time from (-65 dBm) is heard
# in a visit, the interface comes up and stays for ten seconds after the last frame of a near device, for a minute at the most when nothing is
# sent (the network is slower meanwhile, and in a hotel there is always somebody's telephone), then rests for 45 s. A transfer keeps it up by the component's
# own rule. kern.surface_airdrop_near=0 switches it off (surface_optim_ctl.c), 2 keeps it up as long as AirDrop is on.
AIRDROP_NEAR = """uint32_t surface_awdl_near_way = 1u;
#define SURFACE_AWDL_NEAR_HOLD_MS 10000ULL
#define SURFACE_AWDL_NEAR_MOST_MS 60000ULL
#define SURFACE_AWDL_NEAR_REST_MS 45000ULL
/* AirDrop's own three: 6, 44 and 149. */
static bool surface_awdl_own_channel(uint32_t mhz) {
  return mhz == 2437u || mhz == 5220u || mhz == 5745u;
}
/* Whether AirDrop's channel is kept beside the network's (*hold_until_ms, moved on): 1 as it begins, -1 as it ends, 0 otherwise. */
static int surface_awdl_near(uint64_t now_ms, bool near_by, bool enabled, uint64_t *hold_until_ms) {
  static uint64_t since_ms, rest_until_ms;
  const uint32_t way = __atomic_load_n(&surface_awdl_near_way, __ATOMIC_RELAXED);
  const bool want = enabled && (way >= 2u || (way == 1u && near_by && now_ms >= rest_until_ms));
  if (want && (way >= 2u || !since_ms || now_ms - since_ms < SURFACE_AWDL_NEAR_MOST_MS)) {
    const int begins = since_ms == 0u;
    if (begins) since_ms = now_ms ? now_ms : 1u;
    if (*hold_until_ms < now_ms + SURFACE_AWDL_NEAR_HOLD_MS) *hold_until_ms = now_ms + SURFACE_AWDL_NEAR_HOLD_MS;
    return begins;
  }
  if (!since_ms || now_ms < *hold_until_ms) return 0;
  since_ms = 0u;
  rest_until_ms = now_ms + SURFACE_AWDL_NEAR_REST_MS;
  return -1;
}
"""


def airdrop_visits(text):
    for old, new in (
        ('static uint32_t g_awdl_dp_mode = 1u;\n',
         'static uint32_t g_awdl_dp_mode = 4u;\nstatic uint32_t g_awdl_arrive_ms = 40u; /* asked for until there, off the network\'s channel: a running mean */\n'),
        ('    if (lat > rt->ua.roc_lat_max_ms) rt->ua.roc_lat_max_ms = lat;\n',
         '    if (lat > rt->ua.roc_lat_max_ms) rt->ua.roc_lat_max_ms = lat;\n'
         '    if (freq_mhz != rt->last_home_freq_mhz) g_awdl_arrive_ms = (g_awdl_arrive_ms * 3u + (lat > 80u ? 80u : lat) + 3u) / 4u;\n'),
        ('    return has_tx_data ? NW_AWDL_STA_STREAM_XFER_GAP_MS\n                       : NW_AWDL_STA_QUIET_ROC_GAP_MS;\n',
         '    return has_tx_data ? NW_AWDL_STA_STREAM_XFER_GAP_MS\n                       : peer_count == 0u ? 480u : NW_AWDL_STA_QUIET_ROC_GAP_MS;\n'),
        ('          if (idle_discovery && !sta_busy &&\n              req_dwell < NW_AWDL_IDLE_DISCOVERY_DWELL) {\n            req_dwell = NW_AWDL_IDLE_DISCOVERY_DWELL;\n',
         '          if (idle_discovery && !coex.high_throughput && !coex.bulk_throughput) {\n'
         '            if (req_dwell < NW_AWDL_IDLE_DISCOVERY_DWELL) req_dwell = NW_AWDL_IDLE_DISCOVERY_DWELL;\n'),
        ('          if (req_dwell < NW_ROC_MIN_DWELL_MS) req_dwell = NW_ROC_MIN_DWELL_MS;\n',
         '          if (offchan_sta) req_dwell += g_awdl_arrive_ms;\n          if (req_dwell < NW_ROC_MIN_DWELL_MS) req_dwell = NW_ROC_MIN_DWELL_MS;\n'),
        # A device near by: both channels at once for as long as it is there (AIRDROP_NEAR above).
        ('void nw_awdl_set_dp_mode(uint32_t mode) {\n', AIRDROP_NEAR + 'void nw_awdl_set_dp_mode(uint32_t mode) {\n'),
        ('      rt->hwdp_coex_hold_until_ms = now_ms + 8000ULL;\n    }\n    hwdp_coex_active = (now_ms < rt->hwdp_coex_hold_until_ms);\n',
         '      rt->hwdp_coex_hold_until_ms = now_ms + 8000ULL;\n    }\n'
         '    int near_dbm = -128;\n'
         '    for (size_t i = 0u; i < NW_AWDL_MAX_PEERS; i++)\n'
         '      if (rt->proto.peers[i].in_use && rt->proto.peers[i].rssi_dbm > near_dbm) near_dbm = rt->proto.peers[i].rssi_dbm;\n'
         '    near_told = surface_awdl_near(now_ms, near_dbm >= NW_AWDL_SYNC_MIN_RSSI_DBM, proto_enabled && coex.radio_enabled && !coex.sleeping, &rt->hwdp_coex_hold_until_ms);\n'
         '    near_level = near_dbm;\n'
         '    hwdp_coex_active = (now_ms < rt->hwdp_coex_hold_until_ms);\n'),
        # With the network on one of AirDrop's own channels the visits hear everything, and the authors say the firmware keeps AirDrop's frames back when
        # both interfaces share a channel: their first way there, as until now.
        ('  bool hwdp_coex_active = false;\n',
         '  bool hwdp_coex_active = false;\n  int near_told = 0, near_level = 0;\n'
         '  if (dp_mode == 4u && coex.connected && surface_awdl_own_channel(coex.home_freq_mhz)) dp_mode = 1u;\n'),
        ('  bool hwdp_coex_ok = (dp_mode == 4u) && proto_enabled &&\n',
         '  if (near_told != 0) lx_log(6, near_told > 0 ? "awdl: a device near by (%d dBm): its channel beside the network\'s" : "awdl: the device near by is gone or had its time (%d dBm): the network\'s channel alone", near_level);\n'
         '  bool hwdp_coex_ok = (dp_mode == 4u) && proto_enabled &&\n'),
        ('      int want_rx_mode = (dp_mode >= 3u || coex.connected) ? 0 : 2;\n',
         '      /* Until files go over, the frames devices find each other by (sent to all) are needed too: mode 2, at the cost of the network\'s speed. */\n'
         '      int want_rx_mode = (dp_mode >= 3u || coex.connected) && !(coex.connected && rt->proto.xfer_lock_until_ms <= now_ms) ? 0 : 2;\n')):
        if text.count(old) != 1:
            raise SystemExit("the Wi-Fi component changed: look at AirDrop's visits to other channels again")
        text = text.replace(old, new)
    return text


control = module / 'out/nw_cfg80211_control.c'
control.write_text(open_join((module / 'src/nw_cfg80211_control.c').read_text()))
airdrop = module / 'out/nw_awdl_bridge.c'
airdrop.write_text(airdrop_visits((module / 'src/nw_awdl_bridge.c').read_text()))
clang = subprocess.run(['xcrun', '-f', 'clang'], check=True, capture_output=True, text=True).stdout.strip()
resource = subprocess.run([clang, '-print-resource-dir'], check=True, capture_output=True, text=True).stdout.strip() + '/include'
flags = ['-target', TRIPLE, '-mkernel', '-Os', '-g0', '-ffreestanding', '-fno-builtin', '-fno-common', '-fno-strict-aliasing', '-fwrapv',
         '-fno-stack-protector', '-Wno-incompatible-pointer-types', '-Wno-error', '-fno-delete-null-pointer-checks', '-mgeneral-regs-only', '-momit-leaf-frame-pointer', '-std=gnu11', '-w',
         f'-fmacro-prefix-map={module}=Ath12kWifi',
         '-DCONFIG_ATH12K_DEBUG', '-DCONFIG_CFG80211=1', '-DCONFIG_MAC80211=1',
         '-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0', '-DCONFIG_MAC80211_RC_DEFAULT=""',
         '-nostdinc', '-isystem', str(module / 'shim/libc'), '-isystem', resource, '-include', 'lx_pci.h',
         '-I', str(module / 'shim/include'), '-I', str(module / 'include'), '-I', str(module / 'out/pinned'), '-I', str(module / 'src')]
flags += ['-I', str(module / 'out')]
trees = {'ath12k': ['-I', str(module / 'out/ath12k-src'), '-I', str(module / 'out/ath12k-src/wifi7')],
         'mhi': ['-I', str(module / 'out/mhi-src')], 'qmi': ['-I', str(module / 'out/os-src')]}
trees.update({name: ['-I', str(module / 'out' / name)] for name in ('mac80211', 'cfg80211')})
trees['generated'] = trees['cfg80211']
trees['crypto'] = ['-I', str(module / 'shim/crypto'), '-I', str(module / 'out/crypto')]

jobs = []
for line in (module / 'tools/sources.txt').read_text().splitlines():
    line = line.strip()
    if not line or line.startswith('#'):
        continue
    tree, _, name = line.partition(':') if ':' in line else ('', '', line)
    if tree == 'ath12k':
        src = module / 'out/ath12k-src' / name
    elif tree == 'mhi':
        src = module / 'out/mhi-src' / name
    elif tree == 'qmi':
        src = module / 'out/os-src' / name
    elif tree in ('mac80211', 'cfg80211', 'crypto'):
        src = module / 'out' / tree / name
    elif tree == 'generated':
        src = module / 'out' / name
    else:
        src = module / name
    if name == 'src/nw_wifi.c':                             # the same file with this machine's addition behind it
        src = Path(__file__).resolve().parents[1] / 'package/yoga-usb/surface_wifi_try.c'
    if name == 'src/nw_cfg80211_control.c':
        src = control
    if name == 'src/nw_awdl_bridge.c':
        src = airdrop
    obj = out / (('w7_' if '/wifi7/' in str(src) else tree + '_' if tree else '') + src.stem + '.o')
    extra = trees.get(tree, trees['ath12k'] if name.startswith('src/') else [])
    if name.startswith('src/nw_cfg80211_') or name == 'src/nw_awdl_bridge.c': extra = trees['cfg80211']
    if name == 'src/nw_fils.c': extra = trees['mac80211']
    if name == 'src/nw_crypto_mac80211.c': extra = trees['crypto'] + trees['mac80211']
    if tree == 'crypto' and name == 'aes-siv.c':
        extra = [*extra, '-Daes_siv_encrypt=nw_aes_siv_encrypt', '-Daes_siv_decrypt=nw_aes_siv_decrypt']
    jobs.append((src, obj, extra))

def build(job):
    src, obj, extra = job
    raw_obj = raw / obj.name
    dependencies = raw_obj.with_suffix('.d')
    identity = raw_obj.with_suffix('.inputs.json')
    command = [clang, '-c', *extra, *flags, '-MD', '-MF', str(dependencies), str(src), '-o', str(raw_obj)]
    if raw_obj.exists() and identity.exists():
        record = json.loads(identity.read_text())
        if record.get('schema') == 1 and record.get('command') == command and record.get('object_sha256') == hashlib.sha256(raw_obj.read_bytes()).hexdigest() and all(
            Path(path).is_file() and hashlib.sha256(Path(path).read_bytes()).hexdigest() == digest
            for path, digest in record.get('dependencies', {}).items()):
            return raw_obj
    r = subprocess.run(command, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stderr)
        raise SystemExit(f'compile failed: {src}')
    obj.with_suffix('.command.json').write_text(json.dumps(command) + '\n')
    header_paths = shlex.split(dependencies.read_text().replace('\\\n', '').partition(':')[2])
    identity.write_text(json.dumps({'schema': 1, 'command': command, 'object_sha256': hashlib.sha256(raw_obj.read_bytes()).hexdigest(),
        'dependencies': {str(Path(path).absolute()): hashlib.sha256(Path(path).read_bytes()).hexdigest() for path in header_paths}}, sort_keys=True) + '\n')
    return raw_obj

with ThreadPoolExecutor(os.cpu_count() or 8) as pool:
    raw_objects = list(pool.map(build, jobs))

# The module's global names (sock_release, kernel_sendmsg, ...) are common in a kernel: give every one the prefix nwk_ except the entry points the board uses.
keep = {'_nw_wifi_start', '_nw_wifi_step', '_nw_wifi_stop', '_nw_wifi_stats', '_nw_wifi_set_events', '_nw_wifi_scan',
        '_nw_wifi_scan_frequencies', '_nw_wifi_bss_count',
        '_nw_wifi_bss_get', '_nw_wifi_connect', '_nw_wifi_disconnect', '_nw_wifi_teardown_pending', '_nw_wifi_tx', '_nw_wifi_status_get', '_nw_wifi_where',
        '_nw_wifi_power',
        '_nw_wifi_tx_packet', '_nw_wifi_tx_packet_ex', '_nw_wifi_link_state', '_nw_wifi_diag_summary', '_nw_wifi_country_get',
        '_nw_wifi_tx_reasons', '_nw_wifi_buffer_stats_get', '_nw_wifi_buffer_pool_configure', '_nw_wifi_buffer_pool_trim',
        '_nw_wifi_irq_mode', '_nw_wifi_irq_pending', '_nw_wifi_wait_ms', '_nw_wifi_poll',
        '_nw_wifi_m3_request', '_nw_wifi_m3_state', '_nw_wifi_htt_stats'}
keep.update({'_nw_wifi_control_transport_set', '_nw_wifi_control_attach', '_nw_wifi_control_detach',
             '_nw_wifi_control_receive', '_nw_wifi_control_writable', '_nw_wifi_control_stats_get'})
keep.update({'_nw_wifi_awdl_set_events', '_nw_wifi_awdl_configure', '_nw_wifi_awdl_tx',
             '_nw_wifi_awdl_status_get', '_nw_wifi_awdl_set_chanseq', '_nw_wifi_awdl_sleep_quiesce',
             '_nw_wifi_awdl_tx_action', '_nw_wifi_awdl_set_service_tlvs', '_nw_awdl_diag_rxcfg'})
keep.update({'_nw_wifi_set_platform', '_nw_wifi_tx_follow', '_nw_wifi_try_setup', '_surface_awdl_near_way'})
objs = [o for _, o, _ in jobs]
names = set()
for o in raw_objects:
    r = subprocess.run([str(llvm / 'llvm-nm'), '-g', '--defined-only', str(o)], check=True, capture_output=True, text=True)
    for line in r.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] not in keep:
            names.add(parts[2])
mapping = out / 'rename.txt'
mapping.write_text(''.join(f'{n} _nwk{n}\n' for n in sorted(names)))
for o in objs:
    shutil.copyfile(raw / o.name, o)
    subprocess.run([str(llvm / 'llvm-objcopy'), f'--redefine-syms={mapping}', str(o)], check=True)
(out / 'build-report.json').write_text(json.dumps({
    'runtime': 'mainline', 'legacy_station_linked': False, 'hardware_verified': False,
    'objects': [{'path': str(obj), 'source': str(src), 'source_sha256': hashlib.sha256(src.read_bytes()).hexdigest(),
                 'object_sha256': hashlib.sha256(obj.read_bytes()).hexdigest()} for src, obj, _ in jobs],
    'source_identity': json.loads((module / 'out/source-identity.json').read_text()),
    'flags': flags,
}, indent=2) + '\n')
for o in objs:
    print(f'OBJ {o}')
