#!/usr/bin/env bash
# Compile a test case with the counted_by plugin and check the number of
# "counted-by-bounds" warnings it produces.
#
# Usage: check_warnings.sh <xgcc> <xgcc_bindir> <plugin.so> <src.c> <expected>
#                          [opt] [extra-flags]
#
# `extra-flags` is an optional space-separated string of additional compiler
# options appended to the command line (e.g. "-fsanitize=address,undefined").

set -u

XGCC="$1"
BINDIR="$2"
PLUGIN="$3"
SRC="$4"
EXPECTED="$5"
OPT="${6:--O1}"
EXTRA="${7:-}"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

OUT="$TMP/out.txt"

# A compiler from a GCC build tree needs -B to find cc1 and its support
# files; a system compiler does not (callers then pass an empty bindir).
CMD=("$XGCC")
if [ -n "$BINDIR" ]; then
    CMD+=("-B$BINDIR/")
fi
if [ -n "$EXTRA" ]; then
    read -ra EXTRA_ARR <<<"$EXTRA"
    CMD+=("${EXTRA_ARR[@]}")
fi

"${CMD[@]}" -fplugin="$PLUGIN" "$OPT" -S -o "$TMP/out.s" "$SRC" \
    >"$OUT" 2>&1
rc=$?

# The test sources are all valid C and the plugin only emits warnings, so
# the compile must always succeed; a non-zero exit means the test source or
# the plugin is broken (e.g. a version-mismatched plugin that refuses to
# load), even if some other output happens to mention the prefix.
if [ "$rc" -ne 0 ]; then
    echo "FAIL: $SRC ($OPT${EXTRA:+ $EXTRA}): compiler exited with status $rc"
    echo "----- compiler output -----"
    cat "$OUT"
    echo "---------------------------"
    exit 1
fi

# Count the diagnostics this plugin emits.
COUNT="$(grep -c 'counted-by-bounds:' "$OUT" || true)"

if [ "$COUNT" -ne "$EXPECTED" ]; then
    echo "FAIL: $SRC ($OPT${EXTRA:+ $EXTRA}): expected $EXPECTED 'counted-by-bounds' warning(s), got $COUNT"
    echo "----- compiler output -----"
    cat "$OUT"
    echo "---------------------------"
    exit 1
fi

echo "PASS: $SRC ($OPT${EXTRA:+ $EXTRA}): $COUNT warning(s) as expected"
exit 0
