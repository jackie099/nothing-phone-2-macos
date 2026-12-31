"""station.py OUT NW_STA.C: the station and the dispatcher as the build of the driver makes them, and the made-up access point of rekey_test.c
with what the tests of aggregates (harness.inc), of joins (join.inc) and of WPA3 (sae.inc) add to it."""
import runpy, sys
from pathlib import Path
out, src = sys.argv[1:]
rekey = Path(__file__).resolve().parent / 'rekey_test.c'
s = runpy.run_path(out + '/wifi/scripts/pong_wifi_station.py')['adapt'](open(src).read())
s = runpy.run_path(out + '/wifi/scripts/pong_wifi_awdl.py')['station'](s)
# The check of the finished image looks for these lines too, but only after the whole kernel is built.
for line in ('if (g_join.raw_pmk) memcpy(C.pmk,g_join.pass,32);', 'else nw_pbkdf2_sha1(g_join.pass,', 'C.hs_stage == 3 && C.m4_done', 'skb->mark = k->info[0] == 3 ? nw_wifi_m4_cookie : 2'):
    assert line in s, line
a = s.index('static void make_nonce(u8 *out) {'); b = s.index('static void derive_ptk(void)', a)
open(out + '/nw_sta_pong.c', 'w').write(s[:a] + 'extern void PongWifiRandom(void *, size_t);\nstatic void make_nonce(u8 *out) { PongWifiRandom(out, 32); }\n' + s[b:])
base = open(rekey).read(); base = base[:base.index('static void off(void) {')]
def harness(name, changes):
    h = base
    for old, new in changes:
        assert h.count(old) == 1, old; h = h.replace(old, new)
    open(out + '/' + name, 'w').write(h)
room = [('st->freq = 2437', 'st->freq = g_freq'), ('u8 b[200] = { 0 }; unsigned n = 12;', 'u8 b[400] = { 0 }; unsigned n = 12;'), ('struct sk_buff *skb = alloc_skb(400, 0); struct ieee80211_mgmt', 'struct sk_buff *skb = alloc_skb(800, 0); struct ieee80211_mgmt'),
        ('memcpy(b + n, RSN, 22); n += 22;\n', 'memcpy(b + n, RSN, 22); n += 22; n += extra(b + n);\n')]
harness('harness.inc', room + [('.set_key = op_setkey,', '.set_key = op_setkey, .ampdu_action = op_ampdu,'),
        ('  if (ieee80211_is_auth(h->frame_control))', '  if (ieee80211_is_action(h->frame_control)) on_air(skb);\n  else if (ieee80211_is_auth(h->frame_control))')])
harness('join.inc', room + [('mgmt(IEEE80211_STYPE_ASSOC_RESP, "\\x11\\x04\\0\\0\\x01\\xc0", 6);', '{ u8 b[80]; mgmt(IEEE80211_STYPE_ASSOC_RESP, b, answer(b)); }'), ('b[10] = 0x11; b[11] = 4;', 'b[10] = (plain & 1 ? 1 : 0x11) | more; b[11] = more ? more >> 8 : 4;'), ('memcpy(b + n, RSN, 22); n += 22;', 'if (!(plain % 3)) { memcpy(b + n, RSN, 22); n += 22; }'),
        ('CHECK(e && !memcmp(e, RSN, 22), "the ciphers we ask for");', 'CHECK(plain ? !e && !(skb->data[24] & 0x10) : e && !memcmp(e, RSN, 22) && skb->data[24] & 0x10, "the ciphers we ask for");'),
        ('.sta_state = (void *)op_zero, .link_info_changed = (void *)op_none', '.sta_state = (void *)op_sta, .link_info_changed = (void *)op_info, .conf_tx = (void *)op_rules'), ('.vif_cfg_changed = (void *)op_none, .set_key = op_setkey,', '.vif_cfg_changed = (void *)op_cfg, .set_key = op_setkey, .flush = (void *)op_flush,'),
        ('  if (ieee80211_is_auth(h->frame_control))', '  if (silent(h, skb)) ;\n  else if (ieee80211_is_auth(h->frame_control))'),
        ('static void p_log(int l, const char *s) {', 'static void p_log(int l, const char *s) { if (l < 5) heard_line(s);'),
        ('  if (cmd != SET_KEY) {', '  { extern void key_call(int); key_call(cmd == SET_KEY && !i ? 1 : cmd == SET_KEY ? 0 : 2); }\n  if (cmd != SET_KEY) {')])
harness('sae.inc', [room[0], ('u8 b[200] = { 0 }; unsigned n = 12;', 'u8 b[900] = { 0 }; unsigned n = 12;'), ('struct sk_buff *skb = alloc_skb(400, 0); struct ieee80211_mgmt', 'struct sk_buff *skb = alloc_skb(1200, 0); struct ieee80211_mgmt'),
        ('memcpy(b + n, RSN, 22); n += 22;\n', 'n += wears(b + n);\n'), ('memcpy(m->sa, AP, 6); memcpy(m->bssid, AP, 6);', 'memcpy(m->sa, HERE, 6); memcpy(m->bssid, HERE, 6);'),
        ('void PongWifiRandom(void *p, size_t n) { arc4random_buf(p, n); }', 'static int counted; void PongWifiRandom(void *p, size_t n) { arc4random_buf(p, n); if (counted) for (size_t i = 0; i < n; i++) ((u8 *)p)[i] = 0x70 + i; }'),
        ('static void p_log(int l, const char *s) {', 'static void p_log(int l, const char *s) { if (l < 5) heard_line(s);'),
        ('.set_key = op_setkey,', '.set_key = op_setkey, .ampdu_action = (void *)op_zero, .flush = (void *)op_none,'),
        ('  if (ieee80211_is_auth(h->frame_control))', '  if (on_air(h, skb)) ;\n  else if (ieee80211_is_auth(h->frame_control))')])
driver = runpy.run_path(out + '/wifi/scripts/build-pong-ath11k.py')
open(out + '/lx_rt_pong.c', 'w').write(driver['dispatcher'](open(src.replace('src/nw_sta.c', 'shim/src/lx_rt.c')).read()))
g = open(out + '/wifi/drivers/PongWifi/ath11k/PongAth11k.c').read(); a = g.index('/* As Linux: ten messages of a kind'); open(out + '/limit.inc', 'w').write(g[a:g.index('static void says(', a)])
# For second_life.c: a life can be broken off at every look at the clock.
t = open(out + '/join.inc').read(); a = 'static u64 p_now(void) { return g_ms; }'
assert t.count(a) == 1; open(out + '/clocked.inc', 'w').write(t.replace(a, 'static u64 p_now(void) { clock_read(); return g_ms; }'))
