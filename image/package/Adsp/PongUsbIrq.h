/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The USB worker (Usb/PongUsb.cpp) and the network worker (scripts/PongEthernet.cpp) sleep until there is something to do.
 * What wakes them, and how to switch it off: see PongUsbIrq.c. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

// The USB worker. Each round: seen(), look at everything, rest().
void pong_usbirq_open(volatile uint32_t *size_register,uint32_t bytes); // the event buffer's size register, bit 31 masks its interrupt
void pong_usbirq_close(void);                           // before the controller stops
void pong_usbirq_again(void);                           // it runs again, bit 31 of the size register is set
unsigned pong_usbirq_seen(void);
bool pong_usbirq_sleeps(void);                          // the interrupt has proven itself: no polling needed
void pong_usbirq_event(void);                           // an event is there, and has not been taken yet
void pong_usbirq_rest(unsigned seen,bool found,unsigned poll,unsigned nap);     // milliseconds: the old rhythm, the longest sleep
// "Tell me about the next frame." True: look once more now, the flag is up. False: the worker polls anyway.
bool pong_usbirq_want_frames(void);
void pong_usbirq_frame(void);                           // whoever has queued a frame, any thread
void pong_usbirq_ring(void);                            // whoever has something else for the worker

// The network worker, the same way. Nothing but our own threads can ring here, so it needs no proof.
unsigned pong_usbnet_seen(void);
bool pong_usbnet_want(void);
void pong_usbnet_frame(void);
void pong_usbnet_ring(void);
void pong_usbnet_rest(unsigned seen,unsigned poll,unsigned nap);

// osfmk/console/serial_console.c: one call of the bell for the next line in the RAM log.
void pong_ramlog_listen(void (*bell)(void));
void pong_ramlog_want(void);
#ifdef __cplusplus
}
#endif
