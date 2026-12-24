#!/usr/bin/env python3
"""Collects the built programs and packs them into a release archive.

    python scripts/package.py --build build --platform windows-x64

Writes dist/stage/<platform>/ (also used by the Windows installer and the .deb
builder) and dist/PortForge-v<version>-<platform>[-portable].zip or .tar.gz.
Two runs over the same files give the same archive.
"""
import argparse
import gzip
import io
import os
import pathlib
import re
import shutil
import sys
import tarfile
import time
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
PLATFORMS = ("windows-x64", "linux-x64", "linux-arm64", "macos-x64", "macos-arm64")
DOCS = ("README.md", "README.tr.md", "CHANGELOG.md", "LICENSE", "SECURITY.md", "THIRD_PARTY_NOTICES.md", "config/portforge.ini.example")
RUNTIMES_NOTE = """\
PortForge looks for its runtimes in this folder:

  php      PHP for Windows, "x64 Non Thread Safe" zip (contains php-cgi.exe)
  mariadb  MariaDB for Windows, winx64 zip
  java     a Java runtime (JRE or JDK) zip

Unpack each one into the folder of that name. A versioned folder inside, such
as mariadb/mariadb-11.8.10-winx64, is fine. PHP and MariaDB also need the
Microsoft Visual C++ Redistributable (x64).

---

PortForge çalışma ortamlarını bu klasörde arar:

  php      Windows için PHP, "x64 Non Thread Safe" zip dosyası (php-cgi.exe içerir)
  mariadb  Windows için MariaDB, winx64 zip dosyası
  java     bir Java çalışma ortamı (JRE veya JDK) zip dosyası

Her birini bu adları taşıyan klasörlere açın. İçinde sürüm adlı bir klasör
bulunması (örneğin mariadb/mariadb-11.8.10-winx64) sorun değildir. PHP ve
MariaDB ayrıca Microsoft Visual C++ Redistributable (x64) paketini gerektirir.
"""


def find_program(build, name):
    """Multi-configuration generators put programs into build/Release."""
    for folder in (build, build / "Release", build / "RelWithDebInfo", build / "bin"):
        if (folder / name).is_file():
            return folder / name
    sys.exit(f"package: {name} was not found in {build}")


def private_path(data):
    """Compilers like to store the folder they worked in, user name included."""
    for text in (data, data.replace(b"\0", b"")):  # the second one finds UTF-16
        found = re.search(rb"(?:[A-Za-z]:[\\/]Users[\\/]|/home/|/Users/)[\x20-\x7e]*", text)
        if found:
            return found.group(0).decode("ascii")
    return None


def copy_program(build, name, target):
    source = find_program(build, name)
    found = private_path(source.read_bytes())
    if found:
        sys.exit(f"package: {name} contains a path of the build computer: {found}")
    shutil.copy2(source, target / name)
    os.chmod(target / name, 0o755)


def stage(build, platform):
    target = ROOT / "dist" / "stage" / platform
    if target.exists():
        shutil.rmtree(target)
    windows = platform.startswith("windows")
    if windows:
        target.mkdir(parents=True)
        for name in ("portforge.exe", "portforge-tray.exe"):
            copy_program(build, name, target)
    else:
        (target / "bin").mkdir(parents=True)
        copy_program(build, "portforge", target / "bin")
        for name in ("install.sh", "uninstall.sh"):
            shutil.copy2(ROOT / "installer" / "unix" / name, target / name)
            os.chmod(target / name, 0o755)
        (target / "service").mkdir()
        for name in ("portforge.service", "io.portforge.agent.plist"):
            shutil.copy2(ROOT / "installer" / "unix" / name, target / "service" / name)
    (target / "docs").mkdir()
    for doc in DOCS:
        shutil.copy2(ROOT / doc, target / "docs" / pathlib.Path(doc).name)
    return target


def entries(folder, extra):
    files = [(p.relative_to(folder).as_posix(), p.read_bytes(), os.access(p, os.X_OK)) for p in folder.rglob("*") if p.is_file()]
    return sorted(files + [(name, data, False) for name, data in extra.items()])


def write_zip(path, top, files, stamp):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, data, _ in files:
            info = zipfile.ZipInfo(f"{top}/{name}", time.gmtime(max(stamp, 315532800))[:6])
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            z.writestr(info, data)


def write_tar(path, top, files, stamp):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.PAX_FORMAT) as t:
        for name, data, executable in files:
            info = tarfile.TarInfo(f"{top}/{name}")
            info.size, info.mtime = len(data), stamp
            info.mode = 0o755 if executable else 0o644
            t.addfile(info, io.BytesIO(data))
    with open(path, "wb") as f, gzip.GzipFile("", "wb", 9, f, mtime=stamp) as z:
        z.write(raw.getvalue())


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", type=pathlib.Path, default=ROOT / "build", help="CMake build folder")
    parser.add_argument("--platform", choices=PLATFORMS, required=True)
    parser.add_argument("--version", default=(ROOT / "VERSION").read_text(encoding="utf-8").strip())
    args = parser.parse_args()
    folder = stage(args.build.resolve(), args.platform)
    stamp = int(os.environ.get("SOURCE_DATE_EPOCH", time.time()))
    top = f"PortForge-v{args.version}-{args.platform}"
    if args.platform.startswith("windows"):
        # The marker keeps all data next to the program.
        extra = {
            "portforge.portable": b"This file makes PortForge keep its data in this folder.\n",
            "runtimes/README.txt": ("\ufeff" + RUNTIMES_NOTE).replace("\n", "\r\n").encode("utf-8"),
        }
        path = ROOT / "dist" / f"{top}-portable.zip"
        write_zip(path, top, entries(folder, extra), stamp)
    else:
        path = ROOT / "dist" / f"{top}.tar.gz"
        write_tar(path, top, entries(folder, {}), stamp)
    print(path.relative_to(ROOT).as_posix())


if __name__ == "__main__":
    main()
