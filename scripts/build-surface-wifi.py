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


# The ways a data frame can take, chosen by nw_tx_form (package/yoga-usb/surface_wifi_try.c, which says why); 0 leaves each place as it is.
change('mac80211/tx.c',
       ("netdev_tx_t ieee80211_subif_start_xmit_8023(struct sk_buff *skb,\n", "extern int nw_tx_form;\nnetdev_tx_t ieee80211_subif_start_xmit_8023(struct sk_buff *skb,\n"),
       ("sdata->control_port_protocol == ehdr->h_proto))\n\t\tgoto skip_offload;", "sdata->control_port_protocol == ehdr->h_proto || nw_tx_form))\n\t\tgoto skip_offload;"))
change('ath12k-src/wifi7/dp_tx.c',
       ("!(skb_cb->flags & ATH12K_SKB_CIPHER_SET)) || is_null_frame)\n\t\t\t\tis_diff_encap = true;",
        "!(skb_cb->flags & ATH12K_SKB_CIPHER_SET)) || is_null_frame ||\n\t\t\t    ({ extern int nw_tx_form; nw_tx_form == 2; }))\n\t\t\t\tis_diff_encap = true;"))
change('ath12k-src/wifi7/hw.c',
       ("static void ath12k_wifi7_mac_op_tx(struct ieee80211_hw *hw,", "extern int nw_tx_form;\nstatic void ath12k_wifi7_mac_op_tx(struct ieee80211_hw *hw,"),
       ("} else if (ieee80211_is_mgmt(hdr->frame_control) ||\n\t\t   vif->type == NL80211_IFTYPE_P2P_DEVICE) {\n\t\tif (!ieee80211_is_mgmt(hdr->frame_control)) {",
        "} else if (ieee80211_is_mgmt(hdr->frame_control) || nw_tx_form == 3 ||\n\t\t   vif->type == NL80211_IFTYPE_P2P_DEVICE) {\n"
        "\t\tif (!ieee80211_is_mgmt(hdr->frame_control) && vif->type == NL80211_IFTYPE_P2P_DEVICE) {"))
change('ath12k-src/wmi.c',
       ("\tinfo = IEEE80211_SKB_CB(msdu);\n\tmemset(&info->status, 0, sizeof(info->status));\n\n\t/* skip tx rate update from ieee80211_status*/",
        "\t{ extern void nw_try_command_done(const u8 *frame, u32 length, u32 status); nw_try_command_done(msdu->data, msdu->len, status); }\n"
        "\tinfo = IEEE80211_SKB_CB(msdu);\n\tmemset(&info->status, 0, sizeof(info->status));\n\n\t/* skip tx rate update from ieee80211_status*/"))
# Round 88: the class of every data frame (nw_tx_class), a connection with plain rates only (nw_join_plain), the word to the card that data is
# allowed left to that file (nw_join_wait), and the card's report of every transmission given to it.
change('ath12k-src/wifi7/dp_tx.c',
       ("\tti.tid = ath12k_dp_tx_get_tid(skb);\n", "\tti.tid = ({ extern int nw_tx_class; nw_tx_class ? nw_tx_class - 1 : ath12k_dp_tx_get_tid(skb); });\n"))
change('mac80211/mlme.c',
       ("\t/* FIXME: no support for 4-addr MLO yet */\n\tif (sdata->u.mgd.use_4addr && req->link_id >= 0)\n\t\treturn -EOPNOTSUPP;\n\n\tassoc_data = kzalloc(",
        "\t{ extern int nw_join_plain;\n\t  if (nw_join_plain && !req->ap_mld_addr && req->bss && req->bss->channel->band != NL80211_BAND_6GHZ)\n"
        "\t\treq->flags |= ASSOC_REQ_DISABLE_HT | ASSOC_REQ_DISABLE_VHT | ASSOC_REQ_DISABLE_HE | ASSOC_REQ_DISABLE_EHT; }\n\n"
        "\t/* FIXME: no support for 4-addr MLO yet */\n\tif (sdata->u.mgd.use_4addr && req->link_id >= 0)\n\t\treturn -EOPNOTSUPP;\n\n\tassoc_data = kzalloc("))
change('ath12k-src/mac.c',
       ("static int ath12k_mac_station_authorize(struct ath12k *ar,\n", "extern int nw_join_wait;\nstatic int ath12k_mac_station_authorize(struct ath12k *ar,\n"),
       ("\tif (vif->type == NL80211_IFTYPE_STATION && arvif->is_up) {\n\t\tret = ath12k_wmi_set_peer_param(ar, arsta->addr,\n\t\t\t\t\t\tarvif->vdev_id,\n\t\t\t\t\t\tWMI_PEER_AUTHORIZE,",
        "\tif (vif->type == NL80211_IFTYPE_STATION && arvif->is_up && !nw_join_wait) {\n\t\tret = ath12k_wmi_set_peer_param(ar, arsta->addr,\n\t\t\t\t\t\tarvif->vdev_id,\n\t\t\t\t\t\tWMI_PEER_AUTHORIZE,"),
       ("\t\tif (ath12k_wmi_supports_6ghz_cc_ext(ar) &&\n\t\t    arvif->ahvif->vdev_type == WMI_VDEV_TYPE_STA) {",
        "\t\tif (ath12k_wmi_supports_6ghz_cc_ext(ar) && !nw_join_wait &&\n\t\t    arvif->ahvif->vdev_type == WMI_VDEV_TYPE_STA) {"))
change('ath12k-src/dp_htt.c',
       ("\t\t\tif (peer->delayba_flag)\n\t\t\t\tath12k_copy_to_bar(peer, usr_stats);\n\t\t}\n\t}\n",
        "\t\t\tif (peer->delayba_flag)\n\t\t\t\tath12k_copy_to_bar(peer, usr_stats);\n\t\t}\n\t}\n\t{ extern void nw_try_ppdu(const struct htt_ppdu_stats_info *p); nw_try_ppdu(ppdu_info); }\n"))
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
keep.update({'_nw_wifi_set_platform', '_nw_wifi_tx_follow', '_nw_wifi_try_setup'})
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
