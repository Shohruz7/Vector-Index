#!/usr/bin/env bash
# Stands in for `aws s3 cp` with a directory ($FAKE_S3) as the buckets. Used by
# test_run_bench.py and the cloud-script CI job. FAKE_AWS_FAIL: fail when the target matches.
set -euo pipefail
[[ "$1 $2" == "s3 cp" ]] || { echo "fake aws: only s3 cp, got $*" >&2; exit 2; }
shift 2
[[ "$1" == --only-show-errors ]] && shift
local_path() { case "$1" in s3://*) echo "$FAKE_S3/${1#s3://}" ;; *) echo "$1" ;; esac; }
if [[ -n "${FAKE_AWS_FAIL:-}" && "$2" == *$FAKE_AWS_FAIL* ]]; then
  echo "fake aws: refusing $2" >&2
  exit 1
fi
src=$(local_path "$1")
dst=$(local_path "$2")
mkdir -p "$(dirname "$dst")"
cp "$src" "$dst"
