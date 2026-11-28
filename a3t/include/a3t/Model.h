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
    constexpr int formatVersion = 1;   // a3t.json
    constexpr int sidecarVersion = 2;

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
        juce::var extra;
    };

    // v1.2: how the stems were made. Read as stored, whatever the value; checkProvenance says whether it is one the
    // format knows. Absent members stay absent on a round trip.
    inline constexpr const char* stemSourceMethods[] = { "a3-stem-separator", "ni-stems", "loose-files", "artist-stems", "unknown" };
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

    struct TrackInfo
    {
        juce::String title, artist, album, albumArtist, genre, label, remixer, composer, lyricist,
            comment, isrc, colour, dateAdded, sourceService, sourceId;
        int year = 0, trackNo = 0, discNo = 0, rating = 0, playCount = 0;
        double gainDb = 0.0;
        juce::StringArray myTags;
        AudioInfo audio;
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
}
