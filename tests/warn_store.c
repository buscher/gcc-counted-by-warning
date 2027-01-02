#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Stores are accesses too: `len >= 2` does not cover a write to ptr[2],
   which needs len >= 3.

   Expected: 1 warning. */
void store_past_end(struct buffer *b)
{
    if (b->len >= 2) {
        b->ptr[2] = 7;
    }
}