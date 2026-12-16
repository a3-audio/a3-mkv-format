// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// A save changes the head of the file, not the audio: a3t.json, the attachments, the tags and chapters are written in
// place, over the reserve the writer left before the first cluster; only a head that does not fit is rewritten whole.
#include "a3t/Json.h"
#include "a3t/Reader.h"
#include "a3t/Writer.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

using namespace a3t;

namespace
{
    constexpr int rate = 44100;
    constexpr juce::int64 frames = 30000;
    constexpr juce::int64 smallReserve = 256 * 1024;
    const juce::String uuid = "11111111-2222-3333-4444-555555555555";

    WriteRequest requestFor (const TempDir& t, juce::int64 reserve)
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, 2, 24, frames, 440.0);
        r.stems.resize (numStems);
        for (int s = 0; s < numStems; ++s)
            r.stems[(size_t) s] = writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, 24, frames, 220.0 + 110.0 * s);
        r.data.uuid = uuid;
        r.data.revision = 3;
        r.data.track.title = "Test Title";
        r.data.cues = { hotCue (0, 0.05, "in") };
        r.cover = t.dir.getChildFile ("cover.png");
        r.cover.replaceWithData (tinyPng, sizeof (tinyPng));
        r.output = t.dir.getChildFile ("song.a3mkv");
        r.headReserve = reserve;
        return r;
    }

    WriteRequest written (const TempDir& t, juce::int64 reserve)
    {
        auto r = requestFor (t, reserve);
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << result.error;
        return r;
    }

    // The segment's top-level elements up to the first cluster: id, offset of the header, size of the whole element.
    struct Element { juce::uint32 id; juce::int64 offset, size; };
    constexpr juce::uint32 idCluster = 0x1F43B675, idVoid = 0xEC;

    juce::uint64 readVint (const juce::MemoryBlock& b, size_t& at, bool keepMarker)
    {
        const auto first = (juce::uint8) b[at];
        int length = 1;
        while (length <= 8 && (first & (0x80 >> (length - 1))) == 0)
            ++length;
        juce::uint64 value = keepMarker ? first : (first & ((0x80 >> (length - 1)) - 1));
        for (int i = 1; i < length; ++i)
            value = (value << 8) | (juce::uint8) b[at + (size_t) i];
        at += (size_t) length;
        return value;
    }

    std::vector<Element> headOf (const juce::File& file)
    {
        const auto bytes = bytesOf (file);
        size_t at = 0;
        readVint (bytes, at, true);
        at += (size_t) readVint (bytes, at, false);       // the EBML header
        readVint (bytes, at, true);
        readVint (bytes, at, false);                       // the segment: its children follow
        std::vector<Element> elements;
        while (at < bytes.getSize())
        {
            const auto start = at;
            const auto id = (juce::uint32) readVint (bytes, at, true);
            const auto size = (juce::int64) readVint (bytes, at, false);
            if (id == idCluster)
                break;
            elements.push_back ({ id, (juce::int64) start, (juce::int64) (at - start) + size });
            at += (size_t) size;
        }
        return elements;
    }

    juce::int64 voidBytes (const std::vector<Element>& head)
    {
        juce::int64 total = 0;
        for (const auto& e : head)
            total += e.id == idVoid ? e.size : 0;
        return total;
    }

    // Where the first cluster starts: the end of the last head element.
    juce::int64 firstClusterAt (const juce::File& file)
    {
        const auto head = headOf (file);
        return head.back().offset + head.back().size;
    }

    A3tData changedFrom (const juce::File& file)
    {
        auto data = openTrack (file).data;
        data.revision += 1;
        data.track.rating = 5;
        data.track.artist = "A Longer Artist Name Than Before";
        data.cues.push_back (hotCue (1, 0.1, "drop"));
        return data;
    }
}

TEST (InPlace, TheDefaultReserveIsFiveMebibytes)
{
    EXPECT_EQ (defaultHeadReserve, 5 * 1024 * 1024);
    EXPECT_EQ (WriteRequest {}.headReserve, defaultHeadReserve);
}

TEST (InPlace, AWrittenFileHoldsTheReserveBeforeItsFirstCluster)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    EXPECT_GE (voidBytes (headOf (r.output)), smallReserve - 64);
}

TEST (InPlace, ASaveThatFitsLeavesEveryByteFromTheFirstClusterOn)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    const auto before = bytesOf (r.output);
    const auto clusters = (size_t) firstClusterAt (r.output);

    const auto changed = changedFrom (r.output);
    const auto result = rewriteMetadata (r.output, changed);
    ASSERT_TRUE (result.ok) << result.error;

    const auto after = bytesOf (r.output);
    ASSERT_EQ (after.getSize(), before.getSize()) << "the file is not longer or shorter";
    EXPECT_EQ (firstClusterAt (r.output), (juce::int64) clusters) << "the clusters stay where they were";
    EXPECT_EQ (0, std::memcmp (static_cast<const char*> (after.getData()) + clusters,
                               static_cast<const char*> (before.getData()) + clusters, after.getSize() - clusters));
    EXPECT_TRUE (openTrack (r.output).data == changed);
}

TEST (InPlace, ASaveThatFitsMakesAFileThatPassesTheSameChecksAsAFullRewrite)
{
    TempDir inPlace, whole;
    const auto a = written (inPlace, smallReserve);
    const auto b = written (whole, 0);                    // no reserve: the same change cannot fit, it is rewritten
    const auto change = changedFrom (a.output);
    ASSERT_TRUE (rewriteMetadata (a.output, change).ok);
    ASSERT_TRUE (rewriteMetadata (b.output, change).ok);
    EXPECT_TRUE (verifyTrack (a.output).ok);
    EXPECT_TRUE (verifyTrack (b.output).ok);
    EXPECT_TRUE (openTrack (a.output).data == openTrack (b.output).data);
    const auto left = streamsOf (a.output), right = streamsOf (b.output);
    ASSERT_EQ (left.size(), right.size());
    for (size_t i = 0; i < left.size(); ++i)
    {
        EXPECT_EQ (left[i].title, right[i].title) << i;
        EXPECT_EQ (left[i].filename, right[i].filename) << i;
        EXPECT_EQ (left[i].bytes, right[i].bytes) << i;
    }
    EXPECT_EQ (decodeAll (a.output, 0), decodeAll (b.output, 0));
    EXPECT_EQ (packetsOf (a.output, 3, 1000), packetsOf (b.output, 3, 1000));
}

TEST (InPlace, AHeadThatDoesNotFitIsRewrittenWholeAndStillReadsBack)
{
    TempDir t;
    const auto r = written (t, 0);
    const auto changed = changedFrom (r.output);
    const auto result = rewriteMetadata (r.output, changed);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_TRUE (openTrack (r.output).data == changed);
    EXPECT_TRUE (verifyTrack (r.output).ok);
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (InPlace, AFileRewrittenWholeKeepsTheReserveForTheNextSave)
{
    TempDir t;
    const auto r = written (t, 0);
    ASSERT_TRUE (rewriteMetadata (r.output, changedFrom (r.output)).ok);
    EXPECT_GE (voidBytes (headOf (r.output)), defaultHeadReserve - 64);
}

TEST (InPlace, SeveralSavesInARowEachChangeOnlyTheHead)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    const auto size = bytesOf (r.output).getSize();
    const auto clusters = firstClusterAt (r.output);
    for (int i = 0; i < 5; ++i)
    {
        auto data = openTrack (r.output).data;
        data.revision += 1;
        data.track.rating = i % 6;
        data.cues.push_back (hotCue (1 + i, 0.125 * (i + 1), "cue"));
        ASSERT_TRUE (rewriteMetadata (r.output, data).ok) << i;
        EXPECT_TRUE (openTrack (r.output).data == data) << i;
    }
    EXPECT_EQ (bytesOf (r.output).getSize(), size);
    EXPECT_EQ (firstClusterAt (r.output), clusters);
    EXPECT_TRUE (verifyTrack (r.output).ok);
}

TEST (InPlace, TheOldHeadIsNotLeftBesideTheFileAfterASave)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    ASSERT_TRUE (rewriteMetadata (r.output, changedFrom (r.output)).ok);
    EXPECT_TRUE (t.dir.findChildFiles (juce::File::findFiles, false, "*.a3head").isEmpty());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (InPlace, ASymlinkedFileIsSavedThroughTheLinkAndStaysALink)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    const auto link = t.dir.getChildFile ("link.a3mkv");
    ASSERT_TRUE (r.output.createSymbolicLink (link, true));
    const auto changed = changedFrom (r.output);
    ASSERT_TRUE (rewriteMetadata (link, changed).ok);
    EXPECT_TRUE (link.isSymbolicLink());
    EXPECT_TRUE (openTrack (r.output).data == changed);
}

TEST (InPlace, AFileThatIsNotWritableIsStillSavedWholeAndKeepsItsMode)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    const auto changed = changedFrom (r.output);
    ::chmod (r.output.getFullPathName().toRawUTF8(), 0444);
    const auto result = rewriteMetadata (r.output, changed);
    struct stat info {};
    ::stat (r.output.getFullPathName().toRawUTF8(), &info);
    ::chmod (r.output.getFullPathName().toRawUTF8(), 0644);
    EXPECT_TRUE (result.ok) << result.error;
    EXPECT_EQ (info.st_mode & 0777, (mode_t) 0444);
    EXPECT_TRUE (openTrack (r.output).data == changed);
}

TEST (InPlace, AFileWithTheDefaultReserveIsSavedInPlaceToo)
{
    TempDir t;
    const auto r = written (t, defaultHeadReserve);
    const auto size = bytesOf (r.output).getSize();
    const auto clusters = firstClusterAt (r.output);
    ASSERT_GT (clusters, 4 * 1024 * 1024) << "a head longer than the first piece that is read";
    const auto changed = changedFrom (r.output);
    ASSERT_TRUE (rewriteMetadata (r.output, changed).ok);
    EXPECT_EQ (bytesOf (r.output).getSize(), size);
    EXPECT_EQ (firstClusterAt (r.output), clusters);
    EXPECT_TRUE (openTrack (r.output).data == changed);
}

TEST (InPlace, TheWholeRewriteReplacesTheFileSoAHardLinkKeepsTheOldOne)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    const auto link = t.dir.getChildFile ("way-back.a3mkv");
    ASSERT_EQ (0, ::link (r.output.getFullPathName().toRawUTF8(), link.getFullPathName().toRawUTF8()));
    const auto before = bytesOf (r.output);

    const auto changed = changedFrom (r.output);
    const auto result = rewriteMetadataWhole (r.output, changed);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_TRUE (openTrack (r.output).data == changed);
    EXPECT_EQ (bytesOf (link), before) << "the second name still holds the file as it was";
    EXPECT_GE (voidBytes (headOf (r.output)), defaultHeadReserve - 64) << "and the new file has its reserve again";
}

TEST (InPlace, ASaveInPlaceChangesTheSameFileASecondNameSeesIt)
{
    TempDir t;
    const auto r = written (t, smallReserve);
    const auto link = t.dir.getChildFile ("second-name.a3mkv");
    ASSERT_EQ (0, ::link (r.output.getFullPathName().toRawUTF8(), link.getFullPathName().toRawUTF8()));
    const auto changed = changedFrom (r.output);
    ASSERT_TRUE (rewriteMetadata (r.output, changed).ok);
    EXPECT_TRUE (openTrack (link).data == changed) << "one file, two names: a hard link is no way back after an in-place save";
}
