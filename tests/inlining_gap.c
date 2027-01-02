#include <stdint.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Interprocedural guard: the `len >= 2` check lives in the caller, the
   ptr[2] access in a helper — and the same off-by-one as warn_const.c
   (len >= 2 does not cover ptr[2], which needs len >= 3), so this code
   is NOT safe.  Whether the plugin connects guard and access depends on
   whether the helper was already inlined when the analysis pass runs
   (it is anchored right after the early-inlining pass):

     -O0        the helper stays a call -> the access inside it is
                unguarded and silent (intra-procedural limitation) -> 0
     -O1        the final code has the helper inlined, but only by a
                later inliner — the pass still sees the call          -> 0
     -O2        the helper is inlined before the pass runs -> the guard
                is visible and the access is reported                 -> 1

   Verified identical on GCC 16 and GCC 17.  Expected: 0 warnings at
   -O0/-O1 (registered as inlining_gap_silent), 1 at -O2 (registered as
   inlining_gap_reported).

   Note: under `-fsanitize=address,undefined` the early inliner keeps the
   helper as a call even at -O2 (sanitizer instrumentation changes the
   inlining decision), so a sanitized -O2 build is silent here too.  That
   is inliner behaviour, not a difference in the plugin's verdicts. */
uint8_t read_u8(struct buffer *b)
{
    return b->ptr[2];
}

uint8_t safe_const(struct buffer *b)
{
    if (b->len >= 2) {
        return read_u8(b);
    }
    return 0;
}