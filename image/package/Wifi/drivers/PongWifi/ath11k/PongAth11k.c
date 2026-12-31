/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Linux ath11k PCI/MHI + UniXNU's shared dispatcher/station ABI. */
#include "lx_pci.h"
#include "lx_plat.h"
#include "nw_board.h"
#include "nw_wifi.h"
#include "nw_mac80211.h"
#include "nw_sta.h"
#include "nw_qrtr.h"
#include <net/mac80211.h>
#include "core.h"
#include "debug.h"
#include <linux/mhi.h>
#include "pci.h"
#include "common.h"

int pong_ath11k_pci_init(void);
int mhi_init_hook(void);
int nw_qrtr_mhi_register(void);
void nw_qrtr_mhi_unregister(void);
void nw_wifi_receive_pending(void);
void nw_wifi_count_tick(void);
void nw_wifi_tell_country(void);

struct nw_wifi_stats nw_wifi_stats;
static int running;
static struct ieee80211_hw *registered_hw;
static int firmware_error;
static u32 last_wmi[8], wmi_count;
/* Registration is called inside QMI's core bring-up work. Starting the MAC
 * there reenters a half-registered driver through the cooperative waits.
 * Consume this notification only after core bring-up has unwound. */
static void registered(struct ieee80211_hw *hw) { registered_hw = hw; }
static int station_identity(struct ieee80211_hw *hw)
{
    if (is_valid_ether_addr(hw->wiphy->perm_addr)) return 0;
    lx_log(3,"PongWifi: invalid BDF station identity");
    return -ENODEV;
}
void pong_ath11k_wmi_submitted(u32 id)
{ last_wmi[wmi_count++ % ARRAY_SIZE(last_wmi)] = id; }
int nw_wifi_firmware_error(void) { return firmware_error; }
void pong_ath11k_mhi_failed(struct mhi_controller *controller, int reason)
{
    if (firmware_error) return;
    firmware_error = -EIO;
    struct ath11k_base *ab = dev_get_drvdata(controller->cntrl_dev);
    set_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);
    nw_wifi_stats.last_err = firmware_error;
    lx_log(3, "firmware stopped: MHI %s reason=%d, WMI submitted=%u", reason==MHI_CB_EE_RDDM?"RDDM":reason==MHI_CB_SYS_ERROR?"SYS_ERROR":"FATAL", reason, wmi_count);
    for (u32 i = wmi_count > ARRAY_SIZE(last_wmi) ? wmi_count - ARRAY_SIZE(last_wmi) : 0; i < wmi_count; ++i)
        lx_log(3, "WMI before firmware stop: #%u command=0x%x", i + 1, last_wmi[i % ARRAY_SIZE(last_wmi)]);
}
/* Join.inc has found out the country: sure, from the network we have joined, or from what the others say, which counts only once.
 * new_alpha2 is where Linux keeps the firmware's own finding. */
void nw_wifi_country(const u8 letters[2], int sure)
{
    struct ieee80211_hw *hw = nw_wifi_hw();
    struct ath11k *ar = hw ? hw->priv : NULL;
    if (!ar || (!sure && ar->ab->new_alpha2[0]) || !memcmp(ar->ab->new_alpha2, letters, 2)) return;
    memcpy(ar->ab->new_alpha2, letters, 2);
    memcpy(&ar->alpha2, letters, 2);
    if (ath11k_reg_set_cc(ar)) lx_log(3, "wifi: the firmware does not take the country");
}
/* The country whose rules the firmware uses, "XX" while it is not known. The name is UniXNU's. */
void nw_wifi_country_get(char letters[3])
{
    struct ieee80211_hw *hw = nw_wifi_hw();
    struct ath11k *ar = hw ? hw->priv : NULL;
    const u8 *own = ar ? ar->ab->new_alpha2 : NULL;
    int known = own && own[0] >= 'A' && own[0] <= 'Z' && own[1] >= 'A' && own[1] <= 'Z';
    letters[0] = known ? own[0] : 'X'; letters[1] = known ? own[1] : 'X'; letters[2] = 0;
}
static void receive(struct ieee80211_hw *hw, struct sk_buff *skb) { (void)hw; nw_sta_rx(skb); }
int nw_wifi_scan_aborted;
static void scanned(struct ieee80211_hw *hw, bool aborted) { (void)hw; nw_wifi_scan_aborted=aborted; nw_sta_scan_done(aborted); nw_wifi_tell_country(); }
static const struct nw_wifi_hooks hooks = {
    .registered = registered, .rx = receive, .scan_done = scanned,
    .beacon_loss = nw_sta_link_lost, .eapol_status = nw_sta_eapol_status,
};

int nw_wifi_start(const struct lx_platform *p, const struct nw_board *b)
{
    if (running || !p || !b || b->device_id != 0x1103 || !b->bar || b->bar_len < 0x200000 ||
        !p->now_ms || !p->sleep_ms || !p->poll || !p->log || !p->halt || !p->alloc || !p->free ||
        !p->dma_alloc || !p->dma_free || !p->dma_map || !p->dma_sync || !p->fw_get ||
        !b->cfg_read || !b->cfg_write || !b->msi_target || !b->map_phys) return -EINVAL;
    lx_plat = p; nw_board = b;
    /* The shared station queues Ethernet MSDUs with HW_80211_ENCAP.
     * Configure WMI/HTT for that same mode before firmware resource setup;
     * Linux's default NATIVE_WIFI clears vif offload while our TX still
     * supplies Ethernet, so the host/firmware contracts would disagree. */
    ath11k_frame_mode = ATH11K_HW_TXRX_ETHERNET;
    lx_root_init(); nw_qrtr_init(); nw_wifi_set_hooks(&hooks);
    int r = mhi_init_hook();
    if (r) return r;
    r = nw_qrtr_mhi_register();
    if (r) return r;
    nw_wifi_stats.stage = 1;
    r = pong_ath11k_pci_init();
    if (r) {
        nw_wifi_stats.last_err = r;
        nw_qrtr_mhi_unregister();
        lx_log(3, "Pong ath11k PCI/MHI initialization failed: %d", r);
        return r;
    }
    running = 1; nw_wifi_stats.stage = 2;
    return 0;
}
extern unsigned nw_wifi_data_acked,nw_wifi_data_unacked;
extern unsigned nw_wifi_refilled;
extern int nw_wifi_work_left(void);
unsigned nw_wifi_peak_rx,nw_wifi_step_busy,nw_wifi_step_idle;
unsigned nw_wifi_own_round, nw_wifi_full_waits;
unsigned nw_wifi_break;     /* kern.pong_wifi=11, 12: stop the firmware, to test what happens then */
static void break_firmware(void);
unsigned nw_wifi_sweeps,nw_wifi_vector_pumps,nw_wifi_rx_path[4],nw_wifi_tx_path[4];
/* A timer that has nothing to do unless frames arrive, and those wake the
 * dispatcher: it runs when it is due and something else is, or after 100 ms. */
extern const struct work_struct *nw_wifi_lazy;
/* Vectors of the rings that hold an entry the driver has not taken. For the
 * dispatcher's thread, outside lx_pump. The bus's event rings are not among
 * them, nor are rings without an interrupt. */
unsigned nw_wifi_waiting(void)
{
    struct ieee80211_hw *hw = nw_wifi_hw();
    if (!running || firmware_error || registered_hw || !hw) return 0;
    struct ath11k *ar = hw->priv;
    struct ath11k_base *ab = ar->ab;
    unsigned bits = 0;
    if (!test_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags)) return 0;
    nw_wifi_lazy = &ab->mon_reap_timer.d.work;
    for (int i = 0; i < HAL_SRNG_RING_ID_MAX; i++) {
        const struct hal_srng *ring = &ab->hal.srng_list[i];
        if (!ring->initialized || !ring->msi_addr || ring->ring_dir != HAL_SRNG_DIR_DST || !ring->u.dst_ring.hp_addr) continue;
        if (READ_ONCE(*ring->u.dst_ring.hp_addr) != ring->u.dst_ring.tp) bits |= 1u << (ring->msi_data & 31);
    }
    return bits;
}
unsigned nw_wifi_queue_drops(void) { return nw_rx_dropped(); }
int nw_wifi_step(void)
{
    if (!running) return 0;
    const unsigned frames = nw_wifi_stats.frames;
    unsigned completed=nw_wifi_data_acked+nw_wifi_data_unacked;
    unsigned refilled=nw_wifi_refilled;
    unsigned sweeps=nw_wifi_sweeps,vectors=nw_wifi_vector_pumps;
    if (firmware_error) return firmware_error;
    /* The dispatcher's round. A wait of the station below runs lx_pump too,
     * but there nobody empties the receive queue meanwhile. */
    nw_wifi_own_round = 1;
    lx_pump();
    nw_wifi_own_round = 0;
    if (firmware_error) return firmware_error;
    if (registered_hw && registered_hw == nw_wifi_hw()) {
        struct ath11k *ar = registered_hw->priv;
        if (test_bit(ATH11K_FLAG_REGISTERED, &ar->ab->dev_flags)) {
            struct ieee80211_hw *hw = registered_hw;
            registered_hw = NULL;
            int result=station_identity(hw);
            if(result) {nw_wifi_stats.last_err=result;firmware_error=result;return result;}
            nw_sta_ready(hw);
        }
    }
    if (firmware_error) return firmware_error;
    unsigned depth=nw_rx_backlog();
    if(depth>nw_wifi_peak_rx)nw_wifi_peak_rx=depth;
    nw_wifi_receive_pending();
    nw_sta_run();
    if (nw_wifi_break) break_firmware();
    nw_wifi_count_tick();
    /* An interrupt, an interrupt and a look at everything, only the look. */
    int path = vectors!=nw_wifi_vector_pumps ? sweeps!=nw_wifi_sweeps : sweeps!=nw_wifi_sweeps ? 2 : 3;
    nw_wifi_rx_path[path]+=nw_wifi_refilled-refilled;
    nw_wifi_tx_path[path]+=nw_wifi_data_acked+nw_wifi_data_unacked-completed;
    if (depth || nw_rx_backlog() || nw_wifi_work_left() || frames!=nw_wifi_stats.frames ||
        completed!=nw_wifi_data_acked+nw_wifi_data_unacked) {
        nw_wifi_step_busy++;
        return 1;
    }
    nw_wifi_step_idle++;
    return 0;
}
/* Optional extended diagnostic counters are not part of the station path.
 * Their absence is recorded rather than reporting firmware statistics that
 * were never requested or received. */
void nw_wifi_htt_stats(int type) { lx_log(7, "ath11k: optional HTT counter type %d not requested", type); }
void nw_wifi_rx_state(char *out, int n) { if (n > 0) snprintf(out, n, "RX frames=%u", nw_wifi_stats.frames); }
void nw_wifi_ring_state(char *out, int n) { if (n > 0) snprintf(out, n, "ath11k ring snapshot unavailable"); }
void nw_wifi_tx_reasons(char *out, int n) { if (n > 0) snprintf(out, n, "ath11k tx reason snapshot unavailable"); }

/* As Linux: ten messages of a kind in five seconds, then how many were left
 * out. `kind` is the message's own text. A message for each received frame is
 * slower than the frame. Dispatcher only. */
int nw_wifi_may_say(const void *kind)
{
    static struct { const void *kind; u64 since; unsigned said, left; } seen[16];
    const u64 now = lx_now_ms();
    unsigned at = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(seen); i++) {
        if (seen[i].kind == kind) { at = i; break; }
        if (seen[i].since < seen[at].since) at = i;
    }
    if (seen[at].kind != kind || now - seen[at].since >= 5000) {
        const unsigned left = seen[at].left;
        seen[at].kind = kind; seen[at].since = now; seen[at].said = seen[at].left = 0;
        if (left) lx_log(4, "ath11k: %u messages like one before left out", left);
    }
    if (seen[at].said >= 10) { seen[at].left++; return 0; }
    seen[at].said++;
    return 1;
}
static void says(int level, const char *format, va_list args)
{
    if (!nw_wifi_may_say(format)) return;
    // Suppress Linux pointer/MAC dumps, including peer warnings on teardown.
    for (const char *p=format; *p; ++p) if (*p=='%' && p[1]=='p') return;
    char line[256]; vsnprintf(line, sizeof line, format, args);
    lx_log(level, "ath11k: %s", line);
}
void ath11k_info(struct ath11k_base *ab, const char *format, ...)
{ (void)ab; va_list a; va_start(a, format); says(6, format, a); va_end(a); }
void ath11k_warn(struct ath11k_base *ab, const char *format, ...)
{ (void)ab; va_list a; va_start(a, format); says(4, format, a); va_end(a); }
void ath11k_err(struct ath11k_base *ab, const char *format, ...)
{ (void)ab; va_list a; va_start(a, format); says(3, format, a); va_end(a); }

/* The management rate the driver has kept from the last association. It goes
 * to the firmware again after each start of the interface. */
static struct ath11k *radio(void) { struct ieee80211_hw *hw = nw_wifi_hw(); return hw ? hw->priv : NULL; }
unsigned nw_wifi_mgmt_rate(void) { struct ath11k *ar = radio(); return ar ? ar->hw_rate_code : 0; }
/* Data the radio has and has not finished. */
unsigned nw_wifi_in_flight(void) { struct ath11k *ar = radio(); const int n = ar ? atomic_read(&ar->dp.num_tx_pending) : 0; return n > 0 ? n : 0; }
/* For kern.pong_wifi_ghost=2: the lowest rate of the other band. */
void nw_wifi_stale_rate(int five)
{
    struct ath11k *ar = radio();
    if (ar) ar->hw_rate_code = five ? ATH11K_HW_RATE_CODE(ATH11K_HW_RATE_CCK_LP_1M, 0, WMI_RATE_PREAMBLE_CCK)
                                    : ATH11K_HW_RATE_CODE(ATH11K_HW_RATE_OFDM_6M, 0, WMI_RATE_PREAMBLE_OFDM);
}
static void break_firmware(void)
{
    const unsigned how = __atomic_exchange_n(&nw_wifi_break, 0u, __ATOMIC_ACQ_REL);
    struct ath11k *ar = radio();
    if (!ar || !test_bit(ATH11K_FLAG_REGISTERED, &ar->ab->dev_flags)) return;
    lx_log(4, "wifi: test: the firmware is asked to stop, way %u", how);
    int r = how == 1 ? ath11k_wmi_force_fw_hang_cmd(ar, ATH11K_WMI_FW_HANG_ASSERT_TYPE, ATH11K_WMI_FW_HANG_DELAY)
                     : mhi_force_rddm_mode(ath11k_pci_priv(ar->ab)->mhi_ctrl);
    lx_log(4, "wifi: test: result %d", r);
}

/* After the firmware has stopped it writes its memory into buffers that the
 * bus driver gave it at the start (RDDM). Its own words are in there: which
 * check failed, in which file. The worker asks for them before it takes the
 * power away. Reads only, no Linux code runs any more: it could wait. */
static struct mhi_controller *stopped_bus(void)
{
    struct ath11k *ar = firmware_error ? radio() : NULL;
    struct mhi_controller *bus = ar ? ath11k_pci_priv(ar->ab)->mhi_ctrl : NULL;
    return bus && bus->rddm_image && bus->bhie && bus->bhi ? bus : NULL;
}
/* 0 not yet, 1 complete, -1 there will be none */
int nw_wifi_dump_ready(void)
{
    struct mhi_controller *bus = stopped_bus();
    if (!bus) return -1;
    const u32 v = *(volatile u32 *)((u8 *)bus->bhie + BHIE_RXVECSTATUS_OFFS);
    if (v == ~0u) return -1;
    const u32 status = v >> BHIE_RXVECSTATUS_STATUS_SHFT;
    return status == BHIE_RXVECSTATUS_STATUS_XFER_COMPL ? 1 : status == BHIE_RXVECSTATUS_STATUS_ERROR ? -1 : 0;
}
#include "Words.inc"
void nw_wifi_dump_words(void)
{
    struct mhi_controller *bus = stopped_bus();
    if (!bus) return;
    volatile u32 *bhi = bus->bhi;
    lx_log(3, "firmware stop: error code %x, details %x %x %x", bhi[BHI_ERRCODE / 4], bhi[BHI_ERRDBG1 / 4], bhi[BHI_ERRDBG2 / 4], bhi[BHI_ERRDBG3 / 4]);
    if (nw_wifi_dump_ready() != 1) { lx_log(3, "firmware stop: no dump"); return; }
    unsigned said = 0;
    static u8 part[4096 + 128];   /* the buffers are not cached: no byte by byte look at them */
    /* The last buffer is the list of the others. */
    for (u32 i = 0; i + 1 < bus->rddm_image->entries; i++) {
        const struct mhi_buf *b = &bus->rddm_image->mhi_buf[i];
        for (size_t at = 0; at < b->len; at += 4096) {
            const size_t n = min_t(size_t, sizeof part, b->len - at);
            memcpy(part, (const u8 *)b->buf + at, n);
            said = firmware_words(part, n, 4096, said);
        }
    }
    memset(part, 0, sizeof part);
    lx_log(3, "firmware stop: %u sentences in %u kB", said, (unsigned)(bus->rddm_size / 1024));
}
