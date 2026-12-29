#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* `len >= 3` guarantees `len - 3 >= 0` and `len - 3 < len`.
   Expected: 0 warnings. */
uint8_t safe_minus(struct buffer *b)
{
    if (b->len >= 3) {
        return b->ptr[b->len - 3];
    }
    return 0;
}
