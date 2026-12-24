#!/usr/bin/env python3
"""Fails when something is in the repository that must not be published.

    python scripts/check_hygiene.py [--deny TEXT]... [FOLDER]

Looks for secrets, personal data, unsafe C functions and unfinished work.
--deny adds texts of your own, such as your name or your company, without
writing them down anywhere. Findings show the place, never a found secret.
"""
import argparse
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SKIP_DIRS = {".git", "dist", "out", "__pycache__", ".vs", ".vscode", ".idea", ".claude"}
BINARY = {".ico", ".png"}
# Reserved by RFC 2606 and RFC 6761, so nobody can own them.
SAFE_MAIL = re.compile(r"@([\w-]+\.)*(example\.(com|org|net)|example|test|invalid|localhost)$", re.I)
# Placeholders people are meant to replace, and accounts of build machines.
SAFE_USERS = {"you", "me", "user", "name", "username", "runner", "runneradmin", "public", "default", "shared", "..."}
FORBIDDEN_FILES = re.compile(
    r"(^|/)(\.env(\..+)?|secrets\.ini|control\.token|id_(rsa|ed25519|ecdsa)|desktop\.ini|thumbs\.db|\.ds_store)$"
    r"|\.(pem|key|crt|p12|pfx|keystore|jks|sql|dump|dmp|log|pid|exe|dll|obj|o|a|lib|pdb)$", re.I)

SECRETS = {
    "private key": r"-----BEGIN [A-Z ]*PRIVATE KEY-----\s*\n[A-Za-z0-9+/=\s]{40}",
    "AWS key": r"\b(AKIA|ASIA)[0-9A-Z]{16}\b",
    "GitHub token": r"\b(gh[pousr]_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,})",
    "Slack token": r"\bxox[abposr]-[A-Za-z0-9-]{10,}",
    "Google key": r"\bAIza[0-9A-Za-z_-]{35}\b",
    "API key": r"\bsk[-_](live|proj|ant)[-_][A-Za-z0-9_-]{16,}",
    "JSON web token": r"\beyJ[A-Za-z0-9_-]{10,}\.eyJ[A-Za-z0-9_-]{10,}\.",
    "password in an address": r"\b[a-z][a-z0-9+.-]*://[^\s/:@\"'<>]+:[^\s/@\"'<>]{3,}@[\w.-]+",
}
PATHS = re.compile(r"(?:[A-Za-z]:[\\/]{1,2}Users[\\/]{1,2}|(?<![\w.%}-])/(?:home|Users)/)([^\\/\s\"'`:;,<>|)*$%{}]+)")
MAIL = re.compile(r"\b[\w.+-]+@[\w-]+(?:\.[\w-]+)+\b")
UNSAFE_C = re.compile(r"\b(strcpy|strcat|sprintf|vsprintf|gets|strtok|tmpnam|mktemp|alloca|wcscpy|wcscat|lstrcpyW?|lstrcatW?)\s*\(")
UNFINISHED = re.compile(r"\b(" + "TO" + "DO|FIX" + "ME|X" + r"XX|HA" + r"CK)\b(?!-)")
MARKS = re.compile(r"^(<{7}|>{7}|={7})( |$)", re.M)


def files(root):
    try:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                             capture_output=True, check=True).stdout
        return [root / n for n in out.decode("utf-8").split("\0") if n and (root / n).is_file()]
    except (OSError, subprocess.CalledProcessError):
        found = []
        for folder, dirs, names in os.walk(root):
            top = pathlib.Path(folder) == root
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS and not (top and (d.startswith("build") or d.startswith("cmake-build")))]
            found += [pathlib.Path(folder) / n for n in names]
        return found


def check(name, text, deny):
    """Yields (offset, message) for one file."""
    for kind, pattern in SECRETS.items():
        for m in re.finditer(pattern, text):
            yield m.start(), kind
    for m in PATHS.finditer(text):
        if m.group(1).lower() not in SAFE_USERS:
            yield m.start(), "path of somebody's computer"
    for m in MAIL.finditer(text):
        if not SAFE_MAIL.search(m.group(0)):
            yield m.start(), "e-mail address"
    for word in deny:
        for m in re.finditer(re.escape(word), text, re.I):
            yield m.start(), "denied text"
    for m in UNFINISHED.finditer(text):
        yield m.start(), "unfinished work: " + m.group(1)
    for m in MARKS.finditer(text):
        yield m.start(), "merge conflict"
    if name.endswith((".c", ".h")):
        for m in UNSAFE_C.finditer(text):
            yield m.start(), f"unsafe function {m.group(1)}()"
    if "\r\n" in text and not name.endswith((".iss", ".bat", ".ps1")):
        yield text.index("\r\n"), "Windows line endings"


def scan(root, deny=()):
    problems = []
    count = 0
    for path in sorted(files(root)):
        name = path.relative_to(root).as_posix()
        count += 1
        for word in deny:
            if word.lower() in name.lower():
                problems.append(f"{name}: denied text in the file name")
        if FORBIDDEN_FILES.search(name):
            problems.append(f"{name}: this kind of file does not belong in the repository")
            continue
        if path.suffix.lower() in BINARY:
            continue
        try:
            text = path.read_bytes().decode("utf-8")
        except UnicodeDecodeError:
            problems.append(f"{name}: not UTF-8 text")
            continue
        for offset, message in check(name, text, deny):
            problems.append(f"{name}:{text.count(chr(10), 0, offset) + 1}: {message}")
    return count, problems


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("folder", nargs="?", type=pathlib.Path, default=ROOT)
    parser.add_argument("--deny", action="append", default=[], metavar="TEXT")
    args = parser.parse_args()
    count, problems = scan(args.folder.resolve(), [d for d in args.deny if d])
    for p in problems:
        print(p)
    print(f"hygiene: {count} files, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
