/* Power save of the station, as mac80211 asks ath11k for it: the firmware tells the access point that we sleep, wakes for the
 * beacons that announce frames, and stays awake for a while after each frame. Worker.h says when (kern.pong_wifi_rest). */
unsigned nw_wifi_rest;           /* wanted */
static unsigned rest_now, rest_changes;
unsigned nw_wifi_resting(void){return rest_now|rest_changes<<1;}
static void rest_set(unsigned on){
  if(on==rest_now||!g_vif||!g_vif->cfg.assoc)return;
  rest_now=on;rest_changes++;
  g_vif->cfg.ps=on;
  g_ops->vif_cfg_changed(g_hw,g_vif,BSS_CHANGED_PS);
}
static void rest_tick(void){rest_set(!!__atomic_load_n(&nw_wifi_rest,__ATOMIC_RELAXED));}
