#!/bin/sh
# Stands in for the `aws` command in the tests of the uploads. FAKE_S3 is a directory: the bucket is
# in it, `calls` lists the arguments of each call, `env` the variables of the last one. With a file
# `fail` there it fails, with `hang` it never ends.
echo "$*" >> "$FAKE_S3/calls"
env > "$FAKE_S3/env"
if [ -e "$FAKE_S3/hang" ]; then
  exec sleep 600
fi
if [ -e "$FAKE_S3/fail" ]; then
  echo "upload failed: no such bucket" >&2
  exit 1
fi
[ "$1 $2 $3 $4 $5" = "s3 cp --only-show-errors --checksum-algorithm CRC32C" ] || exit 64
to="$FAKE_S3/${7#s3://}"
mkdir -p "$(dirname "$to")" && cp "$6" "$to"
