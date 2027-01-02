#include <assert.h>
#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* assert(len >= 4) keeps the program alive only while len >= 4, so on the
   surviving path ptr[3] is in range but ptr[4] is one past the end.

   Expected: 1 warning. */
uint32_t assert_idiom(struct buffer *b)
{
    assert(b->len >= 4);
    return b->ptr[3] + b->ptr[4];
}