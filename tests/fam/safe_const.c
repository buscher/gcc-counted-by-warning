#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* `len >= 3` guarantees `len > 2`, so ptr[2] is in bounds.
   Expected: 0 warnings. */
uint8_t safe_const(struct buffer *b)
{
    if (b->len >= 3) {
        return b->ptr[2];
    }
    return 0;
}
