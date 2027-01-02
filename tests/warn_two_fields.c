#include <stddef.h>
#include <stdint.h>

/* Two independent counted-by buffers, both actually accessed.  The guard is
   on `n` only: p[2] under `n < 5` is guarded-but-insufficient and must warn,
   while q[2] is unguarded w.r.t. `m` and must NOT inherit the `n` guard's
   guarded-but-insufficient flag (the flag is scoped per length field).
   Expected: 1 warning (the p access only). */
struct a {
    uint8_t *p __attribute__((counted_by(n)));
    size_t n;
};

struct b {
    uint8_t *q __attribute__((counted_by(m)));
    size_t m;
};

uint8_t warn_two_fields(struct a *a, struct b *b)
{
    if (a->n < 5) {
        uint8_t x = a->p[2]; /* n < 5 does not prove n >= 3: warn */
        return x + b->q[2];  /* unguarded w.r.t. m: silent */
    }
    return 0;
}