#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Three loop shapes over the same counted-by buffer.

   - contains_warn: the header test `i <= len` lets i == len through, so
     the final iteration reads one past the end -> warning.
   - contains: the strict `i < len` guard proves every access in range
     -> no warning.
   - contains_break: the header says `i <= len`, but the mid-body
     `if (i >= len) break;` guard means the access only ever runs with
     i < len (the guard's FALSE edge proves i + 1 <= len) -> no warning.

   Expected: 1 warning (contains_warn only). */
uint32_t contains_warn(struct buffer *b)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i <= b->len; i++) {
        sum += b->ptr[i];
    }
    return sum;
}

uint32_t contains(struct buffer *b)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < b->len; i++) {
        sum += b->ptr[i];
    }
    return sum;
}

uint32_t contains_break(struct buffer *b)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i <= b->len; i++) {
        if (i >= b->len) {
            break;
        }
        sum += b->ptr[i];
    }
    return sum;
}