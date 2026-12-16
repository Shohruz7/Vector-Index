"""Exercise the project hooks without running nested builds or editing real files."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

HOOKS = Path(__file__).resolve().parents[1] / ".codex" / "hooks"
sys.path.insert(0, str(HOOKS))
import format as formatting
import verify

sys.path.pop(0)


class HookTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.enterContext(patch.object(formatting, "ROOT", self.root))
        self.enterContext(patch.object(verify, "ROOT", self.root))

    @patch("shutil.which", return_value=True)
    @patch("subprocess.run")
    def test_patch(self, run, _which):
        for name in ("a.cpp", "b.py", "bench/results/data.json"):
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        command = "*** Update File: a.cpp"
        formatting.main({"tool_input": {"command": command}})
        self.assertEqual(run.call_count, 1)
        self.assertIn("clang-format==21.1.6", run.call_args.args[0])
        run.reset_mock()
        command += (
            "\n*** Update File: old.py\n*** Move to: b.py\n*** Delete File: gone.h"
        )
        command += (
            f"\n*** Update File: bench/results/data.json\n*** Update File: {__file__}"
        )
        formatting.main({"tool_input": {"command": command}})
        self.assertEqual(
            [c.args[0][-1].name for c in run.call_args_list], ["a.cpp", "b.py"]
        )

    @patch("subprocess.check_output", return_value=b" M docs/note.md\0?? README.md\0")
    @patch("subprocess.run")
    def test_skip(self, run, status):
        self.assertEqual(verify.verify({}), {})
        status.return_value = b" M src/file.cpp\0"
        self.assertEqual(verify.verify({"stop_hook_active": True}), {})
        run.assert_not_called()

    @patch("subprocess.check_output", return_value=b"?? src/new.cpp\0")
    @patch("subprocess.run")
    def test_block_reset_and_limit(self, run, _status):
        run.return_value = subprocess.CompletedProcess([], 1, "failure")
        self.assertIn("failure", verify.verify({})["reason"])
        self.assertEqual(run.call_args.args[0], ["make", "test-fast"])
        run.return_value = subprocess.CompletedProcess([], 0)
        self.assertEqual(verify.verify({}), {})
        run.side_effect = subprocess.TimeoutExpired("make", 300)
        for _ in range(3):
            self.assertEqual(verify.verify({})["decision"], "block")
        self.assertIn("systemMessage", verify.verify({}))
        self.assertEqual(verify.verify({"session_id": "another"})["decision"], "block")


if __name__ == "__main__":
    unittest.main()
