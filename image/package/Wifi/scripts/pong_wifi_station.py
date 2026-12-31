"""Adapt the shared station's request ownership to concurrent Apple80211 callers."""
from pathlib import Path


def adapt(source):
    def replace(old, new):
        nonlocal source
        if source.count(old) != 1:
            raise RuntimeError('Shared station request ABI changed: ' + old[:72])
        source = source.replace(old, new)

    replace('static struct { int kind; u8 ssid[32]; u8 ssid_len; u8 bssid[6]; int has_bssid; char pass[65]; int pass_len; int has_pass; } g_req;',
            'struct join_request { int kind; u8 ssid[32]; u8 ssid_len; u8 bssid[6]; int has_bssid; char pass[65]; int pass_len; int has_pass; };\n'
            'static struct join_request g_req, g_join;\n'
            'static int g_scan_pending;')
    replace(' static int g_scan_directed; static u8 g_scan_ssid[32]; static u8 g_scan_ssid_len;', '\n' +
            (Path(__file__).resolve().parents[1] / 'drivers/PongWifi/ScanWant.h').read_text().replace('#pragma once\n', '') + '''
unsigned nw_wifi_first_mhz;
static struct nw_scan_want g_want, g_looks;   /* asked for, under the lock; on the air */
static bool looks_at(u32 mhz) {
  for (unsigned i = 0; i < g_looks.channels; i++) if (g_looks.mhz[i] == mhz) return true;
  return !g_looks.channels; }''')
    start = source.index('static void start_connect(void) {')
    end = source.index('/* ---- the data path ---- */', start)
    connect = source[start:end].replace('g_req.', 'g_join.')
    connect = connect.replace('  if (C.state != NW_STA_IDLE && C.state != NW_STA_SCANNING) return;',
                              '  if (C.state >= NW_STA_AUTH) { teardown(0, 0); C.state = NW_STA_IDLE; }')
    source = source[:start] + connect + source[end:]
    start = source.index('int nw_wifi_scan(')
    end = source.index('void nw_wifi_status_get(', start)
    source = source[:start] + '''/* Scans cannot replace an accepted join or its credentials. The worker owns
 * g_join until it finishes cancelling a running firmware scan. */
int nw_wifi_scan_want(const struct nw_scan_want *w) {
  if (w->names > ARRAY_SIZE(w->name) || w->channels > ARRAY_SIZE(w->mhz)) return -1;
  for (unsigned i = 0; i < w->names; i++) if (!w->length[i] || w->length[i] > sizeof w->name[i]) return -1;
  lock();
  if (g_req.kind != REQ_NONE || g_connect_waits) { unlock(); return -2; }
  g_scan_pending = 1; g_want = *w;
  unlock(); return 0;
}
int nw_wifi_scan(const uint8_t *ssid, size_t len) {
  struct nw_scan_want w = { .names = len != 0 };
  if (len > sizeof w.name[0] || (len && !ssid)) return -1;
  w.length[0] = len; if (len) memcpy(w.name[0], ssid, len);
  return nw_wifi_scan_want(&w);
}
int nw_wifi_connect(const uint8_t *ssid, size_t len, const uint8_t *bssid, const char *pass, size_t plen) {
  if (!ssid || !len || len > 32 || plen > 64 || (pass && plen < 8)) return -1;
  lock(); memset(&g_req, 0, sizeof g_req); g_req.kind = REQ_CONNECT;
  g_req.ssid_len = len; memcpy(g_req.ssid, ssid, len);
  g_req.has_bssid = bssid != 0; if (bssid) memcpy(g_req.bssid, bssid, 6);
  g_req.has_pass = pass != 0; g_req.pass_len = pass ? plen : 0;
  if (pass) memcpy(g_req.pass, pass, plen);
  g_scan_pending = 0; unlock(); return 0;
}
void nw_wifi_disconnect(void) {
  lock(); memset(&g_req, 0, sizeof g_req); g_req.kind = REQ_DISCONNECT;
  g_scan_pending = 0; unlock();
}
''' + source[end:]
    start = source.index('void nw_sta_run(void) {')
    end = source.index('/* The firmware\'s beacon miss', start)
    source = source[:start] + '''void nw_sta_run(void) {
  /* Do not discard requests before add_interface has completed. Never let
   * another CPU mutate the join snapshot while the worker uses it. */
  if (!g_vif) return;
  struct join_request request; int scan = 0;
  lock(); request = g_req; memset(&g_req, 0, sizeof g_req);
  if (request.kind == REQ_NONE && !g_connect_waits && g_scan_pending) {
    scan = 1; g_looks = g_want; g_scan_pending = 0;
  }
  unlock();
  if (request.kind == REQ_DISCONNECT) {
    g_connect_waits = 0; memset(&g_join, 0, sizeof g_join);
    if (C.state >= NW_STA_AUTH) teardown(0, 0);
    C.state = NW_STA_IDLE;
  } else if (request.kind == REQ_CONNECT) {
    g_join = request;
    if (g_scan_running) {
      if (!g_connect_waits) {
        g_connect_waits = 1;
        lx_log(6, "wifi: accepted join cancels the running scan");
        g_ops->cancel_hw_scan(g_hw, g_vif);
      }
    } else { g_connect_waits = 0; start_connect(); memset(&g_join, 0, sizeof g_join); }
  } else if (scan) do_scan();
  memset(&request, 0, sizeof request);
  if (g_connect_waits && !g_scan_running) {
    g_connect_waits = 0; start_connect(); memset(&g_join, 0, sizeof g_join);
  }
  if (C.state >= NW_STA_AUTH) send_queued();
}
''' + source[end:]
    # Only the channels asked for, and every name. If we may use none of the channels: all, as without a list.
    replace('static void do_scan(const u8 *ssid, u8 len) {', 'static void do_scan(void) {')
    replace(' * n + 2 * sizeof(struct cfg80211_ssid), 1)', ' * n + (1 + ARRAY_SIZE(g_looks.name)) * sizeof(struct cfg80211_ssid), 1)')
    replace('if (!(sb->channels[i].flags & IEEE80211_CHAN_DISABLED)) rq->req.channels[k++] = &sb->channels[i]; }\n',
            'if (!(sb->channels[i].flags & IEEE80211_CHAN_DISABLED) && looks_at(sb->channels[i].center_freq)) rq->req.channels[k++] = &sb->channels[i]; }\n'
            '  if (!k && g_looks.channels) { g_looks.channels = 0; lx_free(rq); do_scan(); return; }\n')
    replace('  if (len) { memcpy(ss[1].ssid, ssid, len); ss[1].ssid_len = len; rq->req.n_ssids++; }\n',
            '  for (unsigned i = 0; i < g_looks.names; i++) { struct cfg80211_ssid *own = &ss[rq->req.n_ssids++]; own->ssid_len = g_looks.length[i]; memcpy(own->ssid, g_looks.name[i], own->ssid_len); }\n')
    # What was heard on the channels that it visits goes, and what is a minute old. The other channels' networks stay.
    replace('  g_scan_running = 1; nw_wifi_stats.stage = 5;', '''  lock(); k = 0;
  for (int i = 0; i < g_nbss; i++) if (!looks_at(g_bss[i].freq) && lx_now_ms() - g_bss[i].seen < 60000) { if (k != i) g_bss[k] = g_bss[i]; k++; }
  memset(g_bss + k, 0, sizeof g_bss - k * sizeof *g_bss); g_nbss = k; unlock(); nw_wifi_stats.bss_seen = k; nw_wifi_stats.last_err = 0;
  k = rq->req.n_channels; g_scan_running = 1; nw_wifi_stats.stage = 5;''')
    replace('  g_req.kind = REQ_SCAN; g_scan_directed = 0;',
            '  lock(); if (g_req.kind == REQ_NONE) { g_scan_pending = 1; memset(&g_want, 0, sizeof g_want); g_want.channels = nw_wifi_first_mhz != 0; g_want.mhz[0] = nw_wifi_first_mhz; } unlock();')
    source += """
void nw_wifi_scrub(void){
 memset(&g_req,0,sizeof g_req);memset(&g_join,0,sizeof g_join);
 if(C.ptk_key)memset(C.ptk_key->key,0,32);
 for(int i=1;i<4;i++)if(C.gtk_key[i])memset(C.gtk_key[i]->key,0,32);
 memset(&C,0,sizeof C);
}
"""
    glue=Path(__file__).resolve().parents[1]/'drivers/PongWifi/ath11k'
    def span(a,b,body):
        nonlocal source
        i=source.index(a)
        j=source.index(b,i)
        source=source[:i]+body+source[j:]
    # The radio encrypts and decrypts. Our own frames are always CCMP: enforce the
    # matching RSN suites and reject 64-byte aliases and disabled bands. No password only by nw_wifi_connect_open().
    # A mixed WPA/WPA2 network sends its broadcasts in TKIP, for its oldest stations.
    # They are taken; a network with nothing better for our own frames is not.
    replace('plen > 64 || (pass && plen < 8)','(raw == 2 ? pass || plen : !pass || plen > 63 || plen < 8)')
    span('if (end - p < 2) return -1; p += 2;', '  if (end - p < 2) return -1; unsigned n',
         '''if (end-p<6 || p[0]!=1 || p[1] || memcmp(p+2,OUI_RSN,3) || (p[5]!=4 && p[5]!=2)) return -1;
  p+=6;
''')
    replace('/* ---- frames out ---- */', '''/* The group cipher of the network we join: TKIP or CCMP, and our RSN element for it, the same in the association and in message 2. */
static int group_tkip(void) { const u8 *e = find_rsn(C.ap.ie, C.ap.ie_len); return e && e[1] >= 6 && e[7] == 2; }
static unsigned group_len(void) { return group_tkip() ? 32 : 16; }
enum { OwnRsn = 22 };
static void own_rsn(u8 *out) {
  static const u8 rsn[OwnRsn] = { WLAN_EID_RSN, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0, 0 };
  memcpy(out, rsn, sizeof rsn); if (group_tkip()) out[7] = 2; }

/* ---- frames out ---- */''')
    span('  if (C.secure) {   /* RSN: version 1,', '  if (g_ht_ie_len) skb_put_data', '  if (C.secure) own_rsn(skb_put(skb, OwnRsn));\n')
    replace('install_key(0, C.gtk_idx, C.gtk, 16)', 'install_key(0, C.gtk_idx, C.gtk, C.gtk_len)')
    # The access point names its own sending MIC key first, Linux ours.
    replace('memcpy(kc->key, key, len);', '''memcpy(kc->key, key, len);
  if (!pairwise && group_tkip()) { kc->cipher = WLAN_CIPHER_SUITE_TKIP; kc->icv_len = 4; memcpy(kc->key + 16, key + 24, 8); memcpy(kc->key + 24, key + 16, 8); }''')
    replace('if (!ch) return -ENODEV;', 'if (!ch || (ch->flags & IEEE80211_CHAN_DISABLED)) return -ENODEV;')
    replace('if (!best || b->signal > best->signal) best = b;',
            '''if (!is_valid_ether_addr(b->bssid) || b->freq>=5925 || !(b->caps&WLAN_CAPABILITY_PRIVACY) != !g_join.has_pass || (!g_join.has_pass && find_rsn(b->ie,b->ie_len))) continue;
    if (!best || (rsn_check(find_rsn(best->ie,best->ie_len)) && !rsn_check(find_rsn(b->ie,b->ie_len))) ||
        ((!rsn_check(find_rsn(best->ie,best->ie_len)) == !rsn_check(find_rsn(b->ie,b->ie_len))) && b->signal>best->signal)) best=b;''')
    span('    if (g_join.pass_len == 64)', 'nw_pbkdf2_sha1(', '    ')
    span('  lx_log(6, "wifi: connecting to', '  send_auth();', '  lx_log(6, "wifi: authentication submitted");\n')
    replace('  if (g_vht_ie_len) skb_put_data(skb, g_vht_ie, g_vht_ie_len);',
            '''  if (g_vht_ie_len) skb_put_data(skb, g_vht_ie, g_vht_ie_len);
  static const u8 wmm[]={221,7,0,0x50,0xf2,2,0,1,0};
  skb_put_data(skb,wmm,sizeof wmm);''')
    # The radio reports that it can listen with one antenna. Said to the access point it means that we do: it then sends one stream instead of two.
    # Linux says what is the case, both antennas on (3, ieee80211_add_ht_ie).
    replace('cpu_to_le16(sb->ht_cap.cap & ~(wide ? 0 : IEEE80211_HT_CAP_SUP_WIDTH_20_40))',
            'cpu_to_le16((sb->ht_cap.cap & ~(wide ? 0 : IEEE80211_HT_CAP_SUP_WIDTH_20_40)) | IEEE80211_HT_CAP_SM_PS)')
    replace('    if (seq != 2) return;', '    if (seq != 2 || m->u.auth.auth_alg) return;')
    replace('  C.chanctx_up = 1;', '  C.chanctx_up = 0;')
    replace('  r = add_station();', '  C.chanctx_up = 1;\n  r = add_station();')
    replace('if (C.ctx) { g_ops->unassign_vif_chanctx','if (C.ctx) { if(C.chanctx_up) g_ops->unassign_vif_chanctx')
    replace('  info->control.vif = g_vif;\n  struct ieee80211_hdr',
            '''  info->control.vif = g_vif;
  if (skb->protocol == cpu_to_be16(ETH_P_PAE)) info->flags|=IEEE80211_TX_CTL_REQ_TX_STATUS;
  struct ieee80211_hdr''')
    span('/* Once a second while connected:', '/* ---- association results ---- */',
         (glue/'Rest.inc').read_text()+(glue/'Aggregate.inc').read_text()+(glue/'Personal.inc').read_text()+
         (glue/'Rules.inc').read_text()+(glue/'He.inc').read_text()+(glue/'Join.inc').read_text()+(glue/'Sae.inc').read_text())
    span('void nw_sta_rx(struct sk_buff *skb)', '/* ---- the connection', (glue/'Receive.inc').read_text())
    replace('case NW_STA_UP: heartbeat(now);','case NW_STA_UP:')
    replace('if (C.hs_stage == 3) C.m4_done = 1;', 'if (C.hs_stage == 3 && acked) C.m4_done = 1;')
    replace('if (C.hs_stage < 3) return;', 'if (C.hs_stage != 3) return;')
    # Linux can call lx_pump while a WMI command waits for completion.
    # Station transitions, key installation and teardown are outer-loop only.
    replace('static struct delayed_work g_timer; static struct delayed_work g_scan_timer;', 'static u64 next_tick;')
    replace('lx_cancel_delayed(&g_timer);', 'next_tick=0;')
    replace('  INIT_DELAYED_WORK(&g_timer, timer_fn);','  next_tick=0;')
    assert source.count('lx_queue_delayed(&g_timer, 100);')==2
    source=source.replace('lx_queue_delayed(&g_timer, 100);','next_tick=lx_now_ms()+100;')
    replace('  if (C.state >= NW_STA_AUTH) send_queued();',
            """  if (C.state >= NW_STA_AUTH) send_queued();
  if ((next_tick && lx_now_ms()>=next_tick) || (C.state==NW_STA_KEYS&&C.m4_done)) {
    next_tick=0;timer_fn(0);
  }""")
    # Only the completion of M4 may authorize key installation. No
    # time-based assertion that the frame reached the AP.
    replace('  skb->protocol = cpu_to_be16(ETH_P_PAE);',
            '  skb->mark = k->info[0] == 3 ? 4 : 2; skb->protocol = cpu_to_be16(ETH_P_PAE);')
    span('    if (C.hs_stage == 3 && (C.m4_done', '    if (C.state == NW_STA_KEYS && now',
         """    if (C.hs_stage == 3 && C.m4_done) {install_keys();break;}
""")
    replace('connect_done(C.hs_stage ? NW_RES_BAD_KEY : NW_RES_TIMEOUT);','connect_done(NW_RES_TIMEOUT);')
    replace('  C.hs_stage = 4;', '  lx_log(6,"wifi: PTK and GTK installed");memset(C.pmk,0,sizeof C.pmk);memset(C.gtk,0,sizeof C.gtk);\n  C.hs_stage = 4;')
    replace('lx_free(kc); return r;', 'memset(kc->key,0,len);lx_free(kc); return r;')
    for key in ('C.ptk_key','C.gtk_key'):
        replace('lx_free('+key+');','memset('+key+'->key,0,32);lx_free('+key+');')
    replace('  if (notify_lost) {', '''  memset(C.pmk,0,sizeof C.pmk);memset(C.ptk,0,sizeof C.ptk);memset(C.gtk,0,sizeof C.gtk);
  if (notify_lost) {''')
    replace('  skb_put_data(skb, e, len);', '  skb->mark=1; skb_put_data(skb, e, len);')
    # One owner: send straight into ath11k from the outer dispatcher. No
    # second unbounded lifetime for a packet queued before peer teardown.
    span('struct txq_item {', '/* ---- the connection', '''unsigned nw_wifi_m4_cookie;
static unsigned peer_frames;
extern unsigned nw_wifi_data_acked,nw_wifi_data_unacked;
''')
    replace('static void tx_eth(', 'static int tx_eth(')
    replace('new_frame(len); if (!skb) return;\n  skb->mark=1;', 'new_frame(len); if (!skb) return -1;\n  skb->mark=1;')
    replace('g_ops->tx(g_hw, &ctl, skb); }\n\n/* ---- the access point', 'g_ops->tx(g_hw, &ctl, skb); return 0; }\n\n/* ---- the access point')
    span('static void send_queued(void)', '/* ---- requests from the board', '''int nw_wifi_tx(const uint8_t *eth, size_t len) {
  if (C.state != NW_STA_UP || (C.secure && !C.ptk_key) || len < 14 || len > 1514) return -1;
  return tx_eth(eth, len);
}

''')
    replace('  if (C.state >= NW_STA_AUTH) send_queued();','')
    # Never accept a delayed completion for an earlier handshake.
    replace('k->info[0] == 3 ? 4 : 2', 'k->info[0] == 3 ? nw_wifi_m4_cookie : 2')
    replace('  struct bss *best = 0;', '''  nw_wifi_m4_cookie = (nw_wifi_m4_cookie + 8u) | 4u;
  struct bss *best = 0;''')
    replace('u64 hb_at; unsigned hb_frames, hb_beacons, hb_quiet;', 'u64 peer_tsf; unsigned acked, unacked, rewound;')
    replace('C.hb_at = lx_now_ms(); C.hb_frames = nw_wifi_stats.frames; C.hb_beacons = nw_wifi_stats.beacons; C.hb_quiet = 0;',
            'C.acked = nw_wifi_data_acked; C.unacked = nw_wifi_data_unacked;')
    replace('static void beacon_miss_check(u64 now);', 'static void peer_beacon(const u8 *);\nstatic void beacon_miss_check(u64 now);')
    replace('  if (C.sta) {\n    if (C.ptk_key)', '''  next_tick=0;
  C.state=NW_STA_IDLE;
  if (notify_lost && g_ev.link_lost) g_ev.link_lost(reason);
  if (C.sta) {
    if (C.ptk_key)''')
    for peer,k in [('C.sta','C.ptk_key'),('0','C.gtk_key')]:
        cmd='g_ops->set_key(g_hw, DISABLE_KEY, g_vif, '+peer+', '+k+')'
        replace(cmd+';', 'if ('+cmd+') { lx_plat->halt(); return; }')
    replace('C.sta_state - 1)) break;', 'C.sta_state - 1)) { lx_plat->halt(); return; }')
    replace('  if (notify_lost) { C.state = NW_STA_IDLE; if (g_ev.link_lost) g_ev.link_lost(reason); } }',
        '''  memset(g_vif->cfg.ssid,0,sizeof g_vif->cfg.ssid); g_vif->cfg.ssid_len=0;
  memset(g_vif->cfg.ap_addr,0,sizeof g_vif->cfg.ap_addr);
  u16 seq=C.seq;
  memset(&C,0,sizeof C); C.state=NW_STA_IDLE; C.seq=seq;
}''')
    span("/* The firmware's beacon miss", 'void nw_sta_ready(', (glue/'Link.inc').read_text())
    # Key renewal, see Personal.inc: a slot for each group key index, the next
    # pairwise key beside the one in use until message 4 is acknowledged, and
    # the PMK only while a new handshake is allowed to need it.
    replace('struct ieee80211_key_conf *ptk_key, *gtk_key;', 'struct ieee80211_key_conf *ptk_key, *gtk_key[4]; u8 next_ptk[48]; int pmk_kept; u64 group_hold;')
    replace('  if (pairwise) { C.ptk_key = kc; } else { C.gtk_key = kc; }', '''  struct ieee80211_key_conf **slot = pairwise ? &C.ptk_key : &C.gtk_key[idx], *old = *slot;
  *slot = kc; if (old) { memset(old->key,0,32); lx_free(old); }''')
    replace('    if (C.gtk_key) { if (g_ops->set_key(g_hw, DISABLE_KEY, g_vif, 0, C.gtk_key)) { lx_plat->halt(); return; } memset(C.gtk_key->key,0,32);lx_free(C.gtk_key); C.gtk_key = 0; }',
            '    for (int i = 1; i < 4; i++) if (C.gtk_key[i]) { if (g_ops->set_key(g_hw, DISABLE_KEY, g_vif, 0, C.gtk_key[i])) { lx_plat->halt(); return; } memset(C.gtk_key[i]->key,0,32);lx_free(C.gtk_key[i]); C.gtk_key[i] = 0; }')
    replace('data, 76, C.ptk, 384)', 'data, 76, C.state == NW_STA_UP ? C.next_ptk : C.ptk, 384)')
    replace('static void sign(struct eapol_key *k,', 'static void sign(const u8 *kck, struct eapol_key *k,')
    replace('nw_hmac_sha1(C.ptk, 16, (const u8 *)k, total, h)', 'nw_hmac_sha1(kck, 16, (const u8 *)k, total, h)')
    replace('memset(C.pmk,0,sizeof C.pmk);memset(C.gtk,0,sizeof C.gtk);\n', 'C.pmk_kept=!!(nw_wifi_rekey&2);if(!C.pmk_kept)memset(C.pmk,0,sizeof C.pmk);memset(C.gtk,0,sizeof C.gtk);\n')
    replace('static u64 next_tick;', 'static u64 next_tick;\nextern unsigned nw_wifi_rekey, nw_wifi_rekey_test;')
    replace('skb->mark = k->info[0] == 3 ? nw_wifi_m4_cookie : 2;', 'skb->mark = k->info[0] == 3 ? nw_wifi_m4_cookie : 2;\n  if (total != sizeof *k || k->info[1] != 10) skb->mark = 2;')
    # On a live link these frames are encrypted like data. The radio does that by
    # itself once it has the key; mac80211 marks them the same way.
    replace('IEEE80211_STYPE_QOS_DATA | IEEE80211_FCTL_TODS);\n  memcpy(h->addr1, C.ap.bssid, 6); memcpy(h->addr2, g_vif->addr, 6); memcpy(h->addr3, C.ap.bssid, 6); h->seq_ctrl = cpu_to_le16(C.seq++ << 4);\n  /* like',
            'IEEE80211_STYPE_QOS_DATA | IEEE80211_FCTL_TODS | (C.state == NW_STA_UP ? IEEE80211_FCTL_PROTECTED : 0));\n  memcpy(h->addr1, C.ap.bssid, 6); memcpy(h->addr2, g_vif->addr, 6); memcpy(h->addr3, C.ap.bssid, 6); h->seq_ctrl = cpu_to_le16(C.seq++ << 4);\n  /* like')
    replace('case NW_STA_UP: beacon_miss_check(now);', 'case NW_STA_UP: pairwise_tick(now); if (C.state == NW_STA_UP) beacon_miss_check(now);')
    replace('(C.state==NW_STA_KEYS&&C.m4_done)', '(C.hs_stage==3&&C.m4_done)')
    replace('  if ((next_tick && lx_now_ms()>=next_tick)', '''  unsigned test = __atomic_exchange_n(&nw_wifi_rekey_test, 0u, __ATOMIC_ACQ_REL);
  if (test) rekey_test(test);
  if ((next_tick && lx_now_ms()>=next_tick)''')
    replace('  next_tick=lx_now_ms()+100; }', '  if (C.state>=NW_STA_AUTH) next_tick=lx_now_ms()+100; }')
    replace('  if (res != NW_RES_OK) { teardown', '  if (res == NW_RES_OK) next_tick=lx_now_ms()+100;\n  if (res != NW_RES_OK) { teardown')
    # Received aggregates, see Aggregate.inc: what was agreed for each traffic
    # class lives as long as the association.
    replace('int rsn_ok; u16 aid;', 'int rsn_ok; u16 aid; struct { u8 on, token; u16 size, timeout; } ba[8];')
    replace('  (void)fc; }', '''  if (C.state >= NW_STA_KEYS && ieee80211_is_action(m->frame_control) && !ieee80211_has_protected(m->frame_control))
    on_action(skb->data + 24, skb->len - 24);
  (void)fc; }''')
    # As mac80211: the windows close before the keys and the station go.
    replace('  if (C.sta) {\n    if (C.ptk_key)', '  if (C.sta) {\n    ba_stop_all(0);\n    if (C.ptk_key)')
    replace('case NW_STA_UP: pairwise_tick(now);', 'case NW_STA_UP: rest_tick(); ba_tick(); pairwise_tick(now);')
    replace('  build_cap_ies(band);', '  build_cap_ies(band); note_ap();')
    # What the access point asks of its stations, see Rules.inc.
    replace('  sta->wme = true;', '  sta->wme = C.kinds = !(nw_wifi_fix & 32) || has_kinds();')
    replace('  skb_put_data(skb,wmm,sizeof wmm);', '  if (C.kinds) skb_put_data(skb,wmm,sizeof wmm);')
    replace('skb_put_data(skb, e, len); skb->protocol', 'skb_put_data(skb, e, len); skb->priority = number_of(); skb->protocol')
    replace(' g_vif->bss_conf.use_short_slot = true;', ' g_vif->bss_conf.use_short_slot = true; const u64 asked = nw_wifi_fix & 32 ? rules_join() : BSS_CHANGED_ERP_SLOT;')
    replace('BSS_CHANGED_BEACON_INT | BSS_CHANGED_ERP_SLOT);', 'BSS_CHANGED_BEACON_INT | asked);')
    replace(' | WLAN_CAPABILITY_SHORT_SLOT_TIME;', ' | WLAN_CAPABILITY_SHORT_SLOT_TIME | (C.ap.freq < 4900 ? WLAN_CAPABILITY_SHORT_PREAMBLE : 0);')
    # Wi-Fi 6, see He.inc.
    replace('  if (g_vht_ie_len) skb_put_data(skb, g_vht_ie, g_vht_ie_len);', '  if (g_vht_ie_len) skb_put_data(skb, g_vht_ie, g_vht_ie_len);\n  he_say(skb);')
    replace('  { int own_nss = 0;', '  { const int he_streams = he_peer(sta); if (he_streams > nss) nss = he_streams; }\n  { int own_nss = 0;')
    replace('build_cap_ies(band); note_ap();', 'build_cap_ies(band); note_ap(); he_begin();')
    replace('    if (set_sta_state(IEEE80211_STA_ASSOC)) {', '    const u64 fast = he_join(skb->data + 30, skb->len - 30);\n    if (set_sta_state(IEEE80211_STA_ASSOC)) {')
    replace('BSS_CHANGED_BEACON_INT | asked);', 'BSS_CHANGED_BEACON_INT | asked | fast);')
    # Joins and leaves as Linux does them, see Join.inc.
    replace('static void tx_frame(struct sk_buff *skb);','static void tx_frame(struct sk_buff *skb);\nextern unsigned nw_wifi_fix;\nstatic u8 number_of(void); static void he_say(struct sk_buff *); static int he_peer(struct ieee80211_sta *); static bool has_kinds(void); static void rules_begin(void); static u64 rules_join(void);\nstatic u32 home_channel(u32, const u8 *, unsigned);\nextern void PongWifiRandom(void *, size_t);')
    replace('int rsn_ok; u16 aid;', 'int rsn_ok, gone; bool kinds; u16 aid;')
    replace('  b.freq = st->freq; b.signal', """  b.freq = home_channel(st->freq, ie, len); if (!b.freq) return;
  b.signal""")
    # cfg80211: the strength of a beacon heard beside its channel says nothing about the channel.
    hidden = '  /* a probe response carries the name even when the beacon hides it: keep a name once known */\n'
    replace(hidden, '  if (b.freq != st->freq && g_bss[at].freq == b.freq && !memcmp(g_bss[at].bssid, b.bssid, 6)) b.signal = g_bss[at].signal;\n' + hidden)
    replace('    if (g_join.has_bssid && memcmp(b->bssid, g_join.bssid, 6)) continue;',
            '    if (nw_wifi_band ? other_band(b->freq) : g_join.has_bssid && memcmp(b->bssid, g_join.bssid, 6)) continue;')
    replace('  nw_wifi_bss_set(C.ap.bssid, chan_for(C.ap.freq), C.ap.ie, C.ap.ie_len);', '  ghost();\n  nw_wifi_bss_set(C.ap.bssid, chan_for(C.ap.freq), C.ap.ie, C.ap.ie_len);')
    replace('  C.chanctx_up = 1;\n  r = add_station();', '  C.chanctx_up = 1;\n  tell_rates(); rules_begin(); join_begins();\n  r = add_station();')
    a = source.index('    g_vif->bss_conf.basic_rates = 0; for (int i = 0;')
    b = source.index('    g_vif->bss_conf.assoc_capability', a)
    source = source[:a] + '    g_vif->bss_conf.basic_rates = basic_rates();\n' + source[b:]
    replace('  C.result = res; next_tick=0;', '  join_ends(res); C.result = res; next_tick=0;')
    replace('    u16 reason = le16_to_cpu(m->u.deauth.reason_code);', '    C.gone = 1; u16 reason = le16_to_cpu(m->u.deauth.reason_code);')
    replace('  if (C.sta) {\n    ba_stop_all(0);', '  if (C.sta) {\n    rest_set(0); goodbye();\n    ba_stop_all(0);')
    down = '    if (g_vif->cfg.assoc) { g_vif->cfg.assoc = false; g_vif->cfg.aid = 0; g_ops->vif_cfg_changed(g_hw, g_vif, BSS_CHANGED_ASSOC); }\n'
    replace(down, down.replace('if (g_vif', 'if (!(nw_wifi_fix & 8) && g_vif'))
    replace('    nw_wifi_sta_set(0); lx_free(C.sta); C.sta = 0; }\n  if (C.ctx)', '    nw_wifi_sta_set(0); lx_free(C.sta); C.sta = 0;\n' + down + '  }\n  if (C.ctx)')
    replace('    lx_log(4, "wifi: peer silent after loss indication");', '    C.gone = 1; lx_log(4, "wifi: peer silent after loss indication");')
    for kind in ('AUTH', 'ASSOC_REQ'):
        replace('mgmt_header(skb, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_' + kind + ');', 'mgmt_header(skb, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_' + kind + '); skb->mark = 5;')
    # WPA3-Personal, see Sae.inc. Of a beacon only the beginning is kept: the second RSN element comes behind much else and is taken from the whole.
    replace('struct bss { u8 bssid[6];', (glue.parent/'Sae.h').read_text().replace('#pragma once\n', '') + 'struct bss { u8 rsnxe[18]; u8 bssid[6];')
    replace('  b.seen = lx_now_ms(); b.ie_len = len;', """  const struct element *more = cfg80211_find_elem_match(WLAN_EID_RSNX, ie, skb->len - hdr, 0, 0, 0);
  if (more && more->datalen + 2 <= sizeof b.rsnxe) memcpy(b.rsnxe, more, more->datalen + 2);
  b.seen = lx_now_ms(); b.ie_len = len;""")
    replace('int rsn_ok, gone;', """int rsn_ok, gone;
  struct { int on, h2e, confirm, tokens, comebacks; unsigned unacked; u64 wait, room[SaeWords]; } sae;
  struct { int on; u64 pn; u8 key[16]; } igtk[2]; u64 robust_sent, robust_heard;
  struct { u64 begun, last; unsigned asked, reason; u16 first; } query;""")
    replace('static void tx_frame(struct sk_buff *skb);\n', """static void tx_frame(struct sk_buff *skb);
static void sae_send(void); static struct ieee80211_key_conf *robust_out(struct sk_buff *); static void take_igtk(const u8 *); static void sa_heard(const u8 *, unsigned);
""")
    replace('enum { OwnRsn = 22 };\nstatic void own_rsn(u8 *out) {', """enum { OwnRsn = 22, OwnSae = 28, OwnMost = OwnSae + 3 };
static unsigned own_rsn(u8 *out) {
  static const u8 sae[OwnSae] = { WLAN_EID_RSN, 26, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 8, 0xc0, 0, 0, 0, 0x00, 0x0f, 0xac, 6 };
  if (C.sae.on) { memcpy(out, sae, sizeof sae); return sizeof sae; }""")
    replace('  memcpy(out, rsn, sizeof rsn); if (group_tkip()) out[7] = 2; }', """  memcpy(out, rsn, sizeof rsn); if (group_tkip()) out[7] = 2; return sizeof rsn; }
static unsigned own_rsnxe(u8 *out) { if (!C.sae.h2e) return 0; memcpy(out, "\\xf4\\x01\\x20", 3); return 3; }   /* the hashed point was used */
/* The low bits of a handshake message name its MIC: 2 is HMAC-SHA1. With SAE it is 0, the one that belongs to SAE. */
static unsigned key_info(unsigned wpa2) { return C.sae.on ? wpa2 & ~7u : wpa2; }""")
    replace('  if (C.secure) own_rsn(skb_put(skb, OwnRsn));\n', '  u8 own[OwnMost]; if (C.secure) skb_put_data(skb, own, own_rsn(own));\n')
    replace('  he_say(skb);', '  he_say(skb);\n  skb_put_data(skb, own, own_rsnxe(own));')
    replace('static void send_auth(void) {\n', 'static void send_auth(void) {\n  if (C.sae.on) { sae_send(); return; }\n')
    replace('  sta->wme = C.kinds =', '  sta->mfp = C.sae.on;\n  sta->wme = C.kinds =')
    replace("  info->control.vif = g_vif;\n  if (skb->protocol", "  info->control.vif = g_vif; info->control.hw_key = robust_out(skb);\n  if (skb->protocol")
    replace('  u8 data[76]; const u8 *a = g_vif->addr, *b = C.ap.bssid;', """  if (C.sae.on) { nw_sae_ptk(C.pmk, C.ap.bssid, g_vif->addr, C.anonce, C.snonce, C.state == NW_STA_UP ? C.next_ptk : C.ptk); C.ptk_ready = 1; return; }
  u8 data[76]; const u8 *a = g_vif->addr, *b = C.ap.bssid;""")
    replace('k->info[1] != 10)', 'k->info[1] != (u8)key_info(10))')
    replace('static void sign(const u8 *kck,', """static int mic_of(const u8 *kck, const u8 *p, unsigned n, u8 mac[20]) {
  if (C.sae.on) return nw_aes_cmac(kck, 0, 0, p, n, mac);
  nw_hmac_sha1(kck, 16, p, n, mac); return 0; }
static void sign(const u8 *kck,""")
    replace('  u8 h[20]; memset(k->mic, 0, 16); nw_hmac_sha1(kck, 16, (const u8 *)k, total, h);', '  u8 h[20] = { 0 }; memset(k->mic, 0, 16); mic_of(kck, (const u8 *)k, total, h);')
    replace('  *slot = kc; if (old)', '  if (pairwise) C.robust_sent = C.robust_heard = 0;\n  *slot = kc; if (old)')
    replace('  if (C.state == NW_STA_AUTH && ieee80211_is_auth(m->frame_control) &&', """  if (C.sae.on && C.state == NW_STA_AUTH && ieee80211_is_auth(m->frame_control)) { sae_heard(skb); return; }
  if (C.state == NW_STA_AUTH && ieee80211_is_auth(m->frame_control) &&""")
    replace('    if (status) { lx_log(4, "wifi: association refused: %u", status);', '    if (status && sae_comeback(skb, status)) return;\n    if (status) { lx_log(4, "wifi: association refused: %u", status);')
    replace('  case NW_STA_AUTH: if (now', '  case NW_STA_AUTH: if (C.sae.on) { sae_tick(now); break; } if (now')
    replace('case NW_STA_ASSOC: if (now - C.last_tx >= STEP_TIMEOUT_MS) {', 'case NW_STA_ASSOC: if (now - C.last_tx >= (C.sae.wait ? C.sae.wait : STEP_TIMEOUT_MS)) { C.sae.wait = 0;')
    replace('if (C.state == NW_STA_UP) beacon_miss_check(now); break;', 'if (C.state == NW_STA_UP) sa_tick(now); if (C.state == NW_STA_UP) beacon_miss_check(now); break;')
    a = source.index('    if (!best || (rsn_check('); b = source.index(' best=b; }', a)
    source = source[:a] + '    if (!best || worth(b) > worth(best) || (worth(b) == worth(best) && b->signal > best->signal))' + source[b:]
    replace('    if (rsn_check(rsn)) { lx_log(4, "wifi: network security', '    C.sae.on = rsn_check(rsn) != 0;\n    if (!worth(&C.ap)) { lx_log(4, "wifi: network security')
    # The point is made from the password, so while there is one, and from the address that is really asked.
    replace('  ghost();\n', '  ghost();\n  if (C.sae.on && !sae_begin()) { connect_done(NW_RES_FAILED); return; }\n')
    # In case the scan request itself cannot be allocated, complete it
    # as a failed scan, rather than killing the worker at its deadline.
    replace('if (!rq) return;', 'if (!rq) { nw_wifi_stats.last_err=-ENOMEM; if(g_ev.scan_done)g_ev.scan_done(); return; }')
    # A derived PMK is a separate internal entry. A 32 byte passphrase
    # still follows the normal derivation path. No text/hex aliasing.
    replace('struct join_request { int kind;', 'struct join_request { int raw_pmk; int kind;')
    replace('    nw_pbkdf2_sha1(g_join.pass,', '    if (C.sae.on) { }   /* SAE makes the key itself */\n    else if (g_join.raw_pmk) memcpy(C.pmk,g_join.pass,32);\n    else nw_pbkdf2_sha1(g_join.pass,')
    replace('int nw_wifi_connect(const uint8_t *ssid, size_t len, const uint8_t *bssid, const char *pass, size_t plen) {',
            'static int station_queue(const uint8_t *ssid, size_t len, const uint8_t *bssid, const char *pass, size_t plen,int raw) {')
    replace('g_req.kind = REQ_CONNECT;', 'g_req.kind = REQ_CONNECT; g_req.raw_pmk=raw==1;')
    replace('void nw_wifi_disconnect(void) {', """int nw_wifi_connect(const uint8_t *s,size_t n,const uint8_t *b,const char *pass,size_t len){
  return station_queue(s,n,b,pass,len,0);
}
int nw_wifi_connect_pmk(const uint8_t *s,size_t n,const uint8_t *b,const uint8_t *pmk){
  return station_queue(s,n,b,(const char *)pmk,32,1);
}
/* A network without a password, and only one that says so itself: never instead of a protected one of the same name. */
int nw_wifi_connect_open(const uint8_t *s,size_t n,const uint8_t *b){
  return station_queue(s,n,b,NULL,0,2);
}
void nw_wifi_disconnect(void) {""")
    replace('  memset(&request, 0, sizeof request);',
            '  { volatile u8 *p=(volatile u8 *)&request; for (size_t i=0;i<sizeof request;i++) p[i]=0; }')
    replace('  g_bss[at] = b;', """  if (C.state == NW_STA_UP && C.ap.freq == b.freq &&
      !memcmp(C.ap.bssid,b.bssid,6) && b.signal<0) C.ap.signal=b.signal;
  g_bss[at] = b;""")
    source += """
/* Dispatcher-only snapshots. Do not touch Linux from Apple80211 threads. */
unsigned nw_wifi_channels(uint16_t *mhz,unsigned limit) {
  unsigned n=0;
  if(!g_hw || !g_hw->wiphy)return 0;
  for(int band=0;band<NUM_NL80211_BANDS;band++){
    struct ieee80211_supported_band *sb=g_hw->wiphy->bands[band];
    if(!sb || (band!=NL80211_BAND_2GHZ && band!=NL80211_BAND_5GHZ))continue;
    for(int i=0;i<sb->n_channels && n<limit;i++)
      if(!(sb->channels[i].flags&IEEE80211_CHAN_DISABLED))
        mhz[n++]=sb->channels[i].center_freq;
  }
  return n;
}
void nw_wifi_current(struct nw_bss_info *o) {
  memset(o,0,sizeof *o);
  if(C.state!=NW_STA_UP)return;
  memcpy(o->bssid,C.ap.bssid,6); memcpy(o->ssid,C.ssid,C.ssid_len);o->ssid_len=C.ssid_len;
  o->freq_mhz=C.ap.freq; o->signal_dbm=C.ap.signal; o->caps=C.ap.caps;
  o->beacon_int=C.ap.interval; o->ie_len=C.ap.ie_len; memcpy(o->ie,C.ap.ie,C.ap.ie_len);
}
"""
    return source
