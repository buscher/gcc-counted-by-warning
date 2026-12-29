#include <stdint.h>

struct buffer {
    char *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Trim loops: both functions run inside `while (len > 0)`, so the plugin's
   dataflow proves a lower bound of 1 on `len` at the accesses.

     - ltrim reads ptr[0]   (constant index 0, and `len > 0` guarantees it is
       in range; the `ptr++` just moves the base along with the shrinking
       length, keeping ptr[len] the end of the data).
     - rtrim reads ptr[len - 1]  (index len-1: `len > 0` guarantees len-1 >= 0
       and len-1 < len).

   The length is decremented inside the loop, but the guard is re-evaluated
   on every iteration, so the bound holds at every access.
   Expected: 0 warnings. */
void ltrim(struct buffer *b)
{
    while (b->len > 0) {
        if (b->ptr[0] == ' ') {
            b->len--;
            b->ptr++;
        } else {
            break;
        }
    }
}

void rtrim(struct buffer *b)
{
    while (b->len > 0) {
        if (b->ptr[b->len - 1] == ' ') {
            b->len--;
        } else {
            break;
        }
    }
}
