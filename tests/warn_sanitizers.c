#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct pbuf {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

struct fbuf {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* Under -fsanitize=address,undefined the compiler reshapes index handling
   in ways a plain build does not produce, and the analysis must cope:

     - the frontend duplicates the SSA name of a variable index
       (`off.1 = off`), so the guard tracks the original name while the
       access uses the copy (san_memcpy_var);
     - signed index arithmetic is wrapped in `.UBSAN_CHECK_ADD` internal
       calls, hiding the `base + delta` relation from a decoder that only
       recognises plain PLUS_EXPR assignments (san_signed_idx);
     - sanitizer passes emit address-computation statements (`&a[i]`)
       next to the real access; those must not be mistaken for accesses
       themselves, so san_fam_len is reported exactly once, not two or
       three times.

   Expected: 3 warnings (one per function). */

/* An 8-byte copy where the guard proves only 4 elements of room. */
uint64_t san_memcpy_var(struct pbuf *b, uint32_t off, size_t size)
{
    if (b->len >= off + 4 && size <= 8) {
        uint64_t v = 0;
        memcpy(&v, &b->ptr[off], size);
        return v;
    }
    return 0;
}

/* ptr[len] is one-past-the-end, always out of bounds. */
uint8_t san_fam_len(struct fbuf *b)
{
    if (b->len >= 2) {
        return b->ptr[b->len];
    }
    return 0;
}

/* The guard proves 4 elements of room past the signed index `i`, but the
   access reads element i + 4. */
uint8_t san_signed_idx(struct pbuf *b, int i)
{
    if (b->len >= i + 4) {
        return b->ptr[i + 4];
    }
    return 0;
}
