#!/usr/bin/env bash
# Downloads datasets into data/ (gitignored). Built in M1; see docs/tasks/M1.md.
#
# Requirements for the M1 implementation:
# - Keep every URL in this one block so a moved host is a one-line fix.
# - Idempotent: skip files that already exist and pass their checksum.
# - Verify a pinned sha256 for every file (record it in scripts/checksums.txt the first time,
#   then commit that file).
#
# Starting points (verify they still resolve before relying on them):
#   siftsmall, SIFT1M  : TEXMEX corpus (http://corpus-texmex.irisa.fr/)
#   SIFT1M, GloVe-100  : ann-benchmarks HDF5 files (https://github.com/erikbern/ann-benchmarks, "Data sets")
set -euo pipefail
echo "fetch_data.sh: not implemented yet (M1)." >&2
exit 1
