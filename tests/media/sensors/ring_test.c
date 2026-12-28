#include "SlpiRing.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
int main(void) {
    uint8_t store[1000], in[600], out[600];
    struct slpi_ring r = {store, sizeof store, 0, 0, 0};
    uint32_t lengths[200], head = 0, tail = 0, refused = 0; uint8_t first[200]; struct slpi_frame f;
    srand(1);
    for (int i = 0; i < 200000; i++) {
        if (rand() % 2) {
            uint32_t n = (uint32_t)rand() % 600; memset(in, i & 255, n);
            bool room = n + 3 + 8 <= sizeof store - r.used, ok = slpi_ring_put(&r, (uint16_t)(n & 1), in, n);
            if (room) assert(ok);
            if (ok) {assert(tail - head < 200); lengths[tail % 200] = n; first[tail++ % 200] = i & 255;} else refused++;
        } else if (slpi_ring_peek(&r, &f)) {
            uint32_t n = lengths[head % 200]; assert(head != tail && f.length == n && f.channel == (n & 1) && !f.zero);
            slpi_ring_look(&r, sizeof f, out, n); for (uint32_t k = 0; k < n; k++) assert(out[k] == first[head % 200]);
            slpi_ring_pop(&r, &f); head++;
        } else assert(head == tail && !r.used);
    }
    assert(refused == r.dropped && refused && !slpi_ring_put(&r, 0, in, 0xffffffffu));
    puts("PASS frame ring");
}
