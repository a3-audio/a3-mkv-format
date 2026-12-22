// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Json.h"

namespace a3t
{
    // Audio track 0 is the original, track n >= 1 is stem n; a file may hold any number of tracks.
    struct TrackLayout
    {
        int audioTracks = 0;
        int sampleRate = 0;           // of the first audio track
        juce::int64 lengthFrames = 0; // of the first audio track, exact

        int stemCount() const { return audioTracks > 0 ? audioTracks - 1 : 0; }
        // The deck lane `slot` (0..numStems-1) has its stem in the file: audio track slot + 1 exists.
        bool hasStem (int slot) const { return slot >= 0 && slot < numStems && slot < stemCount(); }
    };

    struct OpenResult
    {
        Status status = Status::none;
        A3tData data;
        TrackLayout layout;
        juce::String error;           // none: why, when the file was refused for a limit; ok: why no sidecar was taken
        juce::StringArray overLimit;  // ok: the lists a3t.json holds beyond the reader's caps (Loaded::overLimit)
        juce::File appliedSidecar;   // openTrackWithSidecar: the sidecar overlaid on data; none if no file
    };

    // ok: a3t.json read. damaged: the file has audio but a3t.json is missing or unparsable (the layout
    // is filled, so the original still plays). newer: a3t.json's major is above formatVersion.
    // none: not a readable Matroska file with audio, or one with an attachment above its cap (Limits.h; `error`
    // names it, and nothing of the file was read into memory). Never throws; the file name is never parsed.
    // The length comes from a3t.json, so a normal file is not decoded; only a file without that
    // number is decoded once to count its frames.
    OpenResult openTrack (const juce::File&);

    // data = overlay(file data, sidecar) when the sidecar beside the file (or, for a renamed file,
    // the one in its folder that names its uuid) belongs to it; otherwise data is unchanged and
    // `error` says why. Damaged and newer data never take a sidecar.
    OpenResult openTrackWithSidecar (const juce::File&);

    // What the file's audio is, as text: its uuid, its exact length, and per audio track the codec, rate, channels and
    // the codec's own header (for FLAC the STREAMINFO, which carries the stream's sample count and the MD5 of its
    // samples). The same across every rewrite of the metadata (a3t.json, attachments, in place or whole: the tracks are
    // copied bit for bit), another when a track is added, removed or encoded anew. Nothing when the file does not read
    // as status ok. Reads the head only, never the audio. For a cache that belongs to the audio (a3-analysis' levels).
    std::optional<juce::String> audioIdentity (const juce::File&);
}
