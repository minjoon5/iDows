# SPDX-License-Identifier: GPL-3.0-or-later
"""Check that the tools say what is wrong instead of printing a traceback."""
import pathlib
import subprocess
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


def run(*args):
    return subprocess.run([sys.executable, *map(str, args)], cwd=ROOT, capture_output=True,
                          text=True, timeout=60)


class Generators(unittest.TestCase):
    def test_a_generator_without_its_directory_prints_its_usage(self):
        for name in ("tools/gen_mig_names.py", "tools/gen_trap_names.py"):
            with self.subTest(name=name):
                done = run(ROOT / name)
                self.assertNotEqual(done.returncode, 0)
                self.assertNotIn("Traceback", done.stderr)
                self.assertIn("usage:", done.stderr + done.stdout)


if __name__ == "__main__":
    unittest.main()
