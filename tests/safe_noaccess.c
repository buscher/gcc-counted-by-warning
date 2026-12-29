#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* No array access at all.
   Expected: 0 warnings. */
uint32_t safe_noaccess(struct buffer *b)
{
    return b->len;
}
