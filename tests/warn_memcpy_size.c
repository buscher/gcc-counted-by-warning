#include <stdint.h>
#include <string.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The size-aware mem* check: memcpy of 8 elements under `len >= 4` has only
   4 elements proven, so the copy may run past the end.

   Expected: 1 warning. */
void copy_in(struct buffer *b, const void *src)
{
    if (b->len >= 4) {
        memcpy(b->ptr, src, 8);
    }
}