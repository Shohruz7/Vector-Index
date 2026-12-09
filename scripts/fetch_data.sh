#!/usr/bin/env bash
# Downloads benchmark datasets into data/ (gitignored).
#
#   scripts/fetch_data.sh [siftsmall|sift1m|glove100|all]   (default: all)
#
# - Every URL lives in the block below, so a moved host is a one-line fix.
# - Idempotent: an archive that is present and matches its checksum is not downloaded again, and
#   an extracted dataset that is already complete is not extracted again.
# - Checksums: sha256 of each download, pinned in scripts/checksums.txt. A mismatch is a hard
#   failure. A file with no pinned checksum yet is recorded there (trust on first use) with a
#   loud note: commit scripts/checksums.txt afterwards. Under CI (CI=true, set by GitHub
#   Actions) or VINDEX_STRICT_CHECKSUMS=1, a missing checksum is a failure instead.
set -euo pipefail

# ---- sources ------------------------------------------------------------------------------------
URL_SIFTSMALL="ftp://ftp.irisa.fr/local/texmex/corpus/siftsmall.tar.gz"
URL_SIFT1M="ftp://ftp.irisa.fr/local/texmex/corpus/sift.tar.gz"
URL_GLOVE100="http://ann-benchmarks.com/glove-100-angular.hdf5"
# --------------------------------------------------------------------------------------------------

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DATA="${VINDEX_DATA_DIR:-$ROOT/data}"
DOWNLOADS="$DATA/downloads"
CHECKSUMS="$ROOT/scripts/checksums.txt"

log() { printf 'fetch_data: %s\n' "$*" >&2; }
die() { log "error: $*"; exit 1; }

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | cut -d' ' -f1
  else
    shasum -a 256 "$1" | cut -d' ' -f1
  fi
}

pinned_sha() {  # prints the pinned checksum of a file name, or nothing
  [[ -f "$CHECKSUMS" ]] || return 0
  awk -v f="$1" '$2 == f { print $1 }' "$CHECKSUMS"
}

verify_or_pin() {  # verify_or_pin <file>: returns 1 on mismatch
  local file="$1" name actual expected
  name="$(basename "$file")"
  actual="$(sha256 "$file")"
  expected="$(pinned_sha "$name")"
  if [[ -z "$expected" ]]; then
    if [[ "${CI:-}" == "true" || "${VINDEX_STRICT_CHECKSUMS:-}" == "1" ]]; then
      log "no pinned checksum for $name in scripts/checksums.txt (strict mode); got $actual"
      return 1
    fi
    printf '%s  %s\n' "$actual" "$name" >>"$CHECKSUMS"
    log "NOTE: no pinned checksum for $name; recorded $actual in scripts/checksums.txt."
    log "NOTE: commit scripts/checksums.txt so future downloads are verified."
    return 0
  fi
  if [[ "$actual" != "$expected" ]]; then
    log "checksum mismatch for $name: expected $expected, got $actual"
    return 1
  fi
}

download() {  # download <url>: leaves a verified file in $DOWNLOADS, prints its path
  local url="$1" name dest tmp
  name="$(basename "$url")"
  dest="$DOWNLOADS/$name"
  mkdir -p "$DOWNLOADS"
  if [[ -f "$dest" ]] && verify_or_pin "$dest"; then
    log "$name: present, checksum ok"
    printf '%s\n' "$dest"
    return
  fi
  tmp="$(mktemp "$DOWNLOADS/.$name.XXXXXX")"
  trap 'rm -f "$tmp"' EXIT
  log "$name: downloading $url"
  curl --fail --location --retry 3 --retry-delay 5 --connect-timeout 30 --silent --show-error \
    --output "$tmp" "$url" || die "download failed: $url"
  mv -f "$tmp" "$dest"  # atomic within the same directory
  trap - EXIT
  verify_or_pin "$dest" || { rm -f "$dest"; die "$name failed verification; removed it"; }
  printf '%s\n' "$dest"
}

extract_texmex() {  # extract_texmex <archive> <dir inside tar> <target dir> <prefix>
  local archive="$1" inner="$2" target="$3" prefix="$4" tmpdir
  if [[ -f "$target/${prefix}_base.fvecs" && -f "$target/${prefix}_query.fvecs" \
        && -f "$target/${prefix}_groundtruth.ivecs" ]]; then
    log "$(basename "$target"): already extracted"
    return
  fi
  tmpdir="$(mktemp -d "$DATA/.extract.XXXXXX")"
  trap 'rm -rf "$tmpdir"' EXIT  # also on a failed tar under set -e
  tar -xzf "$archive" -C "$tmpdir" || die "cannot extract $archive"
  [[ -d "$tmpdir/$inner" ]] || die "unexpected archive layout: $archive"
  rm -rf "$target"
  mv "$tmpdir/$inner" "$target"
  rmdir "$tmpdir"
  trap - EXIT
  log "$(basename "$target"): extracted to $target"
}

fetch_siftsmall() {
  local a
  a="$(download "$URL_SIFTSMALL")"
  extract_texmex "$a" siftsmall "$DATA/siftsmall" siftsmall
}

fetch_sift1m() {
  local a
  a="$(download "$URL_SIFT1M")"
  extract_texmex "$a" sift "$DATA/sift1m" sift
}

fetch_glove100() {
  local a
  a="$(download "$URL_GLOVE100")"
  mkdir -p "$DATA/glove100"
  ln -sfn "../downloads/$(basename "$a")" "$DATA/glove100/glove-100-angular.hdf5"
  log "glove100: $DATA/glove100/glove-100-angular.hdf5"
}

mkdir -p "$DATA"
case "${1:-all}" in
  siftsmall) fetch_siftsmall ;;
  sift1m) fetch_sift1m ;;
  glove100) fetch_glove100 ;;
  all) fetch_siftsmall; fetch_sift1m; fetch_glove100 ;;
  *) die "unknown dataset '$1' (expected siftsmall, sift1m, glove100 or all)" ;;
esac
