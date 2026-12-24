#!/usr/bin/env python3
"""Checks the control panel's sources.

* English and Turkish carry the same keys, and the same {placeholders}
* every text the scripts ask for exists, and none is left over
* the patterns for messages from the core are valid
* nothing the Content-Security-Policy would block, no markup from strings
"""
import json
import pathlib
import re
import sys

PANEL = pathlib.Path(__file__).resolve().parent.parent / "panel"

# Keys that the scripts put together at run time.
BUILT = {
    "nav.": None, "state.": None, "runtime.": None, "event.": None, "level.": None, "rec.kind.": None,
    "rec.level": None, "unit.": None, "set.": None, "cred.": None,
}


def no_duplicates(pairs):
    keys = [k for k, _ in pairs]
    double = {k for k in keys if keys.count(k) > 1}
    if double:
        raise ValueError(f"duplicate keys: {sorted(double)}")
    return dict(pairs)


def main():
    problems = []
    files = {}
    for code in ("en", "tr"):
        text = (PANEL / "lang" / f"{code}.json").read_text(encoding="utf-8")
        files[code] = json.loads(text, object_pairs_hook=no_duplicates)
    en, tr = files["en"]["texts"], files["tr"]["texts"]
    for key in sorted(en.keys() ^ tr.keys()):
        problems.append(f"{key}: only in {'en' if key in en else 'tr'}.json")
    for key in en.keys() & tr.keys():
        if set(re.findall(r"\{(\w+)\}", en[key])) != set(re.findall(r"\{(\w+)\}", tr[key])):
            problems.append(f"{key}: different placeholders")
        if bool(en[key]) != bool(tr[key]):
            problems.append(f"{key}: empty in one language")

    scripts = "\n".join(p.read_text(encoding="utf-8") for p in sorted(PANEL.rglob("*.js")))
    used = set(re.findall(r"\bt\(\s*'([^']+)'", scripts))
    used |= {m for m in re.findall(r"'([a-zA-Z][\w.-]*)'", scripts) if m in en}
    for key in sorted(used - en.keys()):
        problems.append(f"{key}: used in a script but not translated")
    for key in sorted(en.keys() - used):
        if not any(key.startswith(b) for b in BUILT):
            problems.append(f"{key}: not used anywhere")

    for pattern, replacement in files["tr"]["messages"]:
        try:
            groups = re.compile(pattern).groups
        except re.error as error:
            problems.append(f"message pattern {pattern!r}: {error}")
            continue
        if any(int(n) > groups for n in re.findall(r"\$(\d)", replacement)):
            problems.append(f"message pattern {pattern!r}: the replacement uses a missing group")

    for name, rule in {
        "innerHTML assignment": r"\.(inner|outer)HTML\s*=[^=]",
        "insertAdjacentHTML": r"insertAdjacentHTML",
        "document.write": r"document\.write",
        "eval": r"\beval\(|new Function\(",
        "a remote address": r"https?://(?!www\.w3\.org/|127\.0\.0\.1|\$\{)[a-z]",
    }.items():
        for path in sorted(PANEL.rglob("*.js")):
            if re.search(rule, path.read_text(encoding="utf-8")):
                problems.append(f"{path.relative_to(PANEL)}: {name}")
    html = (PANEL / "index.html").read_text(encoding="utf-8")
    if re.search(r"<script(?![^>]*\bsrc=)|<style|\sstyle=|\son\w+=", html):
        problems.append("index.html: inline script or style")

    for line in problems:
        print(f"panel: {line}", file=sys.stderr)
    print(f"panel: {len(en)} texts in 2 languages, {len(files['tr']['messages'])} message patterns, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
