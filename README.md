# A³ MKV Format

The `.a3mkv` file format of the A³ system's track tools: the format library `a3t` for the **`.a3mkv`**
file, a Matroska file holding the original stereo track (or silence in its place), any number
of stems (0 to 16) and all metadata of a track, plus the `a3t` command-line tool (`cli/`). It is the only reader and writer of the
format; StemDeck (reader only) and the A³ Tunes preparation app both link it.

## Install from the A³ apt archive

This repository ships no package of its own; its code is compiled into `stemdeck` and `a3tunes`. Install those from the signed A³ apt archive: see [installing A³](https://a3-audio.github.io/a3-doc/configuration/install.html).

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
a3t add song.a3mkv --levels levels.json   # the stems' levels document (below), stored as it is
a3t build ... --stem-source a3-stem-separator --model-set space4 --separator-version v0.3-12-gabc1234 \
          --created-at 2026-10-29T19:24:10Z --grid-method btrack   # how the stems and the grid were made (below)
a3t add song.a3mkv --stem-source loose-files [--grid-method manual]  # set them on an existing file, alone or with the blobs
a3t build ... --tag REPLAYGAIN_TRACK_GAIN=-7.64 --tag COPYRIGHT=...  # the source file's tags (below), repeatable
a3t add song.a3mkv --tag URL=https://... --tag UPC=...              # replace all of the file's tags with these
a3t info song.a3mkv                      # a3t.json (sidecar applied), status, tracks, stems, original,
                                         # waveform, sections, levels, tags, rate, frames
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
optionally a cover (`cover.jpg`/`cover.png`) and the analysis attachments `waveform.bin`, `sections.bin` and
`levels.json` (below).
What the rig edits goes beside the file in `<name>.a3events.json` (sidecar) until `a3t merge` takes it in.

`add` takes any of `--waveform`, `--features` and `--levels`; an attachment of the same name is replaced, the others kept. It goes the way `merge`
does (every audio track copied packet for packet, the same refusals), and changes nothing else in a3t.json, not even
`revision`. Both commands check a blob against the file before writing: a waveform must cover every audio track and be
within one column of the file's length, and no feature frame may start after the file's end.

`addStems` (library only, no CLI command) adds Stem 1 to 4 to a file that holds the original alone, which is what a
track is after its first analysis and before its separation. The file ends as a freshly written five-track one:
the original's packets copied, the stems FLAC at the original's rate and exact length (a stem up to
`defaultStemLengthTolerance`, 2048 frames, off is cut or padded; further off, another rate, or a file that already has
stems is refused), a3t.json unchanged but `revision + 1` and, when given, the stem labels and `stemSource`, the sidecar
untouched. The file's own `waveform.bin` covers the original alone and is dropped (`droppedWaveform`) unless the caller
gives a five-track one; its `levels.json`, if any, is dropped too (it cannot be of the new stems). It writes a temporary beside the file and renames it over the file, under an flock on the set's lock in the cache
(`lockPathFor`, see *Outside the library* below; waits for another holder); without the cache folder it refuses and
writes nothing.

`merge`, `add` and `rewriteMetadata` copy the attachments they do not replace and verify the result, so a file that
carries a `waveform.bin` or `sections.bin` of a newer version (or one that does not decode, or a `levels.json` that is
not a JSON object) is refused by that verification and left as it was; nothing is written. A pointer in a3t.json whose attachment the file does not carry
is dropped by `merge`, `add` and `rewriteMetadata`, since the writer sets the pointers from the attachments it writes.

## Source tags (format v1.3)

A prepared track keeps every tag of the file it was made from (Copyright, URL, UPC, ReplayGain, ...), not only the
few that have fields of their own in `track`. They sit in `track.tags` as an ordered list of name/value pairs,
verbatim: order, duplicate names and case are kept. The key is additive: a file without it is a valid v1 file, a
writer omits it when the list is empty (so the library's existing files keep their a3t.json byte for byte through a
rewrite), and the format's major version stays 1.

```json
"track": { "title": "...", ..., "audio": { ... },
           "tags": [ { "name": "REPLAYGAIN_TRACK_GAIN", "value": "-7.64 dB" },
                     { "name": "ARTIST", "value": "First" }, { "name": "ARTIST", "value": "Second" } ] }
```

| Limit | |
|---|---|
| entries | at most 256 |
| `name` | string, 1 to 256 bytes, no `=` |
| `value` | string, 0 to 4096 bytes (empty allowed) |
| both | valid UTF-8 (no overlong forms, surrogates or code points above U+10FFFF), no control characters (U+0000 to U+001F and U+007F to U+009F, so no TAB, CR or LF either) |

Whoever reads the source file's tags replaces a line break in a value with a space before handing it over; the
library does not repair, it refuses. As for v1.2, the reader takes the list as stored, beyond the limits too, and
writes it back unchanged (other keys inside an entry are kept), except for the number of entries: it keeps the
first 256 and reports the rest (see "Limits when reading"); a `tags` that is not a list of objects with a string
`name` and a string `value` is kept as an unknown key. `verify` and the writer refuse what the limits do not allow,
naming the entry (`track.tags[3] name "A=B" holds '='`), so `merge`, `add` and `rewriteMetadata` refuse such a file
and leave it as it was. An empty list is written as no key at all.

`a3t build` takes `--tag NAME=VALUE`, repeatable, split at the first `=` (`--tag A=b=c` is name `A`, value `b=c`;
`--tag COMMENT=` is an empty value); given at all, the options replace the meta file's `tags`. `a3t add FILE --tag
...` replaces the file's whole list with the given tags (alone or together with the other `add` options); without
`--tag` the list stays. As for the other fields, `revision` stays, the audio is copied packet for packet and the
result is verified. `a3t info` prints `tags: N`, and the JSON above it shows them. A name that begins with `--`
cannot be given on the command line (the argument would read as the next option). In the library: `TrackInfo::tags` (a vector of
`SourceTag`), `checkTags`, `replaceTags`, `WriteRequest::data.track.tags` and `TrackAdditions::tags`.

An older a3t (before v1.3) reads such a file as status ok and keeps `tags` among the track's unknown keys, which
every rewrite writes back unchanged, so its `merge`, `add` and `rewriteMetadata` keep them; since the writer puts
`tags` last in `track`, exactly where an older writer appends unknown keys, a file this library wrote comes out
with the same text as well.
An older `verify` does not check the limits.

## Speeds as note values (format 2)

Since format 2 (2026-12-20, `version: 2` in a3t.json) a shot's `speed` and its optional `elevRate` are note values,
as a DAW's synced LFO rate: one cycle (an ORBIT lap, a CROSS or SCAT hop, one wave of the height) per note value,
however long the shot is. 4/4 is assumed. The file stores a token, never a float:

| Token | `1/32` `1/16` `1/8` `1/4` `1/2` | `1/32t` .. `1/2t` | `1/32d` .. `1/2d` | `1/1` `2/1` `4/1` `8/1` |
|---|---|---|---|---|
| Meaning | straight | triplet (2/3 of the length) | dotted (3/2 of the length) | 1, 2, 4, 8 bars |

A missing or unknown `speed` (also a number of format 1's x1/4..x4 set) reads as the shape's default: ORBIT `1/1`,
the others `1/4`. A missing `elevRate` means one wave across the shot (RISE rises once). A format-1 file still
reads; a reader of format 1 refuses a format-2 file as newer. `NoteValue.h` is the set, its order and its names.
The sidecar carries the same events and went to version 3 with it (from 2): a loose set's events file of the same
name is version 2 now and must keep reading a sidecar as newer.

## Event paths and width (format v1.5)

An event in `events` has a `type`; the file knows these, and anything else is kept unchanged (below):

| `type` | Keys beyond `stem`, `beat`, `active`, `origin` |
|---|---|
| `shot` (also when `type` is missing) | `shape`, `bars`, `reversed`, `speed`, `seed` |
| `setpos` | `azimuth`, `elevation` (degrees, the start value), optional `path` |
| `resetpos` | none: the stem goes back to its default position |
| `setwidth` (new) | `width` (degrees, 0 to 360, the start value), optional `path` |
| `resetwidth` (new) | none: the stem goes back to its default width (the player's default unless it says otherwise; StemDeck: 60) |

A `path` is a list of points; `beat` in a point is the offset in beats from the event's own `beat`:

```json
{ "type": "setpos", "stem": 1, "beat": 32, "azimuth": 0, "elevation": 10,
  "path": [ { "beat": 4, "azimuth": 90, "elevation": 10 }, { "beat": 8, "azimuth": 170, "elevation": 40 } ] }
{ "type": "setwidth", "stem": 1, "beat": 32, "width": 360,
  "path": [ { "beat": 8, "width": 45 } ] }
```

Between two points (the event's own values stand at offset 0) the value moves linearly in beats, an azimuth along the
shorter arc (170 to -170 goes through 180); after the last point it holds. The next `setpos`/`resetpos` of the same stem
(`setwidth`/`resetwidth` for width) ends a path where it falls: the path is cut, not stretched. Position and width are
independent, so a stem can have a `setpos` and a `setwidth` at the same beat. `poseAt` (Events.h) is that rule as one
function, `StemPose poseAt (sortedEvents, stem, beat, stemDefault)`; players call it instead of re-implementing it.

Limits: at most 256 points (`maxPathPoints`) in a path, offsets finite, strictly increasing, the first above 0 and the
last at most 4096 beats (`maxPathBeats`), `width` within 0 and 360 degrees (`maxWidthDegrees`), and at most 16384 path points (`maxPathPointsPerFile`)
in a file. The writer refuses an event that breaks any of this (`checkEventPaths`, part of `checkValues`: the message
names the event). A reader keeps the valid prefix of a path (it ends at the first point that breaks a rule, nothing is
reordered), clamps a `width` into 0 to 360 and reports a file over the point total in `overLimit`, so `verify`, `merge`,
`add` and `rewriteMetadata` refuse it. All values are quantised like other beats.

Nothing is written unless it is set: a file without paths or width events has the same `a3t.json` text after a read
and a write as before, and the format's major version stays 1. An older a3t (before v1.5) reads `setwidth` and `resetwidth` as unknown events and writes them back whole, but it
knows `setpos` without `path`: its `merge`, `add` and `rewriteMetadata` write such an event back without the path, so
files that carry paths belong to this version or later. A player that does not
sample paths takes the event's own start value.

Correction: v1.5 as first merged specified width as 0..1. StemDeck's width is in degrees, so the format says degrees,
0 to 360. No tool wrote a width under the 0..1 rule, so no file carries one.

## Stem source and grid method (format v1.2)

Two optional fields record how a file's stems and its beat grid were made. Both are additive: a file without them
is a valid v1 file and stays byte for byte the same through a read and a write, and the format's major version
stays 1.

```json
"stemSource": { "method": "a3-stem-separator", "modelSet": "space4",
                "separatorVersion": "v0.3-12-gabc1234", "createdAt": "2026-10-29T19:24:10Z" },
"analysis": { "grid": { "firstBeat": 0.412, "bpm": 126, "method": "btrack", ... } }
```

| Field | Values |
|---|---|
| `stemSource.method` | required inside `stemSource`: `a3-stem-separator`, `loose-files`, `artist-stems` (stems rendered by the artist from their DAW) or `unknown` |
| `stemSource.modelSet` | optional string, for example `space4`; only meaningful for `a3-stem-separator` |
| `stemSource.separatorVersion` | optional string, for example the separator's `git describe` |
| `stemSource.createdAt` | optional ISO-8601 UTC time, `YYYY-MM-DDTHH:MM:SSZ` (a fraction of a second is allowed) |
| `analysis.grid.method` | optional: `btrack`, `manual` or `unknown` |

The reader takes every value as stored, a method it does not know too, and writes it back unchanged; a value of the
wrong type (a number for `method`, a `stemSource` that is not an object) is kept as an unknown key. One value is the
exception: `ni-stems`, a method the format no longer has, reads as `unknown`, so a library file that still carries
it opens and verifies; reading leaves the file as it is, a rewrite stores `unknown`, and no writer accepts
`ni-stems`. `verify` and the writer refuse what the table does not allow (an unknown method, a missing
`stemSource.method`, a `createdAt` that is not a UTC time, a value of the wrong type), naming the field. Since every
write verifies, `merge`, `add` and `rewriteMetadata` refuse such a file too and leave it as it was. `verify` does
not check that `modelSet` goes with `a3-stem-separator`; the CLI does.

`a3t build` sets them with `--stem-source METHOD [--model-set S] [--separator-version V] [--created-at ISO]` and
`--grid-method M` (which needs an `analysis.grid` in `--meta`); the options override what the meta file says.
`a3t add FILE` takes the same options, alone or together with `--waveform`/`--features`: `--stem-source` replaces
the whole `stemSource` (a model set the option does not repeat is gone), `--grid-method` sets the method of the
file's grid (a file without `analysis.grid` is refused). Everything else in a3t.json stays, `revision` included;
the audio is copied packet for packet and the result is verified, as for the attachments. `--model-set`,
`--separator-version` and `--created-at` need `--stem-source`, and `--model-set` only goes with
`a3-stem-separator`. In the library: `WriteRequest::data.stemSource` / `data.analysis.grid->method`, and
`addToTrack` with `TrackAdditions` (`addAttachments` is the same call for the blobs alone).

An older a3t (before v1.2) reads such a file as status ok, ignores both fields, and keeps them as unknown keys,
so its `merge`, `add` and `rewriteMetadata` write them back unchanged.

A `merge` that takes the rig's `grid` takes it as a whole: a grid from the sidecar without a `method` leaves the
merged grid without one.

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

### Outside the library

The music library holds the sets and nothing else: no lock, no cache, no set-aside file. What the tools keep about a
set lies in one cache folder, defined in `a3t/Cache.h` and used by a3t, a3-analysis and A³ Tunes alike:
`$A3_CACHE_DIR` if set (the test runners set it to a folder of their own), else `$XDG_CACHE_HOME/a3`, else
`~/.cache/a3`. A file's key is the SHA-256 of its canonical path (symlinks resolved), so one file reached by two names
has one key.

| Path | What |
|---|---|
| `locks/<key>.lock` | the write lock of a set (`lockPathFor`); stays after use, never removed while someone may wait on it |
| `levels/<key of the first stem>.json` | a loose set's levels document (`levelsCacheFor`) |
| `folded/<key>-<name>.folded-<date>-<time>` | a sidecar or levels file a fold took into its set (`foldedPathFor`, `moveIntoCache`) |

A temporary that a write keeps beside the file while it runs (so the rename stays on one file system) is gone when the
write ends, also when it fails.

### `levels.json`

The stems' levels, as a3-analysis measures them for its event rules (`StemLevelsFile.h`): per stem and window of
0.1 s the level and the level above 4 kHz in whole dB, under a key of the audio they were measured from. It is the
document a loose set keeps in the cache (`levelsCacheFor`, see *Outside the library*); an `.a3mkv` keeps it inside, so a copied
file carries it and no file lies beside it. MIME type `application/json`, pointed to as the others:

```json
"analysis": { "levels": { "attachment": "levels.json", "version": 1 } }
```

a3t stores the text as given and checks only that it is a JSON object within limits counted before it is parsed
(`levelsShapeProblem`: nested no deeper than 8, at most 2^21 values, at most 64 keys in an object and in all) and its
cap (4 MiB, about 3 h 30 min, below); what the object holds is a3-analysis' to read. Its own `key` is no business of a3t's either, but a3t gives what
it is made from: `audioIdentity (file)` is the file's uuid, its exact length and per audio track the codec, rate,
channels and the codec's own header (FLAC's STREAMINFO, with the stream's sample count and the MD5 of its samples),
read from the head alone. Every metadata rewrite copies the tracks bit for bit and keeps it; `addStems` or a file
built anew changes it. `addStems` drops the file's `levels.json`. An older a3t keeps the pointer as an unknown key and
copies the attachment as any other, so its rewrites keep both.

A reader that meets a version it does not know (or a blob that does not decode) treats the attachment as absent.

## Limits when reading

A reader checks what a file will cost before it spends it, so a damaged or hostile file is refused quickly and
with bounded memory instead of stalling the deck that loads it. None of this changes the format: the writer stays
within every limit, so a file it writes reads whole.

**Attachments, before anything is read.** libav reads every attachment into memory while it opens a Matroska file
and keeps about five times the file's metadata for as long as the file is open (measured: a 15 MiB attachment took
`a3t info` from 37 to 113 MB; StemDeck opens a file once per stem). So every libav open of the library (`openTrack`,
`TrackDecoder`, `readWaveform`, `readSectionFeatures`, `verifyTrack`, the rewrites) goes through two gates on one
read-only file descriptor:

1. *The container scan* (`checkAttachmentSizes`) reads the element headers, attachment names and seek entries, never
   a payload: every top-level element of the segment, a cluster of unknown size child by child, every element a
   SeekHead points to. Sizes count as declared, whether or not the file holds that many bytes. It does not guess
   where libav would resynchronise after damage; it refuses a structure it cannot vouch for (an element that
   overruns its parent, an unreadable or unknown-size header, data after the segment), and its own work is bounded
   (64 top-level elements as in libav, 262144 headers, 32 attachments, 256 seek entries, read through one 16 KiB
   window). A file cut short inside its last element is fine. An attachment with two `FileData` elements counts
   the larger. An attachment's name is read as libav stores it, up to the first NUL; a name longer than 1024 bytes is not
   one a3t knows and is held to the cap for other attachments, which is never larger than the cap of the name
   libav reports.
2. *The open budget.* libav reads the file through a counting reader that ends the open once it has read
   `openBudgetBytes` before the first audio: the metadata cap, 1 MiB for `find_stream_info` and 1 MiB for what
   lies between (element headers, padding, the first cluster headers, a 64 KiB read buffer read ahead), 20 + 1 + 1
   MiB = 23068672 bytes; it never reads past the size the file had when it was opened. Whatever the scan misses,
   libav cannot read more than that while it opens the file. A file the writer makes needs about 1.7 MB, a file with its metadata at the
   cap opens.
3. *The audio.* The budget ends with the open; after it libav reads one block at a time, each whole, and decoding a
   block costs about seven times its size at once (packet, decoded frame, TrackDecoder's float copy). The scan reads
   every cluster header anyway, so a cluster above 8 MiB (in a cluster of unknown size, a block above it) refuses
   the file: `a cluster at 0x... is N bytes; the cap is 8388608 (remux the file with smaller clusters)`. That keeps a
   decoder at about 60 MB more. The library's largest cluster is 1011053 bytes (204 files, at most 733 clusters a
   file); libav's muxer closes a cluster at 5 MiB. The first cluster is read while the file is opened, so its blocks
   are held to the open budget (22 MiB), whatever their cap. Every CueClusterPosition must be the start of a cluster
   the scan walked (`a cue points to 0x..., where no cluster the scan walked starts`): libav seeks to whatever a Cue
   names, and a cluster hidden in a Void or inside another block would otherwise escape the cap. The position is
   computed as libav computes it (added to the segment start as an unsigned 64-bit number, so it can wrap to before
   the segment), and the EBML header, the only place before the segment, may not exceed 4 KiB.

   What the scan bounds is what it walks. After an error inside a block libav resynchronises byte by byte and can
   read a cluster the scan never saw, with a block up to libav's own cap of 256 MiB; the scan does not try to model
   libav's parser. The bound for decoding is the packet cap: every reader (`TrackDecoder`, the frame counts, the
   rewrites' packet copy) refuses a packet above 8 MiB before it decodes or copies it, so what remains is the packet
   libav already holds (measured on a 200 MiB hidden block: about 240 MB for the process, against 1.06 GB when it was
   decoded). Only a process with a memory limit bounds that last packet too.

   A file with more than 262144 clusters and other elements is refused as `the file has
   more than 262144 clusters and other elements; the cap is 262144 (remux it with larger clusters, as the a3t
   writer makes them)`, which is a limit, not damage.

**What the scan costs.** The scan reads every cluster header, one small read per cluster (a library file has 300 to
733 clusters). From the page cache that is under 1 ms; from a cold rotating disk it is one seek per cluster: 1 to 6 s
per file measured on the library's USB disk (NTFS through FUSE) while another job was writing to it, the first open
of a file only, since the headers stay cached for the next opens (StemDeck opens a file once per stem).
`posix_fadvise` (SEQUENTIAL, RANDOM, WILLNEED) made no measurable difference there (1.8 to 6.1 s either way), so it is
not used. A deck that loads from such a disk pays this once per track, on top of reading the audio.

A reader takes the file as Matroska only (so does any open of a file named `*.a3mkv`): an MP4 renamed to `.a3mkv` is
refused before libav reads it. The writer's source audio is probed among the audio demuxers a3t takes (wav, w64,
flac, mp3, mov for MP4/M4A/ALAC, matroska, ogg, aiff, aac) under the same budget; no demuxer may open another file
(an ffconcat list or an HLS playlist named `.wav` is refused), and a source that is refused says why (`cannot read
Original: ... (libav read N bytes before the first audio; ...)`).

**Counting frames.** A file whose a3t.json does not give its length is counted (`countFramesQuickly`): FLAC from
each frame's header, but only a frame whose header CRC-8 holds, whose block size is within STREAMINFO's largest and
whose packet holds exactly that frame (its CRC-16 holds, no second frame inside); PCM from the packet sizes;
anything else, and any FLAC packet that does not check out, by decoding. On the library the count is the decoder's to
the frame; for a crafted file it is only bounded (see below). A count gives up past six hours of audio, and neither `openTrack` nor `TrackDecoder::open` opens a file
whose container says it is longer. The fast count is for FLAC and PCM only: one hour of silent FLAC (3.5 MB) took
3 s to decode and 0.17 s by headers, but 5.8 hours of Opus silence (12.8 MB) still decode, 26.7 s, within the cap.
The FLAC checks are integrity checks, not truth: whoever writes the file writes the CRCs and STREAMINFO too, so a
crafted file still chooses its header count (318 KB of frames with correct CRCs claimed six hours less 2 s).

**Every length a file offers is its author's claim**: the container's Duration, the FLAC frame headers and a3t.json
alike, and a3t.json can be made to agree with the container. The library bounds each one at six hours, which is all a
library can do: a genuine six-hour FLAC of silence is 347 KB and decodes to 952,485,690 frames, honestly. A player that
holds a whole stem in memory (StemDeck) must therefore cap a stem's length itself before it allocates anything (a
limit that fits a DJ set, and a per-set byte budget checked before the allocation), and grow its buffer from the audio
it actually decodes instead of sizing it from `lengthFrames` up front.
`verify` still decodes every track, which checks the audio as well as its length, bounded by the same six hours; on
a cold disk it reads the whole file (4 to 5 s for a library file).

| Attachment | Cap | Why |
|---|---|---|
| `a3t.json` | 8 MiB (8388608 bytes) | The largest legitimate a3t.json, every list at its cap (below) and every tag at its longest, is 2.0 MB; four times that leaves room for long free-text fields. |
| `waveform.bin` | 12 MiB (12582912 bytes) | 150 columns per second (the suggested rate) for the original and four stems over two hours: 16 + 5 x 150 x 7200 x 2 = 10800016 bytes, plus a sixth. More tracks or columns fit for proportionally shorter tracks: 17 tracks at 150 columns per second up to 41 minutes. |
| `sections.bin` | 5760032 bytes | The format's own maximum: 32 + 180000 frames x 32 (two hours at 180 BPM need 691232). |
| `levels.json` | 4 MiB (4194304 bytes) | 0.1 s windows, four stems, two lists each, at most 4 bytes a value: two hours are 2.3 MB, 3 h 30 min at most 4032000 bytes. It is the cap an a3t before `levels.json` gives an attachment it does not know, so such a reader (the rig's) still opens every file that carries one. A longer set keeps its levels out of the file and has them measured when they are needed. |
| any other (`cover.jpg`, `cover.png`, unknown) | 4 MiB | A cover is rarely above 1 MB. |
| all of the file's metadata together | 20 MiB | Every top-level element libav reads at open (attachments, tags, chapters, track headers, cues), the audio clusters excepted. It covers a waveform at its cap, two hours of sections, the largest legitimate a3t.json and a cover at its cap (19504178 bytes, 18.6 MiB), and keeps one open under about 140 MB (measured: 129 MB for `a3t info` on such a file). |

A set longer than about 2 h 19 min with the original and four stems (a recorded DJ mix) has a waveform above the cap
at 150 columns per second. Write its waveform at fewer columns per second (75 doubles the length that fits), or leave
`waveform.bin` out and let StemDeck compute it on load.

A file beyond any gate is not opened at all: `openTrack` returns status `none` with `error` naming the reason
(`a3t.json is 9000000 bytes; the cap is 8388608`), `TrackDecoder::open` returns nothing,
`readWaveform`/`readSectionFeatures` return nothing, `verifyTrack` and the rewrites fail with that text, and
`a3t info` and `a3t verify` print it and exit with 2, as for any unreadable file. A whole file is refused, not just
the attachment, because libav would read every attachment of it whichever one the caller wants. The blob decoders
check the counts in a blob's header against its real size before they allocate anything, so a waveform header that
claims 2^31 columns costs nothing.

**a3t.json, before it is parsed.** JUCE's parser spends memory per value and inserts every key it has not seen
into a global string pool (quadratic in the number of distinct keys: 8 MiB of distinct keys took minutes). So
before parsing, the text (a3t.json or a sidecar) is refused as `damaged` when it is above 8 MiB, nests deeper than
64, has more than 262144 separators (`,` and `:` outside strings; the largest legitimate a3t.json has 71028), has an
object with more than 256 keys or has more than 1024 distinct keys (`jsonLimitProblem`). Every `:` directly inside an
object counts as a key, whatever whitespace stands before it (JUCE skips everything `iswspace` accepts there).

**Lists, as they are read.** Every list keeps at most its cap, the way events always have:

| List | Cap | Why |
|---|---|---|
| `track.tags` | 256 | the v1.3 limit |
| `track.myTags` | 256 | |
| `cues` | 1024 | 16 hot cues plus memory and load cues; no deck shows a thousand |
| `loops` | 1024 | as cues |
| `phrases` | 4096 | a phrase is at least a bar; 4096 bars are two hours at 136 BPM |
| `events` | 512 | as before |
| path points in all `events` | 16384 | v1.5: 64 paths of the longest length (256); counted over the events the reader takes |

A longer list is not an error for a reader: the file opens with status ok and the first entries up to the cap, and
`overLimit` (in `Loaded` and `OpenResult`) names the list, how many entries the reader would take from it (entries
it skips anyway, such as a cue without a time, do not count) and the cap
(`track.tags has 300 entries; the cap is 256`); `a3t info` prints it as `over limit: ...`. `verify` refuses such a
file, and so do `merge`, `add` and `rewriteMetadata` (a rewrite would drop the rest), leaving it as it was. The
writer refuses longer lists up front (`checkValues`). Sidecar lists are cut the same way, without a report.

**Files that read differently now.** Nothing the writer of this repository can write now is refused. A file that an
earlier writer could write and that is now refused whole: an a3t.json above 8 MiB (only through very long free text),
a waveform above 12 MiB (more than 2 h 19 min of five tracks at 150 columns per second, more tracks for shorter, or
more columns per second), a cover above 4 MiB, more than 20 MiB of metadata, or a container a reader cannot vouch for
(data after the segment, an element overrunning its parent). A file that opens but that `verify` now refuses: more
than 1024 cues or loops, 4096 phrases or 256 `myTags` (cut on reading), and more than 512 events (always cut on
reading; `verify` used to pass it silently). A file as the library's files are made today (150 columns per second,
the original and four stems, under two hours, a cover of a few MB) is within every cap.

## Status

The library and the CLI are done. Next: StemDeck reads `.a3mkv` (reader target `a3t-read`), then the A³ Tunes app.
