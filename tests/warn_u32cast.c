#include <stdint.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* A four-byte read at ptr[0] through an invalid cast *(uint32_t*)&b->ptr[0].
   The guard `len > 0` proves len >= 1, but the read spans [0, 4), so for
   len == 1 (or 2, 3) it runs past the end of the buffer -> reported.  The
   access size in elements comes from the MEM_REF type, and the constant
   index check accounts for it (index 0 plus a 4-element access needs
   len >= 4).

   Expected: 1 warning. */
uint32_t pointer_offset(struct buffer *b)
{
    if (b->len > 0) {
        uint32_t val = *(uint32_t *)&b->ptr[0];
        return val;
    }
    return 0;
}