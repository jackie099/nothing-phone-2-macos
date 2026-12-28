// SPDX-License-Identifier: BSD-2-Clause-Patent
// Just enough of the kernel for usb-test: any number of waiting threads, one lock for all events, real time.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef void *event_t;
typedef struct waiter *thread_t;
enum {THREAD_UNINT,TIMEOUT_URGENCY_SYS_NORMAL,THREAD_AWAKENED};
#define THREAD_CONTINUE_NULL 0
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_SEC 1000000000ull
thread_t current_thread(void);
void thread_wakeup(event_t e);
void clear_wait(thread_t t,int why);
void assert_wait_timeout_with_leeway(event_t e,int i,int u,uint32_t n,uint32_t leeway,uint32_t scale);
void thread_block(int c);
uint64_t mach_absolute_time(void);
void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns);
void delay(int us);
#ifdef __cplusplus
}
#endif
