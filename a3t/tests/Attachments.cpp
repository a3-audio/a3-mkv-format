// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Attachments.h"
#include "a3t/Json.h"
#include "a3t/Reader.h"
#include "a3t/Writer.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <limits>

using namespace a3t;

namespace
{
    constexpr int rate = 44100;
    constexpr juce::int64 frames = 30000;   // 0.68 s
    constexpr int cps = 150;
    const juce::String uuid = "99999999-2222-3333-4444-555555555555";

    WriteRequest requestFor (const TempDir& t)
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, 2, 16, frames, 440.0);
        for (int s = 0; s < numStems; ++s)
            r.stems.push_back (writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, 16, frames, 220.0 + 110.0 * s));
        r.data.uuid = uuid;
        r.data.revision = 3;
        r.cover = t.dir.getChildFile ("cover.png");
        r.cover.replaceWithData (tinyPng, sizeof (tinyPng));
        r.output = t.dir.getChildFile ("song.a3mkv");
        return r;
    }

    juce::File writtenWithout (const TempDir& t)
    {
        const auto r = requestFor (t);
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << result.error;
        return r.output;
    }

    std::vector<std::vector<std::string>> packetsOfAll (const juce::File& file, int tracks)
    {
        std::vector<std::vector<std::string>> all;
        for (int i = 0; i < tracks; ++i)
            all.push_back (packetsOf (file, i, 100000));
        return all;
    }

    juce::uint16 u16At (const juce::MemoryBlock& b, size_t at)
    {
        const auto* p = static_cast<const unsigned char*> (b.getData()) + at;
        return (juce::uint16) (p[0] | (p[1] << 8));
    }

    juce::uint32 u32At (const juce::MemoryBlock& b, size_t at)
    {
        const auto* p = static_cast<const unsigned char*> (b.getData()) + at;
        return (juce::uint32) p[0] | ((juce::uint32) p[1] << 8) | ((juce::uint32) p[2] << 16) | ((juce::uint32) p[3] << 24);
    }

    double f64At (const juce::MemoryBlock& b, size_t at)
    {
        const auto* p = static_cast<const unsigned char*> (b.getData()) + at;
        juce::uint64 bits = 0;
        for (int i = 7; i >= 0; --i)
            bits = (bits << 8) | p[i];
        double d;
        std::memcpy (&d, &bits, sizeof d);
        return d;
    }

    juce::MemoryBlock withByte (juce::MemoryBlock b, size_t at, unsigned char value)
    {
        static_cast<unsigned char*> (b.getData())[at] = value;
        return b;
    }

    void expectVerifyFails (const juce::File& file, const char* contains)
    {
        const auto v = verifyTrack (file);
        EXPECT_FALSE (v.ok) << contains;
        EXPECT_TRUE (v.error.contains (contains)) << v.error;
    }
}

// ---- the blobs ----

TEST (Attachments, WaveformRoundTripsInTheDocumentedLayout)
{
    const auto w = testWaveform (5, cps, frames, rate);
    const auto blob = encodeWaveform (w);
    ASSERT_EQ (blob.getSize(), 16 + w.peaks.size());
    EXPECT_EQ (std::memcmp (blob.getData(), "A3WF", 4), 0);
    EXPECT_EQ (u16At (blob, 4), 1);       // version
    EXPECT_EQ (u16At (blob, 6), 5);       // tracks
    EXPECT_EQ (u32At (blob, 8), (juce::uint32) cps);
    EXPECT_EQ (u32At (blob, 12), (juce::uint32) w.columns());
    // Track-major, min then max: track 0's column 1 is the third and fourth peak byte.
    EXPECT_EQ ((int8_t) static_cast<const char*> (blob.getData())[16 + 2], w.peaks[2]);

    const auto back = decodeWaveform (blob);
    ASSERT_TRUE (back.has_value());
    EXPECT_EQ (*back, w);
    EXPECT_EQ (back->columns(), (int) std::ceil ((double) frames * cps / rate));
}

TEST (Attachments, SectionFeaturesRoundTripInTheDocumentedLayout)
{
    const auto f = testFeatures (7, -0.25, 0.4761904761904762);
    const auto blob = encodeSectionFeatures (f);
    ASSERT_EQ (blob.getSize(), 32 + 7 * 8 * sizeof (float));
    EXPECT_EQ (std::memcmp (blob.getData(), "A3SF", 4), 0);
    EXPECT_EQ (u16At (blob, 4), 1);       // version
    EXPECT_EQ (u16At (blob, 6), 4);       // stems
    EXPECT_EQ (u32At (blob, 8), 7u);      // frames
    EXPECT_EQ (u32At (blob, 12), 0u);     // reserved
    EXPECT_EQ (f64At (blob, 16), -0.25);
    EXPECT_EQ (f64At (blob, 24), 0.4761904761904762);
    // Frame-major, as StemDeck's Frame: rms[4], then onsets[4].
    float firstOnset;
    std::memcpy (&firstOnset, static_cast<const char*> (blob.getData()) + 32 + 4 * sizeof (float), sizeof firstOnset);
    EXPECT_EQ (firstOnset, f.onsets[0]);

    const auto back = decodeSectionFeatures (blob);
    ASSERT_TRUE (back.has_value());
    EXPECT_EQ (*back, f);
    EXPECT_EQ (back->frames(), 7);
}

TEST (Attachments, DecodeRefusesWhatIsNotAVersionOneBlob)
{
    const auto w = encodeWaveform (testWaveform (2, cps, frames, rate));
    EXPECT_FALSE (decodeWaveform (withByte (w, 0, 'X')));
    EXPECT_FALSE (decodeWaveform (withByte (w, 4, 2)));                          // version 2
    EXPECT_FALSE (decodeWaveform (withByte (w, 6, 0)));                          // no tracks
    EXPECT_FALSE (decodeWaveform (withByte (w, 6, 18)));                         // 18 tracks
    EXPECT_FALSE (decodeWaveform (withByte (withByte (w, 8, 0), 9, 0)));         // 0 columns per second
    EXPECT_FALSE (decodeWaveform (juce::MemoryBlock (w.getData(), w.getSize() - 1)));
    auto longer = w;
    longer.append ("\0", 1);
    EXPECT_FALSE (decodeWaveform (longer));
    EXPECT_FALSE (decodeWaveform (juce::MemoryBlock()));

    const auto f = encodeSectionFeatures (testFeatures (3));
    EXPECT_FALSE (decodeSectionFeatures (withByte (f, 3, 'X')));
    EXPECT_FALSE (decodeSectionFeatures (withByte (f, 4, 2)));                   // version 2
    EXPECT_FALSE (decodeSectionFeatures (withByte (f, 6, 5)));                   // five stems
    EXPECT_FALSE (decodeSectionFeatures (juce::MemoryBlock (f.getData(), f.getSize() - 4)));
    auto badHop = testFeatures (3);
    badHop.hopSeconds = 0.0;
    EXPECT_FALSE (decodeSectionFeatures (encodeSectionFeatures (badHop)));
    auto nanLevel = testFeatures (3);
    nanLevel.rms[5] = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE (decodeSectionFeatures (encodeSectionFeatures (nanLevel)));
}

TEST (Attachments, DecodeRefusesHugeHeadersBeforeReadingAnyPeaks)
{
    // Every header field at its maximum, and nothing behind it: refused on the header alone.
    juce::MemoryBlock allOnes (16);
    allOnes.fillWith (0xff);
    std::memcpy (allOnes.getData(), "A3WF", 4);
    allOnes[4] = 1;
    allOnes[5] = 0;
    EXPECT_FALSE (decodeWaveform (allOnes));
    // A valid rate, but 65535 tracks of 2^32 - 1 columns claimed by a 16 byte blob.
    auto claims = allOnes;
    claims[8] = 100;
    claims[9] = claims[10] = claims[11] = 0;
    EXPECT_FALSE (decodeWaveform (claims));

    auto tooManyFrames = encodeSectionFeatures (testFeatures (1));
    const juce::uint32 frames = (juce::uint32) maxSectionFrames + 1;
    for (int i = 0; i < 4; ++i)
        tooManyFrames[8 + i] = (char) (frames >> (8 * i));
    EXPECT_FALSE (decodeSectionFeatures (tooManyFrames));
}

TEST (Attachments, DecodeRefusesAnInfiniteStartOrHopAndIgnoresTheReservedField)
{
    auto infiniteStart = testFeatures (2);
    infiniteStart.startSeconds = std::numeric_limits<double>::infinity();
    EXPECT_FALSE (decodeSectionFeatures (encodeSectionFeatures (infiniteStart)));
    auto infiniteHop = testFeatures (2);
    infiniteHop.hopSeconds = std::numeric_limits<double>::infinity();
    EXPECT_FALSE (decodeSectionFeatures (encodeSectionFeatures (infiniteHop)));

    const auto reserved = withByte (withByte (encodeSectionFeatures (testFeatures (2)), 12, 0x5a), 15, 0xa5);
    const auto back = decodeSectionFeatures (reserved);
    ASSERT_TRUE (back.has_value());
    EXPECT_EQ (*back, testFeatures (2));
}

TEST (Attachments, AStoredMinusOneTwentyEightIsAccepted)
{
    auto w = testWaveform (1, 100, 20000, rate);
    w.peaks[0] = -128;
    EXPECT_EQ (decodeWaveform (encodeWaveform (w)), w);
}

TEST (Attachments, TheColumnRuleIsWithinOneColumnOfTheExactLength)
{
    constexpr juce::int64 handFrames = 20000;   // 45.35 columns at 100 per second
    EXPECT_EQ (checkWaveform (testWaveform (2, 100, handFrames, rate, -1), 2, handFrames, rate), "");   // 45
    EXPECT_EQ (checkWaveform (testWaveform (2, 100, handFrames, rate, 0), 2, handFrames, rate), "");    // 46
    const auto over = checkWaveform (testWaveform (2, 100, handFrames, rate, 1), 2, handFrames, rate);  // 47
    EXPECT_TRUE (over.contains ("47 columns")) << over;
    EXPECT_TRUE (over.contains ("45.35")) << over;
    const auto under = checkWaveform (testWaveform (2, 100, handFrames, rate, -2), 2, handFrames, rate);  // 44
    EXPECT_FALSE (under.isEmpty());
}

// ---- a3t.json's pointers ----

TEST (Attachments, PointersRoundTripThroughA3tJsonAndKeepUnknownKeys)
{
    A3tData d;
    d.uuid = uuid;
    auto* extra = new juce::DynamicObject();
    extra->setProperty ("future", 1);
    d.analysis.waveform = AttachmentRef { "waveform.bin", 1, juce::var (extra) };
    d.analysis.sections = AttachmentRef { "sections.bin", 1, {} };
    const auto text = serialise (d);
    EXPECT_TRUE (text.contains ("\"waveform\"")) << text;
    const auto back = parse (text);
    ASSERT_EQ (back.status, Status::ok);
    EXPECT_TRUE (back.data == d);
    ASSERT_TRUE (back.data.analysis.waveform.has_value());
    EXPECT_EQ (back.data.analysis.waveform->attachment, "waveform.bin");
    EXPECT_EQ (back.data.analysis.sections->version, 1);
}

// ---- writing and reading ----

TEST (Attachments, AWrittenFileCarriesBothBlobsAndPointsToThem)
{
    TempDir t;
    auto r = requestFor (t);
    r.attachments.waveform = testWaveform (5, cps, frames, rate);
    r.attachments.sections = testFeatures (6);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;

    EXPECT_EQ (readWaveform (r.output), r.attachments.waveform);
    EXPECT_EQ (readSectionFeatures (r.output), r.attachments.sections);
    const auto opened = openTrack (r.output);
    ASSERT_EQ (opened.status, Status::ok);
    ASSERT_TRUE (opened.data.analysis.waveform.has_value());
    EXPECT_EQ (opened.data.analysis.waveform->attachment, waveformAttachment);
    EXPECT_EQ (opened.data.analysis.waveform->version, waveformVersion);
    ASSERT_TRUE (opened.data.analysis.sections.has_value());
    EXPECT_EQ (opened.data.analysis.sections->attachment, sectionsAttachment);
    EXPECT_EQ (opened.data.analysis.sections->version, sectionsVersion);
    const auto streams = streamsOf (r.output);
    ASSERT_NE (attachmentNamed (streams, "waveform.bin"), nullptr);
    EXPECT_EQ (attachmentNamed (streams, "waveform.bin")->mimetype, "application/octet-stream");
    EXPECT_NE (attachmentNamed (streams, "sections.bin"), nullptr);
    EXPECT_NE (attachmentNamed (streams, "cover.png"), nullptr);
    const auto v = verifyTrack (r.output);
    EXPECT_TRUE (v.ok) << v.error;
}

TEST (Attachments, AFileWithoutThemReadsAsNothingAndStillPlays)
{
    TempDir t;
    const auto file = writtenWithout (t);
    EXPECT_FALSE (readWaveform (file).has_value());
    EXPECT_FALSE (readSectionFeatures (file).has_value());
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    EXPECT_FALSE (opened.data.analysis.waveform.has_value());
    EXPECT_FALSE (opened.data.analysis.sections.has_value());
    EXPECT_FALSE (serialise (opened.data).contains ("waveform"));
    EXPECT_EQ (decodeAll (file, 0).at (0).size(), (size_t) frames);
}

TEST (Attachments, PointersAreFileFactsNotTheCallers)
{
    TempDir t;
    auto r = requestFor (t);
    r.data.analysis.waveform = AttachmentRef { "elsewhere.bin", 7, {} };
    ASSERT_TRUE (writeTrack (r).ok);
    EXPECT_FALSE (openTrack (r.output).data.analysis.waveform.has_value());
}

TEST (Attachments, TheWriterRefusesAWaveformThatDoesNotFitTheFile)
{
    TempDir t;
    auto r = requestFor (t);
    r.attachments.waveform = testWaveform (4, cps, frames, rate);   // the file has five tracks
    auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("4 tracks")) << result.error;
    EXPECT_FALSE (r.output.exists());

    r.attachments.waveform = testWaveform (5, cps, frames, rate, 2);
    result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("columns")) << result.error;
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));

    r.attachments.waveform = testWaveform (5, cps, frames, rate, -1);   // within one column
    result = writeTrack (r);
    EXPECT_TRUE (result.ok) << result.error;
}

TEST (Attachments, TheWriterRefusesFeaturesBeyondTheEndOfTheFile)
{
    TempDir t;
    auto r = requestFor (t);
    r.attachments.sections = testFeatures (8, 0.0, 0.1);   // the eighth frame starts at 0.7 s, the file ends at 0.68 s
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("sections.bin")) << result.error;
    EXPECT_FALSE (r.output.exists());
}

TEST (Attachments, ASilentOriginalFileTakesAWaveformOfAllItsTracks)
{
    TempDir t;
    auto r = requestFor (t);
    r.original = juce::File();
    r.noOriginal = true;
    r.attachments.waveform = testWaveform (5, cps, frames, rate);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_EQ (readWaveform (r.output)->tracks, 5);
}

// ---- verify on files not written by the writer ----

TEST (Attachments, VerifyRejectsAWaveformMoreThanOneColumnOffTheLength)
{
    TempDir t;
    constexpr juce::int64 handFrames = 20000;   // 0.4535 s: 45.35 columns at 100 per second
    const auto good = writeTestA3mkv (t.dir, 4, false, handFrames, {}, "good.a3mkv",
                                      { { "waveform.bin", encodeWaveform (testWaveform (5, 100, handFrames, rate)) } });
    const auto v = verifyTrack (good);
    EXPECT_TRUE (v.ok) << v.error;

    const auto off = writeTestA3mkv (t.dir, 4, false, handFrames, {}, "off.a3mkv",
                                     { { "waveform.bin", encodeWaveform (testWaveform (5, 100, handFrames, rate, 2)) } });
    expectVerifyFails (off, "columns");
}

TEST (Attachments, VerifyRejectsAWaveformOfTheWrongTrackCount)
{
    TempDir t;
    const auto file = writeTestA3mkv (t.dir, 4, false, 20000, {}, "tracks.a3mkv",
                                      { { "waveform.bin", encodeWaveform (testWaveform (4, 100, 20000, rate)) } });
    expectVerifyFails (file, "4 tracks");
}

TEST (Attachments, VerifyRejectsAnUndecodableBlobAndMissingOrStrayPointers)
{
    TempDir t;
    const auto blob = encodeWaveform (testWaveform (3, 100, 20000, rate));
    const auto newer = writeTestA3mkv (t.dir, 2, false, 20000, {}, "newer.a3mkv", { { "waveform.bin", withByte (blob, 4, 2) } });
    expectVerifyFails (newer, "waveform.bin");

    const auto unpointed = writeTestA3mkv (t.dir, 2, false, 20000, {}, "unpointed.a3mkv", { { "waveform.bin", blob, false } });
    expectVerifyFails (unpointed, "waveform.bin");

    const auto features = encodeSectionFeatures (testFeatures (2));
    const auto ok = writeTestA3mkv (t.dir, 2, false, 20000, {}, "ok.a3mkv",
                                    { { "waveform.bin", blob }, { "sections.bin", features } });
    const auto v = verifyTrack (ok);
    EXPECT_TRUE (v.ok) << v.error;
}

TEST (Attachments, VerifyRejectsAPointerToAnAttachmentTheFileDoesNotHave)
{
    TempDir t;
    const auto file = writeTestA3mkv (t.dir, 2, false, 20000, {}, "pointing.a3mkv",
                                      { { "sections.bin", encodeSectionFeatures (testFeatures (2)) } });
    ASSERT_TRUE (verifyTrack (file).ok);
    // a3t.json now points at a waveform.bin the file does not carry (the attachment's own name is unquoted).
    patchBytes (file, "\"sections\": {", "\"waveform\": {");
    patchBytes (file, "\"sections.bin\"", "\"waveform.bin\"");
    ASSERT_TRUE (openTrack (file).data.analysis.waveform.has_value());
    expectVerifyFails (file, "waveform.bin");
}

// ---- adding to an existing file ----

TEST (Attachments, AddAppendsBothWithoutTouchingTheAudio)
{
    TempDir t;
    const auto file = writtenWithout (t);
    const auto before = openTrack (file).data;
    const auto packets = packetsOfAll (file, 5);

    AnalysisAttachments add;
    add.waveform = testWaveform (5, cps, frames, rate);
    add.sections = testFeatures (6);
    const auto result = addAttachments (file, add);
    ASSERT_TRUE (result.ok) << result.error;

    EXPECT_EQ (packetsOfAll (file, 5), packets);
    EXPECT_EQ (readWaveform (file), add.waveform);
    EXPECT_EQ (readSectionFeatures (file), add.sections);
    const auto after = openTrack (file).data;
    EXPECT_EQ (after.uuid, before.uuid);
    EXPECT_EQ (after.revision, before.revision);
    EXPECT_TRUE (after.analysis.waveform.has_value());
    EXPECT_TRUE (after.analysis.sections.has_value());
    EXPECT_NE (attachmentNamed (streamsOf (file), "cover.png"), nullptr);
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Attachments, AddOneKeepsTheOtherAndReplacesItsOwn)
{
    TempDir t;
    const auto file = writtenWithout (t);
    AnalysisAttachments first;
    first.waveform = testWaveform (5, cps, frames, rate);
    first.sections = testFeatures (6);
    ASSERT_TRUE (addAttachments (file, first).ok);

    AnalysisAttachments second;
    second.waveform = testWaveform (5, 100, frames, rate);
    const auto result = addAttachments (file, second);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_EQ (readWaveform (file), second.waveform);
    EXPECT_EQ (readSectionFeatures (file), first.sections);
    int waveforms = 0;
    for (const auto& s : streamsOf (file))
        waveforms += s.filename == "waveform.bin" ? 1 : 0;
    EXPECT_EQ (waveforms, 1);
}

TEST (Attachments, AddToAFileOfSevenTracksWithASilentOriginal)
{
    TempDir t;
    const auto file = writeTestA3mkv (t.dir, 6, true, 20000);
    const auto packets = packetsOfAll (file, 7);
    AnalysisAttachments add;
    add.waveform = testWaveform (7, 100, 20000, rate);
    const auto result = addAttachments (file, add);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_EQ (packetsOfAll (file, 7), packets);
    EXPECT_EQ (readWaveform (file)->tracks, 7);
    EXPECT_EQ (openTrack (file).data.track.audio.source, noOriginalSource);
}

TEST (Attachments, AddRefusesWhatDoesNotFitAndLeavesTheFileAlone)
{
    TempDir t;
    const auto file = writtenWithout (t);
    const auto before = bytesOf (file);

    AnalysisAttachments wrongTracks;
    wrongTracks.waveform = testWaveform (6, cps, frames, rate);
    auto result = addAttachments (file, wrongTracks);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("6 tracks")) << result.error;

    result = addAttachments (file, {});
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("nothing")) << result.error;

    EXPECT_EQ (bytesOf (file), before);
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Attachments, ARewriteKeepsBothAndTheirPointers)
{
    TempDir t;
    auto r = requestFor (t);
    r.attachments.waveform = testWaveform (5, cps, frames, rate);
    r.attachments.sections = testFeatures (6);
    ASSERT_TRUE (writeTrack (r).ok);

    auto data = openTrack (r.output).data;
    data.analysis.waveform.reset();   // a caller that knows nothing of them, as an older merge
    data.analysis.sections.reset();
    data.track.title = "Renamed";
    const auto result = rewriteMetadata (r.output, data);
    ASSERT_TRUE (result.ok) << result.error;
    const auto after = openTrack (r.output).data;
    EXPECT_EQ (after.track.title, "Renamed");
    EXPECT_TRUE (after.analysis.waveform.has_value());
    EXPECT_TRUE (after.analysis.sections.has_value());
    EXPECT_EQ (readWaveform (r.output), r.attachments.waveform);
    EXPECT_EQ (readSectionFeatures (r.output), r.attachments.sections);
}
