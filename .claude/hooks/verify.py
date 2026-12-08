#!/usr/bin/env python3
"""Stop hook: if code changed, run `make test-fast` before Claude finishes.

Exit 2 blocks the stop and feeds the failure back to Claude.
Guards against loops: skips when stop_hook_active is set, and blocks at most
MAX_BLOCKS times per session, then lets the stop through with a warning.
"""
import json
import os
import subprocess
import sys

MAX_BLOCKS = 3
TIMEOUT_S = 300
NON_CODE_PREFIXES = ("docs/", "bench/results/", "README", "SPEC", "AGENTS", "CLAUDE")

try:
    data = json.load(sys.stdin)
except Exception:
    sys.exit(0)

if data.get("stop_hook_active"):
    sys.exit(0)

root = os.environ.get("CLAUDE_PROJECT_DIR", data.get("cwd", "."))


def git(*args: str) -> str:
    r = subprocess.run(["git", *args], cwd=root, capture_output=True, text=True)
    return r.stdout if r.returncode == 0 else ""


changed = git("status", "--porcelain").splitlines()
code_changed = [
    line[3:] for line in changed
    if line[3:] and not line[3:].startswith(NON_CODE_PREFIXES)
]
if not code_changed:
    sys.exit(0)

# Per-session block counter, so a test that can't be fixed doesn't loop forever.
state_dir = os.path.join(root, ".claude", ".state")
os.makedirs(state_dir, exist_ok=True)
counter = os.path.join(state_dir, f"verify-{data.get('session_id', 'unknown')}")
blocks = int(open(counter).read()) if os.path.exists(counter) else 0
if blocks >= MAX_BLOCKS:
    print(f"verify hook: tests still failing after {MAX_BLOCKS} attempts; "
          "letting you stop. Tell the human exactly what fails.", file=sys.stderr)
    sys.exit(0)

try:
    r = subprocess.run(["make", "test-fast"], cwd=root, capture_output=True,
                       text=True, timeout=TIMEOUT_S)
    ok, out = r.returncode == 0, (r.stdout + r.stderr)
except subprocess.TimeoutExpired:
    ok, out = False, f"make test-fast timed out after {TIMEOUT_S}s"

if ok:
    if os.path.exists(counter):
        os.remove(counter)
    sys.exit(0)

open(counter, "w").write(str(blocks + 1))
tail = "\n".join(out.strip().splitlines()[-40:])
print("`make test-fast` fails on your changes. Fix the cause before finishing "
      "(do not skip or weaken tests):\n" + tail, file=sys.stderr)
sys.exit(2)
