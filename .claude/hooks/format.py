#!/usr/bin/env python3
"""PostToolUse hook: format the file Claude just edited. Never blocks."""
import json
import os
import shutil
import subprocess
import sys

try:
    data = json.load(sys.stdin)
except Exception:
    sys.exit(0)

path = (data.get("tool_input") or {}).get("file_path") or ""
if not path or not os.path.exists(path):
    sys.exit(0)

root = os.environ.get("CLAUDE_PROJECT_DIR", data.get("cwd", "."))


def run(cmd: list[str]) -> None:
    try:
        subprocess.run(cmd, cwd=root, capture_output=True, timeout=60)
    except Exception:
        pass


ext = os.path.splitext(path)[1]
if ext in {".cpp", ".hpp", ".h", ".cc"} and shutil.which("uvx"):
    # Same pinned version as `make fmt` and CI; style comes from .clang-format.
    run(["uvx", "--quiet", "--from", "clang-format==21.1.6", "clang-format", "-i", path])
elif ext == ".py":
    if shutil.which("ruff"):
        run(["ruff", "format", "--quiet", path])
    elif shutil.which("uv"):
        run(["uv", "run", "--quiet", "ruff", "format", "--quiet", path])
elif ext in {".ts", ".tsx", ".js", ".jsx", ".css", ".json"} and shutil.which("npx"):
    run(["npx", "--no-install", "prettier", "--write", "--log-level", "silent", path])

sys.exit(0)
