#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The off-by-one loop: `i <= len` lets i == len through, so the access on
   the final iteration is one past the end.

   Expected: 1 warning. */
uint32_t loop_off_by_one(struct buffer *b)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i <= b->len; i++) {
        s += b->ptr[i];
    }
    return s;
}