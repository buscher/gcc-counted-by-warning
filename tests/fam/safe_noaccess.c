#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* No array access at all.
   Expected: 0 warnings. */
uint32_t safe_noaccess(struct buffer *b)
{
    return b->len;
}
