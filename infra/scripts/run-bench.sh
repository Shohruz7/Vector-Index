#!/usr/bin/env bash
# What one benchmark machine runs (ADR 0014), as root: install the toolchain, clone at COMMIT,
# fetch the datasets from the bucket, run sweep.py, upload, then shut down (which terminates).
# Embedded in the SSM document by infra/lib/bench-stack.ts. SSM treats double braces as its own
# parameters, so never write them here.
# The functions are reached through the EXIT trap, which shellcheck does not follow.
# shellcheck disable=SC2317,SC2329
set -euo pipefail

: "${COMMIT:?}" "${DATASET:?}" "${GRID:?}" "${RUN_ID:?}" "${LABEL:?}" "${BUCKET:?}"
REPO_URL=${REPO_URL:-https://github.com/Shohruz7/Vector-Index.git}
RUN_USER=${RUN_USER:-ubuntu}
WORK_DIR=${WORK_DIR:-/opt/bench}
MAX_HOURS=${MAX_HOURS:-14}
UV_VERSION=0.13.13
AWSCLI_VERSION=1.46.3
export HOME="${HOME:-/root}" DEBIAN_FRONTEND=noninteractive
export AWS_DEFAULT_REGION="${AWS_DEFAULT_REGION:-us-east-2}"
# Appended, so tools already on PATH win (that is how CI puts its fake aws in front).
export PATH="$PATH:$WORK_DIR/bin"

mkdir -p "$WORK_DIR/out" "$WORK_DIR/home" "$WORK_DIR/bin"
chown -R "$RUN_USER" "$WORK_DIR"
LOG="$WORK_DIR/run.log"
exec 3>&1
exec >>"$LOG" 2>&1

upload() { # upload <file> <name>
  local attempt
  for attempt in 1 2 3; do
    aws s3 cp --only-show-errors "$1" "s3://$BUCKET/results/$RUN_ID/$LABEL/$2" && return 0
    echo "upload of $2 failed (attempt $attempt)"
    sleep 10
  done
  return 1
}

# Runs on every exit. status.json goes last: cloud.py reads it as "this machine is finished".
finish() {
  local code=$? result result_name=null stuck=0 kept=false
  set +e
  result=$(find "$WORK_DIR/out" -name '*.json' | head -n 1)
  if [[ -d "$WORK_DIR/repo/bench/work" ]]; then
    tar -czf "$WORK_DIR/units.tar.gz" --exclude=ids -C "$WORK_DIR/repo/bench" work &&
      upload "$WORK_DIR/units.tar.gz" units.tar.gz
  fi
  if [[ -n "$result" ]]; then
    if upload "$result" "$(basename "$result")"; then
      result_name="\"$(basename "$result")\""
    else
      stuck=1
    fi
  fi
  echo "finished with exit code $code"
  upload "$LOG" run.log
  [[ $stuck == 1 ]] && kept=true # tells cloud.py not to destroy this machine
  printf '{"exit_code": %d, "commit": "%s", "label": "%s", "result": %s, "kept": %s}\n' \
    "$code" "$COMMIT" "$LABEL" "$result_name" "$kept" >"$WORK_DIR/status.json"
  upload "$WORK_DIR/status.json" status.json
  # First: cloud.py looks for this line, and SSM keeps only the start of long output.
  [[ $stuck == 1 ]] && echo "result not uploaded; it stays in $WORK_DIR/out until the time cap" >&3
  tail -n 100 "$LOG" >&3
  # A result that exists only on this disk keeps the machine up until the time cap, so that it
  # can be fetched through SSM.
  if [[ $stuck == 0 ]]; then
    shutdown -P +5 # replaces the time cap set at boot; SSM gets to report first
  fi
  exit "$code"
}
trap finish EXIT

# Background updates would disturb the measurements.
if command -v cloud-init >/dev/null; then timeout 600 cloud-init status --wait || true; fi
systemctl stop apt-daily.timer apt-daily-upgrade.timer apt-daily.service \
  apt-daily-upgrade.service unattended-upgrades.service || true
if command -v snap >/dev/null; then snap refresh --hold || true; fi

apt-get -o DPkg::Lock::Timeout=600 update
# libomp-dev: hnswlib builds with -fopenmp, which clang needs it for.
apt-get -o DPkg::Lock::Timeout=600 install -y \
  git build-essential clang libomp-dev cmake ninja-build python3-dev curl
curl -LsSf "https://astral.sh/uv/$UV_VERSION/install.sh" |
  env UV_INSTALL_DIR="$WORK_DIR/bin" UV_NO_MODIFY_PATH=1 sh
# Ubuntu 24.04 has no awscli package.
UV_TOOL_DIR="$WORK_DIR/uv-tools" UV_TOOL_BIN_DIR="$WORK_DIR/bin" \
  uv tool install "awscli==$AWSCLI_VERSION"

# Everything that touches the repo runs as one unprivileged user, so git trusts it and
# git_dirty is a real answer. clang builds both vindex and hnswlib (ADR 0014).
AS_USER=(runuser -u "$RUN_USER" -- env "HOME=$WORK_DIR/home" "PATH=$PATH" CC=clang CXX=clang++)
as_user() { "${AS_USER[@]}" "$@"; }

REPO="$WORK_DIR/repo"
as_user git clone "$REPO_URL" "$REPO"
as_user git -C "$REPO" checkout --detach "$COMMIT"
cd "$REPO/bench"
as_user uv sync --frozen

# siftsmall is always needed: it is the drift check's dataset.
archives=(siftsmall.tar.gz)
datasets=(siftsmall)
if [[ "$DATASET" == sift1m ]]; then
  archives+=(sift.tar.gz)
  datasets+=(sift1m)
fi
as_user mkdir -p "$REPO/data/downloads"
for archive in "${archives[@]}"; do
  aws s3 cp --only-show-errors "s3://$BUCKET/datasets/$archive" "$REPO/data/downloads/$archive"
done
chown -R "$RUN_USER" "$REPO/data"
for dataset in "${datasets[@]}"; do
  as_user env VINDEX_STRICT_CHECKSUMS=1 "$REPO/scripts/fetch_data.sh" "$dataset"
done

# The sweep is stopped 30 minutes before the time cap (counted from boot), so that the logs are
# uploaded by a machine that is still up. 124 is timeout's "ran out of time".
sweep() {
  local uptime=0 left
  if [[ -r /proc/uptime ]]; then read -r uptime _ </proc/uptime; fi
  left=$((MAX_HOURS * 3600 - 1800 - ${uptime%.*}))
  if ((left <= 0)); then return 124; fi
  local command=(sweep.py --grid "grids/$GRID.json")
  case "$GRID" in extras | server) command=("$GRID.py") ;; esac
  timeout -k 60 "$left" "${AS_USER[@]}" uv run --frozen python "${command[@]}" \
    --dataset "$DATASET" --out-dir "$WORK_DIR/out"
}
code=0
sweep || code=$?
# 1 is "a unit failed": the same command resumes (extras.py and server.py start over). 3 (drift flagged) and 4 are final.
if [[ $code == 1 ]]; then
  code=0
  sweep || code=$?
fi
exit "$code"
