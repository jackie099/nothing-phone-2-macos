// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
unsigned bt_client(void);
void bt_ring(void); // something changed for the radio thread
int bt_irq_allow(int); // -1 asks
void bt_irq_text(char *, unsigned);
unsigned bt_take(unsigned, uint8_t *, unsigned);
bool bt_give(unsigned, const uint8_t *, unsigned);
bool bt_prepare(void);
void bt_unprepare(void);
int bt_online(void);
bool bt_pause(void);
void bt_offline(int);
bool bt_park(void);
bool bt_needed(void);
bool bt_rearm(void);
void bt_mending(bool);
void bt_identity(const void *, unsigned, uint8_t *);
unsigned pong_bt_metric(unsigned);
unsigned pong_bt_trace_head(void);
unsigned pong_bt_trace_line(unsigned, char *, unsigned);
#define BT_TRACE_ROWS 128u
#define BT_TRACE_LINE 48u
#ifdef __cplusplus
}
#endif
