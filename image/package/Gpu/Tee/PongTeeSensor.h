/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_TEE_SENSOR_H
#define PONG_TEE_SENSOR_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The fingerprint sensor's supply on or off; a reset that waits reset_ms afterwards (0: none, but always one after switching on); the
 * level of its interrupt line. May sleep. 0 or an errno. One caller at a time. */
int pong_tee_sensor(bool on,unsigned reset_ms,uint32_t *level);
#ifdef __cplusplus
}
#endif
extern uint32_t pong_tee_sensor_seen;      /* the supply's own answer after the last switching on: mV, on << 16 */
#endif
