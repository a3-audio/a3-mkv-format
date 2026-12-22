// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// levels.json: the stems' levels document (a3-analysis' StemLevelsFile), stored in the file instead of beside it.
#include "a3t/Attachments.h"
#include "a3t/Json.h"
#include "a3t/Limits.h"
#include "a3t/Reader.h"
#include "a3t/Writer.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

#include <sys/stat.h>
#include <unistd.h>

#include <string>

using namespace a3t;

namespace
{
    constexpr int rate = 44100;
    constexpr juce::int64 frames = 30000;
    const juce::String uuid = "77777777-2222-3333-4444-555555555555";
    const juce::String document = "{\"version\":1,\"key\":\"a3mkv-0123456789abcdef\",\"window\":0.1,\"stems\":["
                                  "{\"level\":[-90,-12],\"bright\":[-90,-30]},{\"level\":[],\"bright\":[]},"
                                  "{\"level\":[-3],\"bright\":[-9]},{\"level\":[-60],\"bright\":[-70]}],"
                                  "\"source\":\"a3-analysis\"}\n";

    WriteRequest requestFor (const TempDir& t, double stemBase = 220.0)
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, 2, 16, frames, 440.0);
        for (int s = 0; s < numStems; ++s)
            r.stems.push_back (writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, 16, frames,
                                             stemBase + 110.0 * s));
        r.data.uuid = uuid;
        r.data.revision = 3;
        r.output = t.dir.getChildFile ("song.a3mkv");
        return r;
    }

    juce::File written (const TempDir& t, std::optional<juce::String> levels = {})
    {
        auto r = requestFor (t);
        r.attachments.levels = std::move (levels);
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << result.error;
        return r.output;
    }

    juce::MemoryBlock textBlock (const juce::String& text)
    {
        return { text.toRawUTF8(), text.getNumBytesAsUTF8() };
    }

    ino_t inodeOf (const juce::File& file)
    {
        struct stat info {};
        ::stat (file.getFullPathName().toRawUTF8(), &info);
        return info.st_ino;
    }
}

// ---- the document ----

TEST (Levels, ADocumentIsAJsonObjectAndDecodesAsItsOwnText)
{
    EXPECT_EQ (decodeLevels (textBlock (document)), document);
    EXPECT_EQ (decodeLevels (textBlock ("{}")), juce::String ("{}"));
    EXPECT_FALSE (decodeLevels (textBlock ("[1,2]")).has_value());
    EXPECT_FALSE (decodeLevels (textBlock ("not json")).has_value());
    EXPECT_FALSE (decodeLevels (textBlock ("")).has_value());
    const unsigned char notUtf8[] = { '{', '"', 0xff, 0xfe, '"', ':', '1', '}' };
    EXPECT_FALSE (decodeLevels (juce::MemoryBlock (notUtf8, sizeof (notUtf8))).has_value());
}

TEST (Levels, ADocumentOfManyKeysIsRefusedBeforeItIsParsed)
{
    juce::String many = "{";
    for (int i = 0; i < 300; ++i)
        many << (i > 0 ? "," : "") << "\"k" << i << "\":" << i;
    many << "}";
    EXPECT_FALSE (decodeLevels (textBlock (many)).has_value());
    EXPECT_TRUE (levelsShapeProblem (many).isNotEmpty());
    EXPECT_TRUE (levelsShapeProblem (document).isEmpty());
}

TEST (Levels, ThreeAndAHalfHoursOfWindowsFitACapAnOlderReaderAccepts)
{
    // 0.1 s windows, four stems, a level and a brightness list each, "-90," per value
    const juce::int64 windows = 7 * 60 * 60 / 2 * 10;
    EXPECT_GE (maxLevelsBytes, windows * numStems * 2 * 4);
    EXPECT_EQ (attachmentCap (levelsAttachment), maxLevelsBytes);
    EXPECT_LE (maxLevelsBytes, maxOtherAttachmentBytes);   // what an a3t before levels.json allows it

    std::string list;
    for (juce::int64 w = 0; w < windows; ++w)
        list += w > 0 ? ",-90" : "-90";
    std::string text = "{\"version\":1,\"stems\":[";
    for (int s = 0; s < numStems; ++s)
        text += (s > 0 ? ",{\"level\":[" : "{\"level\":[") + list + "],\"bright\":[" + list + "]}";
    text += "]}";
    const auto longest = juce::String::fromUTF8 (text.data(), (int) text.size());
    EXPECT_TRUE (levelsShapeProblem (longest).isEmpty()) << levelsShapeProblem (longest);
    EXPECT_TRUE (decodeLevels (textBlock (longest)).has_value());

    const juce::String tooLong = "{\"pad\":\"" + juce::String::repeatedString ("x", (int) maxLevelsBytes) + "\"}";
    EXPECT_FALSE (decodeLevels (textBlock (tooLong)).has_value());
}

TEST (Levels, ThePointerRoundTripsThroughA3tJson)
{
    A3tData data;
    data.uuid = uuid;
    data.analysis.levels = AttachmentRef { levelsAttachment, levelsVersion, {} };
    const auto text = serialise (data);
    EXPECT_TRUE (text.contains ("\"levels\"")) << text;
    const auto back = parse (text);
    ASSERT_EQ (back.status, Status::ok);
    ASSERT_TRUE (back.data.analysis.levels.has_value());
    EXPECT_EQ (back.data.analysis.levels->attachment, levelsAttachment);
    EXPECT_EQ (back.data.analysis.levels->version, levelsVersion);
    EXPECT_EQ (back.data, data);
}

// ---- in the file ----

TEST (Levels, AWrittenFileCarriesTheDocumentAndPointsToIt)
{
    TempDir t;
    const auto file = written (t, document);
    EXPECT_EQ (readLevels (file), document);
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    ASSERT_TRUE (opened.data.analysis.levels.has_value());
    EXPECT_EQ (opened.data.analysis.levels->attachment, levelsAttachment);
    EXPECT_EQ (opened.data.analysis.levels->version, levelsVersion);
    const auto streams = streamsOf (file);
    const auto* stream = attachmentNamed (streams, "levels.json");
    ASSERT_NE (stream, nullptr);
    EXPECT_EQ (stream->mimetype, "application/json");
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
}

TEST (Levels, AFileWithoutReadsAsNothing)
{
    TempDir t;
    const auto file = written (t);
    EXPECT_FALSE (readLevels (file).has_value());
    EXPECT_FALSE (openTrack (file).data.analysis.levels.has_value());
    EXPECT_FALSE (readLevels (t.dir.getChildFile ("missing.a3mkv")).has_value());
}

TEST (Levels, TheWriterRefusesTextThatIsNotADocument)
{
    TempDir t;
    auto r = requestFor (t);
    r.attachments.levels = juce::String ("[1,2,3]");
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("levels.json")) << result.error;
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Levels, VerifyRejectsAnUndecodableDocumentAndAStrayPointer)
{
    TempDir t;
    const auto garbage = writeTestA3mkv (t.dir, 2, false, 20000, {}, "garbage.a3mkv", { { "levels.json", textBlock ("nope") } });
    const auto v = verifyTrack (garbage);
    EXPECT_FALSE (v.ok);
    EXPECT_TRUE (v.error.contains ("levels.json")) << v.error;

    const auto unpointed = writeTestA3mkv (t.dir, 2, false, 20000, {}, "unpointed.a3mkv",
                                           { { "levels.json", textBlock (document), false } });
    EXPECT_FALSE (verifyTrack (unpointed).ok);

    const auto ok = writeTestA3mkv (t.dir, 2, false, 20000, {}, "ok.a3mkv", { { "levels.json", textBlock (document) } });
    const auto fine = verifyTrack (ok);
    EXPECT_TRUE (fine.ok) << fine.error;
}

TEST (Levels, AddStoresThemBesideTheOtherAttachmentsWithoutTouchingTheAudio)
{
    TempDir t;
    auto r = requestFor (t);
    r.attachments.sections = testFeatures (6);
    ASSERT_TRUE (writeTrack (r).ok);
    const auto before = openTrack (r.output).data;
    const auto packets = packetsOfAll (r.output, 5);

    AnalysisAttachments add;
    add.levels = document;
    const auto result = addAttachments (r.output, add);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_EQ (readLevels (r.output), document);
    EXPECT_EQ (readSectionFeatures (r.output), r.attachments.sections);
    EXPECT_EQ (packetsOfAll (r.output, 5), packets);
    const auto after = openTrack (r.output).data;
    EXPECT_EQ (after.revision, before.revision);
    EXPECT_TRUE (after.analysis.levels.has_value());

    AnalysisAttachments again;
    again.levels = juce::String ("{\"version\":1}");
    ASSERT_TRUE (addAttachments (r.output, again).ok);
    EXPECT_EQ (readLevels (r.output), juce::String ("{\"version\":1}"));
    int count = 0;
    for (const auto& s : streamsOf (r.output))
        count += s.filename == "levels.json" ? 1 : 0;
    EXPECT_EQ (count, 1);
}

TEST (Levels, ARewriteKeepsThemAndTheirPointer)
{
    TempDir t;
    const auto file = written (t, document);
    auto data = openTrack (file).data;
    data.analysis.levels.reset();   // a caller that knows nothing of them, as an older a3t
    data.track.title = "Renamed";
    ASSERT_TRUE (rewriteMetadata (file, data).ok);
    EXPECT_EQ (readLevels (file), document);
    EXPECT_TRUE (openTrack (file).data.analysis.levels.has_value());
    ASSERT_TRUE (rewriteMetadataWhole (file, data).ok);
    EXPECT_EQ (readLevels (file), document);
    EXPECT_TRUE (verifyTrack (file).ok);
}

TEST (Levels, AWholeRewriteCanStoreThemWithNewMetadataAndKeepsAHardLinkedOldFile)
{
    TempDir t;
    const auto file = written (t);
    const auto link = t.dir.getChildFile ("old.a3mkv");
    ASSERT_EQ (::link (file.getFullPathName().toRawUTF8(), link.getFullPathName().toRawUTF8()), 0);
    const auto inode = inodeOf (file);

    auto data = openTrack (file).data;
    data.track.title = "With levels";
    AnalysisAttachments add;
    add.levels = document;
    const auto result = rewriteMetadataWholeWith (file, data, add);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_NE (inodeOf (file), inode);
    EXPECT_EQ (readLevels (file), document);
    EXPECT_EQ (openTrack (file).data.track.title, "With levels");
    EXPECT_FALSE (readLevels (link).has_value());
    EXPECT_TRUE (verifyTrack (file).ok);
}

// ---- what identifies the audio ----

TEST (Levels, TheAudioIdentityOutlivesEveryMetadataRewrite)
{
    TempDir t;
    const auto file = written (t);
    const auto identity = audioIdentity (file);
    ASSERT_TRUE (identity.has_value());
    EXPECT_TRUE (identity->isNotEmpty());

    auto data = openTrack (file).data;
    data.track.title = "In place";
    ASSERT_TRUE (rewriteMetadata (file, data).ok);
    EXPECT_EQ (audioIdentity (file), identity);

    data.track.title = "Whole";
    ASSERT_TRUE (rewriteMetadataWhole (file, data).ok);
    EXPECT_EQ (audioIdentity (file), identity);

    AnalysisAttachments add;
    add.levels = document;
    add.waveform = testWaveform (5, 150, frames, rate);
    ASSERT_TRUE (addAttachments (file, add).ok);
    EXPECT_EQ (audioIdentity (file), identity);
}

TEST (Levels, OtherStemsUnderTheSameUuidHaveAnotherIdentity)
{
    TempDir a, b;
    const auto first = written (a);
    auto other = requestFor (b, 1000.0);   // the same track, other stems
    ASSERT_TRUE (writeTrack (other).ok);
    ASSERT_TRUE (audioIdentity (first).has_value());
    ASSERT_TRUE (audioIdentity (other.output).has_value());
    EXPECT_NE (audioIdentity (first), audioIdentity (other.output));
    EXPECT_FALSE (audioIdentity (a.dir.getChildFile ("missing.a3mkv")).has_value());
}

TEST (Levels, AddStemsDropsTheLevelsAndChangesTheIdentity)
{
    TempDir t;
    WriteRequest r;
    r.original = writeTestWav (t.dir, "original.wav", rate, 2, 24, frames, 440.0);
    r.data.uuid = uuid;
    r.output = t.dir.getChildFile ("song.a3mkv");
    r.attachments.levels = document;
    ASSERT_TRUE (writeTrack (r).ok);
    const auto before = audioIdentity (r.output);

    AddStemsRequest add;
    for (int s = 0; s < numStems; ++s)
        add.stems[(size_t) s] = writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, 24, frames, 220.0 + 110.0 * s);
    const auto result = addStems (r.output, add);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_FALSE (readLevels (r.output).has_value());
    EXPECT_FALSE (openTrack (r.output).data.analysis.levels.has_value());
    EXPECT_NE (audioIdentity (r.output), before);
    EXPECT_TRUE (verifyTrack (r.output).ok);
}
