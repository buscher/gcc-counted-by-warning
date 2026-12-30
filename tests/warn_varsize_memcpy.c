#include <stdint.h>
#include <string.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Variable-size copies: the guard proves room relative to a variable index,
   and the copy length is a runtime value bounded by a comparison of its own.

     - match_foo:      `len >= offset + size` relates the length to the very
                       same two-variable expression the copy spans, so the
                       copy is exactly covered by the guard -> no warning.
     - match_foo_warn: `len >= offset + sizeof(uint32_t)` proves only 4
                       elements of room at `offset`, while `size <= 8` lets
                       the copy reach 8 -> reported.

   Expected: 1 warning (from match_foo_warn only). */
uint64_t match_foo(struct buffer *b, uint32_t offset, size_t size)
{
    if (b->len >= offset + size && size <= sizeof(uint64_t)) {
        uint64_t val = 0;
        memcpy(&val, &b->ptr[offset], size); /* no warning */
        return val;
    }
    return 0;
}

uint64_t match_foo_warn(struct buffer *b, uint32_t offset, size_t size)
{
    if (b->len >= offset + sizeof(uint32_t) && size <= sizeof(uint64_t)) {
        uint64_t val = 0;
        memcpy(&val, &b->ptr[offset], size); /* warning */
        return val;
    }
    return 0;
}