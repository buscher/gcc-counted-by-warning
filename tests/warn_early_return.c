#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The early-return guard `len < 2` proves len >= 2 on the edge it falls
   through (the access side): ptr[0] and ptr[1] are then provably in range,
   but ptr[2] needs len >= 3, which only len >= 2 does not prove -> exactly
   one warning, for ptr[2].

   Expected: 1 warning. */
uint32_t pointer_offset(struct buffer *b)
{
    if (b->len < 2) {
        return 0;
    }
    return b->ptr[0] + b->ptr[1] + b->ptr[2];
}