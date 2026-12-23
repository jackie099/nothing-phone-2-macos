// SPDX-License-Identifier: BSD-2-Clause-Patent
// Second, private instance of the ADSP transport for the sensor DSP. The sources are shared, the symbols and
// the "denied" flag behind them are not, so a fault on this link can never stop the battery or audio link.
#pragma once
#define adspRead slpiRead
#define adspWrite slpiWrite
#define adspByte slpiByte
#define qcom_smem_partition slpi_smem_partition
#define qcom_smem_find slpi_smem_find
#define qcom_smem_alloc slpi_smem_alloc
#define qcom_smem_read32 slpi_smem_read32
#define qcom_smem_write32 slpi_smem_write32
#define qcom_smp2p_init_out slpi_smp2p_init_out
#define qcom_smp2p_add_entry slpi_smp2p_add_entry
#define qcom_smp2p_update slpi_smp2p_update
#define qcom_smp2p_out_value slpi_smp2p_out_value
#define qcom_smp2p_check_in slpi_smp2p_check_in
#define qcom_smp2p_find_in slpi_smp2p_find_in
#define qcom_smp2p_in_value slpi_smp2p_in_value
#define qcom_smp2p_service slpi_smp2p_service
#define qcom_qmp_init slpi_qmp_init
#define qcom_qmp_step slpi_qmp_step
#define qcom_qmp_send slpi_qmp_send
#define qcom_glink_init slpi_glink_init
#define qcom_glink_set_rx slpi_glink_set_rx
#define qcom_glink_channel slpi_glink_channel
#define qcom_glink_poll slpi_glink_poll
#define qcom_glink_send slpi_glink_send
#define qcom_glink_rx_avail slpi_glink_rx_avail
#define qcom_glink_tx_avail slpi_glink_tx_avail
