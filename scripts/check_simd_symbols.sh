#!/bin/sh
# Usage: check_simd_symbols.sh <object file>...
# Fails if an object defines a weak function (ADR 0002): the linker may keep that copy for the
# whole program, and code built with -mavx2 / -mavx512f crashes an older CPU. clang's
# __clang_call_terminate is allowed: any noexcept function can emit it, and it has no vector code.
set -eu
[ $# -gt 0 ] || { echo "no object files given" >&2; exit 2; }
for obj in "$@"; do
  symbols=$(nm "$obj")
  weak=$(printf '%s\n' "$symbols" | awk '$2 == "W" && $3 != "__clang_call_terminate" { print $3 }')
  if [ -n "$weak" ]; then
    printf '%s defines weak functions:\n%s\n' "$obj" "$weak" >&2
    exit 1
  fi
done
