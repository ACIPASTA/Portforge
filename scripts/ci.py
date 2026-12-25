#!/usr/bin/env python3
"""Runs one step of a workflow and explains it when it fails.

    python scripts/ci.py [--minutes N] [--title TEXT] COMMAND [ARGUMENT]...

The output passes through unchanged. After a failure the lines that tell why
appear on the overview page of the run, so nobody has to search the log. A
command that hangs is ended after N minutes, while there is still time to say
so. The exit code is that of the command, or 124 when the time was up.
"""
import argparse
import collections
import os
import re
import signal
import subprocess
import sys
import threading

# What compilers, linkers, CMake, shellcheck, sanitizers and our tests print.
TELLING = re.compile(
    r"\b([Ee]rror|ERROR)( [A-Z]+\d+)?\s*:|\bCMake Error\b|undefined (reference|symbol)|\*\*\*(Failed|Timeout|Exception|Not Run)"
    r"|\bFAILED\b|\bHANGS\b|\b\w+\.[ch]:\d+: |\[SC\d+\]|runtime error|(Address|Leak|UndefinedBehavior)Sanitizer"
    r"|^\w+(\.\w+)*(Error|Exception)\b|^install_test: (?!ok)|^Killed$|Segmentation fault")
MOST_LINES, MOST_CHARS, TAIL = 20, 400, 60


def end(process):
    """Ends the command with everything it started."""
    if os.name == "nt":
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(process.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass


def run(command, minutes, out):
    """Returns the exit code, the telling lines and the last lines."""
    telling, tail = [], collections.deque(maxlen=TAIL)
    try:
        process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   start_new_session=os.name != "nt")
    except OSError as e:
        line = f"error: {command[0]} cannot be started: {e.strerror}"
        out.write(line.encode() + b"\n")
        return 127, [line], [line]
    late = threading.Event()

    def time_is_up():
        late.set()
        end(process)

    timer = threading.Timer(minutes * 60, time_is_up)
    timer.start()
    with process.stdout:
        for raw in process.stdout:
            out.write(raw)
            out.flush()
            line = raw.decode("utf-8", "replace").rstrip()[:MOST_CHARS]
            tail.append(line)
            if len(telling) < MOST_LINES and TELLING.search(line) and line.strip() not in telling:
                telling.append(line.strip())
    code = process.wait()
    timer.cancel()
    if late.is_set():
        telling.insert(0, f"The command was still running after {minutes:g} minutes and was ended.")
        code = 124
    return code, telling, list(tail)


def escape(text, value=False):
    for a, b in (("%", "%25"), ("\r", "%0D"), ("\n", "%0A")) + (((":", "%3A"), (",", "%2C")) if value else ()):
        text = text.replace(a, b)
    return text


def explain(title, code, telling, tail, out):
    text = "\n".join(telling or [t for t in tail if t.strip()][-5:]) or "There was no output."
    out.write(f"\n::error title={escape(title, True)}::{escape(text)}\n".encode())
    out.flush()
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if not summary:
        return
    with open(summary, "a", encoding="utf-8", newline="\n") as f:
        f.write(f"### {title}: exit code {code}\n\n````text\n{text}\n````\n\n"
                f"<details><summary>The last lines</summary>\n\n````text\n" + "\n".join(tail) + "\n````\n\n</details>\n\n")


def main(argv=None, out=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--minutes", type=float, default=30)
    p.add_argument("--title", default="")
    p.add_argument("command", nargs=argparse.REMAINDER)
    a = p.parse_args(argv)
    if not a.command:
        p.error("a command is missing")
    out = out or sys.stdout.buffer
    code, telling, tail = run(a.command, a.minutes, out)
    if code:
        explain(a.title or " ".join(a.command)[:80], code, telling, tail, out)
    return code


if __name__ == "__main__":
    sys.exit(main())
