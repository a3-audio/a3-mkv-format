# A³ Library

The shared base of the A³ system's track tools: the format library `a3t` for the **`.a3mkv`**
file, a Matroska file holding the original stereo track (or silence in its place), any number
of stems (0 to 16) and all metadata of a track, plus the `a3t` command-line tool (`cli/`). It is the only reader and writer of the
format; StemDeck (reader only) and the A³ Tunes preparation app both link it.

## Build and test

Needs JUCE (core only) at `~/local/juce` (or `CMAKE_PREFIX_PATH`), the FFmpeg development
libraries (libavformat, libavcodec, libavutil, libswresample) and GoogleTest.

```sh
JOBS=2 ./test.sh          # builds the tests and the CLI, then runs the tests
build/bin/a3t ...         # the CLI
```

### Using the library from another project

`a3t/` builds two static libraries: `a3t-read` (open, list and decode a file and apply its sidecar;
links libavformat, libavcodec and libavutil only) and `a3t` (`a3t-read` plus writing, merging,
rewriting and the seek benchmark; adds libswresample). A player such as StemDeck adds this
directory with `-DA3T_LIBRARY_ONLY=ON` (no tests, no CLI) and links `a3t-read`. If it already
compiles JUCE into a library target of its own, it names that target in `A3T_JUCE_TARGET`; the
library then builds against it instead of its own `a3t-juce`, so the program carries one JUCE.

## The `a3t` tool

```sh
a3t build --original o.flac --stem1 s1.flac --stem2 s2.flac --stem3 s3.flac --stem4 s4.flac \
          --out song.a3mkv [--meta meta.json] [--cover c.jpg] [--convert 44100/24]
a3t build --no-original --stem1 s1.flac --stem2 s2.flac --out two.a3mkv   # track 0 becomes silence
a3t build --original o.flac --stem1 s1.flac ... --stem6 s6.flac --out six.a3mkv   # up to --stem16
a3t info song.a3mkv                      # a3t.json (sidecar applied), status, tracks, stems, original, rate, frames
a3t verify song.a3mkv                    # the writer's checks: names, FLAC stems, exact lengths, a3t.json
a3t merge song.a3mkv --list              # what the rig changed in the sidecar
a3t merge song.a3mkv --take all          # take it into the file (or none / KEY,KEY); removes the sidecar
a3t seekbench song.a3mkv --seeks 100 --compare DIR   # hot-cue seek timing; DIR has stem1.flac.. as many as the file's stems (up to 4)
```

`--original` or `--no-original` is required, never both; stems are numbered without gaps (`--stem3` needs
`--stem2`), and a file without an original needs at least `--stem1`. `merge` copies every audio track of
the file bit for bit, whatever their number, and refuses a file that fails `verify`'s stream checks (names,
default flag, FLAC stems, 1 to 17 tracks). `--stemN empty` (the word, in lower case) makes stem N a silent stem
as long as the others, at the format of the first real stem (or the original); a file of that name is `./empty`.

Exit codes: 0 ok, 1 usage error, 2 failure. Data goes to stdout, reasons to stderr.
`seekbench` draws its random positions from a fixed seed (1), so runs are comparable.
Its "bytes read per second of audio" is the process's `rchar` (from `/proc/self/io`, so page-cache
hits count too) divided by the seconds stem 1 read; the stems (up to four) are read together, so it is bytes
per second of music. The loose files given with `--compare` must share sample rate and channel count.

## File layout

Audio track 0 is `Original` (the original, or digital silence when built with `--no-original`), then `Stem 1` to
`Stem 16` (FLAC), 1 to 17 tracks, all exactly as long. Position is meaning; StemDeck plays stems 1 to 4.
The `a3t.json` attachment (metadata, cues, loops, A³ Motion events), plus tags and chapters derived from it.
What the rig edits goes beside the file in `<name>.a3events.json` (sidecar) until `a3t merge` takes it in.

## Status

The library and the CLI are done. Next: StemDeck reads `.a3mkv` (reader target `a3t-read`), then the A³ Tunes app.
