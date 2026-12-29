#include <stdint.h>
#include <string.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Reading a multi-byte value with a too-short guard.

   The guard `len >= offset + sizeof(uint8_t)` only proves that ONE element
   of room is available before the end of the buffer, but the memcpy reads
   FOUR bytes (the frontend generates a single 4-byte MEM for it).  When
   offset == len - 1 the read spans [len-1, len+3) — past the end.

   Note the size_t arithmetic: `offset + sizeof(uint8_t)` widens both
   operands to 64-bit, so the comparison sees a converted length; the plugin
   follows the conversion chain to recognise the length side of the guard.

   The four-byte access reaches the plugin either as a MEM_REF (the usual
   shape) or, on GCC versions that keep `memcpy` as a builtin call this
   early (e.g. 16 at -O1), as a `__builtin___memcpy_chk` call; both forms
   are recognised.

   (The companion test safe_u32read.c shows the safe form, guarded by
   `len >= offset + sizeof(uint32_t)`.)

   Expected: 1 warning. */

uint32_t get_u32_value_warn(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset + sizeof(uint8_t)) {
        uint32_t tmp;
        memcpy(&tmp, &b->ptr[offset], sizeof(uint32_t));
        return tmp;
    }
    return 0;
}
