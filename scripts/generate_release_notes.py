#!/usr/bin/env python3
"""Writes the bilingual text of a GitHub release from CHANGELOG.md.

    python scripts/generate_release_notes.py --version 1.0.0 --files dist --output notes.md

Every version in CHANGELOG.md has the two parts "### English" and "### Türkçe"
with the same groups and the same number of entries; anything else is an error,
so a release never goes out half translated. --files adds the SHA-256 checksums
of the packages in that folder and writes SHA256SUMS.txt beside them.
"""
import argparse
import hashlib
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
GROUPS = {"Added": "Eklendi", "Changed": "Değişti", "Deprecated": "Kullanımdan kalkacak",
          "Removed": "Kaldırıldı", "Fixed": "Düzeltildi", "Security": "Güvenlik"}

PACKAGES = (
    # (file name part, English, Turkish)
    ("windows-x64-setup.exe", "Windows 10/11 x64, installer", "Windows 10/11 x64, kurulum programı"),
    ("windows-x64-portable.zip", "Windows 10/11 x64, portable", "Windows 10/11 x64, taşınabilir"),
    ("linux-x64.deb", "Debian/Ubuntu x64", "Debian/Ubuntu x64"),
    ("linux-x64.tar.gz", "Linux x64", "Linux x64"),
    ("macos-arm64.tar.gz", "macOS, Apple silicon", "macOS, Apple silicon"),
    ("macos-x64.tar.gz", "macOS, Intel", "macOS, Intel"),
)

INSTALL = {
    "en": """\
**Windows:** run `PortForge-v{v}-windows-x64-setup.exe` and follow the wizard. It can download PHP, MariaDB and Java
for you. The programs are not code-signed, so Windows SmartScreen may ask first: compare the checksum below, then choose
*More info* and *Run anyway*. For the portable edition, unpack the zip and start `portforge-tray.exe`.

**Debian/Ubuntu:**

```sh
sudo apt install ./PortForge-v{v}-linux-x64.deb
portforge
```

**Other Linux and macOS:**

```sh
tar xzf PortForge-v{v}-<platform>.tar.gz
cd PortForge-v{v}-<platform>
./install.sh
portforge
```

Then open <http://127.0.0.1:8088>. The README explains every step.""",
    "tr": """\
**Windows:** `PortForge-v{v}-windows-x64-setup.exe` dosyasını çalıştırın ve sihirbazı izleyin. Sihirbaz PHP, MariaDB
ve Java'yı sizin için indirebilir. Programlar kod imzası taşımadığı için Windows SmartScreen önce uyarabilir: aşağıdaki
sağlama değerini karşılaştırın, ardından *Ek bilgi* ve *Yine de çalıştır* seçeneklerini kullanın. Taşınabilir sürüm için
zip dosyasını açıp `portforge-tray.exe` programını başlatın.

**Debian/Ubuntu:**

```sh
sudo apt install ./PortForge-v{v}-linux-x64.deb
portforge
```

**Diğer Linux dağıtımları ve macOS:**

```sh
tar xzf PortForge-v{v}-<platform>.tar.gz
cd PortForge-v{v}-<platform>
./install.sh
portforge
```

Ardından <http://127.0.0.1:8088> adresini açın. README.tr.md her adımı açıklar.""",
}
TITLES = {
    "en": ("What is new", "Downloads", "Installation", "Checksums (SHA-256)", "File", "System"),
    "tr": ("Yenilikler", "İndirmeler", "Kurulum", "Sağlama değerleri (SHA-256)", "Dosya", "Sistem"),
}
VERIFY = {
    "en": "Compare with `sha256sum -c SHA256SUMS.txt`, or on Windows with `Get-FileHash <file>`.",
    "tr": "`sha256sum -c SHA256SUMS.txt` ile, Windows'ta ise `Get-FileHash <dosya>` ile karşılaştırın.",
}


class Problem(Exception):
    pass


def groups(text):
    """[("Added", ["- entry", ...]), ...]"""
    result = []
    for line in text.strip().splitlines():
        if line.startswith("#### "):
            result.append((line[5:].strip(), []))
        elif line.startswith("- ") and result:
            result[-1][1].append(line)
        elif line.strip() and result and result[-1][1]:
            result[-1][1][-1] += "\n" + line
        elif line.strip():
            raise Problem(f"unexpected line in the changelog: {line}")
    return result


def read_version(changelog, version):
    """The two language parts of one version, checked against each other."""
    m = re.search(rf"^## \[{re.escape(version)}\] - \d{{4}}-\d\d-\d\d\n(.*?)(?=^## |\Z)", changelog, re.M | re.S)
    if not m:
        raise Problem(f"CHANGELOG.md has no dated entry for version {version}")
    text = re.sub(r"^\[[^\]]+\]: \S+$", "", m.group(1), flags=re.M)  # link targets at the end of the file
    parts = dict(re.findall(r"^### (.+?)\n(.*?)(?=^### |\Z)", text, re.M | re.S))
    if set(parts) != {"English", "Türkçe"}:
        raise Problem(f"version {version} needs exactly the parts English and Türkçe")
    en, tr = groups(parts["English"]), groups(parts["Türkçe"])
    if not en or any(not entries for _, entries in en):
        raise Problem(f"version {version} has an empty group")
    for (name, entries), (turkish, translated) in zip(en, tr):
        if GROUPS.get(name) != turkish or len(entries) != len(translated):
            raise Problem(f"version {version}: \"{name}\" and \"{turkish}\" do not match")
    if len(en) != len(tr):
        raise Problem(f"version {version}: the languages have different groups")
    return {"en": parts["English"].strip(), "tr": parts["Türkçe"].strip()}


def checksums(folder, version):
    found = {}
    for path in sorted(folder.iterdir()):
        if path.is_file() and path.name.startswith(f"PortForge-v{version}-"):
            with path.open("rb") as f:
                digest = hashlib.sha256()
                for block in iter(lambda: f.read(1 << 20), b""):
                    digest.update(block)
            found[path.name] = digest.hexdigest()
    if not found:
        raise Problem(f"{folder} has no packages of version {version}")
    return found


def unwrap(text):
    """One line per paragraph and entry: releases on GitHub keep line breaks."""
    out, code = [], False
    for line in text.split("\n"):
        fence = line.startswith("```")
        starts = not line.strip() or re.match(r"(- |#|\||\[)", line) or fence or code
        if starts or not out or not out[-1].strip() or re.match(r"(#|\||```)", out[-1]):
            out.append(line)
        else:
            out[-1] += " " + line.strip()
        code ^= fence
    return "\n".join(out)


def sums_file(sums):
    return "".join(f"{digest}  {name}\n" for name, digest in sums.items())


def render(version, changes, sums):
    out = [f"[English](#english) | [Türkçe](#türkçe)\n"]
    for lang, heading in (("en", "English"), ("tr", "Türkçe")):
        new, downloads, install, checks, file, system = TITLES[lang]
        out.append(f"# {heading}\n\n## {new}\n\n" + re.sub(r"^#### ", "### ", changes[lang], flags=re.M) + "\n")
        rows = [(name, text) for part, *texts in PACKAGES for name in sums if name.endswith(part)
                for text in [texts[0 if lang == "en" else 1]]]
        if rows:
            out.append(f"## {downloads}\n\n| {file} | {system} |\n| --- | --- |\n" + "".join(f"| `{n}` | {t} |\n" for n, t in rows))
        out.append(f"## {install}\n\n" + INSTALL[lang].format(v=version) + "\n")
        if sums:
            out.append(f"## {checks}\n\n{VERIFY[lang]}\n\n```text\n{sums_file(sums)}```\n")
    return unwrap("\n".join(out))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--version", required=True)
    parser.add_argument("--changelog", type=pathlib.Path, default=ROOT / "CHANGELOG.md")
    parser.add_argument("--files", type=pathlib.Path, help="folder with the finished packages")
    parser.add_argument("--output", type=pathlib.Path, help="default: standard output")
    args = parser.parse_args()
    try:
        changes = read_version(args.changelog.read_text(encoding="utf-8"), args.version)
        sums = checksums(args.files, args.version) if args.files else {}
    except (Problem, OSError) as e:
        sys.exit(f"release notes: {e}")
    if sums:
        (args.files / "SHA256SUMS.txt").write_bytes(sums_file(sums).encode("ascii"))
    notes = render(args.version, changes, sums).encode("utf-8")
    if args.output:
        args.output.write_bytes(notes)
    else:
        sys.stdout.buffer.write(notes)


if __name__ == "__main__":
    main()
