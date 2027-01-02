#include <stddef.h>
#include <stdint.h>

/* Two independent counted-by buffers, both actually accessed somewhere in
   the function so that both length fields are registered.  The `n < 5`
   guard injects the guarded-but-insufficient flag for `n` on its true
   edge; the unguarded q[2] there must NOT inherit it (nothing is proven
   about `m`), and the p[2] on the false edge runs with n >= 5.  The flag
   is scoped per length field, so both accesses stay silent.
   Expected: 0 warnings. */
struct a {
    uint8_t *p __attribute__((counted_by(n)));
    size_t n;
};

struct b {
    uint8_t *q __attribute__((counted_by(m)));
    size_t m;
};

uint8_t safe_two_fields(struct a *a, struct b *b)
{
    if (a->n < 5) {
        return b->q[2]; /* unguarded w.r.t. m: silent */
    }
    return a->p[2]; /* false edge: n >= 5 covers index 2: silent */
}