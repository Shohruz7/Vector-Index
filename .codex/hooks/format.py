"""Best-effort formatting for files named in a Codex apply_patch event."""

import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADERS = ("*** Add File: ", "*** Update File: ", "*** Move to: ")


def edited_files(command, cwd):
    for line in command.splitlines():
        if not line.startswith(HEADERS):
            continue
        path = (cwd / line.split(": ", 1)[1]).resolve()
        if not path.is_relative_to(ROOT) or not path.is_file():
            continue
        if path.is_relative_to(ROOT / "bench/results") or path.name.startswith(".env"):
            continue
        yield path


def formatter(ext):
    if ext in {".cpp", ".hpp", ".h", ".cc"} and shutil.which("uvx"):
        return [
            "uvx",
            "--quiet",
            "--from",
            "clang-format==21.1.6",
            "clang-format",
            "-i",
        ]
    if ext == ".py":
        if shutil.which("ruff"):
            return ["ruff", "format", "--quiet"]
        if shutil.which("uv"):
            return ["uv", "run", "--quiet", "ruff", "format", "--quiet"]
    if ext in {".ts", ".tsx", ".js", ".jsx", ".css", ".json"} and shutil.which("npx"):
        return ["npx", "--no-install", "prettier", "--write", "--log-level", "silent"]


def main(event):
    command = event["tool_input"]["command"]
    cwd = Path(event.get("cwd", ROOT))
    for path in dict.fromkeys(edited_files(command, cwd)):
        args = formatter(path.suffix)
        if args:
            try:
                subprocess.run(
                    [*args, path],
                    check=False,
                    cwd=ROOT,
                    capture_output=True,
                    timeout=55,
                )
            except (OSError, subprocess.TimeoutExpired):
                continue


if __name__ == "__main__":
    try:
        main(json.load(sys.stdin))
    except (ValueError, KeyError, TypeError, AttributeError, OSError):
        pass
