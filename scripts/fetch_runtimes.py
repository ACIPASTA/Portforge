#!/usr/bin/env python3
"""Downloads the Windows runtimes the installer offers and unpacks them.

    python scripts/fetch_runtimes.py --into runtimes php mariadb java

Addresses and SHA-256 values are read from installer/windows/setup.iss, the
only place they are written down. CI tests against real PHP and MariaDB this
way; on your own computer it fills the runtimes folder of a source build.
"""
import argparse
import hashlib
import io
import pathlib
import re
import sys
import urllib.request
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
NAMES = {"php": "Php", "mariadb": "MariaDb", "java": "Java"}


def pinned(script, name):
    values = [re.search(rf'#define {NAMES[name]}{what} "([^"]+)"', script).group(1) for what in ("Url", "Hash", "Size")]
    return values[0], values[1], int(values[2])


def fetch(url, digest, size):
    if not url.startswith("https://"):
        sys.exit(f"runtimes: {url} is not an https address")
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "portforge-build"}), timeout=60) as r:
        data = r.read(size + 1)
    if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
        sys.exit(f"runtimes: {url} is not the expected file; nothing was unpacked")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("names", nargs="+", choices=sorted(NAMES))
    parser.add_argument("--into", type=pathlib.Path, required=True)
    args = parser.parse_args()
    script = (ROOT / "installer" / "windows" / "setup.iss").read_text(encoding="utf-8")
    for name in args.names:
        target = args.into / name
        if target.exists():
            sys.exit(f"runtimes: {target} already exists")
        with zipfile.ZipFile(io.BytesIO(fetch(*pinned(script, name)))) as z:
            z.extractall(target)  # never leaves the target folder
        print(target.as_posix())


if __name__ == "__main__":
    main()
