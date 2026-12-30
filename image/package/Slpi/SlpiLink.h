/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Between the DSP worker (Slpi.cpp) and the sysctl and device side (SlpiControl.c). */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {SlpiOff, SlpiUpload, SlpiChecking, SlpiArmed, SlpiStarting, SlpiLive, SlpiStopped, SlpiFailed};
enum {SlpiRouter, SlpiRpc, SlpiChannels};      /* IPCRTR, fastrpcglink-apps-dsp */
#define SLPI_TX_MAX 4096u                       /* our messages: QRTR control and requests, 40 byte RPC messages */
#define SLPI_RX_MAX 0x4400u                     /* the largest intent stock offers on IPCRTR */
#define SLPI_RPC_INTENT 1024u
#define SLPI_ROUTER_INTENTS 12u
#define SLPI_RPC_INTENTS 16u
#define SLPI_ARENA_PAGES 256u                   /* 16 KiB each: 4 MiB shared with the DSP */
#define SLPI_ARENA_PAGE 16384u
#define SLPI_ARENA_IOVA 0x90000000u

void slpi_state(unsigned);
unsigned slpi_current(void);
void slpi_release_image(void);
void slpi_received(unsigned channel,const uint8_t *data,uint32_t length);
bool slpi_next(unsigned channel,uint8_t *to,uint32_t *length);
bool slpi_client(void);
uint8_t *slpi_intents(unsigned channel);
void slpi_queue_counts(unsigned *rx_waiting,unsigned *rx_dropped);

int slpi_launch(const uint8_t *image,bool start);
void slpi_cancel(void);
int slpi_summary(char *out,unsigned size);
int slpi_sleep_stats(char *out,unsigned size);
unsigned slpi_dsps_awake(void);
bool slpi_channel_up(unsigned channel);
uint8_t *slpi_arena(unsigned page);             /* null until the DSP mapping is live */
void slpi_arena_sync(const uint8_t *at,unsigned length);
#ifdef __cplusplus
}
#endif
