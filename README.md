# gcc-counted-by-warning

A GCC plugin that warns about accesses to `counted_by` arrays / pointers whose
index is **not provably within** `[0, len)`.

It uses the `counted_by` attribute to discover the pointer↔length relation,
then flags indices that a simple bounds analysis cannot prove safe.

**GCC version support.** The minimum supported compiler is **GCC 16**.  GCC 15
introduced `counted_by` but with a different `.ACCESS_WITH_SIZE` lowering
(flexible-array members only), which this plugin does not analyse; the plugin
refuses to load into anything older than GCC 16.

## What it catches

Given

```c
struct buffer {
  uint8_t *ptr __attribute__((counted_by(len)));
  uint32_t len;
};
```

the plugin warns when, at the point of the access, the guaranteed lower bound of
`len` does not make the index provably in range:

| Access            | Guard in scope        | Verdict | Why |
|-------------------|-----------------------|---------|-----|
| `ptr[2]`          | `if (len >= 2)`       | ⚠ warn  | `len >= 2` allows `len == 2`, so `ptr[2]` is one past the end. |
| `ptr[len - 3]`    | `if (len >= 2)`       | ⚠ warn  | When `len == 2`, `len - 3` wraps negative. |
| `ptr[len]`         | any                   | ⚠ warn  | One-past-the-end, always out of bounds. |
| `ptr[len + 1]`     | any                   | ⚠ warn  | Always at or past the end. |
| `ptr[0]`           | none                  | ✅ ok   | `len` could be `0`, but unguarded accesses are deliberately silent. |
| `ptr[2]`           | `if (len >= 3)`       | ✅ ok   | `len > 2` is guaranteed, so `ptr[2]` is in range. |
| `ptr[len - 3]`     | `if (len >= 3)`       | ✅ ok   | `len - 3 >= 0` and `< len`. |
| `ptr[0]`           | `if (len >= 1)`       | ✅ ok   | `len > 0`. |
| `ptr[offset]`      | `if (len >= offset)`  | ⚠ warn  | Guard only proves `offset <= len`; `offset == len` is possible. |
| `ptr[offset]`      | `if (len > offset)`   | ✅ ok   | Guard proves `offset < len`. |
| 4-byte read at `ptr[offset]` | `if (len >= offset + 4)` | ✅ ok | Guard proves 4 elements of room — exactly what the read needs. |
| 4-byte read at `ptr[offset]` | `if (len >= offset + 1)` | ⚠ warn | Guard proves only 1 element of room; the read reaches 4. |
| `memcpy(&ptr[offset], src, n)` | `len >= offset + 4` and `n <= 8` | ⚠ warn | Only 4 elements of room are proven, but the copy can reach 8. |
| `memcpy(&ptr[offset], src, size)` | `if (size > 8) return;` and `len >= offset + 4` | ⚠ warn | The early return caps `size` at 8; only 4 elements of room are proven. |
| `memcpy(&ptr[offset], src, size)` | `if (size > 4) return;` and `len >= offset + 4` | ✅ ok   | The early return caps `size` at 4, exactly the proven room. |
| `ptr[1]`           | `if (len < 5)`        | ⚠ warn  | The guard bounds `len` from above only; nothing proves `len >= 2`. |
| `ptr[2]`           | `if (len < 5)`        | ⚠ warn  | Same: `len` may be `0..4`, so `ptr[2]` may be out of bounds. |
| `ptr[1]`           | `if (len < 2) return;`| ✅ ok   | The early return leaves `len >= 2` on the fall-through edge. |
| `ptr[2]`           | `if (len < 2) return;`| ⚠ warn  | Fall-through proves `len >= 2`, but `ptr[2]` needs `len >= 3`. |
| `ptr[1]`           | `if (len == 0) return;`| ⚠ warn | The zero-check leaves `len >= 1`; `ptr[1]` needs `len >= 2`. |
| `ptr[4]`           | `assert(len >= 4)`    | ⚠ warn  | The surviving path proves `len >= 4`; `ptr[4]` needs `len >= 5`. |
| `ptr[2] = v` (store) | `if (len >= 2)`     | ⚠ warn  | Stores are accesses too. |
| `ptr[i]`           | `for (i = 0; i < len; i++)` | ✅ ok | The classic safe loop: `i < len` on every access. |
| `ptr[i]`           | `for (i = 0; i <= len; i++)` | ⚠ warn | `i == len` gets through, one past the end. |
| 2-byte read at `&list[0]` via wider-type cast | `if (len > 0)` | ⚠ warn | The cast dereference reaches 2 elements; `len >= 1` does not cover it. |
| `ptr[2]`           | `if (len > 1 && len < 5)` | ⚠ warn | Only `len >= 2` is proven; `len == 2` leaves the index one past the end. |
| 4-byte read at `ptr[0]` | `if (len > 0)`  | ⚠ warn  | The read spans `[0, 4)`; `len == 1..3` runs past the end. |

The analysis is intentionally **conservative**: anything it cannot decode is
silently skipped, so it only ever reports *potential* problems (no false
"this is definitely wrong" claims).

## How it works

The plugin runs as a GIMPLE pass inserted right after early-inline
(`einline`).  That pass runs at **every** optimization level (`-O0`…`-O3`),
after SSA construction and after the frontend has lowered each `counted_by`
access into a call to the internal function `.ACCESS_WITH_SIZE`
(`IFN_ACCESS_WITH_SIZE`):

```
base = .ACCESS_WITH_SIZE (ptr, &len, align, elemsize)
pointer field:  val = MEM[base + index * elemsize]   (MEM_REF)
flexible array: val = base[index]                    (ARRAY_REF)
```

For each function it:

1. **Collects** every `.ACCESS_WITH_SIZE` call, recording the length
   `FIELD_DECL`, the element size (the 4th call argument), and the SSA name of
   the pointer result.
2. **Builds guards** from block-ending comparisons such as `len >= 2`,
   `len > 2`, `len != 0` (recording the lower bound they raise on the true
   edge), from comparisons between `len` and a variable index, including
   affine forms such as `len >= offset + 4` (recording on the true edge how
   many elements of room the guard guarantees between the index base and the
   end of the buffer), and from range guards the optimizer folded into a
   single wrap-around comparison (e.g. `len > 1 && len < 5` becomes
   `len - 2 <= 2`, from which the bound `len >= 2` is recovered).  A
   comparison of `len` against a constant that raises no bound (`len < 5`,
   `len <= 5`, `5 > len`, ...) is still recorded — not as a bound, but as a
   "guarded" marker so the access can be reported as guarded-but-insufficient
   (see below).  The very same comparisons also prove a lower bound on their
   **false** edge — the early-return idiom `if (len < C) return;` falls
   through with `len >= C` (and `if (len <= C) return;` with `len >= C + 1`)
   — so that bound is recorded too and injected on the false edge.  The
   zero-check idiom `len == 0` is treated the same way: its false edge proves
   `len != 0`, hence `len >= 1` for unsigned lengths, while its true edge
   proves `len == 0`, so any access there is reported instead of staying
   silent.
3. **Runs a forward "must" dataflow** over the CFG computing, per length field
   and per basic block, the largest lower bound on `len` that is guaranteed to
   hold there, per guard-tracked variable index the strongest index/length
   relation, and per variable bounded from above by a non-length block-final
   comparison (`size <= C`, or an early-return `size > C` / `size >= C`
   guard, which cap `size` on their **false** edge) the strongest proven cap
   (join = min over incoming edges; a guard's bound is injected only on the
   edge it actually proves — the true edge for `len >= C`, the false edge for
   an early-return `len < C` guard, and likewise the edge that holds for an
   index relation: the true edge for `len >= offset`, the false edge for a
   break guard `offset >= len`).  Alongside
   it, a per-block, per-length-field "guarded" flag propagates the
   guarded-but-insufficient marker (join = or over incoming edges; a
   block-final comparison that raises no bound injects it on its true edge,
   and it then flows onward so nested guards still mark later accesses; the
   per-field scoping keeps a guard on one length from marking accesses of a
   different length as checked).
4. **Decodes** the offset of every memory access rooted at an
   `.ACCESS_WITH_SIZE` result back into an index — a constant, `len + delta`
   (undoing `* elemsize`, conversions, and two's-complement wrap-around), or
   an affine variable index `base + delta`.  Under `-fsanitize=undefined` the
   same chains can be spelled differently — the frontend duplicates SSA index
   names, and signed arithmetic is wrapped in `.UBSAN_CHECK_ADD` /
   `.UBSAN_CHECK_SUB` internal calls — while sanitizer passes emit
   address-computation statements (`&a[i]`) that are not accesses; all of
   these shapes are decoded or skipped exactly as in a plain build, so
   sanitized compilations produce the same diagnostics.  The accessed object's
   size (in elements) comes from the MEM_REF/ARRAY_REF type, so a multi-byte
   read such as an inlined `memcpy` is accounted for in full.  For
   `ARRAY_REF` accesses the index is already in element units.  GCC versions
   differ in whether a
   `memcpy`/`memmove`/`memset`/`memcmp`/`memchr` on a counted-by buffer has already been
   lowered to a MEM_REF at this point or is still a builtin call (GCC 16 keeps the
   `__builtin___memcpy_chk` form at -O1); both shapes are recognised — for
   builtin calls the byte count is taken from the call's size argument; a
   non-constant size argument is bounded by the strongest cap proven on
   every path reaching the call (e.g. `size <= 8`), and skipped when no cap
   is proven.  When a statement's location is flagged as a system-header
   location — glibc, for example, wraps `memchr` in a `_Generic`-based macro
   under C23 — GCC would silently drop the diagnostic, so the checker falls
   back to the defining statement of the buffer pointer (user code, normally
   the same line).
5. **Warns** (via `warning_at`, greppable prefix `counted-by-bounds:`) when the
   index cannot be proven to satisfy `0 <= index < len` — for constant
   indices the whole accessed object is accounted for (a 4-byte read at
   `ptr[0]` needs `len >= 4`, not merely `len >= 1`), and for variable
   indices the access must fit in the room its guard guarantees (e.g. a
   4-byte read under `len >= offset + 1`).  Accesses that run with no
   established lower bound on `len` and without any guarding length
   comparison (unguarded) are deliberately not reported, to keep the
   diagnostic signal high; accesses that are guarded by a comparison which
   raises no bound (`len < 5` and the like) *are* reported, as
   guarded-but-insufficient.

## Building

**Default: the system GCC.**  With no configuration at all, the plugin is
built against your system GCC >= 16: a suitable C++ compiler is located
automatically and the internal headers it ships with are used (found via
`<compiler> -print-file-name=plugin`, the directory GCC itself documents for
plugin development).  The test suite runs with the matching system C compiler.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

This produces `build/counted_by_warning.so`.  Configure fails with a clear
error if no GCC >= 16 with installed plugin headers is found — in that case
use the tree mode below (or install the headers; on most distros they ship
with the compiler).

**Optional: a specific GCC source+build tree.**  Point `GCC_SOURCE_DIR` and
`GCC_BUILD_DIR` at a GCC >= 16 checkout and its build tree to build the
plugin from those instead — useful when the system GCC is too old, when its
plugin headers are not installed, or when developing against GCC itself.
Both must be given together:

```sh
cmake -S . -B build \
      -DGCC_SOURCE_DIR=/path/to/gcc \
      -DGCC_BUILD_DIR=/path/to/gcc/build/gcc
cmake --build build
```

`GCC_SOURCE_DIR` is the top level of the GCC checkout (contains `gcc/`,
`include/`); `GCC_BUILD_DIR` is the `gcc/` subdirectory of its build tree
(contains the generated `config.h`, `options.h`, ...).  Passing only one of
the two is a configuration error.  At load time the plugin checks that the
running compiler is the **same GCC major release** it was built against (the
header set it is compiled against records this via `plugin-version.h`).  This
is looser than GCC's stock "plugin must come from the exact same build" check
— patch/minor drift within one major version is fine — but it refuses a
mismatched major: the plugin's view of GCC's internals would no longer match
the running compiler, and the analysis would silently produce nothing rather
than fail.  If you switch GCC major versions, rebuild the plugin against the
new tree; `ctest` then uses the matching compiler (the `xgcc` of the given
tree).

## Simple example (make)

The `example/` directory is a self-contained demonstration you can build with
plain `make` — no CMake involvement needed at run time.  Like the CMake build,
it defaults to the system `gcc` (>= 16, matching the plugin project's default
build); to use a specific GCC build tree instead, pass its `gcc/` subdirectory:

```sh
cd example
make                                        # compile with the system gcc;
                                            # the warning is printed
make run                                    # compile and run the program
make WERROR=1                               # promote the diagnostic to a
                                            # build-stopping error
make clean                                  # remove build products
```

To build against a specific GCC tree instead, pass `GCC_BUILD_DIR=/path/to/gcc/build/gcc`
(`xgcc` is derived from it and a `-B` flag is passed so it finds its support
files; pass `XGCC=` explicitly to use a different compiler, in which case no
`-B` flag is passed).  The plugin defaults to the CMake build output
`../build/counted_by_warning.so` — which, with the project's default (system)
configuration, was built against the *system* GCC.  A plugin only loads into
the GCC major release it was built against, so when using a different tree you
must also point `PLUGIN=` at a plugin built from that same tree, e.g.
`make GCC_BUILD_DIR=/path/to/gcc/build/gcc PLUGIN=/path/to/that/build/counted_by_warning.so`;
otherwise the compiler refuses the plugin with a clear version-mismatch error.
`example/example.c` defines a `counted_by` buffer and reads `ptr[2]` under a
`len >= 2` guard — exactly the pattern the plugin flags.  If the compiler or
the plugin is missing, the Makefile prints a helpful error instead of a
cryptic compiler failure.

## CMake integration example

`example/cmake-integration/` is a small **standalone CMake project** (its own
`project()`, its own `main.c`) that consumes the plugin through the exported
`counted_by_warning::plugin` target — the source-tree `add_subdirectory()`
flavour described in [Integrating into other CMake
projects](#integrating-into-other-cmake-projects) below.  It defaults to the
plugin checkout this example ships in (override with `-DCBW_SOURCE_DIR=...`)
and, like the plugin project itself, builds against the system GCC >= 16
unless `GCC_SOURCE_DIR`/`GCC_BUILD_DIR` are given:

```sh
cmake -S example/cmake-integration -B /tmp/cbw-example
cmake --build /tmp/cbw-example   # prints the counted-by-bounds warning
/tmp/cbw-example/cbw_example     # runs; the backing array is oversized so
                                 # the flagged access stays physical-safe
```

To build the plugin from a specific GCC tree instead, add
`-DGCC_SOURCE_DIR=/path/to/gcc -DGCC_BUILD_DIR=/path/to/gcc/build/gcc`; the
example then also picks the matching `xgcc` for compiling `main.c`.

## Testing

The test suite compiles each test case with the plugin and checks the number
of `counted-by-bounds:` diagnostics.  `warn_*` cases must warn, `safe_*` cases
must not.  Each case is run at `-O0`, `-O1` and `-O2`.

There are two suites, covering both `counted_by` attribute forms:

- `tests/*.c` — `counted_by` on **pointer fields**.
- `tests/fam/*.c` — `counted_by` on **flexible-array members** (CTest names
  are prefixed `fam_`).

Test buffers use `uint8_t *` where the contents are consumed numerically
(summed, stored, returned as values) and `char *` where they are text or an
opaque byte blob (compared against character literals, scanned with
`memchr`, compared with `memcmp`, copied with `memcpy`, or type-punned).

```sh
ctest --test-dir build --output-on-failure
```

Verified: 177/177 cases on both GCC 16.2.1 (system installation) and GCC 17
(source + build tree) — including the sanitizer regression cases compiled
with `-fsanitize=address,undefined` at every optimization level, the
optimization-level-dependent `inlining_gap` cases, and the two-buffer
`two_fields` cases that pin the per-field scoping of the guarded flag.

## Using the plugin

```sh
gcc -fplugin=/path/to/build/counted_by_warning.so -O1 your_file.c
```

Add `-Werror` to turn the warnings into errors if you want to enforce them.

The plugin composes with `-fsanitize=address,undefined`: the sanitizer's
reshaping of index handling (duplicated SSA names, checked-arithmetic
internal calls, extra address computations) is decoded transparently, so
sanitized builds produce the same diagnostics as plain ones — no lost
warnings, no duplicates, no crashes.  Dedicated regression cases for this
are in `tests/warn_sanitizers.c` and `tests/safe_sanitizers.c`.

## Integrating into other CMake projects

The project exports the INTERFACE target `counted_by_warning::plugin`, which
adds `-fplugin=<plugin>` to the compile line of anything that links it.
There are two ways to consume it.  A runnable demonstration of flavour 1
ships in `example/cmake-integration/` (see
[CMake integration example](#cmake-integration-example) above).

### 1. Source-tree integration (`add_subdirectory`)

By default the plugin builds against your system GCC >= 16 — just add the
subdirectory and link the target:

```cmake
add_subdirectory(third_party/gcc-counted-by-warning)

add_executable(myapp main.c)
target_link_libraries(myapp PRIVATE counted_by_warning::plugin)
```

To build it from a specific GCC source+build tree instead, provide the two
options — either as plain variables *before* the `add_subdirectory()` or with
`-D` on the configure line (both together, or both omitted):

```cmake
set(GCC_SOURCE_DIR /path/to/gcc)
set(GCC_BUILD_DIR  /path/to/gcc/build/gcc)
add_subdirectory(third_party/gcc-counted-by-warning)
```

The plugin is built as part of your build and its warnings appear in your
build output.  The helper function below is defined inside the plugin's CMake
scope and therefore not visible to the parent project; to use it, include the
module yourself (one line, relative to your source directory):

```cmake
include(third_party/gcc-counted-by-warning/cmake/CountedByWarning.cmake)
counted_by_warning_enable(TARGETS myapp)
```

### 2. Installed package (`find_package`)

Install once, then find it from any project:

```sh
cmake --install build --prefix /path/to/install
```

```cmake
find_package(counted_by_warning REQUIRED)

add_executable(myapp main.c)
counted_by_warning_enable(TARGETS myapp)   # same as linking the target
```

`counted_by_warning_enable(TARGETS <t>...)` links the plugin into each named
target and checks that the configured compiler is GCC >= 16 (warning, not
error).  The package config locates the plugin relative to itself, so
installing to a different prefix or staging via `DESTDIR` keeps working.  The
variable `counted_by_warning_PLUGIN` holds the absolute path of the installed
`.so` if you need it elsewhere.

### Requirements when consuming

- The compiler must be the **same GCC major release** the plugin was built
  against (and >= 16); loading it into a different GCC major is refused —
  see [Limitations](#limitations) for the two failure modes.
- Diagnostics go to stderr with the greppable prefix `counted-by-bounds:`;
  compile with `-Werror` to fail the build on them.

## Limitations

- **GCC 16 minimum, same-major only.**  GCC 15 is not supported: its
  `counted_by` lowering differs (flexible arrays only, 6-argument
  `.ACCESS_WITH_SIZE`), and the plugin refuses to load into compilers older
  than GCC 16.  At load time the plugin also requires the running compiler to
  be the **same GCC major release** it was built against (recorded in the
  header set via `plugin-version.h`); patch/minor drift within a major is
  tolerated, but a mismatched major is refused outright rather than risk
  silently analysing nothing.  The refusal is a hard failure either way: a
  plugin built against *older* headers loaded into a newer compiler reaches
  the plugin's own check and fails with a clear version-mismatch message,
  while a plugin built against *newer* headers loaded into an older compiler
  can already fail at dynamic-link time (undefined symbols the older compiler
  does not export — GCC's internal headers pull in more of the compiler over
  time), before the plugin's check gets to run.  Rebuild the plugin when you
  switch GCC majors.
- **Single-function, intra-procedural.**  Bounds are propagated only within one
  function; there is no interprocedural reasoning about lengths.  A guard in a
  caller only connects to an access in a callee when the optimizer has already
  inlined the callee by the time the analysis pass runs (anchored right after
  early inlining): typically true from -O2 up, not at -O0/-O1 — so whether such
  a case is reported depends on the optimization level.
  `tests/inlining_gap.c` pins the current behaviour at every level.
- **Simple guards only.**  Only straightforward comparisons at the end of a
  basic block are tracked: against constants (`len >= C`, `len > C`,
  `len != 0`, `C < len`, plus range guards the optimizer folded into
  `(len - a) <= C`), against a variable (or affine `var + C`) index
  (`len >= offset`, `len > offset`, ...; the negated forms `offset >= len`,
  `offset > len`, `len < offset`, `len <= offset` prove the index relation on
  their **false** edge instead — the break-guard idiom `if (i >= len) break;`
  leaves the loop body with `i + 1 <= len` proven), and — as a
  guarded-but-insufficient
  marker rather than a bound — upper-bound-only comparisons (`len < C`,
  `len <= C`, `C > len`, `C >= len`), whose **false** edge additionally proves
  a lower bound (the early-return idiom `if (len < C) return;` yields
  `len >= C` on the fall-through path).  Comparisons that do not involve the
  length at all but bound an operand from above (`size <= C`, `size < C`,
  `size == C` and the flipped forms, plus the early-return forms
  `size > C` / `size >= C` / `C < size` / `C <= size`, which cap the operand
  on their **false** edge) are tracked as size caps for variable-size mem*
  calls.  Complex control flow, loop-carried
  bounds, or bounds established via function calls are not modelled (the
  access is then left un-warned).
- **Unguarded accesses are silent.**  An access with no proven lower bound on
  `len` and no guarding length comparison at all (e.g. no `if (len >= C)`
  anywhere dominating it) is never reported, even though `len` could be 0.
  This avoids a flood of warnings on code that proves lengths nonzero by other
  means (callers, helpers, loops); accesses whose bound is known but
  insufficient — and accesses guarded by a comparison that raises no bound
  (`len < 5`) — are flagged instead.
- **Recognised index shapes.**  Constant indices, `len + delta` (with `delta`
  a constant) and guard-tracked affine variable indices `base + delta` (e.g.
  `ptr[offset]` under `len >= offset + 4`) are decoded.  Other index
  expressions (e.g. two variables, indices through arrays of pointers) are
  skipped rather than guessed.
- **Warning, not error.**  The plugin emits warnings, not hard errors, and is a
  lint-style aid — not a substitute for runtime sanitizers (ASan/UBSan).

---

> **AI-generated.** This project — plugin, build system, tests, and docs —
> was mostly generated by AI (Qwen 4, running as a coding agent), not written
> by hand.