// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#ifdef KERNEL
#ifdef __cplusplus
extern "C" {
#endif
uint32_t adspRead(const volatile uint32_t *);
void adspWrite(volatile uint32_t *,uint32_t);
void adspByte(volatile uint8_t *,uint8_t);
#ifdef __cplusplus
}
#endif
#else
static inline uint32_t adspRead(const volatile uint32_t *p){return *p;}
static inline void adspWrite(volatile uint32_t *p,uint32_t v){*p=v;}
static inline void adspByte(volatile uint8_t *p,uint8_t v){*p=v;}
#endif
static inline uint8_t readByte(const volatile uint8_t *p) {
    uintptr_t a=(uintptr_t)p;
    return adspRead((const volatile uint32_t *)(a&~(uintptr_t)3)) >> (8*(a&3));
}
