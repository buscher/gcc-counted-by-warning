#include <stdint.h>

struct buffer {
    uint32_t len;
    uint8_t ptr[] __attribute__((counted_by(len)));
};

/* No guard at all: strictly speaking len could be 0, so even ptr[0] is not
   guaranteed valid.  The plugin deliberately does NOT warn here: unguarded
   accesses would produce too many warnings, since real code usually proves
   the length nonzero by means this simple analysis does not follow.
   Expected: 0 warnings. */
uint8_t safe_unguarded(struct buffer *b)
{
    return b->ptr[0];
}
