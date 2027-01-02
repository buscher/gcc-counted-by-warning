#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The classic counted-by loop: `i < len` proves i <= len - 1, so every
   access ptr[i] is in range.

   Expected: 0 warnings. */
uint32_t safe_loop(struct buffer *b)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < b->len; i++) {
        s += b->ptr[i];
    }
    return s;
}