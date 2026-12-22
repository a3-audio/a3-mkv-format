// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Attachments.h"
#include "a3t/Model.h"

#include <juce_core/juce_core.h>

#include <array>
#include <optional>
#include <vector>

namespace a3t
{
    // keep: the original's packets are copied and the stems keep their rate and depth.
    // Otherwise every track becomes FLAC at sampleRate / bitDepth.
    struct ConvertTarget
    {
        bool keep = true;
        int sampleRate = 44100;
        int bitDepth = 24;
        static ConvertTarget flac44k24() { return { false, 44100, 24 }; }
    };

    // Track 0 is `original`, or, with noOriginal, digital silence as long as the stems (FLAC at the first stem's rate,
    // kept depth and channels, or at the conversion target); exactly one of the two. stems[n - 1] is Stem n: 0 to
    // maxStems entries, position is meaning. An empty File is a silent stem (generated like the silent original, from the
    // first real stem, else the original); noOriginal needs at least one stem, and a request with no real audio at all
    // (all stems empty, no original) is refused.
    // Space left before the first cluster of every file written, so that a save of a3t.json, the attachments, tags and
    // chapters (a cover, lyrics, a waveform) is written in place and never copies the audio.
    constexpr juce::int64 defaultHeadReserve = 5 * 1024 * 1024;

    struct WriteRequest
    {
        juce::File original;
        bool noOriginal = false;
        std::vector<juce::File> stems;
        A3tData data;
        ConvertTarget convert;
        juce::File cover;   // optional: JPEG or PNG
        AnalysisAttachments attachments;   // optional: waveform.bin and sections.bin; must fit the file (checkWaveform, ...)
        juce::File output;
        juce::int64 headReserve = defaultHeadReserve;   // bytes of Void kept before the first cluster; 0: none
        // data.stemSource and data.analysis.grid->method (v1.2) and data.track.tags (v1.3) are written as given;
        // checkValues must pass.
    };

    struct WriteResult
    {
        bool ok = false;
        juce::String error;
    };

    // Writes a unique temporary beside output, verifies it, then renames it over output; an existing output
    // keeps its mode (and owner where permitted), and a symlink is followed, so the file it points to is
    // replaced and the link stays. On any failure
    // output is untouched and the temporary is gone. More than maxEvents events are refused (so is a rewrite).
    // A malformed request (see WriteRequest) is refused before any audio is read or a file is touched. With noOriginal,
    // data.track.audio describes the silent track and its source is noOriginalSource, whatever the caller gave.
    WriteResult writeTrack (const WriteRequest&);

    // Replaces the a3t.json attachment (and the tags and chapters derived from it) of an existing .a3mkv.
    // Every audio track (1 to maxAudioTracks, in order) and the other attachments are copied as packets, bit for
    // bit; attachments libav does not expose (no filename or mimetype) are not carried over. The file is written to
    // a unique temporary beside it, verified as in writeTrack, and renamed over the original (mode, owner and
    // symlinks as in writeTrack).
    // Refused, with the file untouched, unless it opens as status ok, data.uuid is its uuid, and its audio tracks
    // pass verifyTrack's stream checks (count, names, default flag, codecs): a rewrite never repairs. A copied
    // waveform.bin or sections.bin of a newer version (or one that does not decode) fails the verification, so such a
    // file is refused too; an analysis pointer without its attachment is dropped (the writer sets the pointers).
    // data.track.audio is the file's (taken from it, not from data, so a silent original keeps source "none");
    // data.revision is stored as given.
    //
    // The head is written in place, over the reserve before the first cluster, when the new one fits: the audio is not
    // read or written, the file keeps its length and its inode, and a save takes milliseconds. A head that does not fit
    // (or a file without a reserve) is written as below.
    WriteResult rewriteMetadata (const juce::File& a3mkv, const A3tData& data);

    // As rewriteMetadata, but always a new file renamed over the old one, so that a second name (a hard link) made
    // before keeps the file as it was. For a caller that needs that way back; it copies the audio and takes seconds.
    WriteResult rewriteMetadataWhole (const juce::File& a3mkv, const A3tData& data);

    // (Its own name, not an overload: a caller binds rewriteMetadataWhole to a std::function.)
    // rewriteMetadataWhole with `attachments` put in place of the file's of the same name (and the rest kept), as
    // addAttachments stores them: a caller that keeps a hard link as its way back can store analysis too.
    WriteResult rewriteMetadataWholeWith (const juce::File& a3mkv, const A3tData& data, const AnalysisAttachments& attachments);

    // Stores the given waveform.bin and/or sections.bin in an existing .a3mkv, replacing an attachment of the same name
    // and keeping the rest; a3t.json gains the pointers and is otherwise unchanged (revision included, so the rig's
    // sidecar still compares as before). Done as rewriteMetadata does it: the audio is copied packet for packet, and the
    // same refusals apply. Refused, with the file untouched, when there is nothing to add or a blob does not fit the
    // file (checkWaveform, checkSectionFeatures).
    WriteResult addAttachments (const juce::File& a3mkv, const AnalysisAttachments&);

    // What addToTrack stores; an empty member changes nothing.
    struct TrackAdditions
    {
        AnalysisAttachments attachments;
        std::optional<StemSource> stemSource;     // replaces a3t.json's stemSource as a whole
        std::optional<juce::String> gridMethod;   // sets analysis.grid.method; the file must have a grid
        std::optional<std::vector<SourceTag>> tags;   // replaces track.tags as a whole (v1.3)

        bool empty() const { return attachments.empty() && ! stemSource && ! gridMethod && ! tags; }
    };

    // addAttachments, extended by the v1.2 fields and track.tags: a3t.json changes in these fields and the attachments'
    // pointers only (revision included). Refused, with the file untouched, when there is nothing to add, a value fails
    // checkValues, a grid method is given for a file without analysis.grid, or as addAttachments refuses.
    WriteResult addToTrack (const juce::File& a3mkv, const TrackAdditions&);

    // How far a stem may be from the original's length and still be added: a separator pads to its model's block
    // size, so its stems come back a few frames off. 2048 frames is 46 ms at 44.1 kHz; a stem further off is the
    // wrong stem, not a padded one.
    constexpr juce::int64 defaultStemLengthTolerance = 2048;

    // The four stems of a track whose file holds the original only (Plan zero: the track enters the library after its
    // first analysis, the separated stems arrive later).
    struct AddStemsRequest
    {
        std::array<juce::File, numStems> stems;   // Stem 1..4, all four required, any format the writer reads
        std::optional<std::array<juce::String, numStems>> labels;   // a3t.json stems[n].label; unset keeps the file's
        std::optional<StemSource> stemSource;     // replaces a3t.json's stemSource; unset keeps the file's
        // The waveform of the five-track file (the file's own covers the original alone and is dropped either way:
        // waveform.bin must cover every audio track) and the stems' section features. Both must fit the file. The
        // file's own levels.json is dropped too (it cannot be of these stems); `attachments.levels` stores new ones.
        AnalysisAttachments attachments;
        juce::int64 lengthToleranceFrames = defaultStemLengthTolerance;
    };

    struct AddStemsResult : WriteResult
    {
        bool droppedWaveform = false;   // the file's single-track waveform.bin went; the caller computes a new one
    };

    // Adds Stem 1..4 to an existing .a3mkv that holds the original only, as a freshly written five-track file would
    // hold them (FLAC, named by position, at the original's rate; a stem that is not FLAC with millisecond blocks, or
    // not the original's exact length, is encoded to FLAC at its depth, cut or padded with silence to that length).
    // The original's packets are copied; a3t.json keeps every field, the sidecar beside the file is not touched, and
    // revision is one higher. The file is written to a unique temporary beside it, verified as in writeTrack and
    // renamed over it (mode, owner and symlinks as there); on any failure it is untouched and the temporary is gone.
    // Refused, with the file untouched, when it does not open as status ok with a clean a3t.json (a rewrite does not
    // repair), already holds stems (it is not changed twice), a stem is missing or unreadable, a stem's sample rate is
    // not the file's, or a stem's length is further from the original's than lengthToleranceFrames.
    // Holds an exclusive flock on the set's lock in the cache (lockPathFor, Cache.h; never a file beside the set) for
    // the whole operation and waits for another holder; refused, with nothing written, when that lock cannot be taken
    // (no cache folder). The lock file stays in the cache. rewriteMetadata does not take this lock: callers that edit
    // the same file concurrently take it too.
    AddStemsResult addStems (const juce::File& a3mkv, const AddStemsRequest&);

    // The writer's own checks on an existing file: 1 to 17 audio tracks named by position (Original, Stem 1..16), only the
    // original flagged default, stems (tracks 1 and up) FLAC, all exactly as long as the original (decoded), an a3t.json
    // attachment that reads as status ok, and waveform.bin / sections.bin, where present, decoding, fitting the file and
    // pointed to by a3t.json (and no pointer without its attachment). ok, or the first fault found.
    WriteResult verifyTrack (const juce::File&);
}
