#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* `len + 1` is always at or past the end of the array.
   Expected: 1 warning. */
uint8_t warn_plus(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[b->len + 1];
    }
    return 0;
}
