#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* A strided loop is still in bounds: the guard `i < len` proves
   i + 1 <= len on the loop body, and the access ptr[i] reads exactly one
   element at index i.  The step `i += 2` only skips elements; it never
   reads past the guard.  Expected: 0 warnings. */
uint32_t safe_loop_step2(struct buffer *b)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < b->len; i += 2) {
        s += b->ptr[i];
    }
    return s;
}