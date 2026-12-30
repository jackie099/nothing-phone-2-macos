"""AWDL, the radio link under AirDrop: UniXNU's shared implementation beside our station.

The shared files are taken as they are from legacy/awdl, by digest. They were written for ath12k
and the real cfg80211. AwdlRadio.h and Awdl.c stand in for cfg80211, and the changes below do for
ath11k what UniXNU's ath12k-awdl-*.patch do for ath12k. Everything here does nothing until
kern.pong_awdl is 1: each hook asks nw_awdl_bridge_is_active() first.
"""
import hashlib
import re

SHARED = {
    'board/WifiAwdl.cpp': 'b04ac436241ab0ca3faed6d9f0f3a0155bcb65ec8788d1b3d49c433d7ea5b0c1',
    'board/WifiAwdl.h': '874702526a3a30d1098dcd551cc0a3c8f04ce06fb51f197577e22a4b58c38434',
    'board/WifiAwdlCore.h': '8ae21bf0663457e035564e0d555ac326f5e618c112c7405e7e34d83ce39dc93d',
    'board/WifiAwdlIoucRing.h': '4d053b0c4c99f085a84cd93fe26fe186d0c87866fd77ab51d93daf3e9393b858',
    'board/WifiLink.h': 'd2783f39d95dc25adf896c9e5ff750de1f04e7a11fdbbaa0ea147fccbba574a6',
    'board/WifiScan.h': 'e8e06a3d3444303f99819487fa42911b66df049132b1d0de4ea2ef204f01e3dc',
    'board/WifiScanResult.h': 'd130aaedf4106f51228847749f1270c03c6a56694cc14b39806d0b5f4633ada5',
    'include/nw_abi.h': '04cd128cfc04a79fabe43b4f28adc58ec5a9de254f3294428d52cb61932f9d7c',
    'include/nw_awdl_bridge.h': 'a1e861534a3ce256e892a9bae2fc739b5f4745f04e5f9ae017c750ca081d3149',
    'include/nw_awdl_proto.h': '8fd36c893abb2eba1f280565ec572e6dfa670d65dcb494ceaca7e078883c9ebb',
    'include/nw_p2p_awdl.h': '665cde5573970d756e143fabcdbd49b4b447e4a9adf4397594377f2d80918558',
    'src/nw_awdl_bridge.c': '61df92bac5eb4bf154ee2f1be16fed1cd6df764965bc4205f502f2cc24288433',
    'src/nw_awdl_proto.c': '094bd6cccfee915d433c26cf99c5cbd5d43b3c13f4e25835e2ab3a4462c20631',
    'src/nw_p2p_awdl.c': 'ffb8dd54c2bc42d7b46e3af9d5731ab82b65c4be2c910a9382c13c0eb4148d10',
}


def once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('ath11k or the shared code differs, for AWDL: ' + old[:90])
    return text.replace(old, new)


def shared_files(shared):
    """legacy/awdl, or a message that says where it comes from."""
    root = shared / 'awdl'
    for name, digest in SHARED.items():
        f = root / name
        if not f.is_file():
            raise RuntimeError(f'{f} is missing: include/ and src/ are from Ath12kWifi 247804b, board/ from UniXNU-sheng d08f67e package/')
        if hashlib.sha256(f.read_bytes()).hexdigest() != digest:
            raise RuntimeError(f'{f} is not the version this was written for')
    return root


def station(text):
    """The station goes first: a scan takes the radio back, a join takes the second interface away."""
    text = once(text, '  int r = g_ops->hw_scan(', '  nw_wifi_awdl_yield(0);\n  int r = g_ops->hw_scan(')
    text = once(text, '  ghost();\n', '  nw_wifi_awdl_yield(1);\n  ghost();\n')
    return 'void nw_wifi_awdl_yield(int);\n' + text + '''
/* For Awdl.c: 1 connected, 2 scans or is about to, 4 joins or is about to. */
unsigned nw_sta_air(unsigned *mhz, unsigned *frames) {
  const int up = C.state == NW_STA_UP;
  *mhz = up ? C.ap.freq : 0; *frames = J.data;
  return up | (g_scan_running || g_scan_pending) << 1 | (g_connect_waits || g_req.kind == REQ_CONNECT || (C.state >= NW_STA_AUTH && !up)) << 2;
}
'''


def radio(gen, receive):
    """ath11k, after build-pong-ath11k.py has made its own changes to the copies in gen."""
    def edit(name, *changes):
        text = (gen / name).read_text()
        for old, new in changes:
            text = once(text, old, new)
        (gen / name).unlink()      # never through a link into Linux's own tree
        (gen / name).write_text(text)

    p2p = 'vif->type == NL80211_IFTYPE_P2P_DEVICE'
    start = '\tret = ath11k_start_scan(ar, arg);\n\tif (ret) {\n\t\tath11k_warn(ar->ab, "failed to start roc scan: %d\\n", ret);\n'
    edit('mac.c',
         ('arvif->vif->type == NL80211_IFTYPE_STATION) goto pong_station_chains;',
          'arvif->vif->type == NL80211_IFTYPE_STATION || arvif->' + p2p + ') goto pong_station_chains;'),
         # The country and the rules of the station's channel are not the second interface's to change.
         ('\t\tif (test_bit(WMI_TLV_SERVICE_11D_OFFLOAD, ab->wmi_ab.svc_map)) {\n\t\t\treinit_completion(&ar->completed_11d_scan);\n\t\t\tar->state_11d = ATH11K_11D_PREPARING;',
          '\t\tif (!(' + p2p + ') && test_bit(WMI_TLV_SERVICE_11D_OFFLOAD, ab->wmi_ab.svc_map)) {\n\t\t\treinit_completion(&ar->completed_11d_scan);\n\t\t\tar->state_11d = ATH11K_11D_PREPARING;'),
         ('\tif (ath11k_wmi_supports_6ghz_cc_ext(ar)) {\n\t\tstruct cur_regulatory_info *reg_info;\n\n\t\treg_info = &ab->reg_info_store[ar->pdev_idx];\n\t\tath11k_dbg(ab, ATH11K_DBG_MAC, "interface added',
          '\tif (!(' + p2p + ') && ath11k_wmi_supports_6ghz_cc_ext(ar)) {\n\t\tstruct cur_regulatory_info *reg_info;\n\n\t\treg_info = &ab->reg_info_store[ar->pdev_idx];\n\t\tath11k_dbg(ab, ATH11K_DBG_MAC, "interface added'),
         ('\tif (arvif->vdev_type == WMI_VDEV_TYPE_STA)\n\t\tath11k_mac_11d_scan_stop(ar);\n',
          '\tif (arvif->vdev_type == WMI_VDEV_TYPE_STA && !(' + p2p + '))\n\t\tath11k_mac_11d_scan_stop(ar);\n'),
         # One thread does everything: it must not wait seconds for a visit to another channel of 16 to 500 ms.
         ('\tret = wait_for_completion_timeout(&ar->scan.completed, 3 * HZ);\n\tif (ret == 0) {\n\t\tath11k_warn(ar->ab,\n\t\t\t    "failed to receive scan abort comple',
          '\tret = wait_for_completion_timeout(&ar->scan.completed, pong_awdl_visit(ar) ? msecs_to_jiffies(150) : 3 * HZ);\n\tif (ret == 0) {\n\t\tath11k_warn(ar->ab,\n\t\t\t    "failed to receive scan abort comple'),
         ('\tret = wait_for_completion_timeout(&ar->scan.started, timeout);\n',
          '\tif (pong_awdl_visit(ar)) timeout = msecs_to_jiffies(150);\n\tret = wait_for_completion_timeout(&ar->scan.started, timeout);\n'),
         (start, '''\tconst bool awdl = ''' + p2p + ''' && nw_awdl_bridge_is_active();
\tconst u32 stay = min_t(u32, max_t(u32, duration, 16), scan_time_msec);
\tif (awdl) {
\t\targ->scan_f_promisc_mode = 1;
\t\targ->scan_f_offchan_mgmt_tx = 1;
\t\targ->scan_f_offchan_data_tx = 1;
\t\targ->dwell_time_active = arg->dwell_time_active_2g = arg->dwell_time_passive = stay;
\t\targ->max_scan_time = stay + 16;
\t}

''' + start),
         ('\tret = wait_for_completion_timeout(&ar->scan.on_channel, 3 * HZ);\n',
          '''\tif (awdl) {
\t\t/* The arrival is an event for the bridge (wmi.c), nobody waits here. */
\t\tieee80211_queue_delayed_work(ar->hw, &ar->scan.timeout, msecs_to_jiffies(stay + 40));
\t\tret = 0;
\t\tgoto free_chan_list;
\t}

\tret = wait_for_completion_timeout(&ar->scan.on_channel, 3 * HZ);
'''),
         ('\t} else if (ieee80211_is_mgmt(hdr->frame_control)) {\n\t\tis_prb_rsp',
          '\t} else if (ieee80211_is_mgmt(hdr->frame_control) || ' + p2p + ''') {
\t\tif (!ieee80211_is_mgmt(hdr->frame_control) && !nw_awdl_is_data_frame(skb->data, skb->len)) {
\t\t\tieee80211_free_txskb(ar->hw, skb);
\t\t\treturn;
\t\t}
\t\tis_prb_rsp'''),
         ('static int ath11k_scan_stop(struct ath11k *ar)\n{',
          '''/* kern.pong_awdl: is the running scan a visit to a channel for AWDL? */
int nw_awdl_bridge_is_active(void);
int nw_awdl_is_data_frame(const u8 *, size_t);
static bool pong_awdl_visit(struct ath11k *ar) { return ar->scan.is_roc && nw_awdl_bridge_is_active(); }

static int ath11k_scan_stop(struct ath11k *ar)\n{'''))

    ended = '\t\t__ath11k_mac_scan_finish(ar);\n'
    edit('wmi.c',
         ('\t[WMI_TAG_SCAN_EVENT]\n', '\t[WMI_TAG_OFFCHAN_DATA_TX_COMPL_EVENT]\n\t\t= { .min_len = 3 * sizeof(u32) },\n\t[WMI_TAG_SCAN_EVENT]\n'),
         # Unicast data without a peer: the command for management frames never completes for it.
         ('\tstruct sk_buff *skb;\n\tu32 buf_len;\n\tint ret, len;\n\n\tbuf_len = frame->len < WMI_MGMT_SEND_DOWNLD_LEN',
          '''\tstruct sk_buff *skb;
\tu32 buf_len;
\tint ret, len;
\tconst struct ieee80211_hdr *hdr = (const void *)frame->data;
\tconst bool data = ATH11K_SKB_CB(frame)->vif && ATH11K_SKB_CB(frame)->''' + p2p + ''' &&
\t\tieee80211_is_data(hdr->frame_control) && !is_multicast_ether_addr(hdr->addr1) &&
\t\t(test_bit(WMI_TLV_SERVICE_OFFCHAN_TX_WMI, ar->ab->wmi_ab.svc_map) ||
\t\t test_bit(WMI_TLV_SERVICE_OFFCHAN_DATA_TID_SUPPORT, ar->ab->wmi_ab.svc_map));

\tbuf_len = frame->len < WMI_MGMT_SEND_DOWNLD_LEN'''),
         ('FIELD_PREP(WMI_TLV_TAG, WMI_TAG_MGMT_TX_SEND_CMD)', 'FIELD_PREP(WMI_TLV_TAG, data ? WMI_TAG_OFFCHAN_DATA_TX_SEND_CMD : WMI_TAG_MGMT_TX_SEND_CMD)'),
         ('ath11k_wmi_cmd_send(wmi, skb, WMI_MGMT_TX_SEND_CMDID)', 'ath11k_wmi_cmd_send(wmi, skb, data ? WMI_OFFCHAN_DATA_TX_SEND_CMDID : WMI_MGMT_TX_SEND_CMDID)'),
         # Before the status is cleared: it lies over ath11k's own notes on the frame.
         ('\tmemset(&info->status, 0, sizeof(info->status));\n\tinfo->status.rates[0].idx = -1;\n\n\tif ((!(info->flags & IEEE80211_TX_CTL_NO_ACK)) &&\n\t    !tx_compl_param->status)',
          '\tif (skb_cb->vif && skb_cb->' + p2p + ')\n\t\tnw_awdl_mgmt_tx_compl_hook(tx_compl_param->status, msdu->data, msdu->len);\n\tmemset(&info->status, 0, sizeof(info->status));\n\tinfo->status.rates[0].idx = -1;\n\n\tif ((!(info->flags & IEEE80211_TX_CTL_NO_ACK)) &&\n\t    !tx_compl_param->status)'),
         ('\tieee80211_rx_ni(ar->hw, skb);\n\nexit:',
          '\tif (nw_awdl_mgmt_rx_hook(skb->data, skb->len, status->freq, (s8)status->signal, PongWifiNs() / 1000)) {\n\t\tdev_kfree_skb(skb);\n\t\tgoto exit;\n\t}\n\n\tieee80211_rx_ni(ar->hw, skb);\n\nexit:'),
         ('\tcase ATH11K_SCAN_STARTING:\n\t\tcomplete(&ar->scan.started);\n' + ended,
          '\tcase ATH11K_SCAN_STARTING:\n\t\tcomplete(&ar->scan.started);\n\t\tpong_awdl_visit_over(ar, 1);\n' + ended),
         ('\tcase ATH11K_SCAN_RUNNING:\n\tcase ATH11K_SCAN_ABORTING:\n' + ended,
          '\tcase ATH11K_SCAN_RUNNING:\n\tcase ATH11K_SCAN_ABORTING:\n\t\tpong_awdl_visit_over(ar, 0);\n' + ended),
         ('\tcase WMI_SCAN_EVENT_DEQUEUED:\n' + ended, '\tcase WMI_SCAN_EVENT_DEQUEUED:\n\t\tpong_awdl_visit_over(ar, 1);\n' + ended),
         ('\t\tif (ar->scan.is_roc && ar->scan.roc_freq == freq)\n\t\t\tcomplete(&ar->scan.on_channel);\n',
          '\t\tif (ar->scan.is_roc && ar->scan.roc_freq == freq) {\n\t\t\tnw_awdl_scan_event_hook(freq, 1, 0, 0);\n\t\t\tcomplete(&ar->scan.on_channel);\n\t\t}\n'),
         ('\tcase WMI_SCAN_EVENTID:\n\t\tath11k_scan_event(ab, skb);\n',
          '\tcase WMI_OFFCHAN_DATA_TX_COMPLETION_EVENTID:\n\t\tpong_awdl_data_sent(ab, skb);\n\t\tbreak;\n\tcase WMI_SCAN_EVENTID:\n\t\tath11k_scan_event(ab, skb);\n'),
         ('static void ath11k_wmi_event_scan_start_failed(', '''/* kern.pong_awdl: a visit to another channel has ended, before the driver forgets which. */
static void pong_awdl_visit_over(struct ath11k *ar, int failed)
{
\tif (ar->scan.is_roc && ar->scan.state != ATH11K_SCAN_IDLE) nw_awdl_scan_event_hook(ar->scan.roc_freq, 0, 1, failed);
}

/* Which management frames arrive during a visit at all: every one, action frames, Apple's of those, damaged ones. */
unsigned pong_awdl_heard[4];
static void pong_awdl_listen(const struct ath11k *ar, const struct sk_buff *skb, bool bad)
{
\tconst struct ieee80211_hdr *hdr = (const void *)skb->data;

\tif (!nw_awdl_bridge_is_active() || !ar->scan.is_roc || ar->scan.state != ATH11K_SCAN_RUNNING || skb->len < sizeof(struct ieee80211_hdr_3addr)) return;
\tpong_awdl_heard[0]++;
\tif (bad) pong_awdl_heard[3]++;
\tif (!ieee80211_is_action(hdr->frame_control)) return;
\tpong_awdl_heard[1]++;
\tif (skb->len > 28 && skb->data[24] == 127 && !memcmp(skb->data + 25, "\\x00\\x17\\xf2", 3)) pong_awdl_heard[2]++;
}

static void ath11k_wmi_event_scan_start_failed('''),
         ('\tif ((test_bit(ATH11K_CAC_RUNNING, &ar->dev_flags)) ||\n\t    (rx_ev.status',
          '\tpong_awdl_listen(ar, skb, rx_ev.status & (WMI_RX_STATUS_ERR_DECRYPT | WMI_RX_STATUS_ERR_KEY_CACHE_MISS | WMI_RX_STATUS_ERR_CRC));\n\tif ((test_bit(ATH11K_CAC_RUNNING, &ar->dev_flags)) ||\n\t    (rx_ev.status'),
         ('static void ath11k_mgmt_tx_compl_event(', '''/* As a management frame, or its buffer and number would never come back. */
static void pong_awdl_data_sent(struct ath11k_base *ab, struct sk_buff *skb)
{
\tstruct wmi_mgmt_tx_compl_event done = {};
\tconst void **tb = ath11k_wmi_tlv_parse_alloc(ab, skb, GFP_ATOMIC);
\tconst u32 *ev;
\tstruct ath11k *ar;

\tif (IS_ERR(tb)) return;
\tev = tb[WMI_TAG_OFFCHAN_DATA_TX_COMPL_EVENT];
\tif (ev) {
\t\tdone.desc_id = ev[0];
\t\tdone.status = ev[1];
\t\tdone.pdev_id = ev[2];
\t\tar = ath11k_mac_get_ar_by_pdev_id(ab, done.pdev_id);
\t\tif (ar) wmi_process_mgmt_tx_comp(ar, &done);
\t}
\tkfree(tb);
}

static void ath11k_mgmt_tx_compl_event('''))
    text = (gen / 'wmi.c').read_text()
    (gen / 'wmi.c').write_text('''#include <linux/types.h>
void nw_awdl_mgmt_tx_compl_hook(u32, const u8 *, u32);
int nw_awdl_mgmt_rx_hook(const u8 *, size_t, u32, s8, u64);
int nw_awdl_bridge_is_active(void);
void nw_awdl_scan_event_hook(u32, int, int, int);
u64 PongWifiNs(void);
''' + text)

    drop = '\tif (drop) {\n\t\tdev_kfree_skb_any(msdu);\n\t\treturn 0;\n\t}\n'
    lost = '\tif (drop) {\n\t\tdev_kfree_skb_any(msdu);\n\t\treturn;\n\t}\n'
    unmapped = '\t\t\t\t\t DMA_FROM_DEVICE);\n\t\t\tdev_kfree_skb_any(skb);\n'
    # Frames of strangers have no peer here. Which of the ways out of the receive hardware they take is counted.
    edit('dp_rx.c',
         ('static void ath11k_dp_rx_deliver_msdu(', receive + 'static void ath11k_dp_rx_deliver_msdu('),
         ('\tbool is_eapol = rxcb->is_eapol;\n\n\tif (status->encoding == RX_ENC_HE &&',
          '\tbool is_eapol = rxcb->is_eapol;\n\n\tif (!(status->flag & RX_FLAG_ONLY_MONITOR) && pong_awdl_take(ar, rxcb->rx_desc, 0)) {\n\t\tdev_kfree_skb_any(msdu);\n\t\treturn;\n\t}\n\n\tif (status->encoding == RX_ENC_HE &&'),
         (drop, drop.replace('\t\tdev', '\t\tpong_awdl_take(ar, (struct hal_rx_desc *)msdu->data, 1);\n\t\tdev')),
         (lost, lost.replace('\t\tdev', '\t\tif (msdu->data == (u8 *)rxcb->rx_desc) pong_awdl_take(ar, rxcb->rx_desc, 2);\n\t\tdev')),
         (unmapped, unmapped.replace('\t\t\tdev', '\t\t\tpong_awdl_take(ar, (struct hal_rx_desc *)skb->data, 3);\n\t\t\tdev')))


def sources(root, out):
    """The bridge as the build compiles it: our cfg80211, and rings for a phone's memory."""
    text = (root / 'src/nw_awdl_bridge.c').read_text()
    text = once(text, '#include <net/cfg80211.h>\n#include "cfg80211/core.h"\n#include "cfg80211/rdev-ops.h"\n', '')
    text = once(text, '#include "nw_mainline.h"\n#include "nw_cfg80211_control.h"\n', '#include "AwdlRadio.h"\n')
    for ring in ('DATA', 'TX'):
        text, n = re.subn(r'(#define NW_AWDL_' + ring + r'_RING_SLOTS\s+)2048u', r'\g<1>512u', text)
        if n != 1: raise RuntimeError('AWDL ring size differs')
    (out / 'nw_awdl_bridge_pong.c').write_text(text)


def jobs(root, out, ours):
    """Source, object and extra flags. The shared code is written for a newer nw_abi.h than the station's: -iquote puts it first."""
    new = ['-iquote', str(root / 'include'), '-iquote', str(ours)]
    return [(src, out / ('awdl_' + src.stem + '.o'), new) for src in
            (out / 'nw_awdl_bridge_pong.c', root / 'src/nw_awdl_proto.c', root / 'src/nw_p2p_awdl.c', ours / 'Awdl.c')]


def headers(root):
    return ['-iquote', str(root / 'include'), '-iquote', str(root / 'board')]


def board(root, out):
    """UniXNU's kernel side of awdl0 with this phone's names, and without the two messages that show an address."""
    out.mkdir(exist_ok=True)
    text = (root / 'board/WifiAwdl.cpp').read_text()
    text = once(text, '  unsigned enabled = 0;\n  if (!PE_parse_boot_argn("awdl", &enabled, sizeof enabled) || enabled != 1) return;\n', '')   # Awdl.cpp: kern.pong_awdl
    text = once(text, 'n = nw_wifi_bss_count()', 'n = 0')      # only the worker has the list; the regulatory data has the country
    text, n = re.subn(r'awdlLog\(6, "wifi-awdl: node %s %02x.*?static_cast<unsigned>\(drops\)\);', '(void)rc; (void)drops;', text, flags=re.S)
    text, k = re.subn(r'awdlLog\(6, "wifi-awdl: started awdl0 mac=.*?\);', 'awdlLog(6, "wifi-awdl: started");', text, flags=re.S)
    if n != 1 or k != 1 or '%02x' in text: raise RuntimeError('WifiAwdl.cpp: messages differ')
    (out / 'WifiAwdl.cpp').write_text(text)
    core = (root / 'board/WifiAwdlCore.h').read_text()
    core = once(core, 'kParent[] SHENG_AWDL_DC = "en0"', 'kParent[] SHENG_AWDL_DC = "en1"')
    core = once(core, 'kHwVer[] SHENG_AWDL_DC = "WCN7850"', 'kHwVer[] SHENG_AWDL_DC = "WCN6855"')
    # Offers only the channels that the regulatory data lets us send on.
    core = once(core, '''    uint32_t count = (uint32_t)(sizeof(kAwdlFreqs) / sizeof(kAwdlFreqs[0]));
    if (count > max_entries) count = max_entries;
    uint32_t hdr[2] = { 1u, count };
    memcpy(buf, hdr, 8);
    for (uint32_t i = 0; i < count; i++) {
''', '''    uint32_t count = 0u;
    for (uint32_t i = 0; i < sizeof(kAwdlFreqs) / sizeof(kAwdlFreqs[0]) && count < max_entries; i++) {
      if (!pong_awdl_may(kAwdlFreqs[i])) continue;
''')
    core = once(core, 'memcpy(buf + 8u + i * sizeof(ch), &ch, sizeof(ch));\n    }\n    *req_len = 8u + count * (uint32_t)sizeof(struct sheng_wifi_channel);\n',
                'memcpy(buf + 8u + count++ * sizeof(ch), &ch, sizeof(ch));\n    }\n    uint32_t hdr[2] = { 1u, count };\n    memcpy(buf, hdr, 8);\n    *req_len = 8u + count * (uint32_t)sizeof(struct sheng_wifi_channel);\n')
    core = once(core, '#include "WifiAwdlIoucRing.h"\n', '#include "WifiAwdlIoucRing.h"\nextern "C" int pong_awdl_may(uint32_t mhz);\n')
    (out / 'WifiAwdlCore.h').write_text(core)
    names = {'nw_wifi_country_get': 'pong_awdl_country', 'native_wifi_logf': 'pong_awdl_say', 'sheng_wifi_wake': 'pong_wifi_kick',
             'sheng_bt_set_awdl_coex': 'pong_awdl_bt'}
    names.update({'nw_wifi_awdl_' + n: 'pong_awdl_' + n for n in
                  ('set_events', 'configure', 'tx', 'status_get', 'set_chanseq', 'sleep_quiesce', 'tx_action', 'set_service_tlvs')})
    names.update({'sheng_ethernet_awdl_' + n: 'pong_awdl_port_' + n for n in ('attach', 'link', 'ifnet', 'mac', 'post_event')})
    return out / 'WifiAwdl.cpp', headers(root) + ['-D%s=%s' % x for x in names.items()]
