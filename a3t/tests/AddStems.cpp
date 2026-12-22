// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Cache.h"
#include "a3t/Reader.h"
#include "a3t/Sidecar.h"
#include "a3t/Writer.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <thread>

using namespace a3t;

namespace
{
    constexpr int rate = 44100;
    constexpr juce::int64 frames = 30000;
    const juce::String uuid = "11111111-2222-3333-4444-555555555555";

    // What Plan zero's first stage leaves in the library: the original and a3t.json, no stems.
    WriteRequest originalOnly (const TempDir& t)
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, 2, 24, frames, 440.0);
        r.data.uuid = uuid;
        r.data.revision = 3;
        r.data.track.title = "Test Title";
        r.data.track.rating = 2;
        r.data.track.myTags = juce::StringArray ("opener", "dub");
        r.data.cues = { hotCue (0, 0.05, "in"), hotCue (3, 0.4, "drop") };
        Grid grid;
        grid.firstBeat = 0.02;
        grid.bpm = 128.0;
        grid.corrected = true;   // a hand-corrected grid must survive
        r.data.analysis.grid = grid;
        r.cover = t.dir.getChildFile ("cover art.png");
        r.cover.replaceWithData (tinyPng, sizeof (tinyPng));
        r.output = t.dir.getChildFile ("song.a3mkv");
        return r;
    }

    juce::File originalOnlyFile (const TempDir& t)
    {
        const auto result = writeTrack (originalOnly (t));
        EXPECT_TRUE (result.ok) << result.error;
        return t.dir.getChildFile ("song.a3mkv");
    }

    std::array<juce::File, numStems> stemFiles (const TempDir& t, juce::int64 length = frames, int sampleRate = rate)
    {
        std::array<juce::File, numStems> files;
        for (int s = 0; s < numStems; ++s)
            files[(size_t) s] = writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", sampleRate, 2, 24, length,
                                              220.0 + 110.0 * s);
        return files;
    }

    AddStemsRequest requestFor (const TempDir& t)
    {
        AddStemsRequest r;
        r.stems = stemFiles (t);
        r.labels = std::array<juce::String, numStems> { "low", "tops", "music", "vocals" };
        StemSource source;
        source.method = separatorMethod;
        source.modelSet = "space4";
        r.stemSource = source;
        return r;
    }

    // The same track written in one go, the reference a file with added stems has to read like.
    juce::File freshFile (const TempDir& t, const AddStemsRequest& add)
    {
        auto r = originalOnly (t);
        r.output = t.dir.getChildFile ("fresh.a3mkv");
        r.stems.assign (add.stems.begin(), add.stems.end());
        for (size_t s = 0; s < numStems; ++s)
            r.data.stems[s].label = (*add.labels)[s];
        r.data.stemSource = add.stemSource;
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << result.error;
        return r.output;
    }

    A3tData dataOf (const juce::File& file)
    {
        const auto opened = openTrack (file);
        EXPECT_EQ (opened.status, Status::ok);
        return opened.data;
    }

    struct ReadOnly
    {
        explicit ReadOnly (const juce::File& d) : dir (d) { ::chmod (dir.getFullPathName().toRawUTF8(), 0555); }
        ~ReadOnly() { ::chmod (dir.getFullPathName().toRawUTF8(), 0755); }
        juce::File dir;
    };

    void expectRefusedAndUntouched (const juce::File& file, const AddStemsRequest& request, const char* why)
    {
        const auto before = bytesOf (file);
        const auto result = addStems (file, request);
        EXPECT_FALSE (result.ok) << why;
        EXPECT_FALSE (result.error.isEmpty()) << why;
        EXPECT_EQ (bytesOf (file), before) << why;
        EXPECT_TRUE (noTemporaryIn (file.getParentDirectory())) << why;
    }
}

TEST (AddStems, TheResultReadsLikeAFreshlyWrittenFiveTrackFile)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    const auto request = requestFor (t);
    const auto fresh = freshFile (t, request);
    const auto originalSamples = decodeAll (file, 0);

    const auto result = addStems (file, request);
    ASSERT_TRUE (result.ok) << result.error;

    EXPECT_TRUE (verifyTrack (file).ok);
    const auto added = audioStreamsOf (file), reference = audioStreamsOf (fresh);
    ASSERT_EQ (added.size(), (size_t) (1 + numStems));
    for (size_t i = 0; i < added.size(); ++i)
    {
        EXPECT_EQ (added[i].title, reference[i].title);
        EXPECT_EQ (added[i].codec, reference[i].codec);
        EXPECT_EQ (added[i].isDefault, reference[i].isDefault);
    }
    EXPECT_EQ (decodeAll (file, 0), originalSamples);   // the original is copied, not touched
    for (int s = 1; s <= numStems; ++s)
        EXPECT_EQ (packetsOf (file, s, 1000), packetsOf (fresh, s, 1000)) << "stem " << s;

    auto expected = dataOf (fresh);
    expected.revision += 1;   // fresh keeps 3, an add is one more save
    EXPECT_EQ (dataOf (file), expected);
    const auto opened = openTrack (file);
    EXPECT_EQ (opened.layout.audioTracks, 1 + numStems);
    EXPECT_EQ (opened.layout.lengthFrames, frames);
}

TEST (AddStems, KeepsWhatTheFileCarriedAndBumpsTheRevisionByOne)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    auto edited = dataOf (file);
    edited.cues.push_back (hotCue (5, 0.2, "hand"));   // the user worked on the track in between
    edited.track.comment = "keep me";
    edited.analysis.grid->firstBeat = 0.031;
    edited.revision = 7;
    ASSERT_TRUE (rewriteMetadata (file, edited).ok);
    const auto before = dataOf (file);
    const auto coverBefore = attachmentNamed (streamsOf (file), "cover.png")->bytes;

    ASSERT_TRUE (addStems (file, requestFor (t)).ok);

    auto after = dataOf (file);
    EXPECT_EQ (after.revision, before.revision + 1);
    after.revision = before.revision;
    after.stems = before.stems;
    after.stemSource = before.stemSource;
    EXPECT_EQ (after, before);   // cues, the corrected grid, tags, uuid: all unchanged
    EXPECT_EQ (attachmentNamed (streamsOf (file), "cover.png")->bytes, coverBefore);
}

TEST (AddStems, TheSidecarOfTheUuidStillApplies)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    Sidecar sidecar;
    sidecar.basedOnUuid = uuid;
    sidecar.trackFields.set ("rating", 5);
    ASSERT_TRUE (saveSidecar (sidecarFileFor (file), sidecar));
    const auto sidecarBytes = bytesOf (sidecarFileFor (file));

    ASSERT_TRUE (addStems (file, requestFor (t)).ok);

    EXPECT_EQ (bytesOf (sidecarFileFor (file)), sidecarBytes);   // not merged, not deleted
    const auto opened = openTrackWithSidecar (file);
    EXPECT_EQ (opened.appliedSidecar, sidecarFileFor (file));
    EXPECT_EQ (opened.data.track.rating, 5);
    EXPECT_EQ (opened.layout.audioTracks, 1 + numStems);
}

TEST (AddStems, AFileWithStemsRefusesASecondAdd)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    const auto request = requestFor (t);
    ASSERT_TRUE (addStems (file, request).ok);
    expectRefusedAndUntouched (file, request, "second add");
}

TEST (AddStems, LengthWithinTheToleranceIsFittedAndBeyondItRefused)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    auto request = requestFor (t);

    request.stems = stemFiles (t, frames - defaultStemLengthTolerance - 1);
    expectRefusedAndUntouched (file, request, "too short");
    request.stems = stemFiles (t, frames + defaultStemLengthTolerance + 1);
    expectRefusedAndUntouched (file, request, "too long");

    request.stems = stemFiles (t, frames - 100);   // the separator's padding: cut or padded to the original
    const auto result = addStems (file, request);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_TRUE (verifyTrack (file).ok);
    for (int s = 0; s <= numStems; ++s)
        EXPECT_EQ (countFrames (file, s), frames) << "track " << s;
}

TEST (AddStems, AToleranceOfZeroDemandsTheExactLength)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    auto request = requestFor (t);
    request.stems = stemFiles (t, frames - 1);
    request.lengthToleranceFrames = 0;
    expectRefusedAndUntouched (file, request, "one frame short");
}

TEST (AddStems, ADifferentSampleRateIsRefused)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    auto request = requestFor (t);
    request.stems = stemFiles (t, frames, 48000);
    expectRefusedAndUntouched (file, request, "48 kHz stems");
}

TEST (AddStems, AMissingOrUnreadableStemIsRefused)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    auto request = requestFor (t);
    request.stems[2] = juce::File();
    expectRefusedAndUntouched (file, request, "no file given");
    request.stems[2] = t.dir.getChildFile ("not-there.flac");
    expectRefusedAndUntouched (file, request, "missing file");
    request.stems[2] = t.dir.getChildFile ("garbage.flac");
    request.stems[2].replaceWithText ("this is not audio");
    expectRefusedAndUntouched (file, request, "garbage");
}

TEST (AddStems, ADamagedFileIsNotRepaired)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    patchBytes (file, "\"version\": 2", "\"version\": x");
    expectRefusedAndUntouched (file, requestFor (t), "damaged a3t.json");
}

TEST (AddStems, ARefusedWriteLeavesTheFileAsItWas)
{
    if (::geteuid() == 0)
        GTEST_SKIP() << "root writes into a read-only directory";
    TempDir t;
    const auto file = originalOnlyFile (t);
    const auto request = requestFor (t);
    const ReadOnly readOnly (t.dir);
    expectRefusedAndUntouched (file, request, "read-only directory");
}

TEST (AddStems, ASingleTrackWaveformIsDroppedAndReportedUnlessANewOneIsGiven)
{
    TempDir t;
    auto written = originalOnly (t);
    written.attachments.waveform = testWaveform (1, 100, frames, rate);
    ASSERT_TRUE (writeTrack (written).ok);
    const auto file = written.output;
    ASSERT_TRUE (readWaveform (file).has_value());

    auto request = requestFor (t);
    const auto kept = addStems (file, request);   // no new waveform: the stale one cannot stay
    ASSERT_TRUE (kept.ok) << kept.error;
    EXPECT_TRUE (kept.droppedWaveform);
    EXPECT_FALSE (readWaveform (file).has_value());
    EXPECT_FALSE (dataOf (file).analysis.waveform.has_value());
    EXPECT_TRUE (verifyTrack (file).ok);

    TempDir u;
    auto again = originalOnly (u);
    again.attachments.waveform = testWaveform (1, 100, frames, rate);
    ASSERT_TRUE (writeTrack (again).ok);
    auto withWaveform = requestFor (u);
    withWaveform.attachments.waveform = testWaveform (1 + numStems, 100, frames, rate);
    const auto replaced = addStems (again.output, withWaveform);
    ASSERT_TRUE (replaced.ok) << replaced.error;
    EXPECT_FALSE (replaced.droppedWaveform);
    EXPECT_EQ (readWaveform (again.output), withWaveform.attachments.waveform);
}

TEST (AddStems, ATooLongWaveformIsRefusedBeforeAnythingIsWritten)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    auto request = requestFor (t);
    request.attachments.waveform = testWaveform (1 + numStems, 100, frames, rate, 50);   // 50 columns too many
    expectRefusedAndUntouched (file, request, "waveform that does not fit");
}

TEST (AddStems, WaitsForAnotherWriterHoldingTheFilesLock)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    const auto request = requestFor (t);
    const auto lockPath = lockPathFor (file).getFullPathName();
    const auto holder = ::open (lockPath.toRawUTF8(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    ASSERT_GE (holder, 0);
    ASSERT_EQ (::flock (holder, LOCK_EX), 0);

    std::atomic<bool> done { false };
    WriteResult result;
    std::thread adder ([&] { result = addStems (file, request); done = true; });
    std::this_thread::sleep_for (std::chrono::milliseconds (300));
    EXPECT_FALSE (done.load());   // still waiting
    EXPECT_EQ (openTrack (file).layout.audioTracks, 1);

    ::flock (holder, LOCK_UN);
    ::close (holder);
    adder.join();
    EXPECT_TRUE (result.ok) << result.error;
    EXPECT_EQ (openTrack (file).layout.audioTracks, 1 + numStems);
}

TEST (AddStems, LeavesNoLockOrAnyOtherFileBesideTheSet)
{
    TempDir t;
    const auto file = originalOnlyFile (t);
    const auto request = requestFor (t);
    const auto before = t.dir.findChildFiles (juce::File::findFilesAndDirectories, false, "*");
    const auto result = addStems (file, request);
    ASSERT_TRUE (result.ok) << result.error;
    const auto after = t.dir.findChildFiles (juce::File::findFilesAndDirectories, false, "*");
    juce::StringArray beforeNames, afterNames;
    for (const auto& f : before)
        beforeNames.add (f.getFileName());
    for (const auto& f : after)
        afterNames.add (f.getFileName());
    beforeNames.sort (false);
    afterNames.sort (false);
    EXPECT_EQ (afterNames, beforeNames);
    EXPECT_TRUE (lockPathFor (file).existsAsFile());   // the lock lies in the cache, and may stay there
}

TEST (AddStems, IsRefusedWhenTheLockCannotBeTakenOutsideTheLibrary)
{
    TempDir t, cache;
    const auto file = originalOnlyFile (t);
    const auto request = requestFor (t);
    const auto blocker = cache.dir.getChildFile ("file");
    blocker.replaceWithText ("not a folder");
    const auto old = juce::String::fromUTF8 (std::getenv ("A3_CACHE_DIR"));
    ::setenv ("A3_CACHE_DIR", blocker.getChildFile ("a3").getFullPathName().toRawUTF8(), 1);
    const auto result = addStems (file, request);
    ::setenv ("A3_CACHE_DIR", old.toRawUTF8(), 1);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("lock")) << result.error;
    EXPECT_EQ (openTrack (file).layout.audioTracks, 1);
    EXPECT_FALSE (file.getSiblingFile (file.getFileName() + ".lock").exists());
}
