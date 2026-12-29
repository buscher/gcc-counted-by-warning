#include <stdint.h>
#include <string.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Reading a multi-byte value at a variable offset.

   The guard `len >= offset + sizeof(uint32_t)` proves that the four bytes
   [offset, offset+4) all lie before the end of the buffer: the plugin tracks
   the affine guard expression (base = offset, 4 elements of guaranteed room)
   and the access size (the 4-byte MEM the frontend generates for the memcpy),
   so it can prove the whole read is in range.

   For comparison: with only `len >= offset + 1` the same 4-byte read would
   be reported (the guard guarantees 1 element of room, the access reaches 4).

   Expected: 0 warnings. */

uint32_t get_u32_value(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset + sizeof(uint32_t)) {
        uint32_t tmp;
        memcpy(&tmp, &b->ptr[offset], sizeof(uint32_t));
        return tmp;
    }
    return 0;
}
