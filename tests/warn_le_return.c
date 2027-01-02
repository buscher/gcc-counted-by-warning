#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The `<=` early-return variant: `if (len <= 2) return;` falls through with
   len >= 3, so ptr[2] is in range but ptr[3] needs len >= 4.

   Expected: 1 warning. */
uint32_t le_return(struct buffer *b)
{
    if (b->len <= 2) {
        return 0;
    }
    return b->ptr[2] + b->ptr[3];
}