#pragma once
/* What UniXNU's nw_awdl_bridge.c asks of cfg80211, for a build without it: one second interface, visits to a channel, single frames.
 * Awdl.c does the work with ath11k's own mac80211 functions. The file is compiled as it is; this header takes the place of
 * cfg80211/core.h, cfg80211/rdev-ops.h, nw_mainline.h and nw_cfg80211_control.h. */
#include <net/cfg80211.h>
#include "../Awdl.h"
struct nw_sta_coex_state;
struct nw_vdev_table;
struct nw_roc_engine;
struct nw_vdev_table *nw_mainline_p2p_vdevs(void);
void nw_mainline_p2p_coex_get(struct nw_sta_coex_state *);
struct nw_roc_engine *nw_mainline_p2p_roc(void);

struct wireless_dev *pong_awdl_add(const u8 *address);
void pong_awdl_remove(void);
int pong_awdl_listen(struct ieee80211_channel *, unsigned ms, u64 *cookie);
int pong_awdl_leave(void);
int pong_awdl_send(const struct cfg80211_mgmt_tx_params *, u64 *cookie);
void pong_awdl_flush(void);
struct ieee80211_channel *pong_awdl_channel(u32 mhz);
void pong_awdl_log(int level, const char *format, ...);

/* The bridge looks whether these exist, then calls the rdev_ functions. */
struct pong_awdl_radio {
	struct { bool add_virtual_intf, start_p2p_device, del_virtual_intf, remain_on_channel, cancel_remain_on_channel, mgmt_tx; } *ops;
	struct { u32 interface_modes; } wiphy;
	int opencount;
};
struct pong_awdl_station { struct { struct pong_awdl_radio *wiphy; } *ieee80211_ptr; };
struct pong_awdl_station *nw_cfg80211_primary(void);

#ifndef PONG_AWDL_RADIO
#define cfg80211_registered_device pong_awdl_radio
#define net_device pong_awdl_station
#define wiphy_to_rdev(radio) (radio)
#define rdev_add_virtual_intf(radio, name, assign, type, params) pong_awdl_add((params)->macaddr)
#define cfg80211_init_wdev(dev) ((void)(dev))
#define cfg80211_register_wdev(radio, dev) ((void)(dev))
#define rdev_start_p2p_device(radio, dev) ((void)(dev), 0)
#define cfg80211_stop_p2p_device(radio, dev) ((dev)->is_running = false, (radio)->opencount--)
#define rdev_del_virtual_intf(radio, dev) (pong_awdl_remove(), 0)
#define rdev_remain_on_channel(radio, dev, chan, ms, cookie) pong_awdl_listen(chan, ms, cookie)
#define rdev_cancel_remain_on_channel(radio, dev, cookie) pong_awdl_leave()
#define rdev_mgmt_tx(radio, dev, params, cookie) pong_awdl_send(params, cookie)
#define ieee80211_get_channel(radio, mhz) pong_awdl_channel(mhz)
#define wiphy_lock(radio) ((void)(radio))
#define wiphy_unlock(radio) ((void)(radio))
#define wiphy_work_flush(radio, work) pong_awdl_flush()
#define lx_shared_spin_lock spin_lock
#define lx_shared_spin_unlock spin_unlock
#define lx_now_ns PongWifiNs
#define lx_log pong_awdl_log
/* Only asked for an address, and Awdl.cpp always gives one. */
#define nw_wifi_status_get(status) memset(status, 0, sizeof(*(status)))
#endif
