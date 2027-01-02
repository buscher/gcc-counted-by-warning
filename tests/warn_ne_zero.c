#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* `len != 0` proves len >= 1 on the true edge, so ptr[0] is in range but
   ptr[1] is not provably so.

   Expected: 1 warning. */
uint32_t ne_zero(struct buffer *b)
{
    if (b->len != 0) {
        return b->ptr[0] + b->ptr[1];
    }
    return 0;
}