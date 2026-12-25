#!/usr/bin/env python3
"""Tests for the scripts that check and publish the project."""
import contextlib
import hashlib
import importlib.util
import io
import os
import pathlib
import re
import sys
import tarfile
import tempfile
import unittest
import unittest.mock
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True


def load(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / "scripts" / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


hygiene, notes, package, runtimes, ci = (
    load(n) for n in ("check_hygiene", "generate_release_notes", "package", "fetch_runtimes", "ci"))

CHANGELOG = """\
# Changelog

## [1.1.0] - 2030-01-02

### English

#### Added

- First entry
  over two lines.
- Second entry.

### Türkçe

#### Eklendi

- Birinci madde.
- İkinci madde.

## [1.0.0] - 2029-01-01

### English

#### Fixed

- Old entry.

### Türkçe

#### Düzeltildi

- Eski madde.

[1.0.0]: ../../releases/tag/v1.0.0
"""


class ReleaseNotes(unittest.TestCase):
    def test_both_languages(self):
        changes = notes.read_version(CHANGELOG, "1.1.0")
        text = notes.render("1.1.0", changes, {"PortForge-v1.1.0-linux-x64.deb": "ab" * 32})
        for part in ("First entry", "Birinci madde", "Checksums", "Sağlama", "PortForge-v1.1.0-linux-x64.deb", "ab" * 32, "### Eklendi"):
            self.assertIn(part, text)
        self.assertIn("- First entry over two lines.\n", text)  # GitHub shows line breaks as they are
        self.assertNotIn("Old entry", text)
        self.assertNotIn("{v}", text)

    def test_incomplete_changelogs_are_refused(self):
        broken = {
            "missing version": (CHANGELOG, "2.0.0"),
            "missing entry": (CHANGELOG.replace("- İkinci madde.\n", ""), "1.1.0"),
            "missing language": (CHANGELOG.replace("### Türkçe", "### Deutsch"), "1.1.0"),
            "wrong group": (CHANGELOG.replace("#### Eklendi", "#### Değişti"), "1.1.0"),
            "no date": (CHANGELOG.replace(" - 2030-01-02", ""), "1.1.0"),
        }
        for name, (text, version) in broken.items():
            with self.subTest(name), self.assertRaises(notes.Problem):
                notes.read_version(text, version)

    def test_link_targets_are_left_out(self):
        self.assertNotIn("releases/tag", notes.read_version(CHANGELOG, "1.0.0")["tr"])

    def test_current_version_is_ready(self):
        version = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
        self.assertTrue(notes.read_version((ROOT / "CHANGELOG.md").read_text(encoding="utf-8"), version))

    def test_checksums(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = pathlib.Path(folder)
            (folder / "PortForge-v1.1.0-linux-x64.deb").write_bytes(b"package")
            (folder / "other.txt").write_bytes(b"x")
            sums = notes.checksums(folder, "1.1.0")
            self.assertEqual(sums, {"PortForge-v1.1.0-linux-x64.deb": hashlib.sha256(b"package").hexdigest()})
            with self.assertRaises(notes.Problem):
                notes.checksums(folder, "9.9.9")


class Hygiene(unittest.TestCase):
    def findings(self, text, name="file.c", deny=()):
        return [message for _, message in hygiene.check(name, text, deny)]

    def test_finds(self):
        # Put together here so that this file passes its own check.
        bad = {
            "AWS key": "AKIA" + "ABCDEFGHIJKLMNOP",
            "GitHub token": "ghp" + "_" + "a1" * 18,
            "private key": "-----BEGIN PRIVATE" + " KEY-----\n" + "QUJD" * 12,
            "password in an address": "mysql://root:" + "hunter22" + "@db.internal/x",
            "path of somebody's computer": "C:\\Us" + "ers\\Someone\\file",
            "e-mail address": "someone" + "@" + "mail.net",
            "unfinished work: TO" + "DO": "/* TO" + "DO: later */",
            "unsafe function strcpy()": "str" + "cpy(a, b);",
            "Windows line endings": "a\r\nb",
        }
        for message, text in bad.items():
            with self.subTest(message):
                self.assertIn(message, self.findings(text))
        self.assertEqual(self.findings("/ho" + "me/someone/x"), ["path of somebody's computer"])
        self.assertEqual(self.findings("written by Jane", deny=("jane",)), ["denied text"])

    def test_leaves_ordinary_text_alone(self):
        for text in ("C:\\Us" + "ers\\you\\sites", "user@example.com", "%s/home/runtimes", "pf_copy(a, n, b);",
                     "http://127.0.0.1:8088/a:b@c", "~/.local/share", "snprintf(a, n, b);"):
            with self.subTest(text):
                self.assertEqual(self.findings(text), [])

    def test_repository_is_clean(self):
        count, problems = hygiene.scan(ROOT)
        self.assertGreater(count, 80)
        self.assertEqual(problems, [])


class Packages(unittest.TestCase):
    FILES = [("bin/portforge", b"program", True), ("docs/README.md", b"text", False)]

    def test_archives_are_reproducible(self):
        with tempfile.TemporaryDirectory() as folder:
            for write, name in ((package.write_zip, "a.zip"), (package.write_tar, "a.tar.gz")):
                first, second = pathlib.Path(folder) / ("1" + name), pathlib.Path(folder) / ("2" + name)
                write(first, "top", self.FILES, 1700000000)
                write(second, "top", self.FILES, 1700000000)
                self.assertEqual(first.read_bytes(), second.read_bytes())
            with tarfile.open(pathlib.Path(folder) / "1a.tar.gz") as t:
                self.assertEqual({m.name: m.mode for m in t}, {"top/bin/portforge": 0o755, "top/docs/README.md": 0o644})
            with zipfile.ZipFile(pathlib.Path(folder) / "1a.zip") as z:
                self.assertEqual(z.read("top/bin/portforge"), b"program")

    def test_paths_of_the_build_computer_are_found(self):
        path = "C:\\Us" + "ers\\someone\\x.c"
        for data in (path.encode(), path.encode("utf-16-le"), ("/ho" + "me/someone/x.c").encode()):
            self.assertIsNotNone(package.private_path(b"\x7fELF\0" + data + b"\0"))
        self.assertIsNone(package.private_path(b"build/panel_assets.c\0/usr/bin/php-cgi\0" + "C:\\Windows".encode("utf-16-le")))

    def test_everything_that_is_packed_exists(self):
        for name in package.DOCS:
            self.assertTrue((ROOT / name).is_file(), name)

    def test_runtimes_are_pinned(self):
        script = (ROOT / "installer" / "windows" / "setup.iss").read_text(encoding="utf-8")
        for name in runtimes.NAMES:
            url, digest, size = runtimes.pinned(script, name)
            self.assertTrue(url.startswith("https://") and url.endswith(".zip"), url)
            self.assertRegex(digest, r"^[0-9a-f]{64}$")
            self.assertGreater(size, 1 << 20)


class Documents(unittest.TestCase):
    def read(self, name):
        return (ROOT / name).read_text(encoding="utf-8")

    def test_links_lead_somewhere(self):
        for path in [*ROOT.glob("*.md"), *(ROOT / "docs").glob("*.md")]:
            text = re.sub(r"```.*?```", "", path.read_text(encoding="utf-8"), flags=re.S)
            anchors = {self.anchor(h) for h in re.findall(r"^#+ (.+)$", text, re.M)}
            for target in re.findall(r"\]\(([^)\s]+)\)", text):
                if target.startswith(("http", "../../")):
                    continue  # other websites and GitHub's own pages
                file, _, fragment = target.partition("#")
                with self.subTest(f"{path.name}: {target}"):
                    if file:
                        self.assertTrue((path.parent / file).exists())
                    else:
                        self.assertIn(fragment, anchors)

    @staticmethod
    def anchor(heading):
        """The way GitHub makes link targets from headings."""
        return re.sub(r"[^\w\- ]", "", heading.strip().lower()).replace(" ", "-")

    def test_translations_have_the_same_structure(self):
        def shape(text):
            text = re.sub(r"^\*\*Türkçe karakterler.*?\n\n", "", text, flags=re.M | re.S)  # only makes sense in Turkish
            return {
                "headings": [len(h) for h in re.findall(r"^(#+) ", text, re.M)],
                "code blocks": re.findall(r"^\s*```(\w*)", text, re.M),
                "table rows": len(re.findall(r"^\|", text, re.M)),
                "bold paragraphs": len(re.findall(r"^\*\*", text, re.M)),
            }
        self.assertEqual(shape(self.read("README.md")), shape(self.read("README.tr.md")))


class WorkflowSteps(unittest.TestCase):
    """scripts/ci.py"""

    def step(self, code, *options):
        out = io.BytesIO()
        with tempfile.TemporaryDirectory() as folder:
            summary = pathlib.Path(folder) / "summary.md"
            with unittest.mock.patch.dict(os.environ, {"GITHUB_STEP_SUMMARY": str(summary)}):
                rc = ci.main([*options, "--title", "Test", sys.executable, "-c", code], out)
            return rc, out.getvalue().decode(), summary.read_text("utf-8") if summary.exists() else ""

    def test_success_says_nothing(self):
        rc, out, summary = self.step("print('core: killed and started again ok')")
        self.assertEqual((rc, out.split(), summary), (0, "core: killed and started again ok".split(), ""))

    def test_a_failure_is_explained(self):
        rc, out, summary = self.step("print('fine'); print('    app_test.c:7: 100% wrong'); print('::x'); raise SystemExit(8)")
        self.assertEqual(rc, 8)
        self.assertIn("\n::error title=Test::app_test.c:7: 100%25 wrong\n", out)
        self.assertIn("app_test.c:7: 100% wrong", summary)
        self.assertIn("fine", summary)

    def test_a_hanging_command_is_ended(self):
        rc, out, summary = self.step("import time; print('begun', flush=True); time.sleep(60)", "--minutes", "0.03")
        self.assertEqual(rc, 124)
        self.assertIn("still running", out)
        self.assertIn("begun", summary)

    def test_a_missing_program_is_a_failure(self):
        out = io.BytesIO()
        with unittest.mock.patch.dict(os.environ): # or it would show up on the page of the real run
            os.environ.pop("GITHUB_STEP_SUMMARY", None)
            self.assertEqual(ci.main(["no-such-program-here"], out), 127)
        self.assertIn(b"::error title=no-such-program-here::error: no-such-program-here cannot be started", out.getvalue())

    def test_what_tells_the_reason(self):
        for line in ("x.c(145,5): error C2308: concatenating mismatched strings", "LINK : fatal error LNK1120: 1 unresolved externals",
                     "src/a.c:3:1: error: unknown type name", "tests/a.sh:3:1: warning: glob [SC2211]", "==1==ERROR: AddressSanitizer: x",
                     "  4/4 Test #4: app_test ...***Timeout 420.03 sec", "  php: requests       HANGS", "CMake Error at CMakeLists.txt:3:"):
            self.assertRegex(line, ci.TELLING)
        for line in ("php: crashes and hangs    ok  2100 ms", "src/a.c:3:1: warning: unused", "  0 Error(s)", "[3/9] Building C object error.c.o"):
            self.assertNotRegex(line, ci.TELLING)


if __name__ == "__main__":
    with contextlib.suppress(AttributeError):
        sys.stdout.reconfigure(encoding="utf-8")
    unittest.main()
