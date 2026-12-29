#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* ptr[len] is one-past-the-end, always out of bounds.
   Expected: 1 warning. */
uint8_t warn_len(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[b->len];
    }
    return 0;
}
