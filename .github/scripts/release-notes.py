#!/usr/bin/env python3
"""What a release says is new, from the commits since the release before.

    release-notes.py [REF]      # a tag, or HEAD (the default): what the next one would say

Written in Markdown for the release on GitHub, which the app shows as it is
under "What's new" (app/update/history.h).

A commit is told by its subject, under New, Fixed or Changed by its first word,
if it touches what the user gets: the app, the libraries beneath it, the
server. Tests, benchmarks, docs, the build and the website are left out. A
commit says it better itself with trailers, one for each thing to tell:

    Changelog: fixed: No more frozen picture after the sharer's screen turns off
    Changelog: none
"""

import re
import subprocess
import sys

REPOSITORY = "https://github.com/librats/ratcast"
KINDS = {"new": "New", "fixed": "Fixed", "changed": "Changed"}
NEW = {"add", "let", "offer", "record", "share", "show", "support"}
FIXED = {"correct", "fix", "repair", "stop"}
SHIPPED = ("app/", "client/", "engine/", "libratcast/", "server/")


def git(*arguments):
    return subprocess.run(
        ["git", *arguments], check=True, capture_output=True, encoding="utf-8"
    ).stdout


def previous_release(ref):
    """The release before `ref`; a full release's is a full one, not its candidates."""
    candidates = "-" in ref
    found = subprocess.run(
        ["git", "describe", "--tags", "--abbrev=0", "--match", "v[0-9]*",
         *([] if candidates else ["--exclude", "*-*"]), f"{ref}^"],
        capture_output=True, encoding="utf-8",
    )
    return found.stdout.strip() if found.returncode == 0 else None


def is_shipped(path):
    return (path.startswith(SHIPPED) and "/tests/" not in path
            and not path.endswith((".md", "CMakeLists.txt")))


def entries(subject, trailers, paths):
    """What a commit tells: (kind, text) for each thing."""
    if trailers:
        for trailer in trailers:
            kind, _, text = trailer.partition(":")
            kind, text = kind.strip().lower(), text.strip()
            if kind in KINDS and text:
                yield kind, text
            elif kind != "none":
                print(f"warning: \"{subject}\": not understood: Changelog: {trailer}",
                      file=sys.stderr)
        return
    words = subject.split()
    # "fix CI", "update": nothing told.
    if len(words) < 3 or not any(map(is_shipped, paths)):
        return
    first = words[0].lower()
    yield "new" if first in NEW else "fixed" if first in FIXED else "changed", subject


def markdown(text):
    """`text` as it is: nothing in it markup, nor a mention that tells somebody."""
    text = re.sub(r"([\\`*_<>\[\]])", r"\\\1", text)
    return re.sub(r"(?<!\w)@(?=\w)", "@\u200b", text)


def main():
    ref = sys.argv[1] if len(sys.argv) > 1 else "HEAD"
    previous = previous_release(ref)
    log = git("-c", "core.quotePath=false", "log", "--no-merges", "--name-only",
              "--format=%x1e%s%x1f%(trailers:key=Changelog,valueonly,unfold)%x1f",
              f"{previous}..{ref}" if previous else ref)

    told = {kind: [] for kind in KINDS}
    for commit in log.split("\x1e")[1:]:
        subject, trailers, paths = commit.split("\x1f")
        trailers = [line.strip() for line in trailers.splitlines() if line.strip()]
        for kind, text in entries(subject, trailers, paths.split("\n")):
            if text not in told[kind]:
                told[kind].append(text)

    parts = [f"### {KINDS[kind]}\n\n" + "\n".join(f"- {markdown(text)}" for text in texts)
             for kind, texts in told.items() if texts]
    if not parts:
        parts.append("Small changes under the hood.")
    if previous:
        parts.append(f"**Full Changelog**: {REPOSITORY}/compare/{previous}...{ref}")
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    print("\n\n".join(parts))


if __name__ == "__main__":
    main()
