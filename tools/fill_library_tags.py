#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Raphael Eismann
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fill the empty artist, album and year of a library's .a3mkv files, with `a3t fill`.

A maintainer's tool for his own library (not shipped, standard library only).

    fill_library_tags.py LIBRARY [--originals DIR ...] [--a3t PATH] [--report FILE] [--apply]

Where the values come from, in this order:
  1. The file's original (a loose audio file of the same name, found under LIBRARY/*/originals and any
     --originals DIR), when exactly one is found and its tags carry an artist: artist, and album and year
     where it has them.
  2. Else the file's title: what stands before its first " - " is the artist ("Artist - Title"); the album
     and the year stay empty. Several artists ("A, B - Title") stay as written.
Fields that already have a value are never touched (a3t fill does not overwrite either).

Without --apply nothing is written: every file gets one line in the report (or on stdout) saying what would be
set, then the counts. With --apply each file with something to set goes through `a3t fill`.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys
import unicodedata

AUDIO_EXTENSIONS = {".flac", ".mp3", ".m4a", ".wav", ".aiff", ".aif", ".ogg"}
MAX_ARTIST_LENGTH = 200
FIRST_YEAR, LAST_YEAR = 1900, 2100


def normalise(name):
    folded = unicodedata.normalize("NFKC", name).lower()
    return re.sub(r"[\W_]+", " ", folded).strip()


def artist_from_title(title):
    left, separator, _ = title.partition(" - ")
    left = left.strip()
    if not separator or not left or len(left) > MAX_ARTIST_LENGTH:
        return None
    return left


def year_from_tag(value):
    match = re.match(r"\s*(\d{4})", value or "")
    if not match:
        return None
    year = int(match.group(1))
    return year if FIRST_YEAR <= year <= LAST_YEAR else None


class Plan:
    def __init__(self, artist=None, album=None, year=None, source=None):
        self.artist, self.album, self.year, self.source = artist, album, year, source

    def empty(self):
        return self.artist is None and self.album is None and self.year is None

    def fill_arguments(self):
        arguments = []
        for flag, value in (("--artist", self.artist), ("--album", self.album), ("--year", self.year)):
            if value is not None:
                arguments += [flag, str(value)]
        return arguments

    def describe(self):
        parts = [f"{name}={value!r}" for name, value in (("artist", self.artist), ("album", self.album), ("year", self.year))
                 if value is not None]
        return f"{self.source}: " + ", ".join(parts) if parts else "nothing"


def plan_for(track, find_originals, read_tags):
    """What to set on a track with these fields: `find_originals(name)` lists candidate files, `read_tags(path)` gives
    the tags of one (names lower-case)."""
    wanted = {"artist": not track.get("artist"), "album": not track.get("album"), "year": not track.get("year")}
    if not any(wanted.values()):
        return Plan()
    source = (track.get("audio") or {}).get("source", "")
    candidates = find_originals(os.path.splitext(source)[0]) if source else []
    if len(candidates) != 1:
        candidates = find_originals(track.get("title", ""))
    if len(candidates) == 1:
        tags = {name.lower(): value for name, value in read_tags(candidates[0]).items()}
        if tags.get("artist", "").strip():
            return Plan(artist=tags["artist"].strip() if wanted["artist"] else None,
                        album=tags.get("album", "").strip() or None if wanted["album"] else None,
                        year=year_from_tag(tags.get("date") or tags.get("year")) if wanted["year"] else None,
                        source="original")
    artist = artist_from_title(track.get("title", "")) if wanted["artist"] else None
    return Plan(artist=artist, source="filename") if artist else Plan()


def read_a3t_info(a3t, path):
    out = subprocess.run([a3t, "info", path], capture_output=True, text=True, timeout=120).stdout
    info, _ = json.JSONDecoder().raw_decode(out)   # the JSON, then the status lines
    return info["track"]


def read_tags(path):
    out = subprocess.run(["ffprobe", "-v", "quiet", "-show_entries", "format_tags", "-of", "json", path],
                         capture_output=True, text=True, timeout=30).stdout
    return json.loads(out).get("format", {}).get("tags", {}) or {}


def index_originals(library, extra):
    index = collections.defaultdict(list)
    roots = [os.path.join(library, d, "originals") for d in sorted(os.listdir(library))] + list(extra)
    for root in roots:
        for directory, _, names in os.walk(root):
            for name in names:
                stem, extension = os.path.splitext(name)
                if extension.lower() in AUDIO_EXTENSIONS:
                    index[normalise(stem)].append(os.path.join(directory, name))
    return index


def a3mkv_files(library):
    for directory, _, names in os.walk(library):
        for name in sorted(names):
            if name.endswith(".a3mkv"):
                yield os.path.join(directory, name)


def run(arguments, out):
    index = index_originals(arguments.library, arguments.originals)
    find = lambda name: index.get(normalise(name), [])
    counts = collections.Counter()
    for path in sorted(a3mkv_files(arguments.library)):
        rel = os.path.relpath(path, arguments.library)
        try:
            track = read_a3t_info(arguments.a3t, path)
            plan = plan_for(track, find, read_tags)
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            counts["unreadable"] += 1
            print(f"UNREADABLE  {rel}  ({error})", file=out)
            continue
        counts[plan.source or "nothing"] += 1
        print(f"{'SET' if not plan.empty() else 'SKIP':<11} {rel}  {plan.describe()}", file=out)
        if arguments.apply and not plan.empty():
            result = subprocess.run([arguments.a3t, "fill", path] + plan.fill_arguments(), capture_output=True, text=True)
            if result.returncode != 0:
                counts["fill failed"] += 1
                print(f"FAILED      {rel}  {result.stderr.strip()}", file=out)
    print("", file=out)
    print("summary:", dict(counts), "(applied)" if arguments.apply else "(dry run: nothing written)", file=out)
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("library")
    parser.add_argument("--originals", action="append", default=[], help="another folder with loose originals")
    parser.add_argument("--a3t", default=os.path.expanduser("~/bin/a3t"))
    parser.add_argument("--report", help="write the report here instead of stdout")
    parser.add_argument("--apply", action="store_true", help="write (default: a dry run)")
    arguments = parser.parse_args(argv)
    if arguments.report:
        with open(arguments.report, "w", encoding="utf-8") as out:
            return run(arguments, out)
    return run(arguments, sys.stdout)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
