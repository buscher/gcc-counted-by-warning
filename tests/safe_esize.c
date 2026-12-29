#include <stdint.h>

struct buffer {
    uint32_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Element size is 4 bytes.  `len >= 3` guarantees `len > 2`, so ptr[2]
   (byte offset 8) is in bounds.
   Expected: 0 warnings. */
uint32_t safe_esize(struct buffer *b)
{
    if (b->len >= 3) {
        return b->ptr[2];
    }
    return 0;
}