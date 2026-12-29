#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Variable-index guards: the index is the runtime value `offset`, so the
   plugin tracks what a guard proves about `offset` relative to `len`.

     - get_value:      `if (len > offset)` proves offset < len at the access
                       (the frontend emits this as `offset < len`), so the
                       index is provably in range -> no warning.
     - get_value_warn: `if (len >= offset)` only proves offset <= len, so
                       offset == len — one past the last element — is
                       possible -> the access is reported.

   Expected: 1 warning (from get_value_warn only). */

uint8_t get_value(struct buffer *b, uint32_t offset)
{
    if (b->len > offset) {
        return b->ptr[offset];
    }
    return 0;
}

uint8_t get_value_warn(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset) {
        return b->ptr[offset];
    }
    return 0;
}
