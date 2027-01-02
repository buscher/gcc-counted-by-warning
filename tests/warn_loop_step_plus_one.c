#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Same strided loop as safe_loop_step2.c, but the access reaches one
   element past the loop variable: on the final iteration i can be len - 1
   (whenever len is odd), so ptr[i + 1] is ptr[len] — out of bounds.  The
   guard only guarantees 1 element of room, this access needs 2.
   Expected: 1 warning. */
uint32_t loop_step_plus_one(struct buffer *b)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < b->len; i += 2) {
        s += b->ptr[i + 1];
    }
    return s;
}