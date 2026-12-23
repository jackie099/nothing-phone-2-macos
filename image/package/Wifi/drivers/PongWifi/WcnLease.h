// SPDX-License-Identifier: BSD-2-Clause-Patent
// Serialize BT with entry into Wi-Fi phase 1. After that transition,
// Wi-Fi owns supplies and XO through coldLink; BT requires stable Wi-Fi.
// In phase 9 the Wi-Fi worker can always assert PERST# and drop WLAN_EN.
static unsigned wcnBusy;
struct WcnLease {
    bool held=!__atomic_exchange_n(&wcnBusy,1u,__ATOMIC_ACQ_REL);
    ~WcnLease() { if (held) __atomic_store_n(&wcnBusy,0u,__ATOMIC_RELEASE); }
};
