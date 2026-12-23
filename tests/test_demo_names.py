"""Independent name evidence stays scoped to its consumer and source revision."""
from contextlib import redirect_stdout
import io
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import check_demo_names as checker


class Evidence(unittest.TestCase):
    def test_pinned_symbols_are_scoped_and_comments_are_excluded(self):
        rev = "a" * 40
        source = Path("upstream")
        seen = []

        def read(cmd, **kw):
            seen.append(cmd)
            self.assertEqual(cmd[-3:-1], ["cat-file", "blob"])
            self.assertIn("--no-replace-objects", cmd)
            self.assertTrue(cmd[-1].startswith(rev + ":"))
            self.assertEqual(kw["env"]["GIT_NO_LAZY_FETCH"], "1")
            data = (b'// MentionOnly\nvoid Sample::RecomputePoint() { const char *s = "OtherToken"; }\n'
                    b'/* void Sample::HiddenName(); */')
            if cmd[-1].endswith("mirror.cpp"):
                return subprocess.CompletedProcess(cmd, 0, stdout=data)
            return subprocess.CompletedProcess(cmd, 1, stdout=b"FailedLookup")

        with patch.object(Path, "exists", return_value=True), patch.object(checker.subprocess, "run", read):
            proof = checker.upstream_names(source, rev)
        self.assertEqual(len(seen), sum(map(len, checker.UPSTREAM.values())))
        self.assertEqual(proof["tools/build_mafia_re.py"], set())
        names = proof["tools/audit_hf1_timing.py"]
        self.assertTrue({"Sample::RecomputePoint", "RecomputePoint"} <= names)
        self.assertFalse({"OtherToken", "MentionOnly", "HiddenName", "Other::RecomputePoint"} & names)
        self.assertNotIn("host/other.cpp", proof)

    def test_missing_source_or_unpinned_revision_gives_no_exemption(self):
        with patch.object(Path, "exists", return_value=False):
            self.assertEqual(checker.upstream_names(Path("absent"), "b" * 40), {})
        with patch.object(Path, "exists", return_value=True):
            self.assertEqual(checker.upstream_names(Path("upstream"), "HEAD"), {})

    def test_actual_scan_refuses_the_same_word_in_an_unrelated_file(self):
        consumer = "tools/build_mafia_re.py"
        word = "FixtureMethodName"
        source = {consumer: {word}}

        def check(files):
            reply = [subprocess.CompletedProcess([], 0, stdout=out) for out in ("", "\n".join(files))]
            with patch.object(checker, "demo_names", return_value={word}), \
                    patch.object(checker, "other_names", return_value=set()), \
                    patch.object(checker, "sdk_names", return_value=set()), \
                    patch.object(checker, "upstream_names", return_value=source), \
                    patch.object(checker.subprocess, "run", side_effect=reply), \
                    patch("builtins.open", side_effect=lambda *a, **k: io.StringIO(word)), \
                    redirect_stdout(io.StringIO()):
                return checker.main()

        self.assertEqual(check([consumer]), 0)
        self.assertEqual(check([consumer, "host/other.cpp"]), 1)
        source.clear()
        self.assertEqual(check([consumer]), 1)

    def test_heap_api_uses_real_header_contents(self):
        with patch.object(checker.os.path, "isdir", return_value=True), \
                patch.object(checker.os, "listdir", return_value=["10.0"]), \
                patch.object(checker.os.path, "isfile", side_effect=lambda p: p.endswith("ucrt/corecrt_malloc.h")
                             or p.endswith("ucrt\\corecrt_malloc.h")), \
                patch.object(checker.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, stdout="")), \
                patch("builtins.open", side_effect=lambda *a, **k: io.StringIO("void *ExampleHeapFunction(void *);")):
            names = checker.sdk_names()
        self.assertIn("ExampleHeapFunction", names)
        self.assertNotIn("UnrelatedHeapFunction", names)


if __name__ == "__main__":
    unittest.main()
