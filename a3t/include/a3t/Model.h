// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Events.h"

#include <juce_core/juce_core.h>

#include <array>
#include <optional>
#include <vector>

// The in-memory form of a3t.json: what a track file carries besides its audio.
namespace a3t
{
    constexpr int numStems = 4;   // the stems a deck plays (and a3t.json labels); a file may hold more
    constexpr int maxStems = 16;
    constexpr int maxAudioTracks = 1 + maxStems;
    inline constexpr const char* noOriginalSource = "none";   // track.audio.source of a file with a silent track 0

    // Position is meaning: audio track 0 is the Original, track n >= 1 is Stem n.
    juce::String trackName (int audioTrack);
    // a3t.json. 2 (2026-12-20): a shot's speed and elevRate are note-value tokens ("1/4", "1/8t", "2/1"), no longer
    // the x1/4..x4 numbers of 1; a 1 file still reads, its speeds as the shape's default.
    constexpr int formatVersion = 2;
    // The sidecar. 3 (2026-12-20): its events carry the note-value speeds of a3t.json 2. It shares its name with a loose
    // set's events file (a3-analysis, version 2), which reads a higher version as newer and leaves it alone: keep this
    // number above that one.
    constexpr int sidecarVersion = 3;

    struct Key
    {
        juce::String camelot, musical;
        double confidence = 0.0;
        juce::var extra;   // unknown keys, kept on rewrite (as on every struct below that has one)
    };

    struct Grid
    {
        double firstBeat = 0.0, bpm = 0.0;
        int beatsPerBar = 4;
        int gridVersion = 2;
        bool corrected = false;
        std::optional<juce::String> method;   // v1.2: how the grid was found, one of gridMethods
        juce::var extra;   // e.g. "segments", reserved for a later minor version (spec 9)
    };

    struct Loudness
    {
        double lufs = 0.0, peakDb = 0.0;
        juce::var extra;
    };

    // a3t.json's pointer to an analysis attachment (Attachments.h). The writer sets it from the attachments it
    // actually writes, whatever the caller's data says: present exactly when the attachment is.
    struct AttachmentRef
    {
        juce::String attachment;
        int version = 0;
        juce::var extra;
    };

    struct Analysis
    {
        std::optional<double> bpm;
        std::optional<Key> key;
        std::optional<Grid> grid;
        std::optional<Loudness> loudness;
        std::optional<AttachmentRef> waveform, sections;   // v1.1; a reader without them computes on load
        std::optional<AttachmentRef> levels;               // format 2, added 2026-12: levels.json (a3-analysis)
        juce::var extra;
    };

    // v1.2: how the stems were made. Read as stored, whatever the value; checkProvenance says whether it is one the
    // format knows. Absent members stay absent on a round trip. One exception: retiredStemSourceMethod, a value the
    // format no longer knows, which files in a library may still carry, is read as "unknown" (and so written, should
    // the file be rewritten); reading never rewrites a file.
    inline constexpr const char* stemSourceMethods[] = { "a3-stem-separator", "loose-files", "artist-stems", "unknown" };
    inline constexpr const char* retiredStemSourceMethod = "ni-stems";
    inline constexpr const char* gridMethods[] = { "btrack", "manual", "unknown" };
    inline constexpr const char* separatorMethod = "a3-stem-separator";

    struct StemSource
    {
        juce::String method;                        // required: one of stemSourceMethods
        std::optional<juce::String> modelSet;       // e.g. "space4"; meaningful for separatorMethod only
        std::optional<juce::String> separatorVersion;   // e.g. a git describe
        std::optional<juce::String> createdAt;      // ISO-8601 UTC, "2026-10-29T19:24:10Z"
        juce::var extra;
    };

    struct AudioInfo
    {
        int sampleRate = 0, bitDepth = 0, channels = 0;
        juce::int64 bitrate = 0;
        juce::String codec, source;
        double lengthSeconds = 0.0;
    };

    // v1.3: one tag of the source file, as it was read there (name and value verbatim, case kept). checkTags says
    // whether it fits the limits; the reader keeps it as stored either way.
    struct SourceTag
    {
        juce::String name, value;
        juce::var extra;
    };
    constexpr int maxSourceTags = 256, maxTagNameBytes = 256, maxTagValueBytes = 4096;

    struct TrackInfo
    {
        juce::String title, artist, album, albumArtist, genre, label, remixer, composer, lyricist,
            comment, isrc, colour, dateAdded, sourceService, sourceId;
        int year = 0, trackNo = 0, discNo = 0, rating = 0, playCount = 0;
        double gainDb = 0.0;
        juce::StringArray myTags;
        AudioInfo audio;
        std::vector<SourceTag> tags;   // v1.3: every tag of the source file, in order, duplicates kept; empty = absent
        juce::var trackExtra;   // unknown keys of "track", kept on rewrite
    };

    struct Cue
    {
        enum class Kind { hot, memory, load } kind = Kind::memory;
        int slot = -1;
        double time = 0.0;
        juce::String colour, name;
        juce::var extra;
    };

    struct Loop
    {
        int slot = -1;
        double in = 0.0, out = 0.0;
        juce::String colour, name;
        bool active = false;
        juce::var extra;
    };

    struct Phrase
    {
        enum class Kind { intro, up, down, chorus, bridge, outro } kind = Kind::intro;
        enum class Mood { high, mid, low } mood = Mood::mid;
        double start = 0.0, end = 0.0;
        juce::String label;
        juce::var extra;
    };

    struct StemLabel
    {
        juce::String label, colour;
        juce::var extra;
    };

    // The longest lists a reader keeps (maxSourceTags and maxEvents too); the writer refuses longer ones (README,
    // "Limits when reading"). Hot cues have 16 slots, memory cues and loops have no format limit but no deck shows
    // a thousand; a phrase is at least a bar, and 4096 bars are two hours at 136 BPM.
    constexpr int maxCues = 1024, maxLoops = 1024, maxPhrases = 4096, maxMyTags = 256;

    struct A3tData
    {
        juce::String uuid;
        int revision = 0;
        TrackInfo track;
        Analysis analysis;
        std::optional<StemSource> stemSource;   // v1.2
        std::array<StemLabel, numStems> stems;
        std::vector<Cue> cues;
        std::vector<Loop> loops;
        std::vector<Phrase> phrases;
        std::vector<Event> events;
        juce::var extra;   // unknown top-level keys
    };

    // The writer records the original's length as seconds at its own rate, which round-trips to the exact
    // frame count; this is that count at sampleRate, rescaled as the writer does. 0 without a record.
    juce::int64 lengthFramesAt (const AudioInfo&, int sampleRate);

    juce::String newUuid();   // random, lower-case, 8-4-4-4-12
    // The one order every section is kept in: cues by (time, hot < memory < load, slot),
    // loops by (in, slot), phrases by start, events as EventList sorts them. Stable.
    void canonicalOrder (A3tData&);
    bool operator== (const A3tData&, const A3tData&);   // field-wise; used by tests and the merge

    bool isStemSourceMethod (const juce::String&);
    bool isGridMethod (const juce::String&);
    bool isUtcTimestamp (const juce::String&);   // YYYY-MM-DDTHH:MM:SS[.fraction]Z

    // The v1.2 fields (stemSource, analysis.grid.method) against what the format allows: a value the format does not
    // know, a missing method, a createdAt that is not a UTC timestamp, or a value of the wrong type (which the reader
    // keeps among the unknown keys). An error naming the field, or empty. The writer and verifyTrack apply it.
    juce::String checkProvenance (const A3tData&);

    // Strict UTF-8: no overlong forms, surrogates or code points above U+10FFFF.
    bool isValidUtf8 (const char* bytes);

    // track.tags (v1.3) against the limits: at most maxSourceTags entries; a name of 1 to maxTagNameBytes bytes without
    // '='; a value of 0 to maxTagValueBytes bytes; both valid UTF-8 without control characters (Unicode Cc: U+0000 to
    // U+001F and U+007F to U+009F, TAB and LF included). A list the reader could not take (kept among the unknown
    // keys) is refused too. An error naming the entry, track.tags[i], or empty.
    juce::String checkTags (const TrackInfo&);

    // Sets track.tags as a whole; a stored list the reader could not take (kept among the unknown keys) goes too.
    void replaceTags (TrackInfo&, std::vector<SourceTag>);

    // Every list within the cap a reader keeps (maxCues, maxLoops, maxPhrases, maxEvents, maxMyTags; track.tags is
    // checkTags'): an error naming the list, or empty.
    juce::String checkListSizes (const A3tData&);

    // Every event's path and width within the format's rules (Events.h: finite, increasing offsets, at most
    // maxPathPoints, width 0..360 degrees) and the file's path points within maxPathPointsPerFile: an error naming the event, or empty.
    juce::String checkEventPaths (const A3tData&);

    // Everything the format restricts beyond its types: checkProvenance, checkTags, checkListSizes, then checkEventPaths. The writer,
    // addToTrack and verifyTrack apply it.
    juce::String checkValues (const A3tData&);
}
