/* Minimal demonstration of the counted_by bounds-checking GCC plugin.
 *
 * Build it with the plugin (see the Makefile in this directory):
 *
 *     make
 *
 * The plugin flags the access in read_at_two(): the guard `len >= 2` only
 * guarantees that len is *at least* 2, so when len == 2 the expression
 * ptr[2] reads one element past the end of the counted-by array.  Compiling
 * emits a diagnostic such as:
 *
 *   example.c:NN:CC: warning: counted-by-bounds: index 2 may be out of
 *   bounds: counted-by length 'len' is only known to be at least 2
 *
 * main() below happens to set len == 3, so the program itself runs without
 * faulting; the warning is about the *potential* problem that the compiler
 * cannot rule out from the code alone.
 */

#include <stdint.h>
#include <stdio.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* The plugin warns about the ptr[2] access below. */
int read_at_two(struct buffer *b)
{
    if (b->len >= 2) {
        return b->ptr[2];
    }
    return -1;
}

int main(void)
{
    uint8_t storage[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    struct buffer b = {.ptr = storage, .len = 3};

    /* At runtime len == 3, so ptr[2] (== storage[2] == 30) is genuinely in
       bounds; the compile-time warning is about the general case. */
    printf("read_at_two -> %d\n", read_at_two(&b));
    return 0;
}