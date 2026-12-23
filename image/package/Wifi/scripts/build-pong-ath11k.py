#!/usr/bin/env python3
"""Build Linux 7.0.14 ath11k PCI/MHI using UniXNU's shared Wi-Fi ABI.

Sources are the configured Linux and UniXNU Ath12kWifi checkouts.
The driver is not replaced by success stubs. Missing core symbols fail the
link recipe; power/DMA/MSI remain the consuming Pong board's responsibility.
"""
import argparse
import sys
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import subprocess
import shutil
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'scripts'))



def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--linux', type=Path, default=Path('/wifi/linux'))
    p.add_argument('--shared', type=Path, default=Path('/wifi/legacy'))
    p.add_argument('--output-dir', type=Path, required=True)
    p.add_argument('--jobs', type=int, default=4)
    a = p.parse_args(); linux = a.linux.resolve(); shared = a.shared.resolve(); out = a.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if not (linux / 'drivers/net/wireless/ath/ath11k/pci.c').is_file(): raise RuntimeError('Linux ath11k PCI sources required')
    for file in ('include/nw_abi.h', 'shim/src/lx_rt.c', 'src/nw_sta.c'):
        if not (shared / file).is_file(): raise RuntimeError('UniXNU Ath12kWifi shared ABI required: ' + file)
    source = linux / 'drivers/net/wireless/ath/ath11k'
    gen = out / 'ath11k'; gen.mkdir(exist_ok=True)
    for f in source.glob('*'):
        if f.suffix not in ('.c', '.h') or f.name == 'trace.h': continue
        target = gen / f.name
        if target.exists() or target.is_symlink(): target.unlink()
        target.symlink_to(f)
    traces = sorted({v for f in source.glob('*.[ch]') for v in re.findall(r'\btrace_ath11k_[a-z0-9_]+', f.read_text())})
    (gen / 'trace.h').write_text('\n'.join('#define ' + n + '(...) ' + ('0' if n.endswith('_enabled') else '((void)0)') for n in traces) + '\n')
    spectral = out / 'spectral_common.h'
    if spectral.exists() or spectral.is_symlink(): spectral.unlink()
    spectral.symlink_to(source.parent / 'spectral_common.h')
    # A kernel variable-like jiffies macro cannot also name this statistics
    # member. Rename only the generated member/access, not time expressions.
    for name in ('core.h', 'dp_rx.c'):
        content = (source / name).read_text().replace('unsigned long jiffies;', 'unsigned long bp_jiffies;').replace('bp_stats->jiffies', 'bp_stats->bp_jiffies')
        (gen / name).unlink(); (gen / name).write_text(content)
    # RX refill: the shared idr_alloc starts at 1 on every allocation.
    # Use its cyclic counterpart with exactly the same firmware cookie bounds.
    rx=(gen/'dp_rx.c').read_text()
    rx_start=rx.index('int ath11k_dp_rxbufs_replenish(')
    rx_end=rx.index('static int ath11k_dp_rxdma_buf_ring_free',rx_start)
    replenish=rx[rx_start:rx_end]
    assert replenish.count('buf_id = idr_alloc(')==1 and replenish.count('skb_pull(skb,')==1
    # skb_pull on a zero-length shim skb returns NULL. Advance reserved
    # headroom before DMA mapping, within DP_RX_BUFFER_ALIGN_SIZE.
    replenish=replenish.replace('buf_id = idr_alloc(', 'buf_id = idr_alloc_cyclic(').replace('skb_pull(skb,','skb_reserve(skb,')
    assert replenish.count('return req_entries - num_remain;')==2
    replenish=replenish.replace('return req_entries - num_remain;',
        'nw_wifi_refilled+=req_entries-num_remain; nw_wifi_short+=num_remain; return req_entries - num_remain;')
    (gen/'dp_rx.c').write_text(rx[:rx_start]+'unsigned nw_wifi_refilled, nw_wifi_short;\n'+replenish+rx[rx_end:])
    hal=(source/'hal.h').read_text()
    for name,old,new in [('BATCH_THRESHOLD_RX',128,32),('BATCH_THRESHOLD_TX',256,32),
                         ('TIMER_THRESHOLD_RX',500,128),('TIMER_THRESHOLD_TX',1000,256)]:
        key='#define HAL_SRNG_INT_'+name+' '
        assert hal.count(key+str(old)+'\n')==1
        hal=hal.replace(key+str(old)+'\n',key+str(new)+'\n')
    (gen/'hal.h').unlink();(gen/'hal.h').write_text(hal)
    buffers=(shared/'src/nw_net.c').read_text()
    hook='struct sk_buff *alloc_skb('
    alloc='u64 bus; u8 *b = lx_plat->dma_alloc(size + sizeof(struct skb_shared_info) + 64, &bus);'
    release='lx_plat->dma_free(0, s->head, 0);'
    assert all(buffers.count(k)==1 for k in [alloc,release,hook])
    buffers=buffers.replace(hook,(ROOT/'drivers/PongWifi/ath11k/Recycle.inc').read_text()+hook)
    (out/'nw_net_pong.c').write_text(buffers.replace(alloc,'u8 *b = packet_data(size);').replace(release,'return_data(s);'))
    pc = (source / 'pci.c').read_text()
    for old, new in [('static int ath11k_pci_init(void)', 'int pong_ath11k_pci_init(void)'),
                     ('static void ath11k_pci_exit(void)', 'void pong_ath11k_pci_exit(void)')]:
        if pc.count(old) != 1: raise RuntimeError('Linux 7.0.14 PCI entry differs: ' + old)
        pc = pc.replace(old, new)
    # Pong excludes even the endpoint WLAON power-control read. Delete
    # the complete reset helper and its only call. Reject address aliases
    # in both BAR window accessors, including the bulk read path.
    start=pc.index('static void ath11k_pci_set_wlaon_pwr_ctrl(')
    end=pc.index('static void ath11k_pci_force_wake(',start)
    assert pc.count('ath11k_pci_set_wlaon_pwr_ctrl')==2
    pc=(pc[:start]+pc[end:]).replace('\t\tath11k_pci_set_wlaon_pwr_ctrl(ab);\n','')
    header=(source/'pci.h').read_text()
    header=re.sub(r'(?m)^#define [^\n]*QFPROM[^\n]*\n','',header)
    (gen/'pci.h').unlink()
    (gen/'pci.h').write_text(header)
    guard='\tBUG_ON((offset & 0x1fffffcu) == 0x1f8031cu);\n'
    needle='\twindow_start = ath11k_pci_get_window_start(ab, offset);'
    assert pc.count(needle)==2
    pc=pc.replace(needle,guard+needle)
    assert 'wlaon_pwr_ctrl' not in pc
    assert not re.search('qfprom|efuse|vdd4blow',pc+header,re.I)
    # Pin hardware independently of board file substring matching.
    needle='\tret = ath11k_pcic_init_msi_config(ab);'
    assert pc.count(needle)==1
    pc=pc.replace(needle,'''    if (ab->hw_rev != ATH11K_HW_WCN6855_HW21) {
        ath11k_err(ab, "Pong unexpected hw revision %u\\n", ab->hw_rev);
        ret = -ENODEV;
        goto err_pci_free_region;
    }
''' + needle)
    qmi=(source/'qmi.c').read_text()
    needle='\tif (ab->hw_params.supports_regdb)\n'
    assert qmi.count(needle)==1
    qmi=qmi.replace(needle,'''    ath11k_info(ab,"QMI target chip=%x board=%x\\n", ab->qmi.target.chip_id, ab->qmi.target.board_id);
    if (ab->qmi.target.chip_id != 0x12 || ab->qmi.target.board_id != 0xff)
        return -ENODEV;
''' + needle)
    needle='\tret = ath11k_qmi_fw_ind_register_send(ab);'
    assert qmi.count(needle)==1
    qmi=qmi.replace(needle,'\tath11k_info(ab, "QRTR QMI server arrived\\n");\n'+needle)
    needle='\tath11k_dbg(ab, ATH11K_DBG_QMI, "firmware ready\\n");'
    assert qmi.count(needle)==1
    qmi=qmi.replace(needle,'\tath11k_info(ab, "QMI firmware ready\\n");')
    (gen/'qmi.c').unlink()
    (gen/'qmi.c').write_text(qmi)
    print('PASS reset helper removed, window guards and QMI identity pinned')
    (gen / 'pci.c').unlink(); (gen / 'pci.c').write_text(pc)
    # Leave Linux board-2 API and subsystem matching intact.
    # A radio crash is terminal for this dispatcher incarnation. Do not send
    # new WMI packets or repeatedly schedule Linux recovery inside the work
    # item that is still bringing the MAC up; the board retains DMA/reset.
    mhi_source = (source / 'mhi.c').read_text()
    needle = '\tswitch (cb) {\n\tcase MHI_CB_SYS_ERROR:'
    replacement = '''    if (cb == MHI_CB_SYS_ERROR || cb == MHI_CB_EE_RDDM || cb == MHI_CB_FATAL_ERROR) {
        extern void pong_ath11k_mhi_failed(struct mhi_controller *, int);
        pong_ath11k_mhi_failed(mhi_cntrl, cb);
        ab_pci->mhi_pre_cb = cb;
        return;
    }
''' + needle
    if mhi_source.count(needle) != 1: raise RuntimeError('ath11k MHI status ABI differs')
    (gen / 'mhi.c').unlink(); (gen / 'mhi.c').write_text(mhi_source.replace(needle, replacement))
    wmi = (source / 'wmi.c').read_text()
    needle = '\tstruct ath11k_base *ab = wmi_ab->ab;\n\n\tmight_sleep();'
    replacement = '''\tstruct ath11k_base *ab = wmi_ab->ab;
    extern void pong_ath11k_wmi_submitted(u32);
    if (test_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags)) return -ESHUTDOWN;
    pong_ath11k_wmi_submitted(cmd_id);

\tmight_sleep();'''
    if wmi.count(needle) != 1: raise RuntimeError('ath11k WMI send ABI differs')
    (gen / 'wmi.c').unlink(); (gen / 'wmi.c').write_text(wmi.replace(needle, replacement))
    # Pong's mobile HSP firmware has no MBSSID AP context for a station.
    # Linux's generic fallback labels even a station NON_MBSSID_AP; don't
    # send AP-role flags on this STA-only board integration.
    mac_source = (source / 'mac.c').read_text()
    needle = '\tparams->mbssid_tx_vdev_id = 0;\n\n\tif (!test_bit('
    replacement = '''\tparams->mbssid_tx_vdev_id = 0;
    if (arvif->vif->type == NL80211_IFTYPE_STATION) goto pong_station_chains;

\tif (!test_bit('''
    if mac_source.count(needle) != 1: raise RuntimeError('ath11k vdev parameters differ')
    mac_source = mac_source.replace(needle, replacement)
    needle = '\tif (pdev->cap.supported_bands & WMI_HOST_WLAN_2G_CAP) {\n\t\tparams->chains'
    if mac_source.count(needle) != 1: raise RuntimeError('ath11k STA chain setup differs')
    mac_source = mac_source.replace(needle, 'pong_station_chains:\n' + needle)
    # ath12k station uses split link/vif notifications; ath11k implements
    # their combined legacy bss_info_changed callback. Forward real changes
    # to that implementation, including assoc/disassoc, rather than NULL or
    # a success stub. The non-MLO vif's default link is the selected BSS.
    marker = 'static const struct ieee80211_ops ath11k_ops = {'
    adapter = """static void pong_ath11k_vif_cfg_changed(struct ieee80211_hw *hw,
        struct ieee80211_vif *vif, u64 changed)
{
    ath11k_mac_op_bss_info_changed(hw, vif, &vif->bss_conf, changed);
}

"""
    if mac_source.count(marker) != 1: raise RuntimeError('ath11k operations table differs')
    mac_source = mac_source.replace(marker, adapter + marker)
    needle = '\t.bss_info_changed               = ath11k_mac_op_bss_info_changed,'
    if mac_source.count(needle) != 1: raise RuntimeError('ath11k combined BSS callback differs')
    mac_source = mac_source.replace(needle, needle +
        '\n\t.link_info_changed              = ath11k_mac_op_bss_info_changed,' +
        '\n\t.vif_cfg_changed                = pong_ath11k_vif_cfg_changed,')
    (gen / 'mac.c').unlink(); (gen / 'mac.c').write_text(mac_source)
    mac = (shared / 'src/nw_mac80211.c').read_text()
    # Keep response handlers out of cooperative nested waits. Firmware
    # completions may run there, but station RX is drained only at top level.
    assert mac.count('  queue_work(system_wq, &g_rx_work); }')==1
    mac=mac.replace('  queue_work(system_wq, &g_rx_work); }',
        '  }\nvoid nw_wifi_receive_pending(void) { if(g_rx_init)rx_work(&g_rx_work); }')
    mac=mac.replace('while ((skb = skb_dequeue(&g_rxq)))',
                    'for(unsigned i=0; i<128 && (skb=skb_dequeue(&g_rxq)); i++)')
    mac='extern unsigned nw_wifi_m4_cookie;\n'+mac
    mac=mac.replace('if (g_hooks.eapol_status)', 'if (st->skb->mark==nw_wifi_m4_cookie && g_hooks.eapol_status)')
    mac=mac.replace('unsigned nw_eapol_tx[3];','unsigned nw_eapol_tx[3],nw_wifi_data_acked,nw_wifi_data_unacked;')
    mac=mac.replace('  kfree_skb(st->skb); }',"""  else if(st->skb->mark==1) {
    if(IEEE80211_SKB_CB(st->skb)->flags & IEEE80211_TX_STAT_ACK) nw_wifi_data_acked++;
    else nw_wifi_data_unacked++;
  }
  kfree_skb(st->skb); }""")
    mac += r"""
/* Linux ath11k still uses these mac80211 APIs; the shared station has one
 * hardware and an explicit active-vif list. Honour the supplied vif address. */
struct ieee80211_sta *ieee80211_find_sta_by_ifaddr(struct ieee80211_hw *hw, const u8 *addr, const u8 *local) {
    if (hw != g_hw || !g_sta || !ether_addr_equal(g_sta->addr, addr)) return 0;
    for (int i = 0; i < g_nvif; ++i) if (!local || ether_addr_equal(g_vif[i]->addr, local)) return g_sta;
    return 0;
}
void ieee80211_queue_work(struct ieee80211_hw *hw, struct work_struct *work) { if (hw == g_hw) lx_queue_work(work); }
"""
    (out / 'nw_mac80211_pong.c').write_text(mac)

    pinned = out / 'pinned'; pinned.mkdir(exist_ok=True)
    inputs = {'linux/mhi.h': 'linux/mhi.h', 'linux/ieee80211.h': 'linux/ieee80211.h',
        'linux/soc/qcom/qmi.h': 'linux/soc/qcom/qmi.h', 'net/cfg80211.h': 'net/cfg80211.h',
        'net/regulatory.h': 'net/regulatory.h', 'net/codel.h': 'net/codel.h',
        'net/ieee80211_radiotap.h': 'net/ieee80211_radiotap.h',
        'linux/nl80211.h': 'uapi/linux/nl80211.h', 'linux/rfkill.h': 'uapi/linux/rfkill.h',
        'uapi/linux/rfkill.h': 'uapi/linux/rfkill.h', 'net/mac80211.real.h': 'net/mac80211.h'}
    inputs.update({str(f.relative_to(linux / 'include')): str(f.relative_to(linux / 'include'))
                   for f in (linux / 'include/linux').glob('ieee80211-*.h')})
    for target, name in inputs.items():
        src = linux / 'include' / name
        if not src.is_file(): raise RuntimeError('Missing Linux public header: ' + str(src))
        dest = pinned / target; dest.parent.mkdir(parents=True, exist_ok=True)
        if dest.exists() or dest.is_symlink(): dest.unlink()
        dest.symlink_to(src)
    mhi = out / 'mhi'; mhi.mkdir(exist_ok=True)
    for name in ('init.c', 'main.c', 'pm.c', 'boot.c', 'internal.h'):
        dest = mhi / name
        if dest.exists() or dest.is_symlink(): dest.unlink()
        dest.symlink_to(linux / 'drivers/bus/mhi/host' / name)
    (mhi / 'trace.h').write_text((shared / 'shim/mhi/trace.h').read_text())
    common = out / 'common.h'
    if common.exists() or common.is_symlink(): common.unlink()
    common.symlink_to(linux / 'drivers/bus/mhi/common.h')
    env = os.environ.copy()
    clang = '/opt/unixnu-linux/llvm/bin/clang'
    resource = subprocess.check_output([clang, '-print-resource-dir'], text=True).strip() + '/include'
    overlay = ROOT / 'drivers/PongWifi/ath11k/compat'
    flags = ['-target', 'arm64e-apple-ios27.0', '-mkernel', '-fptrauth-function-pointer-type-discrimination', '-Xclang', '-fptrauth-block-descriptor-pointers', '-fno-asynchronous-unwind-tables', '-fno-unwind-tables', '-Os', '-g0', '-ffreestanding',
        '-fno-builtin', '-fno-common', '-fno-strict-aliasing', '-fwrapv', '-fno-stack-protector',
        '-fno-delete-null-pointer-checks', '-mgeneral-regs-only', '-std=gnu11',
        '-Wno-incompatible-pointer-types', '-Wno-error', '-Wno-unused-value',
        '-nostdinc', '-isystem', str(shared / 'shim/libc'), '-isystem', resource,
        '-I', str(overlay), '-include', 'PongCompat.h', '-I', str(shared / 'shim/include'),
        '-I', str(shared / 'include'), '-I', str(pinned), '-I', str(shared / 'pinned'), '-I', str(shared / 'src'),
        '-I', str(gen), '-I', str(out), '-I', str(source.parent), '-DCONFIG_ATH11K_PCI=1',
        '-DLX_BOOT_SETTLE_MS=0']
    ath = 'core hal hal_tx hal_rx wmi mac reg htc qmi dp dp_tx dp_rx ce peer dbring hw pcic fw p2p mhi pci'.split()
    jobs = [(gen / (n + '.c'), out / ('ath11k_' + n + '.o'), []) for n in ath]
    jobs += [(mhi / (n + '.c'), out / ('mhi_' + n + '.o'), ['-I', str(mhi)]) for n in ('init', 'main', 'pm', 'boot')]
    # WPA station nonces use Darwin's entropy source, not a timer/counter.
    sta = (shared / 'src/nw_sta.c').read_text()
    from pong_wifi_station import adapt
    sta = adapt(sta)
    trigger='  g_scan_running = 1; nw_wifi_stats.stage = 5;'
    assert sta.count(trigger)==1
    sta=sta.replace(trigger, '  lock(); memset(g_bss,0,sizeof g_bss); g_nbss=0; unlock(); nw_wifi_stats.bss_seen=0; nw_wifi_stats.last_err=0;\n'+trigger)
    begin = sta.index('static void make_nonce(u8 *out) {')
    end = sta.index('static void derive_ptk(void)', begin)
    sta = sta[:begin] + 'extern void PongWifiRandom(void *, size_t);\nstatic void make_nonce(u8 *out) { PongWifiRandom(out, 32); }\n' + sta[end:]
    (out / 'nw_sta_pong.c').write_text(sta)
    # Firmware is pinned at build time. Avoid logging payload bytes.
    runtime = (shared / 'shim/src/lx_rt.c').read_text()
    begin = runtime.index('  static int settled;\n', runtime.index('int lx_request_firmware('))
    end = runtime.index('  *fw = f;', begin)
    runtime = runtime[:begin] + runtime[end:]
    i=runtime.index("  /* The endpoint's interrupts are writes")
    j=runtime.index("  for (int i = 0; i < 64;",i)
    runtime=runtime[:i]+"""
  extern unsigned PongWifiVectors(void);
  extern unsigned nw_wifi_sweeps, nw_wifi_vector_pumps;
  unsigned vectors=PongWifiVectors();
  if(vectors)nw_wifi_vector_pumps++;
  while(vectors){lx_irq_raise(800+__builtin_ctz(vectors));vectors&=vectors-1;}
  // Nested MHI/WMI waits need the original polling cadence. The outer
  // dispatcher uses hardware events and a bounded insurance poll.
  static u64 last_raise;
  u64 tick=lx_now_ms();
  extern unsigned PongWifiPollMs(void);
  if(tick-last_raise>=(g_depth>1?1:PongWifiPollMs())){
    last_raise=tick;nw_wifi_sweeps++;lx_irq_raise_all();
  }
"""+runtime[j:]
    # A callback may cancel or free another timer. Restart from the live
    # head on each pass instead of using a saved next pointer across calls.
    start=runtime.index('  struct list_head *p, *n;',runtime.index('int lx_pump(void)'))
    end=runtime.index('  /* one item at a time',start)
    runtime=runtime[:start]+"""
  for(unsigned budget=0;budget<128;budget++){
    struct delayed_work *due=0;
    for(struct list_head *p=g_timers.next;p!=&g_timers;p=p->next){
      struct delayed_work *d=container_of(p,struct delayed_work,work.entry);
      if(d->armed && now>=d->due && !is_running(&d->work)){due=d;break;}
    }
    if(!due)break;
    due->armed=0;list_del_init(&due->work.entry);ran=1;
    where(2,(const void *)due->work.func);
    g_running[g_nrunning++]=&due->work;
    due->work.func(&due->work);
    g_nrunning--;
  }
"""+runtime[end:]
    # Do not run hundreds of NAPI rounds into a 512-frame deferred RX
    # queue before letting the station consume any of them.
    loop='for (int budget = 256; budget > 0; budget--) {'
    assert runtime.count(loop)==1
    runtime=runtime.replace(loop,loop+'''
    extern unsigned nw_rx_backlog(void);
    if (g_depth==1 && nw_rx_backlog()>=256) break;''')
    runtime+='\nint nw_wifi_work_left(void) {return g_work.next!=&g_work;}\n'
    (out / 'lx_rt_pong.c').write_text(runtime)
    pci=(shared/'src/nw_pci.c').read_text()
    pci=pci[:pci.index('int pci_alloc_irq_vectors(')]+(overlay.parent/'Vectors.inc').read_text()+pci[pci.index('void pci_free_irq_vectors('):]
    (out/'nw_pci_pong.c').write_text(pci)
    common_sources = ['src/nw_mac80211.c', 'src/nw_net.c', 'src/nw_pci.c',
        'src/nw_qrtr.c', 'src/nw_qrtr_mhi.c', 'src/nw_sta.c', 'shim/src/lx_rt.c', 'shim/src/mhi_hook.c']
    replacements = {'src/nw_net.c':out/'nw_net_pong.c','src/nw_pci.c':out/'nw_pci_pong.c','src/nw_sta.c': out / 'nw_sta_pong.c',
                    'src/nw_mac80211.c': out / 'nw_mac80211_pong.c',
                    'shim/src/lx_rt.c': out / 'lx_rt_pong.c'}
    jobs += [(replacements.get(n, shared / n), out / ('shared_' + Path(n).stem + '.o'), []) for n in common_sources]
    jobs += [(linux / ('drivers/soc/qcom/' + n + '.c'), out / (n + '.o'), []) for n in ('qmi_interface', 'qmi_encdec')]
    jobs += [(ROOT / 'drivers/PongWifi/ath11k/PongAth11k.c', out / 'PongAth11k.o', [])]
    for f in [*gen.glob('*.h'),*(src for src,_,_ in jobs)]:
        assert not re.search(r'QFPROM|EFUSE_|VDD4BLOW',f.read_text(),re.I),f
    commands = []
    def compile(job):
        src, obj, extra = job; cmd = [clang, *flags, *extra, '-c', str(src), '-o', str(obj)]
        commands.append(cmd)
        r = subprocess.run(cmd, capture_output=True, text=True)
        (out / (obj.stem + '.log')).write_text(r.stdout + r.stderr)
        return obj.name if r.returncode else None
    with ThreadPoolExecutor(a.jobs) as pool: failed = [r for r in pool.map(compile, jobs) if r]
    (out / 'compile-commands.json').write_text(json.dumps(commands, indent=2) + '\n')
    if failed: raise SystemExit('ath11k compile failures (retained .log): ' + ', '.join(failed))

    objects=[o for _,o,_ in jobs]
    def symbols(*flags):
        outp=subprocess.check_output(['llvm-nm','-j',*flags,*objects],text=True)
        return {x.strip() for x in outp.splitlines() if x.strip() and not x.endswith(':')}
    defined=symbols('--defined-only','--extern-only')
    undefined=symbols('-u')-defined
    (out / 'undefined-symbols.txt').write_text('\n'.join(undefined) + '\n')
    allowed = {'_PongWifiPollMs','_PongWifiVectors','_nw_hmac_sha1','_nw_prf','_nw_pbkdf2_sha1','_nw_aes_unwrap','_PongWifiRandom','_bzero','_memcmp','_memcpy','_memmove','_memset','_snprintf','_strchr','_strcmp','_strlen','_strncmp','_strncpy','_strtoul','_vsnprintf'}
    if set(undefined) - allowed: raise RuntimeError('unimplemented ath11k imports: ' + repr(set(undefined) - allowed))
    # Export only the documented board/station boundary. Linux shims have the
    # same C names as XNU helpers, so namespace every other defined symbol.
    exports = {'_PongWifiRandom', '_nw_wifi_where'}
    renames = {n: '_pong11_' + n[1:] for n in defined if not n.startswith('_nw_wifi_') and n not in exports}
    mapping = out / 'symbol-map.txt'; mapping.write_text(''.join(k + ' ' + v + '\n' for k, v in renames.items()))
    # ld64.lld lacks -r. Rename definitions and references in every member.
    members=[]
    for o in objects:
        dst=o.with_suffix('.wifi.o')
        subprocess.run(['llvm-objcopy','--redefine-syms='+str(mapping),o,dst],check=True)
        members.append(dst)
    objects=members
    assert symbols('--defined-only','--extern-only') == {renames.get(n,n) for n in defined}
    assert symbols('-u')-symbols('--defined-only','--extern-only') == undefined
    (out/'members').write_text(''.join(str(m)+'\n' for m in members))
    print('PASS Linux members',len(members),'namespaced',len(renames))

if __name__ == '__main__': main()
