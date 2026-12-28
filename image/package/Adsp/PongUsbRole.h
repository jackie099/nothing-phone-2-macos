/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The switch of the USB port's host role, between the USB worker (Usb/Host/PongHostRole.h) and whoever sets it. See PongUsbRole.c. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool pong_usb_host_armed(void);                         // the boot arguments pong_usb_host=1 and pong-active=1
uint32_t pong_usb_host_quirks(void);                    // controller settings for the host role, bits as in setCoreRole()
bool pong_usb_host_wanted(unsigned *changes);           // the switch, and how often somebody has set it
void pong_usb_host_report(unsigned role,bool source,unsigned mode,bool hosting,const char *last,uint32_t port1,uint32_t port2,uint32_t fault,
    uint32_t irqs);
#ifdef __cplusplus
}
#endif
