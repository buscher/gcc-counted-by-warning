#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Two combined guards: `len > 1` proves len >= 2 on its true edge, the
   second condition `len < 5` only bounds from above.  The access ptr[2]
   needs len >= 3, but only len >= 2 is proven, so len == 2 leaves the
   index one past the end -> reported ("len 2 is not enough").

   Expected: 1 warning. */
uint8_t pointer_offset(struct buffer *b)
{
    if (b->len > 1 && b->len < 5) {
        return b->ptr[2];
    }
    return 0;
}