// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Attachments.h"

#include <juce_core/juce_core.h>

#include <utility>
#include <vector>

// What a reader spends on a file at most, checked before it spends it (README, "Limits when reading"). libav reads
// every attachment into memory while it opens a Matroska file and keeps about five times the file's metadata for as
// long as the file is open (measured: a 15 MiB attachment took `a3t info` from 37 to 113 MB). So the sizes are
// checked in the container first, and libav itself may read no more than openBudgetBytes while it opens the file.
// The caps keep one open under about 140 MB. The list caps are in Model.h.
namespace a3t
{
    constexpr juce::int64 mebibyte = 1024 * 1024;

    // a3t.json, and a sidecar: the largest legitimate a3t.json, every list at its cap and every tag at its longest,
    // is 2.0 MB; 8 MiB leaves four times that for long free-text fields.
    constexpr juce::int64 maxJsonBytes = 8 * mebibyte;

    // waveform.bin: the suggested 150 columns per second for the original and four stems over two hours is
    // 16 + 5 x 150 x 7200 x 2 = 10800016 bytes; 12 MiB is the cap, which five tracks reach after 2 h 19 min. More
    // tracks or columns fit for proportionally shorter tracks (17 tracks at 150 columns per second: 41 minutes).
    constexpr int longestTrackSeconds = 2 * 60 * 60;
    constexpr int waveformBudgetColumnsPerSecond = 150;
    constexpr juce::int64 maxWaveformBytes = 12 * mebibyte;
    static_assert (maxWaveformBytes >= 16 + (juce::int64) (1 + numStems) * waveformBudgetColumnsPerSecond * longestTrackSeconds * 2);

    // sections.bin: the format's own maximum, 32 + 180000 frames x 32 bytes (two hours at 180 BPM is 21600 frames,
    // 691232 bytes).
    constexpr juce::int64 maxSectionsBytes = 32 + (juce::int64) maxSectionFrames * 32;

    // levels.json: 0.1 s windows of the four stems, a level and a brightness list each, at most 4 bytes a value ("-90,"):
    // two hours are 2.3 MB, 3 h 30 min at most 4032000 bytes. The cap is the one an a3t before levels.json gives any
    // attachment it does not know, so such a reader (the rig's) still opens every file that carries one.
    constexpr juce::int64 maxLevelsBytes = 4 * mebibyte;
    static_assert (maxLevelsBytes >= (juce::int64) (7 * 60 * 60 / 2) * 10 * numStems * 2 * 4);

    // The cover and any attachment a3t does not know (a cover is rarely above 1 MB).
    constexpr juce::int64 maxOtherAttachmentBytes = 4 * mebibyte;
    static_assert (maxLevelsBytes <= maxOtherAttachmentBytes);

    // Everything libav reads into memory at open, summed: every top-level element of the file but the clusters
    // (the audio) and Void padding, so the attachments, tags, chapters, track headers and cues together. It covers a
    // waveform at its cap, a two-hour sections.bin, the largest legitimate a3t.json and a cover at its cap (19504178 bytes, 18.6 MiB).
    constexpr juce::int64 maxContainerMetadataBytes = 20 * mebibyte;
    static_assert (maxContainerMetadataBytes >= maxWaveformBytes + 691232 + 2035730 + maxOtherAttachmentBytes);

    // What libav may read while it opens a file (avformat_open_input and avformat_find_stream_info), counted on the
    // descriptor it reads: the metadata cap, what find_stream_info may read of the audio (its probesize; a file
    // the writer made needs 1.7 MB in all), and 1 MiB for what lies between (element headers, Void padding, the
    // first cluster headers, a 64 KiB read buffer read ahead): 20 + 1 + 1 MiB = 23068672 bytes. Past it the open
    // fails, whatever the scan said. The audio after the open is not counted.
    constexpr juce::int64 openProbeBytes = 1 * mebibyte;
    constexpr juce::int64 openSlackBytes = 1 * mebibyte;
    constexpr juce::int64 openBudgetBytes = maxContainerMetadataBytes + openProbeBytes + openSlackBytes;
    constexpr int maxOpenStreams = 64;                // 17 audio tracks and maxScanAttachments, with room

    // a3t.json's structure, counted before JUCE parses it (it costs memory per value and, for a key it has not
    // seen, an insert into its global string pool, quadratic in the number of distinct keys). The largest
    // legitimate a3t.json has 71028 separators, fewer than 30 keys in an object and fewer than 100 distinct keys.
    constexpr int maxJsonDepth = 64;
    constexpr int maxJsonSeparators = 262144;   // ',' and ':' outside strings
    constexpr int maxJsonObjectKeys = 256;      // in one object, repeats counted
    constexpr int maxJsonDistinctKeys = 1024;   // in the whole text

    // The cap for an attachment of that file name.
    juce::int64 attachmentCap (const juce::String& filename);

    // The container scan's own work: libav keeps at most 64 top-level elements; nothing a3t writes comes near the
    // other counts (a two-hour file has about 1500 clusters and fewer than ten attachments).
    constexpr int maxScanLevel1 = 64;           // loaded top-level elements (SeekHead, Info, Tracks, Cues, ...)
    constexpr int maxScanElements = 262144;     // element headers read in all
    constexpr int maxScanAttachments = 32;
    constexpr int maxScanNameBytes = 1024;      // a longer attachment name is held to the cap for any other attachment
    constexpr int maxEbmlHeaderBytes = 4096;    // the EBML header libav and mkvmerge write is about 40 bytes

    // A cluster, and in a cluster of unknown size a block: libav reads a block into memory whole when the audio is
    // read, after the open budget is lifted, and decoding it costs about seven times its size at once (the packet,
    // the decoded frame and TrackDecoder's float copy: a 31 MiB block of 8-bit mono PCM took a decoder to 225 MB).
    // The library's largest cluster is 1011053 bytes (204 files, at most 733 clusters a file) and libav's muxer
    // closes one at 5 MiB: 8 MiB is eight times the library's largest and keeps a decoder at about 60 MB more.
    // Every Cue has to name a cluster the scan walked, so a seek cannot reach one it did not check.
    // What this bounds is what the scan walks. libav, after an error inside a block, resynchronises byte by byte and
    // can read a cluster the scan never saw, with a block up to its own 256 MiB binary-element cap; the scan does not
    // model that parser. The bound for decoding is that every reader refuses a packet above this cap before it
    // decodes or copies it (av::packetTooLarge): the packet libav already holds is what remains (a 200 MiB hidden
    // block: about 240 MB for the process, against 1.06 GB when it was decoded).
    constexpr juce::int64 maxClusterBytes = 8 * mebibyte;

    // What a container scan found: each attachment's declared size, in file order, the metadata total, and why the
    // scan does not vouch for the structure (empty if it does).
    struct ContainerSizes
    {
        std::vector<std::pair<juce::String, juce::int64>> attachments;
        juce::int64 metadataBytes = 0;
        juce::String structureProblem;
    };

    // An error naming the structure problem, the first attachment above its cap (its name, size and cap) or the total
    // above its cap; empty when everything fits.
    juce::String checkContainerSizes (const ContainerSizes&);

    // The file's Matroska structure read from disk without its payloads, then checkContainerSizes. Empty for a
    // file that fits and for one that is not Matroska. Never throws. Every libav open of the library applies it (on
    // the same file descriptor libav then reads), and bounds what libav may read as well (openBudgetBytes).
    juce::String checkAttachmentSizes (const juce::File&);

    // Why `json` is not handed to the parser (above maxJsonBytes, nested deeper than maxJsonDepth, or beyond one
    // of the structure counts); empty if it may be parsed.
    juce::String jsonLimitProblem (const juce::String& json);

    // The same structure count for a levels document (levels.json), whose lists are long and keys few: nested deeper
    // than 8, more than 2^21 values (six hours of windows are 1728000), more than 64 keys in an object or in all. Its
    // size is checked against its cap.
    juce::String levelsShapeProblem (const juce::String& text);
}
