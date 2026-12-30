#include <stdint.h>
#include <string.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* memchr scans a counted-by buffer for a byte: the scan length is an access
   of the buffer.  A guard on the length proves 4 elements of room while the
   scan length is bounded by 8, so the scan may run past the end.

   glibc wraps memchr in a _Generic-based macro under C23 (and fortifies it
   at -O1+), which moves the statement's location into a system header where
   GCC would otherwise drop the diagnostic; the checker falls back to the
   defining statement of the buffer pointer, so the warning is still emitted
   and attributed to user code.

     - match_foo:       glibc `memchr`, length bounded by `size <= 8`
                        against 4 elements of room -> warning.
     - match_foo_safe:  `len >= 8` covers the 8-byte scan -> no warning.
     - match_foo_builtin: same case spelled `__builtin_memchr` -> warning.

   Expected: 2 warnings. */
const void *match_foo(struct buffer *b, size_t size, int c)
{
    if (b->len >= 4 && size <= 8) {
        return memchr(b->ptr, c, size); /* warning */
    }
    return 0;
}

const void *match_foo_safe(struct buffer *b, size_t size, int c)
{
    if (b->len >= 8 && size <= 8) {
        return memchr(b->ptr, c, size); /* no warning */
    }
    return 0;
}

const void *match_foo_builtin(struct buffer *b, size_t size, int c)
{
    if (b->len >= 4 && size <= 8) {
        return __builtin_memchr(b->ptr, c, size); /* warning */
    }
    return 0;
}
