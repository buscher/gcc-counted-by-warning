#include <stdint.h>

struct buffer {
    uint32_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Element size is 4 bytes.  `len >= 2` does NOT guarantee `len > 2`, so
   ptr[2] (byte offset 8) may be out of bounds.  Exercises the path that
   divides a byte offset by the element size to recover the index.
   Expected: 1 warning. */
uint32_t warn_esize(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[2];
    }
    return 0;
}