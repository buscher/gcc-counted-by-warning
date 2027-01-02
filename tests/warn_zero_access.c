#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Access on the TRUE edge of `len == 0`: the guard proves len == 0, so the
   buffer is empty and any access is out of bounds.  The plugin reports it as
   guarded-but-insufficient instead of staying silent.

   Expected: 1 warning. */
void zero_access(struct buffer *b)
{
    if (b->len == 0) {
        b->ptr[0] = 0;
    }
}