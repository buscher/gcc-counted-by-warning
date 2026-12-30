#include <stdint.h>

struct pbuf {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

struct fbuf {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* In-bounds accesses must stay silent under -fsanitize=address,undefined
   just as in a plain build: the sanitizer reshaping must not manufacture
   false positives.

   Expected: 0 warnings. */

/* Strict guard: off < len proves the access in bounds. */
uint8_t safe_varindex(struct pbuf *b, uint32_t off)
{
    if (b->len > off) {
        return b->ptr[off];
    }
    return 0;
}

/* Constant reads inside the proven room. */
uint32_t safe_const(struct pbuf *b)
{
    if (b->len >= 4) {
        return b->ptr[0] | (b->ptr[1] << 8) | (b->ptr[2] << 16) |
               ((uint32_t)b->ptr[3] << 24);
    }
    return 0;
}

/* len - 1 is the last element of a non-empty buffer. */
uint8_t safe_fam_last(struct fbuf *b)
{
    if (b->len >= 1) {
        return b->ptr[b->len - 1];
    }
    return 0;
}
