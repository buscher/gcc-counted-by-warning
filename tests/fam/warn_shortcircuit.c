#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* Short-circuit guard: both accesses only run when `len >= 1` (which the
   compiler lowers to `len != 0` for an unsigned length, and which the plugin
   propagates as a lower bound of 1).

     - ptr[len - 1]  is then always safe (len-1 >= 0 and < len)  -> no warning.
     - ptr[len - 2]  is NOT safe: when len == 1 the index len-2
                     wraps to all-ones, so it must be warned about.

   Expected: 1 warning (the ptr[len - 2] access only). */
int foo(struct buffer *b)
{
    if (b->len >= 1 && (b->ptr[b->len - 1] == 1 || b->ptr[b->len - 2] == 1)) {
        return 1;
    }
    return 0;
}
