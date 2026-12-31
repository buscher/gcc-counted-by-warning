#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Short-circuit OR chain: every access runs only when its own `len > k`
   comparison held on the same path, so the plugin proves each index in
   bounds (`len > 7` gives len >= 8, which covers ptr[7]; likewise for the
   other arms).  The chain also exercises short-circuit evaluation: once an
   arm's guard fails, the later arms are not even tested.

   Expected: 0 warnings. */
int foo(struct buffer *b)
{
    if ((b->len > 7 && b->ptr[7]) || (b->len > 12 && b->ptr[12]) ||
        (b->len > 2 && b->ptr[2])) {
        return 1;
    }
    return 0;
}