#!/usr/bin/env bash
# Checks a server image: create, upsert, search, restart, search (tasks/M11.md).
#   scripts/smoke_image.sh <image>
set -euo pipefail
image=$1
name="vindex-smoke-$$"
read_token=$(openssl rand -hex 16)
write_token=$(openssl rand -hex 16)
trap 'docker logs "$name" 2>&1 | tail -20 || true; docker rm -f "$name" >/dev/null || true; docker volume rm "$name" >/dev/null || true' EXIT

fail() { echo "smoke test: $*" >&2; exit 1; }
[[ "$(docker run --rm --entrypoint id "$image" -u)" != 0 ]] || fail "the image runs as root"
[[ "$(docker run --rm --entrypoint aws "$image" --version)" == aws-cli/2* ]] || fail "no AWS CLI v2"

docker run -d --name "$name" --read-only --tmpfs /tmp --cap-drop ALL \
  --security-opt no-new-privileges -p 127.0.0.1::8080 -v "$name:/data" \
  -e "VINDEX_READ_TOKEN=$read_token" -e "VINDEX_WRITE_TOKEN=$write_token" "$image" >/dev/null

call() { # call <token> <method> <path> [body]
  curl -sS --fail-with-body -X "$2" -H "Authorization: Bearer $1" \
    ${4:+--data "$4"} "http://$address$3"
}
wait_until_up() {
  address=$(docker port "$name" 8080/tcp | head -n 1) # changes with a restart
  for _ in $(seq 100); do
    curl -sf "http://$address/health" >/dev/null && return
    sleep 0.1
  done
  fail "the server doesn't answer"
}
search() { call "$read_token" POST /collections/docs/search '{"vector":[1,2],"k":1}'; }
expected='{"results":[{"distance":0.0,"id":7}]}'

wait_until_up
call "$write_token" PUT /collections/docs '{"dims":2,"capacity":100}' >/dev/null
call "$write_token" POST /collections/docs/points \
  '{"points":[{"id":7,"vector":[1,2]},{"id":8,"vector":[5,5]}]}' >/dev/null
[[ "$(search)" == "$expected" ]] || fail "wrong answer: $(search)"
[[ "$(docker inspect -f '{{.State.Running}}' "$name")" == true ]]
docker restart -t 30 "$name" >/dev/null
wait_until_up
[[ "$(search)" == "$expected" ]] || fail "wrong answer after a restart: $(search)"
docker stop -t 30 "$name" >/dev/null
[[ "$(docker inspect -f '{{.State.ExitCode}}' "$name")" == 0 ]] || fail "it didn't stop cleanly"
log=$(docker logs "$name" 2>&1)
[[ "$log" != *"$read_token"* && "$log" != *"$write_token"* ]] || fail "a token is in the log"
echo "smoke test passed: $image"
