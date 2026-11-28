// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Attachments.h"

#include <juce_core/juce_core.h>

#include <utility>
#include <vector>

// What a reader spends on a file at most, checked before it spends it (README, "Limits when reading"). libav reads
// every attachment into memory while it opens a Matroska file, so the sizes are checked in the container itself
// first: a file with an attachment above its cap is not handed to libav at all. The list caps are in Model.h.
namespace a3t
{
    constexpr juce::int64 mebibyte = 1024 * 1024;

    // a3t.json, and a sidecar: the largest legitimate a3t.json, every list at its cap and every tag at its longest,
    // is 2.0 MB; 8 MiB leaves four times that for long free-text fields.
    constexpr juce::int64 maxJsonBytes = 8 * mebibyte;

    // waveform.bin: the suggested 150 columns per second for the original and four stems over two hours is
    // 16 + 5 x 150 x 7200 x 2 = 10800016 bytes; 16 MiB is the cap. More tracks or columns fit for proportionally
    // shorter tracks (17 tracks at 150 columns per second: 54 minutes; 5 tracks at 1000: 27 minutes).
    constexpr int longestTrackSeconds = 2 * 60 * 60;
    constexpr int waveformBudgetColumnsPerSecond = 150;
    constexpr juce::int64 maxWaveformBytes = 16 * mebibyte;
    static_assert (maxWaveformBytes >= 16 + (juce::int64) (1 + numStems) * waveformBudgetColumnsPerSecond * longestTrackSeconds * 2);

    // sections.bin: the format's own maximum, 32 + 180000 frames x 32 bytes.
    constexpr juce::int64 maxSectionsBytes = 32 + (juce::int64) maxSectionFrames * 32;

    // The cover and any attachment a3t does not know.
    constexpr juce::int64 maxOtherAttachmentBytes = 16 * mebibyte;

    // Everything libav reads into memory at open, summed: every top-level element of the file but the clusters
    // (the audio) and Void padding, so the attachments, tags, chapters, track headers and cues together. libav holds
    // about 3.5 times this for as long as the file is open, once per open (StemDeck opens a file once per stem).
    // a3t.json, waveform.bin and sections.bin at their caps come to 29.5 MiB.
    constexpr juce::int64 maxContainerMetadataBytes = 32 * mebibyte;
    static_assert (maxContainerMetadataBytes >= maxJsonBytes + maxWaveformBytes + maxSectionsBytes);

    // a3t.json's structure, counted before JUCE parses it (it costs memory per value and, for a key it has not
    // seen, an insert into its global string pool, quadratic in the number of distinct keys). The largest
    // legitimate a3t.json has 71028 separators, fewer than 30 keys in an object and fewer than 100 distinct keys.
    constexpr int maxJsonDepth = 64;
    constexpr int maxJsonSeparators = 262144;   // ',' and ':' outside strings
    constexpr int maxJsonObjectKeys = 256;      // in one object, repeats counted
    constexpr int maxJsonDistinctKeys = 1024;   // in the whole text

    // The cap for an attachment of that file name.
    juce::int64 attachmentCap (const juce::String& filename);

    // What a container scan found: each attachment's declared size, in file order, and the metadata total.
    struct ContainerSizes
    {
        std::vector<std::pair<juce::String, juce::int64>> attachments;
        juce::int64 metadataBytes = 0;
    };

    // An error naming the first attachment above its cap (its name, size and cap) or the total above its cap; empty
    // when everything fits.
    juce::String checkContainerSizes (const ContainerSizes&);

    // The file's Matroska structure read from disk without its payloads, then checkContainerSizes. Empty for a
    // file that fits and for one that is not Matroska. Never throws. Every reader of the library applies it before
    // it hands a file to libav.
    juce::String checkAttachmentSizes (const juce::File&);

    // Why `json` is not handed to the parser (above maxJsonBytes, nested deeper than maxJsonDepth, or beyond one
    // of the structure counts); empty if it may be parsed.
    juce::String jsonLimitProblem (const juce::String& json);
}
