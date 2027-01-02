#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Two early-return guards refine the bound: after `len < 2` and `len < 5`
   the fall-through proves len >= 5, so ptr[3] and ptr[4] are in range but
   ptr[5] is not provably so.

   Expected: 1 warning. */
uint32_t early_return_chain(struct buffer *b)
{
    if (b->len < 2) {
        return 0;
    }
    if (b->len < 5) {
        return 0;
    }
    return b->ptr[3] + b->ptr[4] + b->ptr[5];
}