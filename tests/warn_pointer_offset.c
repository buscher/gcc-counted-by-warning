#include <stdint.h>
#include <string.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The guard and the access share the index expression `2 + (long)&offset`
   (the address of the local `offset`, widened to `long`, plus 2):

     - guard:  `len >= base + 2` proves two elements of room past the index
               base `base = (long)&offset`;
     - access: `ptr[base + 2]` reads one element, i.e. up to (but not
               including) `base + 3`.

   Two elements of guaranteed room do not cover a read that reaches
   `base + 3`, so the access is reported.

   Expected: 1 warning (from pointer_offset). */

uint8_t pointer_offset(struct buffer *b, int offset)
{
    if (b->len >= 2 + (long)&offset) {
        return b->ptr[2 + (long)&offset];
    }
    return 0;
}