"""Run the fast suite on dirty code, with bounded Stop continuations."""

import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NON_CODE = ("docs/", "bench/results/", "README", "SPEC", "AGENTS", "CLAUDE")
MAX_BLOCKS = 3


def verify(event):
    if event.get("stop_hook_active"):
        return {}
    status = subprocess.check_output(
        ["git", "status", "--porcelain=v1", "-z", "--no-renames", "-uall"],
        cwd=ROOT,
        timeout=10,
    )
    paths = (
        entry[3:].decode(errors="replace") for entry in status.split(b"\0") if entry
    )
    if not any(not path.startswith(NON_CODE) for path in paths):
        return {}

    session = hashlib.sha256(event.get("session_id", "unknown").encode()).hexdigest()
    counter = ROOT / ".cache" / "codex" / session
    blocks = int(counter.read_text()) if counter.exists() else 0
    if blocks >= MAX_BLOCKS:
        return {
            "systemMessage": "Fast tests failed repeatedly. Report the failure to the user."
        }
    try:
        result = subprocess.run(
            ["make", "test-fast"],
            check=False,
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
            timeout=300,
        )
        if result.returncode == 0:
            counter.unlink(missing_ok=True)
            return {}
        failure = "\n".join(result.stdout.splitlines()[-40:])
    except subprocess.TimeoutExpired:
        failure = "Timed out after 300 seconds."

    counter.parent.mkdir(parents=True, exist_ok=True)
    counter.write_text(str(blocks + 1))
    return {
        "decision": "block",
        "reason": "make test-fast failed. Fix the cause without weakening tests.\n"
        + failure,
    }


if __name__ == "__main__":
    try:
        print(json.dumps(verify(json.load(sys.stdin))))
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(json.dumps({"systemMessage": f"Could not verify changes: {error}"}))
