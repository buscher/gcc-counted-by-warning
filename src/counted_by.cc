/* GCC plugin: warn about accesses to `counted_by` arrays/pointers whose index
   is not provably within the range [0, len).

   The analysis works on GIMPLE.  The C/C++ frontend lowers accesses to
   `counted_by` members into a call to the internal function
   IFN_ACCESS_WITH_SIZE (".ACCESS_WITH_SIZE"):

       base = .ACCESS_WITH_SIZE (ptr_ref, &len_ref, align, elemsize)
       pointer-member access:  val = MEM[base + index * elemsize]
       array access:           val = base[index]          (ARRAY_REF)

   The plugin recognises both access forms:

     1. Locates every .ACCESS_WITH_SIZE call and records the length FIELD_DECL,
        the element size and the SSA name the pointer result is assigned to.

     2. Runs a small forward "must" dataflow over the CFG that tracks, for each
        length field, the largest lower bound that is guaranteed to hold at each
        basic block (driven by comparisons such as `if (len >= 2)`).

     3. Decodes the byte offset of every memory access rooted at an
        .ACCESS_WITH_SIZE result back into an index, recognising

          - a constant index            ->  ptr[c]
          - an index of the form len+d  ->  ptr[len + d]
          - a variable index base + d   ->  ptr[i + d]

     4. Warns when the index cannot be proven to satisfy 0 <= index < len:
          - constant index c      : warn unless len is known to be > c
          - index len - k (k > 0) : warn unless len is known to be >= k
          - index len + k (k >= 0): always invalid (at or past the end)
          - variable index i + d  : a guard comparing len with the index (or
                                    an affine expression of it, e.g.
                                    `len >= i + 4`) proves how much room is
                                    left before the end of the buffer; the
                                    access (which reads `size` elements, from
                                    its MEM_REF type) is reported when it
                                    reaches past that room

    Accesses that run with no established lower bound on len (unguarded)
    are not reported, to keep the diagnostic signal high.

   The plugin is intentionally conservative: anything it cannot decode is
   silently skipped (no warning), so it only ever reports potential problems.

   Build as a GCC plugin and load with  -fplugin=counted_by_warning.so.
*/

/* The include order below is significant: GCC's internal headers must be
   pulled in config.h first, then system.h, then coretypes.h, and headers
   like function.h / basic-block.h must precede gimple.h (whose gimple
   machinery uses the types they define).  Do not sort them (the project
   .clang-format sets SortIncludes: false for this reason). */
#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "function.h"
#include "basic-block.h"
#include "tree.h"
#include "gimple.h"
#include "gimple-iterator.h"
#include "tree-pass.h"
#include "context.h"
#include "diagnostic.h"
#include "hash-map.h"
#include "gcc-plugin.h"
/* Records the version of the header set this plugin is compiled against
   (`gcc_version` plus the GCCPLUGIN_VERSION_* macros).  plugin_init uses it
   to refuse to load into a compiler from a different GCC major release —
   see gcc_version_supported below. */
#include "plugin-version.h"
#include "input.h"

int plugin_is_GPL_compatible;

/* The `counted_by` attribute first appeared in GCC 15, but support starts at
   GCC 16: that is the first release whose .ACCESS_WITH_SIZE lowering the
   plugin analyses (4-argument form, pointer-field and flexible-array
   members).  GCC 15 used a different 6-argument form for flexible arrays
   only, which this plugin does not recognise.

   Compatibility is checked per GCC *major* release, not per exact build.
   GCC's stock plugin_default_version_check demands an identical
   basever/datestamp/devphase/revision/configure-args, which would force a
   rebuild for every point release.  Instead we require the running compiler
   to be the same major release as the header set this plugin was compiled
   against (`gcc_version` from plugin-version.h).  Matching majors keep the
   internal data structures the plugin relies on in agreement, while still
   tolerating patch/minor drift (16.2 vs 16.3).  A *mismatched* major is
   rejected outright: the plugin's view of GCC's internals would no longer
   match the running compiler, and the analysis would silently produce no
   diagnostics (or worse) rather than fail — which for a bounds-checking
   tool is the one outcome we must not allow.  Rebuild the plugin against the
   running compiler's tree (the CMake project makes that a one-liner) if you
   switch GCC major versions. */
#define CBW_MIN_GCC_MAJOR 16

/* Leading integer of a basever string ("16.2.1" -> 16, "17.0.0" -> 17);
   0 when there is none. */
static int parse_gcc_major(const char *basever)
{
    int major = 0;
    if (!basever) {
        return 0;
    }
    while (*basever >= '0' && *basever <= '9') {
        major = major * 10 + (*basever++ - '0');
    }
    return major;
}

/* True if the running compiler (VERSION) is the same GCC major release this
   plugin was built against (and at least CBW_MIN_GCC_MAJOR).  `gcc_version`
   records the header set the plugin was compiled against. */
static bool gcc_version_supported(struct plugin_gcc_version *version)
{
    if (!version || !version->basever) {
        return false;
    }
    int hdr_major = parse_gcc_major(gcc_version.basever);
    int run_major = parse_gcc_major(version->basever);
    return hdr_major == run_major && hdr_major >= CBW_MIN_GCC_MAJOR;
}

/* ------------------------------------------------------------------ */
/* Data structures                                                     */
/* ------------------------------------------------------------------ */

/* One .ACCESS_WITH_SIZE relation found in the function. */
struct awss_info {
    tree result;    /* SSA name the pointer result is assigned to.  */
    tree len_field; /* FIELD_DECL of the counted-by length field.  */
    unsigned HOST_WIDE_INT elemsize; /* element size in bytes.  */
};

/* Decoded access index, relative to the length. */
enum index_kind {
    IDX_UNKNOWN, /* could not decode -> never warn.  */
    IDX_CONST,   /* index is the constant `value`.  */
    IDX_LEN,     /* index is `len + value` (value may be negative).  */
    IDX_VAR      /* index is a bare variable; judged by guard relations.  */
};

struct index_info {
    enum index_kind kind;
    HOST_WIDE_INT value = 0;
    unsigned var_pos = 0;    /* IDX_VAR: position in analyzer::idx_vars.  */
    HOST_WIDE_INT delta = 0; /* IDX_VAR: constant offset past the base index. */
};

/* A guard at the end of a block, relating the counted-by length to something
   on either of its two edges: a lower bound on the true edge, a relation
   between the length and a variable index on the true edge, a lower bound
   proven on the false edge (the early-return idiom `if (len < C) return;`),
   or (as a last resort) the mere presence of a comparison against the length
   that raises no bound on either edge. */
struct guard_rec {
    unsigned field_pos;            /* index into len_fields.  */
    unsigned HOST_WIDE_INT raised; /* guaranteed lower bound on true edge.  */
    basic_block true_bb;           /* the true successor block.  */
    /* Variable-index relation proven on the true edge (rel_var == NULL_TREE
       when the guard only raises the lower bound):  the guard proves
       rel_var + rel_head <= len, i.e. there are at least rel_head elements of
       room between the index base `rel_var` and the end of the buffer. */
    tree rel_var;
    unsigned HOST_WIDE_INT rel_head;
    /* True when the block-final comparison involves the length and a
       constant but raises no lower bound (`len < C`, `len <= C`,
       `C > len`, `C >= len`):  the access it guards is checked, just not
       enough, so it may still be reported. */
    bool cmp_seen;
    /* Lower bound guaranteed on the FALSE edge (false_bb, 0 when the false
       edge proves nothing).  An upper-bound-only comparison such as
       `len <= C` is false exactly when len >= C + 1, so the fall-through
       edge of an early-return guard `if (len < C) return;` carries the
       lower bound C (resp. C + 1 for `<=`). */
    unsigned HOST_WIDE_INT false_raised;
    basic_block false_bb;
    /* Variable-index relation proven on the FALSE edge (rel_var_false ==
       NULL_TREE when the false edge proves no index relation):  the
       negation of an upper-bound test, e.g. the break-guard idiom
       `if (idx >= len) break;` falls through with idx < len, proving
       rel_var_false + rel_head_false <= len with the same meaning of
       rel_head as the true-edge relation above. */
    tree rel_var_false;
    unsigned HOST_WIDE_INT rel_head_false;
};

/* A block-final comparison that does not involve the length but bounds one
   of its operands from above — e.g. `size <= 8` proves `size` at most 8 on
   the true edge.  Used to bound the byte count of a variable-size mem* call
   (the count is a runtime value the length relations say nothing about). */
struct cap_rec {
    tree var;                   /* the SSA name bounded from above.  */
    unsigned HOST_WIDE_INT cap; /* var <= cap holds on the true edge.  */
    basic_block true_bb;        /* the true successor block.  */
    /* Upper bound guaranteed on the FALSE edge (the early-return idiom
       `if (var > C) return;` falls through with var <= C); 0 when the false
       edge proves no cap. */
    unsigned HOST_WIDE_INT false_cap;
    basic_block false_bb;
};

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Strip conversions / address-of wrappers that do not change the value. */
static tree strip_conv(tree t)
{
    while (t &&
           (TREE_CODE(t) == NOP_EXPR || TREE_CODE(t) == CONVERT_EXPR ||
            TREE_CODE(t) == VIEW_CONVERT_EXPR || TREE_CODE(t) == ADDR_EXPR ||
            TREE_CODE(t) == NON_LVALUE_EXPR)) {
        t = TREE_OPERAND(t, 0);
    }
    return t;
}

/* True if T is an SSA name. */
static inline bool is_ssa_p(tree t)
{
    return t && TREE_CODE(t) == SSA_NAME;
}

/* True for GIMPLE rhs codes that merely retype a value. */
static bool is_conversion_code(enum tree_code code)
{
    switch (code) {
    case NOP_EXPR:
    case CONVERT_EXPR:
    case VIEW_CONVERT_EXPR:
    case NON_LVALUE_EXPR:
        return true;
    default:
        return false;
    }
}

/* Interpret the unsigned constant `c` as a signed delta in a `prec`-bit
   two's-complement type (used to undo wrap-around of `len - k`). */
static HOST_WIDE_INT interpret_signed(unsigned HOST_WIDE_INT c, unsigned prec)
{
    if (prec >= (unsigned)HOST_BITS_PER_WIDE_INT) {
        return (HOST_WIDE_INT)c; /* reinterpret bits.  */
    }
    unsigned HOST_WIDE_INT half = ((unsigned HOST_WIDE_INT)1) << (prec - 1);
    if (c < half) {
        return (HOST_WIDE_INT)c;
    }
    return (HOST_WIDE_INT)c - (((unsigned HOST_WIDE_INT)1) << prec);
}

/* The effective arithmetic operator and operands of the defining statement
   of SSA name SSA, for the affine `base +/- const` forms the analysis
   reasons about.  Besides plain PLUS_EXPR / MINUS_EXPR assignments, this
   sees through the internal calls -fsanitize=undefined wraps signed
   arithmetic in: IFN_UBSAN_CHECK_ADD(a, b) evaluates a + b with an
   overflow check, IFN_UBSAN_CHECK_SUB(a, b) evaluates a - b.  The checked
   result is the very value the plain operator produces, so treating the
   two forms identically keeps the analysis sound and gives sanitized
   builds the same verdicts as plain ones (the internal calls only exist
   under -fsanitize=undefined, so plain builds never take the new path).
   Returns false for anything else — parameters, phis, other operators,
   unknown internal calls. */
static bool affine_op(tree ssa, enum tree_code *code, tree *a, tree *b)
{
    if (!is_ssa_p(ssa)) {
        return false;
    }
    gimple *st = SSA_NAME_DEF_STMT(ssa);
    if (!st) {
        return false;
    }
    if (gimple_code(st) == GIMPLE_ASSIGN) {
        enum tree_code c = gimple_assign_rhs_code(st);
        if (c != PLUS_EXPR && c != MINUS_EXPR) {
            return false;
        }
        *code = c;
        *a = gimple_assign_rhs1(st);
        *b = gimple_assign_rhs2(st);
        return true;
    }
    if (gimple_code(st) == GIMPLE_CALL && gimple_call_internal_p(st)) {
        enum tree_code c = ERROR_MARK;
        switch (gimple_call_internal_fn(st)) {
        case IFN_UBSAN_CHECK_ADD:
            c = PLUS_EXPR;
            break;
        case IFN_UBSAN_CHECK_SUB:
            c = MINUS_EXPR;
            break;
        default:
            break;
        }
        if (c == ERROR_MARK) {
            return false;
        }
        *code = c;
        *a = gimple_call_arg(st, 0);
        *b = gimple_call_arg(st, 1);
        return true;
    }
    return false;
}

/* Decompose the value of SSA name EXPR into a variable base and a constant
   delta such that EXPR == base + delta, where `base` is the conversion root
   of the underlying variable (so the same variable reached through different
   conversions maps to the same base).  A plain SSA value decomposes to
   (itself, 0).  Returns false when the value is not a simple base or an
   affine `base + delta` expression over an SSA base. */
static bool decompose_index_expr(tree expr, tree *base, HOST_WIDE_INT *delta)
{
    if (!is_ssa_p(expr)) {
        return false;
    }

    /* Peel conversions wrapping the value. */
    tree cur = expr;
    for (int i = 0; i < 24; i++) {
        if (!is_ssa_p(cur)) {
            break;
        }
        gimple *st = SSA_NAME_DEF_STMT(cur);
        if (!st || !is_gimple_assign(st) ||
            !is_conversion_code(gimple_assign_rhs_code(st))) {
            break;
        }
        cur = gimple_assign_rhs1(st);
    }
    if (!is_ssa_p(cur)) {
        return false;
    }

    /* Plain root value (parameter, phi, load, ...) or a non-affine
       definition: base + 0.  Affine definitions — plain PLUS_EXPR /
       MINUS_EXPR assignments and the UBSan internal calls wrapping them
       under -fsanitize=undefined (see affine_op) — are decomposed below. */
    enum tree_code code = ERROR_MARK;
    tree a = NULL_TREE, b = NULL_TREE;
    if (!affine_op(cur, &code, &a, &b)) {
        *base = cur;
        *delta = 0;
        return true;
    }

    /* `cur = var +/- const`: decompose. */
    tree var_op = NULL_TREE, cst_op = NULL_TREE;
    if (is_ssa_p(a) && TREE_CODE(b) == INTEGER_CST) {
        var_op = a;
        cst_op = b;
    } else if (is_ssa_p(b) && TREE_CODE(a) == INTEGER_CST) {
        var_op = b;
        cst_op = a;
    } else {
        return false; /* two variables or some other operand form. */
    }

    HOST_WIDE_INT d;
    if (code == PLUS_EXPR) {
        d = interpret_signed(tree_to_uhwi(cst_op),
                             TYPE_PRECISION(TREE_TYPE(cur)));
    } else {
        if (var_op != a) {
            return false; /* const - var: not an upper-bound form. */
        }
        d = -(HOST_WIDE_INT)tree_to_uhwi(cst_op);
    }

    /* Peel conversions of the base operand too, so the base matches the root
       the access side decodes to. */
    tree bse = var_op;
    for (int i = 0; i < 24; i++) {
        if (!is_ssa_p(bse)) {
            break;
        }
        gimple *s = SSA_NAME_DEF_STMT(bse);
        if (!s || !is_gimple_assign(s) ||
            !is_conversion_code(gimple_assign_rhs_code(s))) {
            break;
        }
        bse = gimple_assign_rhs1(s);
    }

    *base = bse;
    *delta = d;
    return true;
}

/* True if the two index-base trees denote the same value, compared
   structurally (bounded depth; anything not recognised compares unequal).

   The pass anchor runs before CSE, so the same source expression spelled
   more than once produces distinct SSA names and distinct ADDR_EXPR nodes:
   a guard `len >= 2 + (long)&offset` and an access `ptr[2 + (long)&offset]`
   each compute `(long)&offset` on their own.  Pointer equality alone would
   miss those relations, so addresses of the same declaration, equally typed
   SSA names with equal definitions and equal constants count as the same
   base. */
static bool same_index_base_p(tree a, tree b, int depth)
{
    if (a == b) {
        return true;
    }
    if (depth <= 0 || !a || !b || TREE_CODE(a) != TREE_CODE(b)) {
        return false;
    }
    switch (TREE_CODE(a)) {
    case INTEGER_CST:
        return tree_int_cst_equal(a, b);
    case ADDR_EXPR:
        return same_index_base_p(TREE_OPERAND(a, 0), TREE_OPERAND(b, 0),
                                 depth - 1);
    case SSA_NAME: {
        /* The same value requires the same type. */
        if (TREE_TYPE(a) != TREE_TYPE(b)) {
            return false;
        }
        gimple *sa = SSA_NAME_DEF_STMT(a);
        gimple *sb = SSA_NAME_DEF_STMT(b);
        if (!sa || !sb || !is_gimple_assign(sa) || !is_gimple_assign(sb) ||
            gimple_assign_rhs_code(sa) != gimple_assign_rhs_code(sb)) {
            return false; /* parameter, phi or call result: only pointer
                             equality can prove sameness. */
        }
        if (!same_index_base_p(gimple_assign_rhs1(sa), gimple_assign_rhs1(sb),
                               depth - 1)) {
            return false;
        }
        tree a2 = gimple_assign_rhs2(sa);
        tree b2 = gimple_assign_rhs2(sb);
        if ((a2 == NULL_TREE) != (b2 == NULL_TREE)) {
            return false;
        }
        return a2 == NULL_TREE || same_index_base_p(a2, b2, depth - 1);
    }
    default:
        return false;
    }
}

/* Size in bytes of the object accessed by REF (a MEM_REF / ARRAY_REF /
   INDIRECT_REF node whose base is an .ACCESS_WITH_SIZE result); 0 if the
   size cannot be determined. */
static unsigned HOST_WIDE_INT ref_size_bytes(tree ref)
{
    tree ty = TREE_TYPE(ref);
    if (!ty) {
        return 0;
    }
    tree su = TYPE_SIZE_UNIT(ty);
    if (!su || TREE_CODE(su) != INTEGER_CST) {
        return 0;
    }
    return tree_to_uhwi(su);
}

/* Decide whether an access with this index, this length lower bound, this
   guard-proven index relation, this access size and this "a length
   comparison was seen" flag is potentially out of bounds.  `lo` is the
   largest lower bound on `len` that the dataflow proved at the access point
   (0 = nothing is known).  `relv` is the dataflow value for a variable index
   (0 = nothing proven; otherwise relv - 1 is the number of elements of
   guaranteed room between the index base and the end of the buffer).
   `size` is the access size in elements (>= 1).  `cmp_seen` is set when a
   block-final comparison against THIS length field guards the access but
   raises no lower bound (e.g. `len < 5`); it is scoped per field, so a
   comparison on a different length can never set it.

   Accesses that run with no established lower bound and no such comparison
   (unguarded, lo == 0 && !cmp_seen) are deliberately NOT reported: in real
   code the length is usually proven nonzero by means this simple analysis
   does not follow (callers, loops, helper functions), and warning about
   every unguarded access would bury the genuine problems. */
static bool should_warn(index_info idx, unsigned HOST_WIDE_INT lo,
                        unsigned HOST_WIDE_INT relv,
                        unsigned HOST_WIDE_INT size, bool cmp_seen)
{
    if (idx.kind == IDX_VAR) {
        if (relv == 0) {
            return false; /* nothing proven about this index: skip. */
        }
        if (idx.delta < 0) {
            return false; /* negative offset past the base: not reasoned about.
                           */
        }
        /* The guard proves base + (relv-1) <= len; the access reads from
           base + delta up to (but not including) base + delta + size.  It is
           provably in bounds exactly when delta + size <= relv - 1. */
        return (unsigned HOST_WIDE_INT)idx.delta + size > relv - 1;
    }

    if (lo == 0) {
        /* No lower bound proven.  A length comparison that guards the access
           anyway (cmp_seen) marks it as guarded-but-insufficient: the author
           checked the length, but the check does not prove the access safe,
           so a constant index may still run past the end.  Report those;
           truly unguarded accesses stay silent. */
        return cmp_seen && idx.kind == IDX_CONST && idx.value >= 0;
    }

    switch (idx.kind) {
    case IDX_CONST: {
        HOST_WIDE_INT c = idx.value;
        if (c < 0) {
            return true;
        }
        /* The access reads elements [c, c + size); it is provably in bounds
           exactly when len >= c + size.  For size == 1 this is the classic
           `lo <= c` test. */
        return lo < (unsigned HOST_WIDE_INT)c + size;
    }
    case IDX_LEN: {
        HOST_WIDE_INT d = idx.value;
        if (d >= 0) {
            return true; /* len + d >= len. */
        }
        unsigned HOST_WIDE_INT k = (unsigned HOST_WIDE_INT)(-d);
        return lo < k;
    }
    default:
        return false;
    }
}

/* Recognise calls to the mem* builtins (memcpy, memmove, mempcpy, memset and
   their _chk variants, plus memcmp and memchr), which copy, fill, compare, or
   scan a buffer of a known byte count.
   GCC versions disagree on how these appear in GIMPLE at this pass's anchor
   point: some keep the plain BUILT_IN_MEMCPY form, while e.g. GCC 16 inlines
   an artificial `memcpy` wrapper whose body calls `__builtin___memcpy_chk`,
   leaving that spelling in the tree.  Match on the builtin code where
   available and fall back to the callee's name, normalised by stripping a
   leading `__builtin` marker, leading underscores and a trailing `_chk`.

   On success *is_set is true for the memset family (one pointer argument),
   false for the copy forms, memcmp (both pointer arguments are reads —
   bounds analysis treats reads and writes alike) and memchr (its pointer
   argument is scanned), and the byte count is always argument 2 (the
   trailing object-size argument of the _chk forms is irrelevant here). */
static bool is_mem_builtin_call(const gimple *stmt, bool *is_set)
{
    if (gimple_code(stmt) != GIMPLE_CALL) {
        return false;
    }

    static const enum built_in_function builtin_codes[] = {
        BUILT_IN_MEMCPY,      BUILT_IN_MEMCPY_CHK, BUILT_IN_MEMMOVE,
        BUILT_IN_MEMMOVE_CHK, BUILT_IN_MEMPCPY,    BUILT_IN_MEMPCPY_CHK,
        BUILT_IN_MEMSET,      BUILT_IN_MEMSET_CHK, BUILT_IN_MEMCMP,
        BUILT_IN_MEMCHR,
    };
    for (enum built_in_function code : builtin_codes) {
        if (gimple_call_builtin_p(stmt, code)) {
            *is_set = code == BUILT_IN_MEMSET || code == BUILT_IN_MEMSET_CHK;
            return true;
        }
    }

    tree fndecl = gimple_call_fn(stmt);
    if (!fndecl || TREE_CODE(fndecl) != FUNCTION_DECL) {
        return false;
    }
    tree name = DECL_NAME(fndecl);
    if (!name) {
        return false;
    }
    const char *p = IDENTIFIER_POINTER(name);
    if (!strncmp(p, "__builtin", 9)) {
        p += 9;
    }
    while (*p == '_') {
        p++;
    }
    char buf[32];
    size_t l = strlen(p);
    bool chk = l >= 4 && !strcmp(p + l - 4, "_chk");
    if (chk) {
        l -= 4;
    }
    if (l >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, p, l);
    buf[l] = '\0';

    *is_set = !strcmp(buf, "memset");
    return !strcmp(buf, "memcpy") || !strcmp(buf, "memmove") ||
           !strcmp(buf, "mempcpy") || !strcmp(buf, "memset") ||
           !strcmp(buf, "memcmp") || !strcmp(buf, "memchr");
}

/* ------------------------------------------------------------------ */
/* Per-function analysis                                               */
/* ------------------------------------------------------------------ */

namespace
{

    struct analyzer {
        /* Collected state (fresh per function).  The vec members must be
           value-initialized: vec's default ctor is trivial and leaves the
           internal pointer indeterminate. */
        hash_map<tree, awss_info> awss; /* result SSA -> relation.  */
        vec<tree> len_fields{};         /* unique length fields.  */
        hash_map<tree, unsigned> field_pos;
        hash_map<basic_block, unsigned> bb_pos;
        hash_map<basic_block, guard_rec> guard;
        vec<unsigned HOST_WIDE_INT>
            bounds{}; /* nblocks*nfields lower bounds.  */
        /* Variable index bases that some block-final guard compared against a
           length (registered by build_guards), and the dataflow result for
           them: rels[bi*nidx+j] is 0 when nothing is proven at block bi for
           idx_vars[j], otherwise rels - 1 is the strongest number of elements
           of guaranteed room between the index base and the end of the buffer.
         */
        vec<tree> idx_vars{};
        hash_map<tree, unsigned> idx_pos;
        vec<unsigned HOST_WIDE_INT> rels{};
        /* Per-block, per-length-field flag (indexed bi * nfields + f like
           bounds): 1 once a block-final comparison against THAT length field
           which raises no lower bound has been seen on some path reaching the
           block (OR-joined over the predecessors; the guard's true edge
           injects the flag, which then flows onward so nested guards still
           mark later accesses).  Scoped per field so a guarded-but-
           insufficient comparison on one length can never mark an unguarded
           access of a different length as checked. */
        vec<unsigned char> guard_seen{};

        /* Variables bounded from above by a block-final comparison that does
           not involve the length (registered by build_guards), and the
           dataflow result for them: caps[bi*ncap+j] is 0 when no cap is
           proven at block bi for cap_vars[j], otherwise the strongest
           (smallest) upper bound on the value on every path reaching bi. */
        vec<tree> cap_vars{};
        hash_map<tree, unsigned> cap_pos;
        vec<unsigned HOST_WIDE_INT> caps{};
        hash_map<basic_block, cap_rec> cap_guard;

        void run();

        tree len_field_of_load(tree ssa);
        tree len_plus_delta(tree val, HOST_WIDE_INT *delta, unsigned *prec);
        bool is_load_of_field(tree ssa, tree field);
        tree field_from_ref(tree ref);
        bool find_access_offset(tree ref, awss_info *info, tree *offset,
                                bool *index_in_elements,
                                unsigned HOST_WIDE_INT *size_bytes,
                                bool bare_pointer_ok);
        bool report_access(gimple *stmt, unsigned bi, const awss_info &info,
                           tree offset, bool in_elements,
                           unsigned HOST_WIDE_INT size_bytes);
        void scan_mem_builtin_call(gimple *stmt, unsigned bi, bool is_set);
        index_info decode_index(tree offset, unsigned HOST_WIDE_INT elemsize,
                                tree len_field, bool in_elements);
        bool find_idx_var(tree base, unsigned *pos);
        void collect_awss();
        void build_guards();
        void record_cap_guard(basic_block bb, gcond *cond);
        void run_dataflow();
        void scan_and_warn();
    };

    const pass_data pass_data_counted_by = {
        GIMPLE_PASS,         /* type */
        "counted_by_bounds", /* name */
        OPTGROUP_NONE,       /* optinfo_flags */
        TV_NONE,             /* tv_id */
        PROP_ssa,            /* properties_required */
        0,                   /* properties_provided */
        0,                   /* properties_destroyed */
        0,                   /* todo_flags_start */
        0,                   /* todo_flags_finish */
    };

    class pass_counted_by_bounds : public gimple_opt_pass
    {
      public:
        pass_counted_by_bounds(gcc::context *ctxt)
            : gimple_opt_pass(pass_data_counted_by, ctxt)
        {
        }

        bool gate(function *) final override
        {
            return true;
        }
        unsigned int execute(function *) final override;
    };

} /* anonymous namespace */

/* True if `ssa` is defined by loading FIELD. */
bool analyzer::is_load_of_field(tree ssa, tree field)
{
    if (!ssa || !is_ssa_p(ssa) || !field) {
        return false;
    }

    /* Follow conversion chains: the frontend may retype the length (e.g.
       widen it to size_t for `len >= offset + sizeof (...)`, or narrow it)
       before a comparison, so the load of FIELD can sit behind one or more
       NOP/CONVERT definitions.  Only conversions are followed — an arbitrary
       expression (like `len + 1`) must NOT count as the length itself. */
    gimple *stmt = NULL;
    tree cur = ssa;
    for (int i = 0; i < 8; i++) {
        if (!is_ssa_p(cur)) {
            return false;
        }
        stmt = SSA_NAME_DEF_STMT(cur);
        if (!stmt || !is_gimple_assign(stmt)) {
            return false;
        }
        if (!is_conversion_code(gimple_assign_rhs_code(stmt))) {
            break;
        }
        cur = gimple_assign_rhs1(stmt);
    }

    tree rhs = strip_conv(gimple_assign_rhs1(stmt));
    if (rhs && TREE_CODE(rhs) == COMPONENT_REF) {
        return TREE_OPERAND(rhs, 1) == field;
    }
    return false;
}

/* Extract the FIELD_DECL referenced by an expression such as `&b->len`. */
tree analyzer::field_from_ref(tree ref)
{
    /* Resolve SSA names to their defining expression. */
    for (int i = 0; ref && is_ssa_p(ref) && i < 8; i++) {
        gimple *st = SSA_NAME_DEF_STMT(ref);
        if (!st || !is_gimple_assign(st)) {
            return NULL_TREE;
        }
        ref = gimple_assign_rhs1(st);
    }
    ref = strip_conv(ref);
    if (ref && TREE_CODE(ref) == COMPONENT_REF) {
        return TREE_OPERAND(ref, 1);
    }
    return NULL_TREE;
}

/* Return the length field that `ssa` loads, or NULL_TREE. */
tree analyzer::len_field_of_load(tree ssa)
{
    unsigned i;
    tree f;
    FOR_EACH_VEC_ELT(len_fields, i, f)
    if (is_load_of_field(ssa, f)) {
        return f;
    }
    return NULL_TREE;
}

/* If `val` computes `load(FIELD) + delta` for a registered counted-by length
   field FIELD and an integer constant delta, return FIELD, store the signed
   delta (two's-complement at the operand's precision) in *delta and the
   precision in *prec, and return true.

   This recognises the shape GCC leaves behind when it folds a range guard
   such as `len > a && len < b` into a single comparison, e.g. at -O1/-O2
   `len > 1 && len < 5` becomes `(len - 2) <= 2`, i.e. `load(len) + K <= C`
   with K = -2 wrapped to the operand width.  Only `+`/`-` of a constant
   against a (possibly converted) load of the length is recognised. */
tree analyzer::len_plus_delta(tree val, HOST_WIDE_INT *delta, unsigned *prec)
{
    if (!val || !is_ssa_p(val)) {
        return NULL_TREE;
    }
    gimple *stmt = SSA_NAME_DEF_STMT(val);
    if (!stmt || !is_gimple_assign(stmt)) {
        return NULL_TREE;
    }
    enum tree_code code = gimple_assign_rhs_code(stmt);
    if (code != PLUS_EXPR && code != MINUS_EXPR) {
        return NULL_TREE;
    }
    tree a = gimple_assign_rhs1(stmt);
    tree b = gimple_assign_rhs2(stmt);
    tree var = NULL_TREE;
    tree cst = NULL_TREE;
    if (TREE_CODE(a) == INTEGER_CST && is_ssa_p(b)) {
        var = b;
        cst = a;
    } else if (TREE_CODE(b) == INTEGER_CST && is_ssa_p(a)) {
        var = a;
        cst = b;
    } else {
        return NULL_TREE;
    }
    if (code == MINUS_EXPR && var != a) {
        return NULL_TREE; /* `constant - len` is not of the form len + delta. */
    }
    tree field = len_field_of_load(var);
    if (!field) {
        return NULL_TREE;
    }
    unsigned p = TYPE_PRECISION(TREE_TYPE(val));
    if (p == 0 || p > (unsigned)HOST_BITS_PER_WIDE_INT) {
        return NULL_TREE;
    }
    if (!tree_fits_uhwi_p(cst)) {
        return NULL_TREE;
    }
    HOST_WIDE_INT s = interpret_signed(tree_to_uhwi(cst), p);
    if (code == MINUS_EXPR) {
        if (s == (HOST_WIDE_INT)HOST_WIDE_INT_MIN) {
            return NULL_TREE; /* -(HOST_WIDE_INT_MIN) is not representable. */
        }
        s = -s;
    }
    *delta = s;
    *prec = p;
    return field;
}

/* Collect every .ACCESS_WITH_SIZE call in the function. */
void analyzer::collect_awss()
{
    basic_block bb;
    FOR_EACH_BB_FN(bb, cfun)
    {
        for (gimple_stmt_iterator gsi = gsi_start_bb(bb); !gsi_end_p(gsi);
             gsi_next(&gsi)) {
            gimple *stmt = gsi_stmt(gsi);
            if (!gimple_call_internal_p(stmt, IFN_ACCESS_WITH_SIZE)) {
                continue;
            }
            if (gimple_call_num_args(stmt) != 4) {
                continue;
            }
            tree result = gimple_call_lhs(stmt);
            if (!result || !is_ssa_p(result)) {
                continue;
            }
            tree len_ref = gimple_call_arg(stmt, 1);
            tree len_field = field_from_ref(len_ref);
            if (!len_field) {
                continue;
            }

            /* Element size in bytes: the 4th argument of the call.  */
            tree esz_cst = gimple_call_arg(stmt, 3);
            if (!esz_cst || TREE_CODE(esz_cst) != INTEGER_CST) {
                continue;
            }

            awss_info info;
            info.result = result;
            info.len_field = len_field;
            info.elemsize = tree_to_uhwi(esz_cst);
            awss.put(result, info);

            /* Record the length field (unique). */
            if (!field_pos.get(len_field)) {
                unsigned pos = len_fields.length();
                len_fields.safe_push(len_field);
                field_pos.put(len_field, pos);
            }
        }
    }
}

/* Scan blocks for length-lowering guards at the end of a block. */
void analyzer::build_guards()
{
    basic_block bb;
    edge e;
    edge_iterator ei;
    FOR_EACH_BB_FN(bb, cfun)
    {
        gimple_stmt_iterator gsi = gsi_last_bb(bb);
        if (gsi_end_p(gsi)) {
            continue;
        }
        gimple *stmt = gsi_stmt(gsi);
        if (gimple_code(stmt) != GIMPLE_COND) {
            continue;
        }
        gcond *cond = as_a<gcond *>(stmt);

        enum tree_code code = gimple_cond_code(cond);
        tree lhs = gimple_cond_lhs(cond);
        tree rhs = gimple_cond_rhs(cond);

        tree len_field = NULL_TREE;
        bool len_on_lhs = false;
        if (is_ssa_p(lhs)) {
            len_field = len_field_of_load(lhs);
            if (len_field) {
                len_on_lhs = true;
            }
        }
        if (!len_field && is_ssa_p(rhs)) {
            len_field = len_field_of_load(rhs);
            if (len_field) {
                len_on_lhs = false;
            }
        }
        /* Folded range guard: GCC folds `len > a && len < b` (and similar
           double comparisons) into a single test of `(len - a)` against a
           constant, e.g. `len > 1 && len < 5` becomes `len - 2 <= 2`.  The
           operand is then not a plain load of the length; recognise the
           `load(len) + delta` shape so the bound hidden in the folded form
           is not lost. */
        bool folded = false;
        HOST_WIDE_INT fold_delta = 0;
        unsigned fold_prec = 0;
        tree fold_val = NULL_TREE;
        if (!len_field && is_ssa_p(lhs)) {
            len_field = len_plus_delta(lhs, &fold_delta, &fold_prec);
            if (len_field) {
                len_on_lhs = true;
                folded = true;
                fold_val = lhs;
            }
        }
        if (!len_field && is_ssa_p(rhs)) {
            len_field = len_plus_delta(rhs, &fold_delta, &fold_prec);
            if (len_field) {
                len_on_lhs = false;
                folded = true;
                fold_val = rhs;
            }
        }
        if (!len_field) {
            /* The comparison does not involve the length, but it may still
               bound one of its operands from above (`size <= 8`): record
               that cap so variable-size mem* calls can be checked against
               the proven byte count. */
            record_cap_guard(bb, cond);
            continue;
        }

        unsigned raised = 0;
        bool have = false;
        if (len_on_lhs && TREE_CODE(rhs) == INTEGER_CST) {
            unsigned HOST_WIDE_INT c = tree_to_uhwi(rhs);
            if (code == GT_EXPR) {
                raised = c + 1;
                have = true;
            } /* len > c  => len >= c+1 */
            else if (code == GE_EXPR) {
                raised = c;
                have = true;
            } /* len >= c */
            else if (code == NE_EXPR && c == 0) {
                raised = 1;
                have = true;
            } /* len != 0 => len >= 1 (unsigned) */
        } else if (!len_on_lhs && TREE_CODE(lhs) == INTEGER_CST) {
            unsigned HOST_WIDE_INT c = tree_to_uhwi(lhs);
            if (code == LT_EXPR) {
                raised = c + 1;
                have = true;
            } /* c < len => len >= c+1 */
        }

        /* Folded form `(len + delta) <op> C` with delta < 0 (write a =
           -delta, so the tested value is `len - a`):  for len < a the
           wrapped value `len - a` is >= 2^prec - a, so the comparison can
           hold on the true edge for a small len only if C + a stays below
           2^prec.  When that is checkable, the true edge proves len >= a:

             (len - a) <= C   (len on the lhs)  =>  len >= a  if C < 2^prec - a
             (len - a) <  C   (len on the lhs)  =>  len >= a  if C <= 2^prec - a
             C >= (len - a)   (len on the rhs)  =>  same as the <= form
             C >  (len - a)   (len on the rhs)  =>  same as the <  form

           (`C < (len - a)` is deliberately NOT used: for len < a the wrapped
           value also satisfies it, so it proves nothing.  The wrap-around
           reasoning requires unsigned arithmetic — signed arithmetic never
           wraps (overflow is UB) — so the operand must be unsigned.
           64-bit lengths and other operators are left alone: no raise,
           stay silent.) */
        if (folded && !have) {
            bool ok_order = len_on_lhs ? (code == LE_EXPR || code == LT_EXPR)
                                       : (code == GE_EXPR || code == GT_EXPR);
            bool strict = (len_on_lhs && code == LT_EXPR) ||
                          (!len_on_lhs && code == GT_EXPR);
            tree cst = len_on_lhs ? rhs : lhs;
            if (ok_order && fold_prec > 0 && fold_prec < 64 && fold_delta < 0 &&
                TREE_CODE(cst) == INTEGER_CST &&
                TYPE_UNSIGNED(TREE_TYPE(fold_val))) {
                unsigned HOST_WIDE_INT a =
                    (unsigned HOST_WIDE_INT)(-fold_delta);
                unsigned HOST_WIDE_INT c = tree_to_uhwi(cst);
                unsigned HOST_WIDE_INT mod = ((unsigned HOST_WIDE_INT)1)
                                             << fold_prec;
                if (strict ? c <= mod - a : c < mod - a) {
                    raised = a;
                    have = true;
                }
            }
        }

        /* A comparison between the length and a variable index constrains the
           index relative to the length on the true edge.  Only relations that
           bound the index from above are useful (the other comparisons prove
           index >= len, which says nothing about validity):

             len > idx   /  idx < len   ->  idx <= len - 1   (strict)
             len >= idx  /  idx <= len  ->  idx <= len       (weak)

           The index expression may be affine (`offset + 4`), so decompose it
           into a base and a constant delta; the guard then proves

             base + delta + (strict ? 1 : 0) <= len

           i.e. `rel_head` elements of guaranteed room between `base` and the
           end of the buffer.  The frontend may swap the operands, so both
           operand orders appear. */
        tree rel_var = NULL_TREE;
        unsigned HOST_WIDE_INT rel_head = 0;
        /* Skipped for folded operands: the rel_head formula below assumes a
           plain load of the length on the other side, which `len + delta`
           invalidates; recording nothing there keeps the analysis silent
           (the safe default) rather than wrong. */
        if (!have && !folded) {
            tree other = len_on_lhs ? rhs : lhs;
            bool strict = (len_on_lhs && code == GT_EXPR) ||
                          (!len_on_lhs && code == LT_EXPR);
            bool bounds_index = strict || (len_on_lhs && code == GE_EXPR) ||
                                (!len_on_lhs && code == LE_EXPR);
            tree base = NULL_TREE;
            HOST_WIDE_INT d = 0;
            if (bounds_index && is_ssa_p(other) &&
                decompose_index_expr(other, &base, &d) && d >= 0) {
                rel_var = base;
                rel_head = (unsigned HOST_WIDE_INT)d + (strict ? 1 : 0);
                if (!idx_pos.get(rel_var)) {
                    idx_pos.put(rel_var, idx_vars.length());
                    idx_vars.safe_push(rel_var);
                }
            }
        }
        /* The negation of the four comparisons above bounds the index on the
           FALSE edge — the break-guard idiom `if (idx >= len) break;` falls
           through with idx < len:

             len <  idx   ->  false edge: idx <= len   (weak)
             len <= idx   ->  false edge: idx <  len   (strict)
             idx >  len   ->  false edge: idx <= len   (weak)
             idx >= len   ->  false edge: idx <  len   (strict)

           (The true edge of these proves idx >= len, which says nothing
           about validity.)  Record the relation for the false successor so
           accesses reached via the fall-through edge are judged against it;
           same affine decomposition and same rel_head meaning as the true
           edge.  When `have` raised a lower bound the other operand is a
           constant, so the is_ssa_p test below simply fails and nothing is
           recorded — the two relations never overlap. */
        tree rel_var_false = NULL_TREE;
        unsigned HOST_WIDE_INT rel_head_false = 0;
        if (!folded) {
            tree other = len_on_lhs ? rhs : lhs;
            bool bounds_index_false =
                (len_on_lhs && (code == LT_EXPR || code == LE_EXPR)) ||
                (!len_on_lhs && (code == GT_EXPR || code == GE_EXPR));
            bool strict_false = (len_on_lhs && code == LE_EXPR) ||
                                (!len_on_lhs && code == GE_EXPR);
            tree base = NULL_TREE;
            HOST_WIDE_INT d = 0;
            if (bounds_index_false && is_ssa_p(other) &&
                decompose_index_expr(other, &base, &d) && d >= 0) {
                rel_var_false = base;
                rel_head_false =
                    (unsigned HOST_WIDE_INT)d + (strict_false ? 1 : 0);
                if (!idx_pos.get(rel_var_false)) {
                    idx_pos.put(rel_var_false, idx_vars.length());
                    idx_vars.safe_push(rel_var_false);
                }
            }
        }
        /* A block-final comparison of the length against a constant that
           raises no lower bound on the true edge (`len < C`, `len <= C`,
           `C > len`, `C >= len`) still shows the author guarded the access —
           just not enough.  Mark it so the scanner can report such
           guarded-but-insufficient accesses even though no bound was raised;
           truly unguarded accesses stay silent.  (`len == C` with C != 0 is
           deliberately excluded: equality does prove len >= C, a bound this
           analysis simply does not derive yet.)  The zero-check idiom
           `len == 0` is the exception: its FALSE edge proves len != 0, hence
           len >= 1 for unsigned lengths (the same assumption the `len != 0`
           raise above relies on), and its TRUE edge proves len == 0, so any
           access there is out of bounds — recording it as guarded makes such
           accesses reportable instead of silent.

           The very same comparisons are exactly the ones whose FALSE edge
           proves a lower bound — the early-return idiom `if (len < C)
           return;` falls through with len >= C, and `if (len <= C) return;`
           with len >= C + 1.  Record that bound too (false_raised below), so
           an access reached via the false edge is checked against it. */
        bool cmp_seen = false;
        unsigned HOST_WIDE_INT false_raised = 0;
        if (!have && !rel_var && !folded) {
            if (len_on_lhs && TREE_CODE(rhs) == INTEGER_CST) {
                unsigned HOST_WIDE_INT c = tree_to_uhwi(rhs);
                if (code == LT_EXPR) { /* len < c */
                    cmp_seen = true;
                    false_raised = c;         /* false edge: len >= c */
                } else if (code == LE_EXPR) { /* len <= c */
                    cmp_seen = true;
                    false_raised = c + 1; /* false edge: len >= c + 1 */
                } else if (code == EQ_EXPR && c == 0) { /* len == 0 */
                    cmp_seen = true;
                    false_raised = 1; /* false edge: len != 0 => len >= 1 */
                }
            } else if (!len_on_lhs && TREE_CODE(lhs) == INTEGER_CST) {
                unsigned HOST_WIDE_INT c = tree_to_uhwi(lhs);
                if (code == GT_EXPR) { /* c > len, i.e. len < c */
                    cmp_seen = true;
                    false_raised = c;         /* false edge: len >= c */
                } else if (code == GE_EXPR) { /* c >= len, i.e. len <= c */
                    cmp_seen = true;
                    false_raised = c + 1; /* false edge: len >= c + 1 */
                } else if (code == EQ_EXPR && c == 0) { /* 0 == len */
                    cmp_seen = true;
                    false_raised = 1; /* false edge: len != 0 => len >= 1 */
                }
            }
        }
        if (!have && !rel_var && !rel_var_false && !cmp_seen) {
            continue;
        }

        /* Determine the true and false successors. */
        basic_block true_bb = NULL;
        basic_block false_bb = NULL;
        FOR_EACH_EDGE(e, ei, bb->succs)
        {
            if (e->flags & EDGE_TRUE_VALUE) {
                true_bb = e->dest;
            } else if (e->flags & EDGE_FALSE_VALUE) {
                false_bb = e->dest;
            }
        }
        if (!true_bb) {
            continue;
        }

        unsigned pos = *field_pos.get(len_field);
        guard_rec g;
        g.field_pos = pos;
        g.raised = raised;
        g.true_bb = true_bb;
        g.rel_var = rel_var;
        g.rel_head = rel_head;
        g.cmp_seen = cmp_seen;
        g.false_raised = false_raised;
        g.false_bb = false_bb;
        g.rel_var_false = rel_var_false;
        g.rel_head_false = rel_head_false;
        guard.put(bb, g);
    }
}

/* A block-final comparison that does not involve the length may still bound
   one of its operands from above.  Record such caps (keyed on the exact SSA
   name of the bounded operand) so variable-size mem* calls in the guarded
   region can be checked against the proven byte count instead of being
   skipped.  Two idioms are covered, in both operand orders:

     direct cap     var <= C / C >= var / var == C   -> cap C on the true
                  var < C  / C > var                 -> cap C - 1
     early return   var > C  / C < var               -> cap C on the FALSE
                  var >= C / C <= var                -> cap C - 1
                  (`if (var > C) return;` falls through with var <= C)

   The operand must be unsigned: a signed variable can be negative, and the
   converted size argument would wrap to a huge value.  No peeling of
   conversions: the cap is recorded for the exact SSA compared, and a
   differently-spelled operand at the call site simply finds no cap (silence,
   the safe default). */
void analyzer::record_cap_guard(basic_block bb, gcond *cond)
{
    enum tree_code code = gimple_cond_code(cond);
    tree lhs = gimple_cond_lhs(cond);
    tree rhs = gimple_cond_rhs(cond);

    bool var_on_lhs = is_ssa_p(lhs) && TREE_CODE(rhs) == INTEGER_CST;
    bool var_on_rhs = is_ssa_p(rhs) && TREE_CODE(lhs) == INTEGER_CST;
    if (!var_on_lhs && !var_on_rhs) {
        return;
    }
    tree var = var_on_lhs ? lhs : rhs;
    tree cst = var_on_lhs ? rhs : lhs;
    if (!tree_fits_uhwi_p(cst)) {
        return;
    }
    unsigned HOST_WIDE_INT c = tree_to_uhwi(cst);
    if (!TYPE_UNSIGNED(TREE_TYPE(var))) {
        return; /* signed operand: the converted size may wrap. */
    }

    unsigned HOST_WIDE_INT cap = 0;       /* true edge */
    unsigned HOST_WIDE_INT false_cap = 0; /* false edge */
    if (var_on_lhs) {
        switch (code) {
        case LT_EXPR:
            if (c > 0) {
                cap = c - 1; /* var < C => var <= C - 1 */
            }
            break;
        case LE_EXPR:
            cap = c; /* var <= C */
            break;
        case EQ_EXPR:
            cap = c; /* var == C */
            break;
        case GT_EXPR:
            false_cap = c; /* false edge: var <= C */
            break;
        case GE_EXPR:
            if (c > 0) {
                false_cap = c - 1; /* false edge: var < C */
            }
            break;
        default:
            break;
        }
    } else {
        switch (code) {
        case LT_EXPR:
            false_cap = c; /* C < var is false => var <= C */
            break;
        case LE_EXPR:
            if (c > 0) {
                false_cap = c - 1; /* C <= var is false => var < C */
            }
            break;
        case GE_EXPR:
            cap = c; /* C >= var */
            break;
        case GT_EXPR:
            if (c > 0) {
                cap = c - 1; /* C > var => var <= C - 1 */
            }
            break;
        case EQ_EXPR:
            cap = c;
            break;
        default:
            break;
        }
    }
    if (!cap && !false_cap) {
        return;
    }

    basic_block true_bb = NULL;
    basic_block false_bb = NULL;
    edge e;
    edge_iterator ei;
    FOR_EACH_EDGE(e, ei, bb->succs)
    {
        if (e->flags & EDGE_TRUE_VALUE) {
            true_bb = e->dest;
        } else if (e->flags & EDGE_FALSE_VALUE) {
            false_bb = e->dest;
        }
    }
    if (!true_bb || (false_cap && !false_bb)) {
        return;
    }

    if (!cap_pos.get(var)) {
        cap_pos.put(var, cap_vars.length());
        cap_vars.safe_push(var);
    }
    cap_rec g;
    g.var = var;
    g.cap = cap;
    g.true_bb = true_bb;
    g.false_cap = false_cap;
    g.false_bb = false_bb;
    cap_guard.put(bb, g);
}

/* Forward "must" dataflow computing a guaranteed lower bound for each length
   field at every basic block. */
void analyzer::run_dataflow()
{
    unsigned nfields = len_fields.length();
    if (nfields == 0) {
        return;
    }

    basic_block bb;
    edge e;
    edge_iterator ei;

    /* Assign block indices. */
    unsigned nb = 0;
    FOR_EACH_BB_FN(bb, cfun)
    bb_pos.put(bb, nb++);

    bounds.create(nb * nfields);
    bounds.safe_grow(nb * nfields, true);
    for (unsigned i = 0; i < bounds.length(); i++) {
        bounds[i] = 0;
    }

    unsigned nidx = idx_vars.length();
    rels.create(nb * nidx);
    rels.safe_grow(nb * nidx, true);
    for (unsigned i = 0; i < rels.length(); i++) {
        rels[i] = 0;
    }

    unsigned ncap = cap_vars.length();
    caps.create(nb * ncap);
    caps.safe_grow(nb * ncap, true);
    for (unsigned i = 0; i < caps.length(); i++) {
        caps[i] = 0;
    }

    /* create() only reserves capacity and safe_grow() leaves the new
       elements uninitialized, so zero them explicitly, as above. */
    guard_seen.create(nb * nfields);
    guard_seen.safe_grow(nb * nfields, true);
    for (unsigned i = 0; i < guard_seen.length(); i++) {
        guard_seen[i] = 0;
    }

    bool changed = true;
    int iter = 0;
    while (changed && iter++ < 64) {
        changed = false;
        FOR_EACH_BB_FN(bb, cfun)
        {
            unsigned bi = *bb_pos.get(bb);

            for (unsigned f = 0; f < nfields; f++) {
                unsigned HOST_WIDE_INT best = 0;
                bool first = true;
                FOR_EACH_EDGE(e, ei, bb->preds)
                {
                    basic_block p = e->src;
                    /* The entry block is not indexed by bb_pos; it has no
                       guaranteed bounds, so it contributes 0. */
                    unsigned *pi_p = bb_pos.get(p);
                    unsigned HOST_WIDE_INT contrib =
                        pi_p ? bounds[*pi_p * nfields + f] : 0;
                    guard_rec *g = guard.get(p);
                    if (g && g->field_pos == f) {
                        /* A guard's bound applies to the specific edge that
                           leads into bb: the true edge carries `raised`, the
                           false edge carries `false_raised`.  A conditional
                           block's two successors are distinct, so at most one
                           of the two tests can hold. */
                        if (g->true_bb == bb) {
                            if (g->raised > contrib) {
                                contrib = g->raised;
                            }
                        } else if (g->false_bb == bb) {
                            if (g->false_raised > contrib) {
                                contrib = g->false_raised;
                            }
                        }
                    }
                    if (first || contrib < best) {
                        best = contrib;
                        first = false;
                    }
                }
                if (first) {
                    best = 0;
                }
                unsigned HOST_WIDE_INT &cur = bounds[bi * nfields + f];
                if (best != cur) {
                    cur = best;
                    changed = true;
                }
            }

            /* Same "must" dataflow for the index/length relations.  A guard on
               a predecessor proves its relation on the edge it holds for —
               the true edge, or the false edge for the break-guard
               comparisons — regardless of the predecessor's own state (so the
               stronger of the two wins there); elsewhere the predecessor's
               relation flows through.  The meet over predecessors is the
               weakest relation proven on all incoming edges (more guaranteed
               room = stronger = larger value). */
            for (unsigned j = 0; j < nidx; j++) {
                unsigned HOST_WIDE_INT best = 0;
                bool first = true;
                FOR_EACH_EDGE(e, ei, bb->preds)
                {
                    basic_block p = e->src;
                    unsigned *pi_p = bb_pos.get(p);
                    unsigned HOST_WIDE_INT contrib =
                        pi_p ? rels[*pi_p * nidx + j] : 0;
                    guard_rec *g = guard.get(p);
                    if (g && g->rel_var == idx_vars[j] && g->true_bb == bb) {
                        unsigned HOST_WIDE_INT gval = g->rel_head + 1;
                        if (gval > contrib) {
                            contrib = gval;
                        }
                    }
                    if (g && g->rel_var_false == idx_vars[j] &&
                        g->false_bb == bb) {
                        unsigned HOST_WIDE_INT gval = g->rel_head_false + 1;
                        if (gval > contrib) {
                            contrib = gval;
                        }
                    }
                    if (first || contrib < best) {
                        best = contrib;
                        first = false;
                    }
                }
                if (first) {
                    best = 0;
                }
                unsigned HOST_WIDE_INT &cur = rels[bi * nidx + j];
                if (best != cur) {
                    cur = best;
                    changed = true;
                }
            }

            /* Same "must" dataflow for the size caps proven by non-length
               block-final comparisons: a predecessor's cap guard applies on
               the edge its comparison actually proves (the true edge for
               `var <= C`, the false edge for the early-return idiom
               `var > C`), regardless of the predecessor's own state;
               elsewhere the predecessor's cap flows through.  The meet over
               predecessors is the weakest cap proven on all incoming edges
               (0 = no cap proven). */
            for (unsigned j = 0; j < ncap; j++) {
                unsigned HOST_WIDE_INT best = 0;
                bool first = true;
                FOR_EACH_EDGE(e, ei, bb->preds)
                {
                    basic_block p = e->src;
                    unsigned *pi_p = bb_pos.get(p);
                    unsigned HOST_WIDE_INT contrib =
                        pi_p ? caps[*pi_p * ncap + j] : 0;
                    cap_rec *g = cap_guard.get(p);
                    if (g && g->var == cap_vars[j]) {
                        if (g->true_bb == bb) {
                            if (g->cap > contrib) {
                                contrib = g->cap;
                            }
                        } else if (g->false_bb == bb &&
                                   g->false_cap > contrib) {
                            contrib = g->false_cap;
                        }
                    }
                    if (first || contrib < best) {
                        best = contrib;
                        first = false;
                    }
                }
                if (first) {
                    best = 0;
                }
                unsigned HOST_WIDE_INT &cur = caps[bi * ncap + j];
                if (best != cur) {
                    cur = best;
                    changed = true;
                }
            }

            /* "A length comparison was seen" flag, per length field: OR-join
               over the incoming edges.  A predecessor whose block-final
               comparison involves THIS length and a constant but raises no
               lower bound injects the flag on its true edge; the flag then
               flows onward through every edge, so nested guards still mark
               later accesses.  Scoping per field keeps a guard on one length
               from marking accesses of another length as checked. */
            for (unsigned f = 0; f < nfields; f++) {
                unsigned char cs = 0;
                FOR_EACH_EDGE(e, ei, bb->preds)
                {
                    basic_block p = e->src;
                    unsigned *pi_p = bb_pos.get(p);
                    unsigned char pseen =
                        pi_p ? guard_seen[*pi_p * nfields + f] : 0;
                    guard_rec *g = guard.get(p);
                    if (g && g->cmp_seen && g->field_pos == f &&
                        (e->flags & EDGE_TRUE_VALUE)) {
                        pseen = 1;
                    }
                    if (pseen) {
                        cs = 1;
                        break;
                    }
                }
                if (cs != guard_seen[bi * nfields + f]) {
                    guard_seen[bi * nfields + f] = cs;
                    changed = true;
                }
            }
        }
    }
}

/* Try to view `ref` as a memory access rooted at an .ACCESS_WITH_SIZE result.
   On success fill *info and *offset (NULL means offset 0) and set
   *index_in_elements: byte offset for MEM_REF/INDIRECT_REF, element index
   for ARRAY_REF.  *size_bytes is the number of bytes the reference touches
   (0 when unknown); for the bare-pointer form accepted when
   `bare_pointer_ok` is set the caller supplies the size instead. */
bool analyzer::find_access_offset(tree ref, awss_info *info, tree *offset,
                                  bool *index_in_elements,
                                  unsigned HOST_WIDE_INT *size_bytes,
                                  bool bare_pointer_ok)
{
    *index_in_elements = false;
    *size_bytes = 0;
    /* A top-level ADDR_EXPR is an address computation (`&a[i]`), not an
       access: nothing is dereferenced by this statement.  Sanitizer
       passes emit such statements next to the real access; scanning them
       would report the access more than once.  (strip_conv peels
       ADDR_EXPR for the operand chains below, but the operand of the
       statement itself must not be an address-only expression.) */
    if (ref && TREE_CODE(ref) == ADDR_EXPR) {
        return false;
    }
    ref = strip_conv(ref);
    if (!ref) {
        return false;
    }

    /* Flexible-array accesses reach the array as an ARRAY_REF on the
       .ACCESS_WITH_SIZE result (at every -O level).  The index operand is
       already in element units, not bytes.  */
    if (TREE_CODE(ref) == ARRAY_REF) {
        tree base = strip_conv(TREE_OPERAND(ref, 0));
        /* The operand is often wrapped in a MEM_REF (`(*base)[idx]`, the
           dereference of the .ACCESS_WITH_SIZE result);  unwrap it when it
           carries no byte offset.  */
        if (base && TREE_CODE(base) == MEM_REF) {
            tree off = TREE_OPERAND(base, 1);
            if (off && TREE_CODE(off) == INTEGER_CST && tree_fits_uhwi_p(off) &&
                tree_to_uhwi(off) != 0) {
                return false;
            }
            base = strip_conv(TREE_OPERAND(base, 0));
        }
        awss_info *ai = base ? awss.get(base) : NULL;
        if (ai) {
            *info = *ai;
            *offset = TREE_OPERAND(ref, 1);
            *index_in_elements = true;
            *size_bytes = ref_size_bytes(ref);
            return true;
        }
        return false;
    }

    if (TREE_CODE(ref) == MEM_REF) {
        tree base = strip_conv(TREE_OPERAND(ref, 0));
        tree off = TREE_OPERAND(ref, 1);
        awss_info *ai = awss.get(base);
        if (ai) {
            *info = *ai;
            *offset = off;
            *size_bytes = ref_size_bytes(ref);
            return true;
        }
        /* base may be `awss_result + byte_offset` (POINTER_PLUS), which
           happens for non-constant indices that forwprop cannot fold. */
        if (is_ssa_p(base)) {
            gimple *d = SSA_NAME_DEF_STMT(base);
            if (d && is_gimple_assign(d) &&
                gimple_assign_rhs_code(d) == POINTER_PLUS_EXPR) {
                ai = awss.get(gimple_assign_rhs1(d));
                if (ai) {
                    *info = *ai;
                    *offset = gimple_assign_rhs2(d);
                    *size_bytes = ref_size_bytes(ref);
                    return true;
                }
            }
        }
        return false;
    }

    if (TREE_CODE(ref) == INDIRECT_REF) {
        tree op = TREE_OPERAND(ref, 0);
        if (!is_ssa_p(op)) {
            return false;
        }
        awss_info *ai = awss.get(op);
        if (ai) {
            *info = *ai;
            *offset = NULL; /* ptr[0]. */
            *size_bytes = ref_size_bytes(ref);
            return true;
        }
        /* op may be `base + byte_offset` (POINTER_PLUS). */
        gimple *d = SSA_NAME_DEF_STMT(op);
        if (d && is_gimple_assign(d) &&
            gimple_assign_rhs_code(d) == POINTER_PLUS_EXPR) {
            ai = awss.get(gimple_assign_rhs1(d));
            if (ai) {
                *info = *ai;
                *offset = gimple_assign_rhs2(d);
                *size_bytes = ref_size_bytes(ref);
                return true;
            }
        }
        return false;
    }

    /* Builtin mem* calls (is_mem_builtin_call) hand the buffer over as a
       bare pointer operand — the .ACCESS_WITH_SIZE result itself or
       `result + byte_offset` — instead of a MEM_REF.  Only the builtin-call
       path opts in via `bare_pointer_ok`; the access size comes from the
       call's byte-count argument, so *size_bytes stays 0 here. */
    if (bare_pointer_ok && is_ssa_p(ref)) {
        awss_info *ai = awss.get(ref);
        if (ai) {
            *info = *ai;
            *offset = NULL; /* ptr[0]. */
            return true;
        }
        gimple *d = SSA_NAME_DEF_STMT(ref);
        if (d && is_gimple_assign(d) &&
            gimple_assign_rhs_code(d) == POINTER_PLUS_EXPR) {
            ai = awss.get(gimple_assign_rhs1(d));
            if (ai) {
                *info = *ai;
                *offset = gimple_assign_rhs2(d);
                return true;
            }
        }
    }

    return false;
}

/* Position of BASE among the guard-registered index bases (idx_vars), or
   false if no guard tracks it.  Pointer equality is tried first (the common
   case); the structural fallback in same_index_base_p catches the same base
   expression spelled more than once, which gets distinct SSA/ADDR_EXPR nodes
   because no CSE has run at this anchor point.  The returned position is
   consistent with the idx_pos map values (idx_vars indices). */
bool analyzer::find_idx_var(tree base, unsigned *pos)
{
    unsigned *jpos = idx_pos.get(base);
    if (jpos) {
        *pos = *jpos;
        return true;
    }
    for (unsigned i = 0; i < idx_vars.length(); i++) {
        if (same_index_base_p(base, idx_vars[i], 8)) {
            *pos = i;
            return true;
        }
    }
    return false;
}

/* Decode an index relative to the length field.  `offset` is a byte offset,
   unless `in_elements` is true, in which case it is already an element
   index (ARRAY_REF form). */
index_info analyzer::decode_index(tree offset, unsigned HOST_WIDE_INT elemsize,
                                  tree len_field, bool in_elements)
{
    index_info res = {IDX_UNKNOWN, 0};

    if (!offset) {
        return (index_info){IDX_CONST, 0}; /* ptr[0]. */
    }

    if (TREE_CODE(offset) == INTEGER_CST) {
        unsigned HOST_WIDE_INT c = tree_to_uhwi(offset);
        if (!in_elements && elemsize > 1) {
            if (c % elemsize != 0) {
                return res;
            }
            c /= elemsize;
        }
        return (index_info){IDX_CONST, (HOST_WIDE_INT)c};
    }

    if (!is_ssa_p(offset)) {
        return res;
    }

    /* Walk back through `* elemsize` and conversions to reach the index value.
       (Only for byte offsets: an ARRAY_REF index is already in element units,
       so any multiplication there is part of the user's index expression.) */
    tree cur = offset;
    for (int i = 0; i < 24; i++) {
        if (!is_ssa_p(cur)) {
            break;
        }
        gimple *st = SSA_NAME_DEF_STMT(cur);
        if (!st || !is_gimple_assign(st)) {
            break; /* parameter / phi / call result: possibly a variable index.
                    */
        }
        enum tree_code code = gimple_assign_rhs_code(st);
        if (!in_elements && elemsize > 1 && code == MULT_EXPR) {
            tree a = gimple_assign_rhs1(st), b = gimple_assign_rhs2(st);
            if (TREE_CODE(a) == INTEGER_CST && tree_to_uhwi(a) == elemsize) {
                cur = b;
            } else if (TREE_CODE(b) == INTEGER_CST &&
                       tree_to_uhwi(b) == elemsize) {
                cur = a;
            } else {
                return res;
            }
            continue;
        }
        if (is_conversion_code(code)) {
            cur = gimple_assign_rhs1(st);
            continue;
        }
        /* Follow trivial copies (`x = y`).  Early passes duplicate SSA
           names — e.g. -fsanitize=undefined makes the frontend emit
           `off.1 = off(D)` so the bounds check and the access can share
           one value — and the guard may track the original while the
           access uses the copy.  A copy carries the same value, so
           following it cannot make the analysis unsound. */
        if (gimple_assign_single_p(st)) {
            tree rhs1 = gimple_assign_rhs1(st);
            if (is_ssa_p(rhs1)) {
                cur = rhs1;
                continue;
            }
        }
        break;
    }

    if (TREE_CODE(cur) == INTEGER_CST) {
        return (index_info){IDX_CONST, (HOST_WIDE_INT)tree_to_uhwi(cur)};
    }

    if (!is_ssa_p(cur)) {
        return res;
    }

    /* index == len. */
    if (is_load_of_field(cur, len_field)) {
        return (index_info){IDX_LEN, 0};
    }

    enum tree_code code = ERROR_MARK;
    tree a = NULL_TREE, b = NULL_TREE;
    if (affine_op(cur, &code, &a, &b)) {
        tree len_op = NULL_TREE, cst_op = NULL_TREE;
        if (is_load_of_field(a, len_field) && TREE_CODE(b) == INTEGER_CST) {
            len_op = a;
            cst_op = b;
        } else if (is_load_of_field(b, len_field) &&
                   TREE_CODE(a) == INTEGER_CST) {
            len_op = b;
            cst_op = a;
        }
        if (len_op && cst_op) {
            unsigned HOST_WIDE_INT c = tree_to_uhwi(cst_op);
            unsigned prec = TYPE_PRECISION(TREE_TYPE(cur));
            HOST_WIDE_INT delta;
            if (code == PLUS_EXPR) {
                delta = interpret_signed(c, prec);
            } else if (len_op == a) { /* len - c */
                delta = -(HOST_WIDE_INT)c;
            } else {
                return res; /* c - len: not a useful form. */
            }
            return (index_info){IDX_LEN, delta};
        }

        /* Not len-based: an affine `base + delta` over a guard-tracked
           variable base (e.g. reading ptr[offset] when the guard talks
           about offset + 4). */
        tree base = NULL_TREE;
        HOST_WIDE_INT d = 0;
        if (decompose_index_expr(cur, &base, &d)) {
            unsigned jpos;
            if (find_idx_var(base, &jpos)) {
                return (index_info){IDX_VAR, 0, jpos, d};
            }
        }
    }

    /* A bare variable index (neither constant nor derived from len).  It is
       only reportable when some block-final guard compared it against the
       length; such names are registered in idx_pos by build_guards, and the
       dataflow tells scan_and_warn how strongly the guard bounds it. */
    unsigned jpos;
    if (find_idx_var(cur, &jpos)) {
        return (index_info){IDX_VAR, 0, jpos, 0};
    }

    return res;
}

/* Analyse one access and emit a diagnostic if the guaranteed bounds do not
   cover it.  `info`/`offset`/`in_elements` say where the access is (as
   decoded by find_access_offset), `bi` is the block index and `size_bytes`
   the number of bytes touched (0 = unknown, counted as one element, the
   conservative minimum).  Returns true if a warning was emitted, so callers
   can stop at the first reportable access of a statement. */
bool analyzer::report_access(gimple *stmt, unsigned bi, const awss_info &info,
                             tree offset, bool in_elements,
                             unsigned HOST_WIDE_INT size_bytes)
{
    index_info idx =
        decode_index(offset, info.elemsize, info.len_field, in_elements);
    if (idx.kind == IDX_UNKNOWN) {
        return false;
    }

    /* Access size in elements of the counted-by buffer; an unknown
       size counts as one element (the conservative minimum). */
    unsigned HOST_WIDE_INT size = 1;
    if (size_bytes && info.elemsize) {
        size = (size_bytes + info.elemsize - 1) / info.elemsize;
    }

    unsigned nfields = len_fields.length();
    unsigned pos = *field_pos.get(info.len_field);
    unsigned HOST_WIDE_INT lo = bounds[bi * nfields + pos];
    bool cmp_seen = guard_seen[bi * nfields + pos] != 0;
    unsigned HOST_WIDE_INT relv = 0;
    if (idx.kind == IDX_VAR) {
        relv = rels[bi * idx_vars.length() + idx.var_pos];
    }
    if (!should_warn(idx, lo, relv, size, cmp_seen)) {
        return false;
    }

    location_t loc = gimple_location(stmt);
    if (loc == UNKNOWN_LOCATION || in_system_header_at(loc)) {
        /* The statement's location is unknown or flagged as a system-header
           location, where GCC silently drops warnings (unless
           -Wsystem-headers).  That happens for calls expanded from a
           function-like macro defined in a system header — glibc, for
           example, wraps memchr/strchr in a _Generic-based const-generic
           macro under C23.  Fall back to the defining statement of the
           pointer's .ACCESS_WITH_SIZE result (user code, normally the same
           line), else to the enclosing function's location. */
        loc = UNKNOWN_LOCATION;
        if (info.result && is_ssa_p(info.result)) {
            gimple *def = SSA_NAME_DEF_STMT(info.result);
            if (def) {
                location_t def_loc = gimple_location(def);
                if (def_loc != UNKNOWN_LOCATION &&
                    !in_system_header_at(def_loc)) {
                    loc = def_loc;
                }
            }
        }
        if (loc == UNKNOWN_LOCATION) {
            loc = DECL_SOURCE_LOCATION(cfun->decl);
        }
    }

    if (idx.kind == IDX_CONST) {
        if (idx.value < 0) {
            warning_at(loc, 0,
                       "counted-by-bounds: negative index %wd is always "
                       "out of bounds for counted-by length %qD",
                       (HOST_WIDE_INT)idx.value, info.len_field);
        } else if (lo == 0) {
            /* Guarded-but-insufficient: a length comparison was seen (the
               dataflow only gets here with cmp_seen when lo == 0). */
            warning_at(loc, 0,
                       "counted-by-bounds: index %wd may be out of bounds: "
                       "the guard on counted-by length %qD does not prove "
                       "it is at least %wu",
                       (HOST_WIDE_INT)idx.value, info.len_field,
                       (unsigned HOST_WIDE_INT)idx.value + size);
        } else if (size == 1) {
            warning_at(loc, 0,
                       "counted-by-bounds: index %wd may be out of "
                       "bounds: "
                       "counted-by length %qD is only known to be "
                       "at least %wu",
                       (HOST_WIDE_INT)idx.value, info.len_field, lo);
        } else {
            warning_at(loc, 0,
                       "counted-by-bounds: %wu-element access at index %wd "
                       "may be out of bounds: counted-by length %qD is only "
                       "known to be at least %wu",
                       size, (HOST_WIDE_INT)idx.value, info.len_field, lo);
        }
    } else if (idx.kind == IDX_VAR) {
        unsigned HOST_WIDE_INT room = relv ? relv - 1 : 0;
        unsigned HOST_WIDE_INT reach = (unsigned HOST_WIDE_INT)idx.delta + size;
        warning_at(loc, 0,
                   "counted-by-bounds: access may be out of bounds: "
                   "the guard only guarantees %wu element%s of room "
                   "before the counted-by length %qD, but this access "
                   "reaches %wu element%s past its index base",
                   room, room == 1 ? "" : "s", info.len_field, reach,
                   reach == 1 ? "" : "s");
    } else /* IDX_LEN */
    {
        HOST_WIDE_INT d = idx.value;
        if (d >= 0) {
            warning_at(loc, 0,
                       "counted-by-bounds: index len plus %wd is "
                       "always out "
                       "of bounds for counted-by length %qD",
                       (HOST_WIDE_INT)d, info.len_field);
        } else {
            warning_at(loc, 0,
                       "counted-by-bounds: index len minus %wd may "
                       "be negative "
                       "or out of bounds: counted-by length %qD is "
                       "only known "
                       "to be at least %wu",
                       (unsigned HOST_WIDE_INT)(-d), info.len_field, lo);
        }
    }
    return true;
}

/* Handle a memcpy/memmove/mempcpy/memset/memcmp-family call: every pointer
   argument designating part of a counted-by buffer is an access of
   `size_bytes` bytes (argument 2 of the call).  The _chk variants carry a
   trailing object-size argument that is irrelevant here.  GCC lowers
   plain memcpy to MEM_REFs at this anchor point on some versions and
   leaves the builtin call in place on others, so both shapes must be
   recognised; MEM_REF shapes are handled by scan_and_warn's reference
   scan.  A non-constant size argument is bounded by the strongest cap
   proven on every path reaching the call (see record_cap_guard); with no
   cap proven the call is skipped.  At most one diagnostic is emitted per
   call. */
void analyzer::scan_mem_builtin_call(gimple *stmt, unsigned bi, bool is_set)
{
    unsigned nargs = gimple_call_num_args(stmt);
    if (nargs < 3) {
        return; /* no byte-count argument: nothing to reason about. */
    }

    tree size_arg = strip_conv(gimple_call_arg(stmt, 2));
    unsigned HOST_WIDE_INT size_bytes = 0;
    if (size_arg && TREE_CODE(size_arg) == INTEGER_CST &&
        tree_fits_uhwi_p(size_arg)) {
        size_bytes = tree_to_uhwi(size_arg);
    } else if (size_arg && is_ssa_p(size_arg)) {
        /* Variable size: use the upper bound proven on every path reaching
           this call, if any. */
        unsigned *cpos = cap_pos.get(size_arg);
        if (cpos) {
            size_bytes = caps[bi * cap_vars.length() + *cpos];
        }
    }
    if (size_bytes == 0) {
        return; /* zero-length access, or no size reasoning. */
    }

    /* dest for all forms (a write); src additionally for the copy forms,
       for memcmp (both of whose pointer arguments are reads) and for memchr
       (its scanned pointer) — bounds analysis treats reads and writes
       alike. */
    int last = is_set ? 0 : 1;
    for (unsigned a = 0; a <= (unsigned)last; a++) {
        awss_info info;
        tree offset;
        bool in_elements = false;
        unsigned HOST_WIDE_INT unused_size = 0;
        if (!find_access_offset(gimple_call_arg(stmt, a), &info, &offset,
                                &in_elements, &unused_size, true)) {
            continue;
        }
        if (report_access(stmt, bi, info, offset, in_elements, size_bytes)) {
            break; /* one diagnostic per call is enough. */
        }
    }
}

void analyzer::scan_and_warn()
{
    basic_block bb;

    FOR_EACH_BB_FN(bb, cfun)
    {
        unsigned bi = *bb_pos.get(bb);
        for (gimple_stmt_iterator gsi = gsi_start_bb(bb); !gsi_end_p(gsi);
             gsi_next(&gsi)) {
            gimple *stmt = gsi_stmt(gsi);

            /* Builtin mem* calls reach the buffer as a bare pointer
               argument; see scan_mem_builtin_call. */
            if (gimple_code(stmt) == GIMPLE_CALL) {
                bool is_set;
                if (is_mem_builtin_call(stmt, &is_set)) {
                    scan_mem_builtin_call(stmt, bi, is_set);
                }
                continue;
            }

            if (!is_gimple_assign(stmt)) {
                continue;
            }

            tree refs[2] = {gimple_assign_rhs1(stmt), gimple_assign_lhs(stmt)};
            for (int r = 0; r < 2; r++) {
                awss_info info;
                tree offset;
                bool in_elements = false;
                unsigned HOST_WIDE_INT size_bytes = 0;
                if (!find_access_offset(refs[r], &info, &offset, &in_elements,
                                        &size_bytes, false)) {
                    continue;
                }
                if (report_access(stmt, bi, info, offset, in_elements,
                                  size_bytes)) {
                    break; /* one access per reference is enough. */
                }
            }
        }
    }
}

void analyzer::run()
{
    collect_awss();
    if (awss.is_empty()) {
        return;
    }

    build_guards();
    run_dataflow();
    scan_and_warn();
}

unsigned int pass_counted_by_bounds::execute(function *)
{
    analyzer an;
    an.run();
    return 0;
}

/* ------------------------------------------------------------------ */
/* Plugin entry point                                                  */
/* ------------------------------------------------------------------ */

int plugin_init(struct plugin_name_args *plugin_info,
                struct plugin_gcc_version *version)
{
    const char *plugin_name = plugin_info->base_name;

    if (!gcc_version_supported(version)) {
        fnotice(stderr,
                "counted_by_warning: built against the internal headers of "
                "GCC %s, but the running compiler is GCC %s.\n"
                "This plugin only works with the GCC major release it was "
                "built for; rebuilding it against the running compiler's "
                "tree (see README.md), or using the compiler it was built "
                "with, fixes this.\n",
                gcc_version.basever,
                (version && version->basever) ? version->basever : "unknown");
        return 1;
    }

    /* Insert the pass right after early-inline ("einline").

       "einline" is chosen deliberately over an optimization pass such as
       "forwprop":  forwprop (and the whole early-optimizations group it lives
       in) is gated off at -O0, so a pass anchored there would silently never
       run at -O0.  "einline" is a single-instance GIMPLE pass that runs at
       *every* optimization level (-O0 through -O3), after SSA construction and
       before release_ssa, and after the frontend has already lowered counted_by
       accesses to .ACCESS_WITH_SIZE.  At that point the pointer/index relation
       is still in its unfolded pointer-arithmetic form, which the analysis
       below decodes directly. */
    struct register_pass_info pass_info;
    pass_info.pass = new pass_counted_by_bounds(g);
    pass_info.reference_pass_name = "einline";
    pass_info.ref_pass_instance_number = 1;
    pass_info.pos_op = PASS_POS_INSERT_AFTER;
    register_callback(plugin_name, PLUGIN_PASS_MANAGER_SETUP, NULL, &pass_info);

    return 0;
}
