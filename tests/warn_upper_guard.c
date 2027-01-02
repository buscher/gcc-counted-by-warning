#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The guard `len < 5` only bounds len from above: on the true edge nothing
   is proven about a lower bound, so ptr[1] (which needs len >= 2) is not
   provably in range.  A block-final comparison on the length that does not
   raise a lower bound still marks the access as guarded-but-insufficient,
   and the plugin reports it.

   Expected: 1 warning. */
uint8_t pointer_offset(struct buffer *b)
{
    if (b->len < 5) {
        return b->ptr[1];
    }
    return 0;
}