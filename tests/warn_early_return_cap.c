#include <stdint.h>
#include <string.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* An early-return guard on the copy size caps that size on every path that
   reaches the copy: `size > 8; return` leaves size <= 8 behind, so a copy
   of up to 8 bytes is analysed against the room proven at the index.

     - match_foo:         cap `size > 8` (size <= 8), room `len >= off + 4`
                          proves only 4 elements -> the copy may overrun
                          -> warning.
     - match_foo_covered: cap `size > 4` (size <= 4) with the same 4 elements
                          of room -> the cap covers the room -> no warning.
     - match_foo_ge:      cap written as `size >= 9`, the same relation as
                          `size > 8` -> warning.

   Expected: 2 warnings. */
uint64_t match_foo(struct buffer *b, uint32_t off, size_t size)
{
    if (size > 8) {
        return 0;
    }
    if (b->len >= off + 4) {
        uint64_t val = 0;
        memcpy(&val, &b->ptr[off], size); /* warning */
        return val;
    }
    return 0;
}

uint64_t match_foo_covered(struct buffer *b, uint32_t off, size_t size)
{
    if (size > 4) {
        return 0;
    }
    if (b->len >= off + 4) {
        uint64_t val = 0;
        memcpy(&val, &b->ptr[off], size); /* no warning */
        return val;
    }
    return 0;
}

uint64_t match_foo_ge(struct buffer *b, uint32_t off, size_t size)
{
    if (size >= 9) {
        return 0;
    }
    if (b->len >= off + 4) {
        uint64_t val = 0;
        memcpy(&val, &b->ptr[off], size); /* warning */
        return val;
    }
    return 0;
}
