#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* `len >= 1` guarantees ptr[0] is in bounds.
   Expected: 0 warnings. */
uint8_t safe_zero(struct buffer *b)
{
    if (b->len >= 1) {
        return b->ptr[0];
    }
    return 0;
}
