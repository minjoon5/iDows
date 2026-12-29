# SPDX-License-Identifier: GPL-3.0-or-later

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


# All paths are relative to the temporary tree, including the mock ikernel.
DEVICE = """\
D=stage
IK=$D/ikernel
dkill() { :; }
dput() { cp "$1" "$2"; }
resolve_island_fill() { :; }
"""


class RunArgsTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for directory in ("scripts", "stage/root/sbin", "build/x86_64", "build/guest"):
            (self.root / directory).mkdir(parents=True)
        shutil.copy(Path(__file__).with_name("run.sh"), self.root / "scripts")
        (self.root / "scripts/device.sh").write_text(DEVICE)
        (self.root / "stage/root/sbin/launchd").touch()
        (self.root / "build/guest/hidmouse").touch()
        for path in ("stage/ikernel", "build/x86_64/ikernel"):
            recorder = self.root / path
            recorder.write_text("""#!/bin/sh
printf '%s\\0' "$@"
""")
            recorder.chmod(0o755)

    def invoke(self, args, prepare="skip"):
        result = subprocess.run(
            ["sh", "scripts/run.sh", *args], cwd=self.root, capture_output=True,
            env={"PATH": "/usr/bin:/bin", "IDROID_PREPARE": prepare},
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.decode().split("\0")[:-1]

    def test_guest_arguments(self):
        for tail in (["a b", "", "z"], ["O'Brien"], ["$HOME", "*", '"quoted"', "a\\b"]):
            with self.subTest(tail=tail):
                args = ["--guest-env", "LABEL=two words", "/usr/local/bin/hello", *tail]
                self.assertEqual(self.invoke(args), ["--root", "stage/root", "--panel-port", "0", *args])

    def test_isolated_hid_arguments(self):
        args = ["/usr/local/bin/hidmouse", "two words", "", "O'Brien", "$PATH", "*"]
        actual = self.invoke(args)
        port = actual[-1]
        self.assertIn(int(port), range(40000, 60000))
        self.assertEqual(actual, ["--root", "stage/root", "--scratch", "stage/run-hidmouse",
                                  "--panel-port", port, *args, port])

    def test_prepare_only(self):
        script = self.root / "scripts/prepare-data.sh"
        script.write_text("#!/bin/sh\ntouch prepared\n")
        script.chmod(0o755)
        self.assertEqual(self.invoke([], prepare="only"), [])
        self.assertTrue((self.root / "prepared").exists())
        self.assertTrue((self.root / "stage/root/usr/local/bin/hidmouse").is_file())


if __name__ == "__main__":
    unittest.main()
