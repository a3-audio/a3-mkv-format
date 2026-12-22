// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Model.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <optional>
#include <vector>

// The analysis a player would otherwise compute on load, stored beside the audio as two binary attachments
// (format v1.1; the byte layouts are in the README), and the stems' levels as a JSON document (levels.json, added within format 2).
// All are optional: a file without them plays, and the player computes what it needs. The library only stores and
// checks them; it computes none.
namespace a3t
{
    inline constexpr const char* waveformAttachment = "waveform.bin";
    inline constexpr const char* sectionsAttachment = "sections.bin";
    inline constexpr const char* levelsAttachment = "levels.json";
    constexpr int waveformVersion = 1;
    constexpr int sectionsVersion = 1;
    constexpr int levelsVersion = 1;   // of the attachment: a JSON object; its content is a3-analysis' (StemLevelsFile.h)
    constexpr int maxColumnsPerSecond = 1000;   // 2 s across 2000 px, StemDeck's closest zoom
    constexpr int sectionStems = numStems;      // the features are always of the four stems a deck plays
    constexpr int maxSectionFrames = 180000;    // a frame a beat: six hours at 500 BPM (StemDeck's cache cap)

    // Min/max peaks of every audio track of the file (track 0 too, silent or not), in file order, at a fixed
    // number of columns per second: column k covers [k / columnsPerSecond, (k + 1) / columnsPerSecond) of the
    // track, as StemDeck's track-anchored columns do. A file of N seconds has ceil(N * columnsPerSecond) columns.
    struct Waveform
    {
        int tracks = 0;              // 1 to maxAudioTracks; the file's audio track count
        int columnsPerSecond = 0;    // 1 to maxColumnsPerSecond
        std::vector<int8_t> peaks;   // track-major: per track, per column, min then max (sample x 127)

        int columns() const;         // peaks.size() / (2 * tracks)
    };

    // StemDeck's section features (Sections.h `Features`): frame i covers
    // [startSeconds + i * hopSeconds, startSeconds + (i + 1) * hopSeconds); per frame each stem's level and attacks.
    struct SectionFeatures
    {
        double startSeconds = 0.0, hopSeconds = 0.0;
        std::vector<float> rms;      // frame-major, sectionStems per frame
        std::vector<float> onsets;   // frame-major, sectionStems per frame

        int frames() const { return (int) (rms.size() / sectionStems); }
    };

    bool operator== (const Waveform&, const Waveform&);
    bool operator== (const SectionFeatures&, const SectionFeatures&);

    // What a write or an add stores; an empty member stores nothing (and an add keeps what the file has).
    struct AnalysisAttachments
    {
        std::optional<Waveform> waveform;
        std::optional<SectionFeatures> sections;
        std::optional<juce::String> levels;   // the levels document's text (decodeLevels must take it)

        bool empty() const { return ! waveform && ! sections && ! levels; }
    };

    // The attachment bytes of a well-formed value; check with waveformShape / sectionFeaturesShape first.
    juce::MemoryBlock encodeWaveform (const Waveform&);
    juce::MemoryBlock encodeSectionFeatures (const SectionFeatures&);

    // Nothing for bytes that are not a well-formed version 1 blob (a newer version too: compute on load).
    std::optional<Waveform> decodeWaveform (const juce::MemoryBlock&);
    std::optional<SectionFeatures> decodeSectionFeatures (const juce::MemoryBlock&);

    // A levels document: its text, when the bytes are UTF-8 within maxLevelsBytes, pass levelsShapeProblem (Limits.h)
    // and parse as a JSON object; nothing otherwise. What the object holds is the business of its writer (a3-analysis).
    std::optional<juce::String> decodeLevels (const juce::MemoryBlock&);

    // Whether the value can be stored at all: an error text, or empty.
    juce::String waveformShape (const Waveform&);
    juce::String sectionFeaturesShape (const SectionFeatures&);

    // Whether it fits a file of `audioTracks` tracks, `frames` long at `rate`: the waveform covers every track and
    // its column count is within one column of the length; no feature frame starts after the end. Error text, or empty.
    juce::String checkWaveform (const Waveform&, int audioTracks, juce::int64 frames, int rate);
    juce::String checkSectionFeatures (const SectionFeatures&, juce::int64 frames, int rate);

    // The file's attachment, decoded; nothing when it has none, it does not decode, or (waveform) it does not cover
    // the file's audio tracks. Never throws.
    std::optional<Waveform> readWaveform (const juce::File&);
    std::optional<SectionFeatures> readSectionFeatures (const juce::File&);
    std::optional<juce::String> readLevels (const juce::File&);
}
