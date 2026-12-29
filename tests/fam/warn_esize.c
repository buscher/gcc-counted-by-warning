#include <stdint.h>

struct buffer {
    uint32_t len;
    uint32_t ptr[] __attribute__((counted_by(len)));
};

/* Element size is 4 bytes.  `len >= 2` does NOT guarantee `len > 2`, so
   ptr[2] may be out of bounds.  Exercises a non-byte element type (the
   element size reaches the plugin as the 4th .ACCESS_WITH_SIZE argument).
   Expected: 1 warning. */
uint32_t warn_esize(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[2];
    }
    return 0;
}
