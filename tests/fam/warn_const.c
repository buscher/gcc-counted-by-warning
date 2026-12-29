#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* `len >= 2` does NOT guarantee `len > 2`, so ptr[2] may be out of bounds.
   Expected: 1 warning. */
uint8_t warn_const(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[2];
    }
    return 0;
}
