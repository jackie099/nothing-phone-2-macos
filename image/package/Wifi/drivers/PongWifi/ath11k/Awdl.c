// SPDX-License-Identifier: BSD-2-Clause-Patent
/* AWDL beside the station, on ath11k: UniXNU's nw_awdl_bridge.c decides, this file does it. The second interface is a P2P_DEVICE,
 * as on ath12k: WCN6855's entry in core.c allows it beside the station. It is never on a channel of its own. The firmware takes the
 * radio there for some milliseconds as a scan of one channel, and home again. */
#include "lx_pci.h"
#include "nw_mac80211.h"
#include "nw_p2p_awdl.h"
#include "nw_awdl_bridge.h"
#include <net/mac80211.h>
#include "core.h"
#include "mac.h"
#define PONG_AWDL_RADIO
#include "AwdlRadio.h"

unsigned nw_sta_air(unsigned *mhz, unsigned *frames);
extern unsigned pong_awdl_ways[4], pong_awdl_decaps[4], nw_wifi_data_acked, nw_wifi_data_unacked;
int nw_wifi_may_say(const void *);

static int begun;
static struct ieee80211_vif *second;
static struct wireless_dev second_dev;
static struct nw_vdev_table vdevs;
static struct nw_roc_engine visits;
static struct nw_sta_coex_state station;
static u32 numbers[AwdlNumbers];
static u16 sequence;
static u64 cookies;

static struct ath11k *radio(void) { struct ieee80211_hw *hw = nw_wifi_hw(); return hw ? hw->priv : NULL; }

struct nw_vdev_table *nw_mainline_p2p_vdevs(void) { return &vdevs; }
struct nw_roc_engine *nw_mainline_p2p_roc(void) { return &visits; }
void nw_mainline_p2p_coex_get(struct nw_sta_coex_state *out) { *out = station; }
struct pong_awdl_station *nw_cfg80211_primary(void)
{
	static typeof(*((struct pong_awdl_radio *)0)->ops) all;
	static struct pong_awdl_radio one;
	static typeof(*((struct pong_awdl_station *)0)->ieee80211_ptr) dev;
	static struct pong_awdl_station primary;
	struct ieee80211_hw *hw = nw_wifi_hw();

	if (!hw) return NULL;
	all.add_virtual_intf = all.start_p2p_device = all.del_virtual_intf = all.remain_on_channel = all.cancel_remain_on_channel = all.mgmt_tx = true;
	one.ops = &all; one.wiphy.interface_modes = hw->wiphy->interface_modes;
	dev.wiphy = &one; primary.ieee80211_ptr = &dev;
	return &primary;
}

/* The bridge names addresses, countries and services in some messages. Only those with nothing but numbers pass. */
void pong_awdl_log(int level, const char *format, ...)
{
	for (const char *c = format; *c; c++) {
		if (*c != '%') continue;
		do c++; while (*c == 'l' || *c == 'z');
		if (*c != 'u' && *c != 'd' && *c != 'x' && *c != '%') return;
	}
	if (!nw_wifi_may_say(format)) return;
	char line[256];
	va_list args;
	va_start(args, format); vsnprintf(line, sizeof(line), format, args); va_end(args);
	lx_log(level, "%s", line);
}

/* ---- The rules of the country, as the firmware reported them. The shared shim does not carry them over to the channels' flags. ---- */
static struct ieee80211_regdomain *rules(void)
{
	struct ath11k *ar = radio();

	if (!ar) return NULL;
	return ar->ab->new_regd[ar->pdev_idx] ?: ar->ab->default_regd[ar->pdev_idx];
}
extern unsigned nw_wifi_country_seen;
static u32 letters(const char *c) { return (u32)(u8)c[0] << 8 | (u8)c[1]; }
static void count_country(const struct ath11k *ar)
{
	const struct ieee80211_regdomain *first = ar->ab->default_regd[ar->pdev_idx], *now = ar->ab->new_regd[ar->pdev_idx];

	numbers[AwdlFirstCountry] = first ? letters(first->alpha2) : 0;
	numbers[AwdlCountry] = now ? letters(now->alpha2) : 0;
	numbers[AwdlHeardCountry] = letters((const char *)&ar->ab->new_alpha2);
	numbers[AwdlCountrySeen] = nw_wifi_country_seen;
	numbers[AwdlCountryScan] = (u32)ar->state_11d << 8 | (ar->vdev_id_11d_scan != ATH11K_11D_INVALID_VDEV_ID) |
		(u32)test_bit(WMI_TLV_SERVICE_11D_OFFLOAD, ar->ab->wmi_ab.svc_map) << 1 |
		(u32)test_bit(WMI_TLV_SERVICE_SUPPORT_11D_FOR_HOST_SCAN, ar->ab->wmi_ab.svc_map) << 2;
}
static bool within_rules(u32 mhz, u32 unwanted)
{
	const struct ieee80211_regdomain *all = rules();
	const u32 low = MHZ_TO_KHZ(mhz - 10), high = MHZ_TO_KHZ(mhz + 10);

	for (u32 i = 0; all && i < all->n_reg_rules; i++) {
		const struct ieee80211_reg_rule *r = &all->reg_rules[i];
		if (r->freq_range.start_freq_khz <= low && r->freq_range.end_freq_khz >= high) return !(r->flags & unwanted);
	}
	return false;
}
int nw_wifi_awdl_allowed(unsigned mhz) { return within_rules(mhz, NL80211_RRF_DFS | NL80211_RRF_NO_IR); }
void nw_wifi_awdl_country(char out[3])
{
	const struct ieee80211_regdomain *all = rules();
	const bool known = all && all->alpha2[0] >= 'A' && all->alpha2[0] <= 'Z';

	out[0] = known ? all->alpha2[0] : 'X'; out[1] = known ? all->alpha2[1] : 'X'; out[2] = 0;
}
struct ieee80211_channel *pong_awdl_channel(u32 mhz)
{
	struct ieee80211_channel *channel = ieee80211_get_channel(nw_wifi_hw()->wiphy, mhz);

	/* Even for listening: a visit there is of no use without an answer, and the bridge announces the channels it visits. */
	if (channel && !(channel->flags & IEEE80211_CHAN_DISABLED) && nw_wifi_awdl_allowed(mhz)) return channel;
	numbers[AwdlNotAllowed]++;
	return NULL;
}

/* ---- The second interface ---- */
struct wireless_dev *pong_awdl_add(const u8 *address)
{
	struct ieee80211_hw *hw = nw_wifi_hw();
	int error;

	if (second) return ERR_PTR(-EBUSY);
	second = lx_alloc(sizeof(*second) + hw->vif_data_size + 64, 1);
	if (!second) return ERR_PTR(-ENOMEM);
	second->type = NL80211_IFTYPE_P2P_DEVICE;
	second->bss_conf.vif = second; second->link_conf[0] = &second->bss_conf;
	memcpy(second->addr, address, ETH_ALEN); memcpy(second->bss_conf.addr, address, ETH_ALEN);
	second->addr_valid = true;
	second->bss_conf.bssid = second->bss_conf.addr;
	second->cab_queue = IEEE80211_INVAL_HW_QUEUE;
	for (int i = 0; i < IEEE80211_NUM_ACS; i++) second->hw_queue[i] = IEEE80211_INVAL_HW_QUEUE;
	error = nw_wifi_ops()->add_interface(hw, second);
	if (error) { lx_free(second); second = NULL; return ERR_PTR(error); }
	nw_wifi_vif_add(second);
	memset(&second_dev, 0, sizeof(second_dev));
	second_dev.iftype = NL80211_IFTYPE_P2P_DEVICE;
	memcpy(second_dev.address, address, ETH_ALEN);
	return &second_dev;
}
void pong_awdl_remove(void)
{
	if (!second) return;
	pong_awdl_flush();
	nw_wifi_ops()->remove_interface(nw_wifi_hw(), second);
	nw_wifi_vif_del(second);
	lx_free(second); second = NULL;
}
int pong_awdl_listen(struct ieee80211_channel *channel, unsigned ms, u64 *cookie)
{
	static u64 again;
	int error;

	if (!second) return -ENODEV;
	if (lx_now_ms() < again) return -EBUSY;
	error = nw_wifi_ops()->remain_on_channel(nw_wifi_hw(), second, channel, ms, IEEE80211_ROC_TYPE_NORMAL);
	numbers[error ? AwdlVisitErrors : AwdlVisits]++;
	/* A radio that refuses would be asked again in every turn, and one that is silent holds up the worker for 300 ms each time. */
	if (error) again = lx_now_ms() + 500;
	else *cookie = ++cookies;
	return error;
}
int pong_awdl_leave(void)
{
	struct ath11k *ar = radio();

	if (!second || !ar || !ar->scan.is_roc || ar->scan.state == ATH11K_SCAN_IDLE) return -ENOENT;
	return nw_wifi_ops()->cancel_remain_on_channel(nw_wifi_hw(), second);
}
int pong_awdl_send(const struct cfg80211_mgmt_tx_params *what, u64 *cookie)
{
	struct ath11k *ar = radio();
	struct ieee80211_tx_control control = {};
	struct ieee80211_tx_info *info;
	struct sk_buff *skb;

	if (!second || !ar) return -ENODEV;
	if (!nw_wifi_awdl_allowed(what->chan->center_freq)) { numbers[AwdlNotAllowed]++; return -EINVAL; }
	if (READ_ONCE(pong_awdl) == 2) { numbers[AwdlHeld]++; return -EPERM; }
	/* The firmware sends on the channel of the visit. When that is over the frame would wait, or go out somewhere else. */
	if (!ar->scan.is_roc || ar->scan.state != ATH11K_SCAN_RUNNING || ar->scan.roc_freq != what->chan->center_freq) { numbers[AwdlLate]++; return -EAGAIN; }
	skb = alloc_skb(what->len + 64, GFP_KERNEL);
	if (!skb) { numbers[AwdlSendErrors]++; return -ENOMEM; }
	skb_reserve(skb, 32);
	skb_put_data(skb, what->buf, what->len);
	((struct ieee80211_hdr *)skb->data)->seq_ctrl = cpu_to_le16(sequence += 0x10);
	skb->mark = 6;      /* not one of the station's frames, for nw_sta_eapol_status() */
	info = IEEE80211_SKB_CB(skb);
	memset(info, 0, sizeof(*info));
	info->control.vif = second;
	info->band = what->chan->band;
	info->flags = IEEE80211_TX_CTL_TX_OFFCHAN | IEEE80211_TX_CTL_NO_CCK_RATE | IEEE80211_TX_CTL_REQ_TX_STATUS;
	nw_wifi_ops()->tx(nw_wifi_hw(), &control, skb);
	numbers[AwdlSent]++;
	*cookie = ++cookies;
	return 0;
}
/* The shim's flush_work() forgets work instead of running it. A frame must reach the firmware while the visit lasts. */
void pong_awdl_flush(void)
{
	struct ath11k *ar = radio();

	if (ar && cancel_work_sync(&ar->wmi_mgmt_tx_work)) ar->wmi_mgmt_tx_work.func(&ar->wmi_mgmt_tx_work);
}

/* ---- The station first ---- */
static void look(void)
{
	static u64 since, busy_until, many_until, bulk_until;
	static u32 before;
	const u64 now = lx_now_ms();
	unsigned mhz, frames;
	const unsigned air = nw_sta_air(&mhz, &frames);

	station.radio_enabled = true; station.sleeping = false;
	station.connected = air & 1; station.scanning = air & 2; station.authenticating = air & 4;
	station.home_freq_mhz = mhz;
	/* The same steps as nw_mainline.c: frames in 250 ms, and a second of memory. */
	if (now - since >= 250) {
		const u32 all = frames + nw_wifi_data_acked + nw_wifi_data_unacked, some = all >= before && since ? all - before : 0;
		before = all; since = now;
		if (some >= 2) busy_until = now + 1000;
		if (some >= 16) many_until = now + 1000;
		if (some >= 500) bulk_until = now + 1000;
	}
	station.sta_active = station.connected && now < busy_until;
	station.high_throughput = station.connected && now < many_until;
	station.bulk_throughput = station.connected && now < bulk_until;
	nw_vdev_set_primary_state(&vdevs, station.connected, mhz);
}
/* Called by the station before a scan (join = 0) and before a join (1). */
void nw_wifi_awdl_yield(int join)
{
	if (!nw_awdl_bridge_is_active()) return;
	numbers[AwdlYields]++;
	if (join) nw_awdl_bridge_quiesce_p2p_device(NW_ROC_END_PREEMPT_ROAM);
	else nw_awdl_bridge_preempt_roc(NW_ROC_END_PREEMPT_SCAN);
}

/* ---- The worker's calls ---- */
int nw_wifi_awdl_begin(void)
{
	if (begun) return 0;
	begun = 1;
	nw_vdev_table_init(&vdevs, nw_wifi_hw()->wiphy->perm_addr, 0);
	nw_roc_init(&visits, NULL, NULL);
	nw_awdl_bridge_init();
	return 1;
}
void nw_wifi_awdl_turn(void)
{
	if (!begun) return;
	nw_awdl_bridge_drain_scan_events();
	look();
	if (visits.state != NW_ROC_IDLE) nw_roc_tick(&visits, lx_now_ms());
	nw_awdl_bridge_step();
}
void nw_wifi_awdl_rest(void)
{
	if (begun) nw_awdl_bridge_quiesce_p2p_device(NW_ROC_END_PREEMPT_SLEEP);
}
void nw_wifi_awdl_end(void)
{
	if (!begun) return;
	nw_wifi_awdl_rest();
	nw_awdl_bridge_shutdown();
	begun = 0;
}
unsigned nw_wifi_awdl_wait(unsigned most)
{
	if (!begun) return most;
	if (visits.state != NW_ROC_IDLE) most = min_t(unsigned, most, nw_roc_next_wait_ms(&visits, lx_now_ms()));
	return nw_awdl_bridge_next_wait_ms(most);
}
void nw_wifi_awdl_numbers(u32 out[AwdlNumbers])
{
	const struct ath11k *ar = radio();

	memcpy(numbers + AwdlGood, pong_awdl_ways, sizeof(pong_awdl_ways));
	memcpy(numbers + AwdlRaw, pong_awdl_decaps, sizeof(pong_awdl_decaps));
	numbers[AwdlDevice] = !!second;
	if (ar) count_country(ar);
	numbers[AwdlVisitFrequency] = ar && ar->scan.is_roc && ar->scan.state != ATH11K_SCAN_IDLE ? ar->scan.roc_freq : 0;
	memcpy(out, numbers, sizeof(numbers));
}
