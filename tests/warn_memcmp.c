#include <stdint.h>
#include <string.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Both functions compare the four bytes at ptr[offset] against "foo" with
   memcmp.  The guard decides whether those four bytes are inside the buffer:

     - match_foo:      `len >= offset + sizeof("foo")` (4) proves four bytes
                       of room at ptr[offset], so the memcmp is in bounds ->
                       no warning.
     - match_foo_warn: `len >= offset + sizeof("fo")` (3) proves only three
                       bytes, but the memcmp still reads four (sizeof("foo")),
                       so ptr[offset + 3] may be out of bounds -> reported.

   Expected: 1 warning (from match_foo_warn only). */

int match_foo(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset + sizeof("foo") &&
        memcmp(&b->ptr[offset], "foo", sizeof("foo")) == 0) {
        return 1;
    }
    return 0;
}

int match_foo_warn(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset + sizeof("fo") &&
        memcmp(&b->ptr[offset], "foo", sizeof("foo")) == 0) {
        return 1;
    }
    return 0;
}
