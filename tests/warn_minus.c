#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* With `len >= 2`, the index `len - 3` can be negative (wraps) when len==2.
   Expected: 1 warning. */
uint8_t warn_minus(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[b->len - 3];
    }
    return 0;
}
