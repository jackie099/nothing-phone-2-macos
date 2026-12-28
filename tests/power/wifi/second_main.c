// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Own variables only, in the ordinary section. RESET as Restart.h does it. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern char first[] __asm("section$start$__DATA$__pong11"), last[] __asm("section$end$__DATA$__pong11");
extern unsigned long life(int *);
static unsigned long reads, stop; static jmp_buf out;
void clock_read(void) { if (++reads == stop) longjmp(out, 1); }
int main(int argc, char **argv) {
  size_t n = last - first; char *keep = malloc(n); memcpy(keep, first, n); int deep = 0;
  unsigned long whole = life(&deep), all = reads; fprintf(stderr, "PASS one life: %lu looks at the clock, waits %d deep, %zu bytes of variables\n", all, deep, n);
  int lives = argc > 1 ? atoi(argv[1]) : 12;
  for (int i = 0; i < lives; i++) {
    memcpy(first, keep, n); reads = 0; stop = 1 + all / lives * i + (i * 7919) % 97;
    if (!setjmp(out)) { life(&deep); fprintf(stderr, "FAIL not broken off\n"); return 1; }
#ifndef FORGETFUL
    memcpy(first, keep, n);
#endif
    reads = stop = 0; unsigned long again = life(&deep);
    if (again != whole || reads != all) { fprintf(stderr, "FAIL life %d is another one\n", i); return 1; } }
  fprintf(stderr, "PASS %d lives after one that was broken off are like the first\n", lives); return 0; }
