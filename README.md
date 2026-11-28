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
a3t build ... --waveform waveform.bin --features sections.bin   # with the analysis attachments (below)
a3t add song.a3mkv --waveform waveform.bin --features sections.bin   # add or replace them; audio copied, not re-encoded
a3t info song.a3mkv                      # a3t.json (sidecar applied), status, tracks, stems, original,
                                         # waveform, sections, rate, frames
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
The `a3t.json` attachment (metadata, cues, loops, A³ Motion events), plus tags and chapters derived from it;
optionally a cover (`cover.jpg`/`cover.png`) and the analysis attachments `waveform.bin` and `sections.bin` (below).
What the rig edits goes beside the file in `<name>.a3events.json` (sidecar) until `a3t merge` takes it in.

`add` takes either option or both; an attachment of the same name is replaced, the other kept. It goes the way `merge`
does (every audio track copied packet for packet, the same refusals), and changes nothing else in a3t.json, not even
`revision`. Both commands check a blob against the file before writing: a waveform must cover every audio track and be
within one column of the file's length, and no feature frame may start after the file's end.

`merge`, `add` and `rewriteMetadata` copy the attachments they do not replace and verify the result, so a file that
carries a `waveform.bin` or `sections.bin` of a newer version (or one that does not decode) is refused by that
verification and left as it was; nothing is written. A pointer in a3t.json whose attachment the file does not carry
is dropped by `merge`, `add` and `rewriteMetadata`, since the writer sets the pointers from the attachments it writes.

## Analysis attachments (format v1.1)

Two optional attachments carry what StemDeck otherwise computes on load: `waveform.bin` (the stems' waveform) and
`sections.bin` (the features its section analysis reads). A file without them is a valid v1 file and plays; the
reader computes them as before. The library stores and checks them and never computes them (A³ Tunes does,
and hands them over through `a3t build`/`a3t add` or `WriteRequest::attachments` / `addAttachments`).

a3t.json points to each one it carries, under `analysis`:

```json
"analysis": { "waveform": { "attachment": "waveform.bin", "version": 1 },
              "sections": { "attachment": "sections.bin", "version": 1 } }
```

The writer sets the pointers from the attachments it actually writes, whatever the caller's data says, so a pointer
is there exactly when its attachment is; `verify` checks that, and that each blob decodes and fits the file.
Both attachments have the MIME type `application/octet-stream`. All numbers are little-endian; offsets in bytes.

### `waveform.bin`

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `A3WF` |
| 4 | 2 | version, uint16 = 1 |
| 6 | 2 | tracks, uint16: 1 to 17, the file's audio track count (track 0 too, silent or not) |
| 8 | 4 | columns per second, uint32: 1 to 1000 |
| 12 | 4 | columns, uint32 |
| 16 | tracks x columns x 2 | peaks, int8: track-major, then per column `min`, `max` |

Column `k` covers `[k / cps, (k + 1) / cps)` of the track, so it is anchored to the track like StemDeck's scrolling
columns (`WaveformColumns.h`), and a file of `N` seconds has `ceil(N x cps)` columns; `verify` accepts any count
within one column of `N x cps` itself (for 45.35: 45 and 46, not 47). A peak is the lowest and highest sample of the
column over all of the track's channels, times 127, rounded and clamped to -127..127 when written: linear, as
`juce::AudioThumbnail` stores and draws its own (8 bit min/max). A stored -128 is accepted on read.
A reader draws a pixel column as the min/max of the stored columns inside it. StemDeck's scrolling view at its
closest zoom (2 s over about 2000 px) needs 1000 columns per second, at its default (8 s) about 125; 150 is the
suggested rate, 300 bytes per track per second: about 540 kB for six minutes of five tracks. The decks draw stems
1 to 4 (tracks 1 to 4); the original's waveform is there for the library preview.

### `sections.bin`

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `A3SF` |
| 4 | 2 | version, uint16 = 1 |
| 6 | 2 | stems, uint16 = 4 (always the four stems a deck plays) |
| 8 | 4 | frames, uint32: 0 to 180000 |
| 12 | 4 | reserved, uint32: written 0, ignored on read |
| 16 | 8 | startSeconds, float64 |
| 24 | 8 | hopSeconds, float64, positive |
| 32 | frames x 32 | per frame `rms[4]`, then `onsets[4]`, float32, finite and not negative |

This is StemDeck's `sections::Features` (`Sections.h`) as it is: frame `i` covers
`[startSeconds + i x hopSeconds, startSeconds + (i + 1) x hopSeconds)`, one frame per beat of the analysed grid
(`startSeconds` = first beat, `hopSeconds` = beat length). The features, not the sections, are stored, because
the sections are worked out from them again whenever Grid Adjust moves the downbeat. 180000 frames is StemDeck's
own cache cap (six hours at 500 BPM). `verify`: no frame starts after the end of the file.

A reader that meets a version it does not know (or a blob that does not decode) treats the attachment as absent.

## Status

The library and the CLI are done. Next: StemDeck reads `.a3mkv` (reader target `a3t-read`), then the A³ Tunes app.
