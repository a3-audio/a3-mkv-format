// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// The limits a reader applies before it spends memory on a file: attachment sizes (checked in the container, before
// libav copies anything), the shape of a3t.json before it is parsed, and the length of every list in it.
#include "a3t/Limits.h"
#include "a3t/Reader.h"
#include "a3t/Sidecar.h"
#include "a3t/Writer.h"
#include "MkvScan.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <unistd.h>
#include <sys/ptrace.h>
#include <sys/wait.h>

#include <chrono>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <limits>

using namespace a3t;

namespace
{
    constexpr const char* uuid = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";

    // a3t.json of exactly `bytes` bytes: a valid v1 object whose comment takes up the rest.
    std::string jsonOfSize (juce::int64 bytes)
    {
        const std::string head = std::string (R"({"version":1,"uuid":")") + uuid + R"(","track":{"comment":")";
        const std::string tail = R"("}})";
        const auto padding = (size_t) bytes - head.size() - tail.size();
        return head + std::string (padding, 'x') + tail;
    }

    std::string jsonWithTags (int count, const std::string& value = "v")
    {
        std::string s = std::string (R"({"version":1,"uuid":")") + uuid + R"(","track":{"tags":[)";
        for (int i = 0; i < count; ++i)
            s += std::string (i ? "," : "") + R"({"name":"N","value":")" + value + R"("})";
        return s + "]}}";
    }

    juce::File fileWithJson (const TempDir& t, const std::string& json, const juce::String& name = "hostile.a3mkv")
    {
        return writeRawA3mkv (t.dir, name, { { "a3t.json", blockOf (json), false } });
    }

    juce::MemoryBlock zeros (juce::int64 bytes)
    {
        juce::MemoryBlock block ((size_t) bytes, true);
        return block;
    }

    // waveform.bin of one track with as many columns as `bytes` allows (header + 2 bytes a column).
    juce::MemoryBlock waveformOfSize (juce::int64 bytes)
    {
        Waveform w;
        w.tracks = 1;
        w.columnsPerSecond = 150;
        w.peaks.assign ((size_t) ((bytes - 16) / 2 * 2), 0);
        return encodeWaveform (w);
    }

    double secondsSince (std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count();
    }

    // The CLI in a process of its own, with its peak memory: the VmHWM of its own address space, read while it is
    // stopped at its exit (ptrace). ru_maxrss would not do: a child's count starts from what its parent had.
    struct Measured
    {
        int exitCode = -1;
        long peakKb = 0;
        double seconds = 0.0;
        juce::String out, err;
    };

    long vmHwmKb (pid_t pid)
    {
        const auto status = juce::File ("/proc/" + juce::String (pid) + "/status").loadFileAsString();
        const auto line = status.fromFirstOccurrenceOf ("VmHWM:", false, false).upToFirstOccurrenceOf ("\n", false, false);
        return line.trim().getLargeIntValue();
    }

    [[noreturn]] void execTraced (const std::string& outPath, const std::string& errPath, std::vector<char*>& argv)
    {
        const auto out = open (outPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        const auto err = open (errPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0 || err < 0 || dup2 (out, 1) < 0 || dup2 (err, 2) < 0 || ptrace (PTRACE_TRACEME, 0, nullptr, nullptr) != 0)
            _exit (127);
        execv (argv[0], argv.data());
        _exit (127);
    }

    // Runs the traced child to its end; the peak is taken at its exit stop.
    void followToExit (pid_t pid, Measured& m)
    {
        int status = 0;
        if (waitpid (pid, &status, 0) != pid || ! WIFSTOPPED (status))   // the stop at exec
            return;
        ptrace (PTRACE_SETOPTIONS, pid, nullptr, PTRACE_O_TRACEEXIT | PTRACE_O_EXITKILL);
        ptrace (PTRACE_CONT, pid, nullptr, nullptr);
        while (waitpid (pid, &status, 0) == pid)
        {
            if (WIFEXITED (status))
            {
                m.exitCode = WEXITSTATUS (status);
                return;
            }
            if (WIFSIGNALED (status))
                return;
            const auto atExit = (status >> 8) == (SIGTRAP | (PTRACE_EVENT_EXIT << 8));
            if (atExit)
                m.peakKb = vmHwmKb (pid);
            ptrace (PTRACE_CONT, pid, nullptr, atExit ? nullptr : (void*) (intptr_t) WSTOPSIG (status));
        }
    }

    Measured runMeasured (const TempDir& t, const juce::StringArray& args)
    {
        const auto outFile = t.dir.getChildFile ("measured-out.txt"), errFile = t.dir.getChildFile ("measured-err.txt");
        std::vector<std::string> strings { A3T_CLI_PATH };
        for (const auto& a : args)
            strings.push_back (a.toStdString());
        std::vector<char*> argv;
        for (auto& s : strings)
            argv.push_back (s.data());
        argv.push_back (nullptr);
        const auto outPath = outFile.getFullPathName().toStdString(), errPath = errFile.getFullPathName().toStdString();

        Measured m;
        const auto start = std::chrono::steady_clock::now();
        const auto pid = fork();
        if (pid == 0)
            execTraced (outPath, errPath, argv);
        if (pid < 0)
            return m;
        followToExit (pid, m);
        m.seconds = secondsSince (start);
        m.out = outFile.loadFileAsString();
        m.err = errFile.loadFileAsString();
        return m;
    }

    // What `a3t info` takes for a small, normal file: the yardstick for the hostile ones.
    long baselinePeakKb (const TempDir& t)
    {
        const auto normal = fileWithJson (t, jsonOfSize (2000), "normal.a3mkv");
        const auto m = runMeasured (t, { "info", normal.getFullPathName() });
        EXPECT_EQ (m.exitCode, 0) << m.err;
        EXPECT_GT (m.peakKb, 0) << "the peak was not measured";
        return m.peakKb;
    }

    constexpr long allowedGrowthKb = 24 * 1024;   // a refused file may cost a few MB, never its own size

    void expectRefusedCheaply (const TempDir& t, const juce::File& file, const juce::String& attachment, juce::int64 size,
                               juce::int64 cap)
    {
        const auto baseline = baselinePeakKb (t);
        for (const auto* command : { "info", "verify" })
        {
            const auto m = runMeasured (t, { command, file.getFullPathName() });
            EXPECT_EQ (m.exitCode, 2) << command << ": " << m.err;
            EXPECT_TRUE (m.err.contains (attachment)) << m.err;
            EXPECT_TRUE (m.err.contains (juce::String (size))) << m.err;
            EXPECT_TRUE (m.err.contains (juce::String (cap))) << m.err;
            EXPECT_GT (m.peakKb, 0) << "the peak was not measured";
            EXPECT_LT (m.peakKb, baseline + allowedGrowthKb) << command << " peaked at " << m.peakKb << " KB";
            EXPECT_LT (m.seconds, 5.0) << command;
        }
    }
}

// ---- the caps themselves ----

// The arithmetic of the README, "Limits when reading".
TEST (Limits, TheCapsCoverWhatTheFormatAllows)
{
    EXPECT_EQ (maxJsonBytes, 8 * 1024 * 1024);
    EXPECT_GE (maxWaveformBytes, 16 + (juce::int64) (1 + numStems) * waveformBudgetColumnsPerSecond * longestTrackSeconds * 2);
    EXPECT_EQ (maxSectionsBytes, 32 + (juce::int64) maxSectionFrames * 32);
    // A waveform at its cap, two hours of sections at 180 BPM, the largest legitimate a3t.json and a cover at its cap.
    EXPECT_GE (maxContainerMetadataBytes, maxWaveformBytes + (32 + 21600 * 32) + 2035730 + maxOtherAttachmentBytes);
    EXPECT_EQ (openBudgetBytes, 23068672);
    EXPECT_EQ (attachmentCap ("a3t.json"), maxJsonBytes);
    EXPECT_EQ (attachmentCap (waveformAttachment), maxWaveformBytes);
    EXPECT_EQ (attachmentCap (sectionsAttachment), maxSectionsBytes);
    EXPECT_EQ (attachmentCap ("cover.jpg"), maxOtherAttachmentBytes);
    EXPECT_EQ (attachmentCap ("anything.else"), maxOtherAttachmentBytes);
}

// The largest a3t.json the writer can make within every list cap (worst-case escaping in the tags, every list full)
// passes the reader's limits and reads back whole.
TEST (Limits, TheLargestLegitimateJsonIsRead)
{
    A3tData d;
    d.uuid = uuid;
    const auto twoByteValue = juce::String::repeatedString (juce::String::fromUTF8 ("\xc3\xa4"), maxTagValueBytes / 2);
    for (int i = 0; i < maxSourceTags; ++i)
        d.track.tags.push_back ({ juce::String::repeatedString ("N", maxTagNameBytes), twoByteValue, {} });
    for (int i = 0; i < maxMyTags; ++i)
        d.track.myTags.add ("tag" + juce::String (i));
    for (int i = 0; i < maxCues; ++i)
        d.cues.push_back (i < 16 ? hotCue (i, i, "hot") : Cue { Cue::Kind::memory, -1, (double) i, "Rose", "memory", {} });
    for (int i = 0; i < maxLoops; ++i)
        d.loops.push_back ({ -1, (double) i, i + 0.5, "Rose", "loop", false, {} });
    for (int i = 0; i < maxPhrases; ++i)
        d.phrases.push_back ({ Phrase::Kind::up, Phrase::Mood::mid, (double) i, i + 1.0, "phrase", {} });
    for (int i = 0; i < maxEvents; ++i)
    {
        Event e;
        e.stem = i % numStems;
        e.beat = i;
        e.seed = 18446744073709551615ull;
        d.events.push_back (e);
    }
    const auto text = serialise (d);
    EXPECT_LT ((juce::int64) text.getNumBytesAsUTF8(), maxJsonBytes);
    EXPECT_TRUE (jsonLimitProblem (text).isEmpty()) << jsonLimitProblem (text);
    const auto r = parse (text);
    ASSERT_EQ (r.status, Status::ok);
    EXPECT_TRUE (r.overLimit.isEmpty()) << r.overLimit.joinIntoString ("; ");
    EXPECT_EQ (r.data.track.tags.size(), (size_t) maxSourceTags);
    EXPECT_EQ (r.data.phrases.size(), (size_t) maxPhrases);
    EXPECT_TRUE (checkValues (r.data).isEmpty()) << checkValues (r.data);
}

TEST (Limits, TheTotalOfTheContainersMetadataIsCapped)
{
    ContainerSizes sizes;
    sizes.attachments = { { "a3t.json", 1000 }, { "notes.txt", maxOtherAttachmentBytes } };
    sizes.metadataBytes = maxContainerMetadataBytes;
    EXPECT_TRUE (checkContainerSizes (sizes).isEmpty()) << checkContainerSizes (sizes);
    sizes.metadataBytes = maxContainerMetadataBytes + 1;
    const auto error = checkContainerSizes (sizes);
    EXPECT_TRUE (error.contains (juce::String (maxContainerMetadataBytes + 1))) << error;
    EXPECT_TRUE (error.contains (juce::String (maxContainerMetadataBytes))) << error;
}

// ---- a3t.json before it is parsed ----

TEST (Limits, JsonAboveTheCapIsNotParsed)
{
    EXPECT_EQ (parse (juce::String (jsonOfSize (maxJsonBytes))).status, Status::ok);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ (parse (juce::String (jsonOfSize (maxJsonBytes + 1))).status, Status::damaged);
    EXPECT_LT (secondsSince (start), 1.0);
}

// Within the byte cap, JUCE's parser still spends memory per value and time per distinct key (its global string
// pool inserts in sorted order): 8 MiB of distinct keys took minutes. These shapes are refused before parsing.
TEST (Limits, JsonOfAHostileShapeIsNotParsed)
{
    std::string manyValues = R"({"version":1,"x":[)";
    for (int i = 0; i <= maxJsonSeparators; ++i)
        manyValues += i ? ",0" : "0";
    manyValues += "]}";

    std::string manyDistinctKeys = R"({"version":1,"x":[)";
    for (int i = 0; i <= maxJsonDistinctKeys; ++i)
        manyDistinctKeys += std::string (i ? "," : "") + "{\"k" + std::to_string (i) + "\":0}";
    manyDistinctKeys += "]}";

    std::string manyKeysInOneObject = R"({"version":1,"x":{)";
    for (int i = 0; i <= maxJsonObjectKeys; ++i)
        manyKeysInOneObject += std::string (i ? "," : "") + "\"k\":0";
    manyKeysInOneObject += "}}";

    for (const auto* text : { &manyValues, &manyDistinctKeys, &manyKeysInOneObject })
    {
        const auto start = std::chrono::steady_clock::now();
        const juce::String json (*text);
        EXPECT_FALSE (jsonLimitProblem (json).isEmpty());
        EXPECT_EQ (parse (json).status, Status::damaged);
        EXPECT_LT (secondsSince (start), 1.0);
    }
    // JUCE skips any character iswspace() accepts between a key and its ':' (0x09 to 0x0D, and in a UTF-8 locale
    // Unicode spaces such as U+2028); none of them may hide a key from the count. 131000 distinct keys behind \f once
    // took 84 s to parse.
    for (const std::string gap : { "\f", "\v", "\t\r\n ", "\xe2\x80\xa8", "\xe3\x80\x80" })
    {
        std::string hidden = R"({"version":1,"x":{)";
        for (int i = 0; i < 131000; ++i)
            hidden += std::string (i ? "," : "") + "\"k" + std::to_string (i) + "\"" + gap + ":0";
        hidden += "}}";
        const auto start = std::chrono::steady_clock::now();
        const juce::String json (hidden);
        EXPECT_FALSE (jsonLimitProblem (json).isEmpty());
        EXPECT_EQ (parse (json).status, Status::damaged);
        EXPECT_LT (secondsSince (start), 1.0);
    }
    // A ':' takes the string before it as its key only once: the reviewer's hashdos.json (one 6 MB string, then
    // `{` + 255 colons + `}` over and over) once rehashed the 6 MB string at every colon, 57.6 s.
    {
        std::string hashdos = "[\"" + std::string (6 * 1000 * 1000, 'A') + "\"";
        while (hashdos.size() < (size_t) maxJsonBytes - 300)
            hashdos += ",{" + std::string (255, ':') + "}";
        hashdos += "]";
        const auto start = std::chrono::steady_clock::now();
        const juce::String json (hashdos);
        EXPECT_FALSE (jsonLimitProblem (json).isEmpty());
        EXPECT_LT (secondsSince (start), 1.0);
    }
    // Keys and separators inside strings are text, not structure.
    const auto inString = R"({"version":1,"track":{"comment":")" + std::string (2 * (size_t) maxJsonSeparators, ',') + R"("}})";
    EXPECT_TRUE (jsonLimitProblem (juce::String (inString)).isEmpty());
    EXPECT_EQ (parse (juce::String (inString)).status, Status::ok);
}

TEST (Limits, ASidecarAboveTheCapIsDamaged)
{
    TempDir t;
    const auto file = t.dir.getChildFile ("x.a3events.json");
    std::string text = R"({"version":2,"based_on":{"uuid":")" + std::string (uuid) + R"(","revision":1},"x":")";
    text += std::string ((size_t) maxJsonBytes, 'x') + "\"}";
    ASSERT_TRUE (file.replaceWithData (text.data(), text.size()));
    EXPECT_EQ (loadSidecar (file).status, Status::damaged);
}

// ---- every list, capped at read time ----

namespace
{
    // a3t.json with `count` entries in one list, given as the JSON of one entry and where the list sits.
    std::string jsonWithList (const std::string& where, const std::string& entry, int count)
    {
        std::string list = "[";
        for (int i = 0; i < count; ++i)
            list += (i ? "," : "") + entry;
        list += "]";
        const std::string head = std::string (R"({"version":1,"uuid":")") + uuid + "\"";
        if (where == "track.tags" || where == "track.myTags")
            return head + R"(,"track":{")" + where.substr (6) + "\":" + list + "}}";
        return head + ",\"" + where + "\":" + list + "}";
    }

    struct ListCase
    {
        std::string where, entry;
        int cap;
        std::function<size_t (const A3tData&)> kept;
    };

    std::vector<ListCase> listCases()
    {
        return {
            { "track.tags", R"({"name":"N","value":"v"})", maxSourceTags, [] (const A3tData& d) { return d.track.tags.size(); } },
            { "track.myTags", R"("t")", maxMyTags, [] (const A3tData& d) { return (size_t) d.track.myTags.size(); } },
            { "cues", R"({"kind":"memory","time":1})", maxCues, [] (const A3tData& d) { return d.cues.size(); } },
            { "loops", R"({"in":1,"out":2})", maxLoops, [] (const A3tData& d) { return d.loops.size(); } },
            { "phrases", R"({"kind":"up","mood":"mid","start":0,"end":1})", maxPhrases, [] (const A3tData& d) { return d.phrases.size(); } },
            { "events", R"({"type":"resetpos","stem":0,"beat":1,"origin":"hand"})", maxEvents, [] (const A3tData& d) { return d.events.size(); } },
        };
    }
}

TEST (Limits, EveryListIsCappedAtReadTimeAndTheOverflowReported)
{
    for (const auto& c : listCases())
    {
        const auto atCap = parse (juce::String (jsonWithList (c.where, c.entry, c.cap)));
        ASSERT_EQ (atCap.status, Status::ok) << c.where;
        EXPECT_EQ (c.kept (atCap.data), (size_t) c.cap) << c.where;
        EXPECT_TRUE (atCap.overLimit.isEmpty()) << c.where << ": " << atCap.overLimit.joinIntoString ("; ");

        const auto over = parse (juce::String (jsonWithList (c.where, c.entry, c.cap + 1)));
        ASSERT_EQ (over.status, Status::ok) << c.where;   // readers tolerate: the first `cap` entries are read
        EXPECT_EQ (c.kept (over.data), (size_t) c.cap) << c.where;
        ASSERT_EQ (over.overLimit.size(), 1) << c.where;
        EXPECT_TRUE (over.overLimit[0].contains (juce::String (c.where))) << over.overLimit[0];
        EXPECT_TRUE (over.overLimit[0].contains (juce::String (c.cap + 1))) << over.overLimit[0];
        EXPECT_TRUE (over.overLimit[0].contains (juce::String (c.cap))) << over.overLimit[0];
    }
}

// Entries the reader skips do not count against the cap: 1025 cues of which two have no time keep 1023, and that is
// not over the limit.
TEST (Limits, SkippedEntriesDoNotCountAsOverflow)
{
    std::string cues = std::string (R"({"version":1,"uuid":")") + uuid + R"(","cues":[)";
    for (int i = 0; i < maxCues + 1; ++i)
        cues += std::string (i ? "," : "") + (i < 2 ? R"({"kind":"memory"})" : R"({"kind":"memory","time":1})");
    cues += "]}";
    const auto r = parse (juce::String (cues));
    ASSERT_EQ (r.status, Status::ok);
    EXPECT_EQ (r.data.cues.size(), (size_t) maxCues - 1);
    EXPECT_TRUE (r.overLimit.isEmpty()) << r.overLimit.joinIntoString ("; ");
}

// 50000 tags fit the byte cap and the structure counts; the reader takes 256 of them, at once. Twice as many break
// the separator count and are not parsed at all.
TEST (Limits, AHugeTagListWithinTheByteCapIsCutQuickly)
{
    EXPECT_EQ (parse (juce::String (jsonWithTags (100000))).status, Status::damaged);
    const auto text = jsonWithTags (50000);
    ASSERT_LT ((juce::int64) text.size(), maxJsonBytes);
    const auto start = std::chrono::steady_clock::now();
    const auto r = parse (juce::String (text));
    EXPECT_LT (secondsSince (start), 2.0);
    ASSERT_EQ (r.status, Status::ok);
    EXPECT_EQ (r.data.track.tags.size(), (size_t) maxSourceTags);
    EXPECT_EQ (r.overLimit.size(), 1);
}

TEST (Limits, TheWriterRefusesListsAReaderWouldCut)
{
    A3tData d;
    d.uuid = uuid;
    d.cues.assign ((size_t) maxCues + 1, Cue { Cue::Kind::memory, -1, 1.0, {}, {}, {} });
    EXPECT_TRUE (checkValues (d).contains (juce::String (maxCues + 1) + " cues")) << checkValues (d);
    d.cues.clear();
    d.phrases.assign ((size_t) maxPhrases + 1, Phrase {});
    EXPECT_TRUE (checkValues (d).contains ("phrases")) << checkValues (d);
    d.phrases.clear();
    d.loops.assign ((size_t) maxLoops + 1, Loop {});
    EXPECT_TRUE (checkValues (d).contains ("loops")) << checkValues (d);
    d.loops.clear();
    for (int i = 0; i <= maxMyTags; ++i)
        d.track.myTags.add ("t");
    EXPECT_TRUE (checkValues (d).contains ("track.myTags")) << checkValues (d);
}

// ---- files: the gate before libav ----

TEST (Limits, AnA3tJsonAboveTheCapIsRefusedBeforeItIsRead)
{
    TempDir t;
    const auto file = fileWithJson (t, jsonOfSize (maxJsonBytes + 1));
    const auto opened = openTrack (file);
    EXPECT_EQ (opened.status, Status::none);
    EXPECT_TRUE (opened.error.contains ("a3t.json")) << opened.error;
    EXPECT_TRUE (opened.error.contains (juce::String (maxJsonBytes + 1))) << opened.error;
    EXPECT_TRUE (opened.error.contains (juce::String (maxJsonBytes))) << opened.error;
    EXPECT_EQ (TrackDecoder::open (file, 0), nullptr);
    EXPECT_FALSE (verifyTrack (file).ok);
    EXPECT_TRUE (verifyTrack (file).error.contains ("a3t.json")) << verifyTrack (file).error;
    expectRefusedCheaply (t, file, "a3t.json", maxJsonBytes + 1, maxJsonBytes);
}

// The issue's case: 10^6 tag entries (about 25 MB of a3t.json) once cost 620 MB at load.
TEST (Limits, AMillionTagsAreRefusedWithBoundedMemory)
{
    TempDir t;
    const auto json = jsonWithTags (1000000);
    const auto file = fileWithJson (t, json);
    expectRefusedCheaply (t, file, "a3t.json", (juce::int64) json.size(), maxJsonBytes);
}

// One 100 MB tag value: a real 100 MB file, so only on request.
TEST (Limits, AHundredMegabyteTagValueIsRefusedWithBoundedMemory)
{
    if (std::getenv ("A3T_HOSTILE") == nullptr)
        GTEST_SKIP() << "set A3T_HOSTILE=1 for the 100 MB file";
    TempDir t;
    const auto json = jsonWithTags (1, std::string (100 * 1000 * 1000, 'v'));
    const auto file = fileWithJson (t, json);
    expectRefusedCheaply (t, file, "a3t.json", (juce::int64) json.size(), maxJsonBytes);
}

TEST (Limits, AnA3tJsonAtNinetyPercentOfTheCapReads)
{
    TempDir t;
    const auto file = fileWithJson (t, jsonOfSize (maxJsonBytes * 9 / 10));
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok) << opened.error;
    EXPECT_EQ (opened.data.uuid, uuid);
    EXPECT_EQ (opened.layout.audioTracks, 1);
}

TEST (Limits, AWaveformAboveTheCapRefusesTheFile)
{
    TempDir t;
    const auto json = jsonOfSize (2000);
    const auto file = writeRawA3mkv (t.dir, "wave.a3mkv", { { "a3t.json", blockOf (json), false },
                                                            { waveformAttachment, zeros (maxWaveformBytes + 1), false } });
    EXPECT_FALSE (readWaveform (file).has_value());
    const auto opened = openTrack (file);
    EXPECT_EQ (opened.status, Status::none);
    EXPECT_TRUE (opened.error.contains (waveformAttachment)) << opened.error;
    expectRefusedCheaply (t, file, waveformAttachment, maxWaveformBytes + 1, maxWaveformBytes);
}

TEST (Limits, AWaveformAtNinetyPercentOfTheCapReads)
{
    TempDir t;
    const auto blob = waveformOfSize (maxWaveformBytes * 9 / 10);
    const auto file = writeRawA3mkv (t.dir, "wave.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false },
                                                            { waveformAttachment, blob, false } });
    const auto waveform = readWaveform (file);
    ASSERT_TRUE (waveform.has_value());
    EXPECT_EQ ((size_t) waveform->columns(), (blob.getSize() - 16) / 2);
    EXPECT_EQ (openTrack (file).status, Status::ok);
}

// One open of a file whose metadata is at the caps stays under about 150 MB, the figure the caps are chosen for.
TEST (Limits, AFileAtTheCapsOpensWithinItsMemoryBudget)
{
    TempDir t;
    const auto file = writeRawA3mkv (t.dir, "full.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000000)), false },
                                                            { waveformAttachment, waveformOfSize (maxWaveformBytes), false },
                                                            { sectionsAttachment, encodeSectionFeatures (testFeatures (21600, 0.0, 0.01)), false },
                                                            { "cover.jpg", zeros (maxOtherAttachmentBytes), false } });
    const auto m = runMeasured (t, { "info", file.getFullPathName() });
    ASSERT_EQ (m.exitCode, 0) << m.err;
    EXPECT_GT (m.peakKb, 0);
    EXPECT_LT (m.peakKb, 150 * 1024) << "a3t info peaked at " << m.peakKb << " KB";
}

// A file with its metadata right at the cap opens: the budget has room for what libav reads besides it.
TEST (Limits, AFileWithItsMetadataAtTheCapOpens)
{
    TempDir t;
    const auto json = jsonOfSize (1000000);
    const auto fixed = (juce::int64) json.size() + maxWaveformBytes + maxOtherAttachmentBytes;
    const auto sectionFrames = (int) ((maxContainerMetadataBytes - 16 * 1024 - fixed - 32) / 32);
    const auto file = writeRawA3mkv (t.dir, "atcap.a3mkv", { { "a3t.json", blockOf (json), false },
                                                             { waveformAttachment, waveformOfSize (maxWaveformBytes), false },
                                                             { sectionsAttachment, encodeSectionFeatures (testFeatures (sectionFrames, 0.0, 0.01)), false },
                                                             { "cover.jpg", zeros (maxOtherAttachmentBytes), false } });
    const auto sizes = scanContainer (file);
    ASSERT_TRUE (sizes.has_value());
    EXPECT_GT (sizes->metadataBytes, maxContainerMetadataBytes - 64 * 1024);
    EXPECT_LE (sizes->metadataBytes, maxContainerMetadataBytes);
    const auto opened = openTrack (file);
    EXPECT_EQ (opened.status, Status::ok) << opened.error;
}

TEST (Limits, SectionsAtTheFormatsMaximumReadAndOneByteMoreIsRefused)
{
    TempDir t;
    const auto full = encodeSectionFeatures (testFeatures (maxSectionFrames, 0.0, 0.01));
    ASSERT_EQ ((juce::int64) full.getSize(), maxSectionsBytes);
    const auto file = writeRawA3mkv (t.dir, "sections.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false },
                                                                { sectionsAttachment, full, false } });
    const auto features = readSectionFeatures (file);
    ASSERT_TRUE (features.has_value());
    EXPECT_EQ (features->frames(), maxSectionFrames);

    const auto over = writeRawA3mkv (t.dir, "over.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false },
                                                            { sectionsAttachment, zeros (maxSectionsBytes + 1), false } });
    EXPECT_FALSE (readSectionFeatures (over).has_value());
    EXPECT_EQ (openTrack (over).status, Status::none);
}

TEST (Limits, AnyOtherAttachmentAboveItsCapRefusesTheFile)
{
    TempDir t;
    const auto file = writeRawA3mkv (t.dir, "other.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false },
                                                             { "notes.txt", zeros (maxOtherAttachmentBytes + 1), false } });
    const auto opened = openTrack (file);
    EXPECT_EQ (opened.status, Status::none);
    EXPECT_TRUE (opened.error.contains ("notes.txt")) << opened.error;
    EXPECT_TRUE (opened.error.contains (juce::String (maxOtherAttachmentBytes))) << opened.error;
}

// A header that claims more than the attachment holds allocates nothing: the size is checked against the bytes first.
TEST (Limits, ABlobHeaderClaimingMoreThanItHoldsIsRefusedBeforeAllocating)
{
    juce::MemoryBlock waveform;
    waveform.append ("A3WF", 4);
    const unsigned char header[] = { 1, 0, 1, 0, 150, 0, 0, 0, 0, 0, 0, 0x80 };   // 1 track, 150 cps, 2^31 columns
    waveform.append (header, sizeof (header));
    waveform.append ("\0\0\0\0", 4);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE (decodeWaveform (waveform).has_value());

    juce::MemoryBlock sections;
    sections.append ("A3SF", 4);
    const unsigned char sectionsHeader[] = { 1, 0, 4, 0, 0x20, 0xbf, 0x02, 0, 0, 0, 0, 0 };   // 180000 frames
    sections.append (sectionsHeader, sizeof (sectionsHeader));
    sections.append (std::string (16, '\0').data(), 16);
    EXPECT_FALSE (decodeSectionFeatures (sections).has_value());
    EXPECT_LT (secondsSince (start), 0.1);

    TempDir t;
    const auto file = writeRawA3mkv (t.dir, "claims.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false },
                                                              { waveformAttachment, waveform, false } });
    EXPECT_FALSE (readWaveform (file).has_value());
    EXPECT_EQ (openTrack (file).status, Status::ok);
}

// ---- files: lists beyond their caps ----

TEST (Limits, AFileWithAnOverlongListOpensButVerifyAndARewriteRefuseIt)
{
    TempDir t;
    const auto file = fileWithJson (t, jsonWithTags (maxSourceTags + 1), "tags.a3mkv");
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    EXPECT_EQ (opened.data.track.tags.size(), (size_t) maxSourceTags);
    ASSERT_EQ (opened.overLimit.size(), 1);

    const auto verified = verifyTrack (file);
    EXPECT_FALSE (verified.ok);
    EXPECT_TRUE (verified.error.contains ("track.tags")) << verified.error;

    const auto before = bytesOf (file);
    const auto rewritten = rewriteMetadata (file, opened.data);
    EXPECT_FALSE (rewritten.ok);
    EXPECT_TRUE (rewritten.error.contains ("track.tags")) << rewritten.error;
    EXPECT_EQ (bytesOf (file), before);

    const auto info = runMeasured (t, { "info", file.getFullPathName() });
    EXPECT_EQ (info.exitCode, 0) << info.err;
    EXPECT_TRUE (info.out.contains ("over limit: track.tags")) << info.out;
    const auto verify = runMeasured (t, { "verify", file.getFullPathName() });
    EXPECT_EQ (verify.exitCode, 2);
    EXPECT_TRUE (verify.err.contains ("track.tags")) << verify.err;
}

// ---- the writer stays within what a reader takes ----

TEST (Limits, TheWriterRefusesAnAttachmentAboveItsCap)
{
    TempDir t;
    WriteRequest r;
    r.original = writeTestWav (t.dir, "original.wav", 44100, 2, 16, 4000, 440.0);
    r.stems = { writeTestWav (t.dir, "stem.wav", 44100, 2, 16, 4000, 220.0) };
    r.data.uuid = uuid;
    r.output = t.dir.getChildFile ("out.a3mkv");

    auto cover = zeros (maxOtherAttachmentBytes + 1);
    cover.copyFrom (tinyPng, 0, sizeof (tinyPng));
    r.cover = t.dir.getChildFile ("cover.png");
    ASSERT_TRUE (r.cover.replaceWithData (cover.getData(), cover.getSize()));
    auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("cover.png")) << result.error;
    EXPECT_FALSE (r.output.exists());

    r.cover = juce::File();
    r.data.track.comment = juce::String::repeatedString ("x", (int) maxJsonBytes);
    result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("a3t.json")) << result.error;
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

// ---- the container scan, on hand-made Matroska ----

namespace
{
    // EBML by hand: an element is its ID bytes, an 8-byte size, the payload.
    std::string header (std::initializer_list<unsigned char> id, juce::uint64 size)
    {
        std::string out (id.begin(), id.end());
        out += (char) 0x01;
        for (int i = 6; i >= 0; --i)
            out += (char) ((size >> (8 * i)) & 0xff);
        return out;
    }

    std::string element (std::initializer_list<unsigned char> id, const std::string& payload)
    {
        return header (id, payload.size()) + payload;
    }

    std::string unknownSize (std::initializer_list<unsigned char> id)
    {
        std::string out (id.begin(), id.end());
        return out + "\x01\xff\xff\xff\xff\xff\xff\xff";
    }

    std::string attachedFile (const std::string& name, size_t dataBytes)
    {
        return element ({ 0x61, 0xa7 }, element ({ 0x46, 0x6e }, name) + element ({ 0x46, 0x5c }, std::string (dataBytes, 'd')));
    }

    std::string attachments (const std::string& files) { return element ({ 0x19, 0x41, 0xa4, 0x69 }, files); }

    std::string ebmlHeader() { return element ({ 0x1a, 0x45, 0xdf, 0xa3 }, element ({ 0x42, 0x82 }, "matroska")); }

    std::string seekTo (std::initializer_list<unsigned char> id, juce::uint64 position)
    {
        std::string pos;
        for (int i = 7; i >= 0; --i)
            pos += (char) ((position >> (8 * i)) & 0xff);
        return element ({ 0x4d, 0xbb }, element ({ 0x53, 0xab }, std::string (id.begin(), id.end())) + element ({ 0x53, 0xac }, pos));
    }

    juce::File written (const TempDir& t, const std::string& bytes)
    {
        const auto file = t.dir.getChildFile ("hand.mkv");
        EXPECT_TRUE (file.replaceWithData (bytes.data(), bytes.size()));
        return file;
    }

    juce::int64 sizeOf (const ContainerSizes& sizes, const juce::String& name)
    {
        for (const auto& [filename, bytes] : sizes.attachments)
            if (filename == name)
                return bytes;
        return -1;
    }
}

TEST (Limits, TheScanFindsAttachmentsInAFileTheMuxerWrote)
{
    TempDir t;
    const auto file = writeRawA3mkv (t.dir, "scan.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false },
                                                            { "notes.txt", zeros (12345), false } });
    const auto sizes = scanContainer (file);
    ASSERT_TRUE (sizes.has_value());
    EXPECT_EQ (sizeOf (*sizes, "a3t.json"), 2000);
    EXPECT_EQ (sizeOf (*sizes, "notes.txt"), 12345);
    EXPECT_GE (sizes->metadataBytes, 2000 + 12345);
    EXPECT_FALSE (scanContainer (writeTestWav (t.dir, "plain.wav", 44100, 2, 16, 100, 440.0)).has_value());
}

// libav follows a SeekHead to an Attachments element wherever it points, here into the payload of a Void that a
// linear walk skips; the scan follows it too.
TEST (Limits, TheScanFollowsTheSeekHead)
{
    TempDir t;
    const auto hidden = attachments (attachedFile ("a3t.json", 300));
    const std::string seekHeadFor0 = element ({ 0x11, 0x4d, 0x9b, 0x74 }, seekTo ({ 0x19, 0x41, 0xa4, 0x69 }, 0));
    // The Void starts right after the SeekHead; its payload (the hidden element) after the Void's 9-byte header.
    const auto voidAt = seekHeadFor0.size();
    const std::string seekHead = element ({ 0x11, 0x4d, 0x9b, 0x74 }, seekTo ({ 0x19, 0x41, 0xa4, 0x69 }, voidAt + 9));
    ASSERT_EQ (seekHead.size(), seekHeadFor0.size());
    const auto segment = seekHead + element ({ 0xec }, hidden);
    const auto file = written (t, ebmlHeader() + element ({ 0x18, 0x53, 0x80, 0x67 }, segment));
    const auto sizes = scanContainer (file);
    ASSERT_TRUE (sizes.has_value());
    EXPECT_EQ (sizeOf (*sizes, "a3t.json"), 300);
}

// A cluster of unknown size is walked child by child; an Attachments element after it is found.
TEST (Limits, TheScanWalksAClusterOfUnknownSize)
{
    TempDir t;
    const auto cluster = unknownSize ({ 0x1f, 0x43, 0xb6, 0x75 }) + element ({ 0xe7 }, std::string (1, '\0')) + element ({ 0xa3 }, std::string (50, 'a'));
    const auto segment = unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + cluster + attachments (attachedFile ("waveform.bin", 777));
    const auto sizes = scanContainer (written (t, ebmlHeader() + segment));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_EQ (sizeOf (*sizes, "waveform.bin"), 777);
}

// After damage libav resynchronises on the next top-level ID, wherever it lies; the scan does not guess where that
// is, it refuses the file.
TEST (Limits, TheScanFailsClosedOnDamage)
{
    TempDir t;
    const auto garbage = unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + std::string ("\xff\xff\x00\x00garbage", 11)
                         + attachments (attachedFile ("a3t.json", 4242));
    auto sizes = scanContainer (written (t, ebmlHeader() + garbage));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_FALSE (checkContainerSizes (*sizes).isEmpty());

    // A Tags child that overruns Tags, the start of the reviewer's resync bypass.
    const auto overrun = unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + header ({ 0x12, 0x54, 0xc3, 0x67 }, 20)
                         + header ({ 0x73, 0x73 }, 1000) + std::string (10, '\0');
    sizes = scanContainer (written (t, ebmlHeader() + overrun));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.contains ("overruns")) << sizes->structureProblem;

    // Anything after a segment of known size.
    const auto after = element ({ 0x18, 0x53, 0x80, 0x67 }, "") + attachments (attachedFile ("a3t.json", 10));
    sizes = scanContainer (written (t, ebmlHeader() + after));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.contains ("after the segment")) << sizes->structureProblem;

    // A file cut short inside its last element is not damage.
    const auto cut = unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + header ({ 0x1f, 0x43, 0xb6, 0x75 }, 100000) + "abc";
    sizes = scanContainer (written (t, ebmlHeader() + cut));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (checkContainerSizes (*sizes).isEmpty()) << checkContainerSizes (*sizes);
}

// The scan's own work is bounded: each of these is refused at once (the reviewer's dos.py shapes, about 10 MB each).
TEST (Limits, TheScanRefusesScannerLoadQuickly)
{
    TempDir t;
    const auto ebml = ebmlHeader() + unknownSize ({ 0x18, 0x53, 0x80, 0x67 });
    for (const auto* unit : { "\x15\x49\xa9\x66\x80", "\x15\x49\xa9\x66\x00", "\x1f\x43\xb6\x75\x80", "\x11\x4d\x9b\x74\x80" })
    {
        std::string bytes = ebml;
        const std::string one (unit, 5);
        bytes.reserve (bytes.size() + 2000000 * one.size());
        for (int i = 0; i < 2000000; ++i)
            bytes += one;
        const auto file = written (t, bytes);
        const auto start = std::chrono::steady_clock::now();
        const auto sizes = scanContainer (file);
        EXPECT_LT (secondsSince (start), 0.5);
        ASSERT_TRUE (sizes.has_value());
        EXPECT_FALSE (sizes->structureProblem.isEmpty());
        file.deleteFile();
    }
}

// Names as libav stores them: up to the first NUL; a name too long to be one a3t knows takes the cap for others.
TEST (Limits, AnAttachmentNameIsReadAsLibavReadsIt)
{
    TempDir t;
    auto sizes = scanContainer (written (t, ebmlHeader() + unknownSize ({ 0x18, 0x53, 0x80, 0x67 })
                                                + attachments (attachedFile (std::string ("a3t.json\0junk", 13), 5))));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_EQ (sizeOf (*sizes, "a3t.json"), 5);

    const auto longName = "a3t.json" + std::string ((size_t) maxScanNameBytes, ' ');
    sizes = scanContainer (written (t, ebmlHeader() + unknownSize ({ 0x18, 0x53, 0x80, 0x67 })
                                           + attachments (attachedFile (longName, (size_t) maxOtherAttachmentBytes + 1))));
    ASSERT_TRUE (sizes.has_value());
    ASSERT_EQ (sizes->attachments.size(), 1u);
    EXPECT_EQ (attachmentCap (sizes->attachments[0].first), maxOtherAttachmentBytes);
    EXPECT_FALSE (checkContainerSizes (*sizes).isEmpty());
}

// The size counts as declared, whether or not the file holds that many bytes: libav allocates what is declared.
TEST (Limits, TheScanTakesTheDeclaredSize)
{
    TempDir t;
    constexpr juce::uint64 gib = (juce::uint64) 1 << 30;
    const auto name = element ({ 0x46, 0x6e }, "a3t.json");
    const auto bytes = ebmlHeader() + unknownSize ({ 0x18, 0x53, 0x80, 0x67 })
                       + header ({ 0x19, 0x41, 0xa4, 0x69 }, gib + 100) + header ({ 0x61, 0xa7 }, gib + 50) + name
                       + header ({ 0x46, 0x5c }, gib) + "only a few bytes";
    const auto sizes = scanContainer (written (t, bytes));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_EQ (sizeOf (*sizes, "a3t.json"), (juce::int64) gib);
    EXPECT_FALSE (checkContainerSizes (*sizes).isEmpty());
}

// ---- the open itself: what libav may read, whatever the scan says ----

namespace
{
    struct Parsed
    {
        juce::uint32 id = 0;
        size_t dataStart = 0, size = 0;
    };

    Parsed parsedAt (const std::string& b, size_t p)
    {
        const auto vint = [&b] (size_t at, int max, bool keepMarker, int& length) {
            const auto first = (unsigned char) b[at];
            length = 1;
            while (length <= max && (first & (0x80 >> (length - 1))) == 0)
                ++length;
            juce::uint64 v = keepMarker ? first : (first & (0xff >> length));
            for (int i = 1; i < length; ++i)
                v = (v << 8) | (unsigned char) b[at + (size_t) i];
            return v;
        };
        int idLength = 0, sizeLength = 0;
        Parsed out;
        out.id = (juce::uint32) vint (p, 4, true, idLength);
        out.size = (size_t) vint (p + (size_t) idLength, 8, false, sizeLength);
        out.dataStart = p + (size_t) idLength + (size_t) sizeLength;
        return out;
    }

    // The reviewer's bypass shapes (craft.py), built from a file the muxer wrote: its EBML header, Info, Tracks and
    // clusters, around one attachment of `bytes` that the scan must not be the only thing to stop.
    std::string bypassFile (const juce::File& source, const std::string& variant, size_t bytes)
    {
        juce::MemoryBlock block;
        source.loadFileAsData (block);
        const std::string b ((const char*) block.getData(), block.getSize());
        const auto ebml = parsedAt (b, 0);
        const auto ebmlBytes = b.substr (0, ebml.dataStart + ebml.size);
        const auto segment = parsedAt (b, ebmlBytes.size());
        std::string info, tracks, clusters;
        for (auto p = segment.dataStart; p < std::min (b.size(), segment.dataStart + segment.size);)
        {
            const auto e = parsedAt (b, p);
            const auto raw = b.substr (p, e.dataStart + e.size - p);
            if (e.id == 0x1549A966) info = raw;
            if (e.id == 0x1654AE6B) tracks = raw;
            if (e.id == 0x1F43B675) clusters += raw;
            p = e.dataStart + e.size;
        }
        const auto big = attachments (attachedFile ("notes.txt", bytes));
        const auto badTags = header ({ 0x12, 0x54, 0xc3, 0x67 }, 20) + header ({ 0x73, 0x73 }, 1000) + std::string (10, '\0');
        const std::initializer_list<unsigned char> segmentId { 0x18, 0x53, 0x80, 0x67 };
        if (variant == "control")
            return ebmlBytes + element (segmentId, info + tracks + big + clusters);
        if (variant == "aftersegment")
            return ebmlBytes + element (segmentId, info + tracks) + big + clusters;
        if (variant == "tagserror")
            return ebmlBytes + element (segmentId, info + tracks + badTags + element ({ 0x4f, 0x00 }, std::string (16, '\0') + big) + clusters);
        return ebmlBytes + element (segmentId, info + tracks + badTags + element ({ 0xec }, std::string (16, '\0') + big) + clusters);
    }

    // Every attachment or picture libav hands out of an opened file is within what a reader takes.
    void expectExposedWithinTheBudget (const juce::File& file)
    {
        const auto format = av::openFormat (file);
        if (format == nullptr)
            return;
        for (unsigned i = 0; i < format->nb_streams; ++i)
        {
            const auto& s = *format->streams[i];
            EXPECT_LE ((juce::int64) s.codecpar->extradata_size, openBudgetBytes);
            EXPECT_LE ((juce::int64) s.attached_pic.size, openBudgetBytes);
            if (s.codecpar->codec_type == AVMEDIA_TYPE_ATTACHMENT)
                EXPECT_LE ((juce::int64) s.codecpar->extradata_size, maxContainerMetadataBytes);
        }
    }
}

TEST (Limits, TheReviewersBypassFilesAreRefusedWithBoundedMemory)
{
    TempDir t;
    const auto source = writeRawA3mkv (t.dir, "source.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false } });
    const auto baseline = baselinePeakKb (t);
    for (const auto* variant : { "control", "aftersegment", "tagserror", "voidtagserror" })
    {
        const auto bytes = bypassFile (source, variant, 20 * mebibyte);
        const auto file = t.dir.getChildFile (juce::String (variant) + ".a3mkv");
        ASSERT_TRUE (file.replaceWithData (bytes.data(), bytes.size()));
        EXPECT_EQ (openTrack (file).status, Status::none) << variant;
        EXPECT_EQ (TrackDecoder::open (file, 0), nullptr) << variant;
        expectExposedWithinTheBudget (file);
        // The same bytes under another name are probed, not forced to Matroska: the budget holds there too.
        const auto renamed = t.dir.getChildFile (juce::String (variant) + ".mkv");
        ASSERT_TRUE (file.copyFileTo (renamed));
        expectExposedWithinTheBudget (renamed);
        renamed.deleteFile();
        for (const auto* command : { "info", "verify" })
        {
            const auto m = runMeasured (t, { command, file.getFullPathName() });
            EXPECT_EQ (m.exitCode, 2) << variant << " " << command << ": " << m.err;
            EXPECT_GT (m.peakKb, 0);
            EXPECT_LT (m.peakKb, baseline + allowedGrowthKb) << variant << " " << command << " peaked at " << m.peakKb << " KB";
            EXPECT_LT (m.seconds, 2.0) << variant;
        }
        file.deleteFile();
    }
}

namespace
{
    std::string box (const char* type, const std::string& payload)
    {
        const auto size = (juce::uint32) (payload.size() + 8);
        std::string out { (char) (size >> 24), (char) (size >> 16), (char) (size >> 8), (char) size };
        return out + std::string (type, 4) + payload;
    }

    // An MP4 that is all cover: ftyp, then moov/udta/meta/ilst/covr/data of `bytes`.
    std::string mp4WithCover (size_t bytes)
    {
        const auto data = box ("data", std::string ("\0\0\0\x0d\0\0\0\0", 8) + std::string (bytes, '\xff'));
        const auto meta = box ("meta", std::string (4, '\0') + box ("hdlr", std::string (8, '\0') + "mdir" + std::string (13, '\0'))
                                       + box ("ilst", box ("covr", data)));
        return box ("ftyp", "M4A " + std::string (4, '\0') + "M4A mp42isom") + box ("moov", box ("udta", meta));
    }
}

// The reviewer's case: an MP4 named .a3mkv with a 23 MB cover. A reader takes Matroska only, so it is refused before
// libav reads anything; under another name libav probes it, and the budget ends the open.
TEST (Limits, AnMp4IsRefusedCheaply)
{
    TempDir t;
    const auto bytes = mp4WithCover (23 * 1000 * 1000);
    const auto named = t.dir.getChildFile ("cover.a3mkv");
    ASSERT_TRUE (named.replaceWithData (bytes.data(), bytes.size()));
    juce::String why;
    EXPECT_EQ (av::openFormat (named, &why), nullptr);
    EXPECT_TRUE (why.contains ("not a Matroska file")) << why;
    EXPECT_EQ (openTrack (named).status, Status::none);
    const auto baseline = baselinePeakKb (t);
    const auto m = runMeasured (t, { "info", named.getFullPathName() });
    EXPECT_EQ (m.exitCode, 2);
    EXPECT_LT (m.peakKb, baseline + allowedGrowthKb);
    named.deleteFile();

    const auto probed = t.dir.getChildFile ("cover.m4a");
    const auto huge = mp4WithCover ((size_t) openBudgetBytes + 1000000);
    ASSERT_TRUE (probed.replaceWithData (huge.data(), huge.size()));
    why.clear();
    const auto format = av::openFormat (probed, &why);
    EXPECT_EQ (format, nullptr);
    EXPECT_TRUE (why.contains ("before the first audio")) << why;
}

// ---- the audio: a block is read whole when it is played ----

// The reviewer's case: one 200 MiB SimpleBlock made verify peak at 244 MB, after the open budget is lifted. The scan
// reads every cluster header anyway, so a cluster (or, in a cluster of unknown size, a block) above the cap refuses
// the file. Sizes count as declared, so a cut-off file is enough to show it.
TEST (Limits, AClusterOrBlockAboveTheCapIsRefused)
{
    TempDir t;
    const auto segment = unknownSize ({ 0x18, 0x53, 0x80, 0x67 });
    auto sizes = scanContainer (written (t, ebmlHeader() + segment
                                                + header ({ 0x1f, 0x43, 0xb6, 0x75 }, (juce::uint64) maxClusterBytes + 1) + "abc"));
    ASSERT_TRUE (sizes.has_value());
    const auto error = checkContainerSizes (*sizes);
    EXPECT_TRUE (error.contains ("a cluster at")) << error;
    EXPECT_TRUE (error.contains (juce::String (maxClusterBytes + 1) + " bytes; the cap is " + juce::String (maxClusterBytes))) << error;
    EXPECT_FALSE (error.contains ("damaged")) << error;

    sizes = scanContainer (written (t, ebmlHeader() + segment + unknownSize ({ 0x1f, 0x43, 0xb6, 0x75 })
                                           + element ({ 0xe7 }, std::string (1, '\0'))
                                           + header ({ 0xa3 }, (juce::uint64) maxClusterBytes + 1) + "abc"));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (checkContainerSizes (*sizes).contains ("a block at")) << checkContainerSizes (*sizes);

    sizes = scanContainer (written (t, ebmlHeader() + segment + header ({ 0x1f, 0x43, 0xb6, 0x75 }, (juce::uint64) maxClusterBytes) + "abc"));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (checkContainerSizes (*sizes).isEmpty()) << checkContainerSizes (*sizes);
}

TEST (Limits, AFileWithA200MegabyteBlockIsRefusedWithBoundedMemory)
{
    TempDir t;
    const auto source = writeRawA3mkv (t.dir, "source.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false } });
    juce::MemoryBlock block;
    source.loadFileAsData (block);
    const std::string b ((const char*) block.getData(), block.getSize());
    const auto ebml = parsedAt (b, 0);
    const auto ebmlBytes = b.substr (0, ebml.dataStart + ebml.size);
    const auto segment = parsedAt (b, ebmlBytes.size());
    std::string body;
    for (auto p = segment.dataStart; p < std::min (b.size(), segment.dataStart + segment.size);)
    {
        const auto e = parsedAt (b, p);
        body += b.substr (p, e.dataStart + e.size - p);
        p = e.dataStart + e.size;
    }
    // One cluster holding one 200 MiB SimpleBlock for track 1, behind the muxer's own elements.
    const auto blockBytes = std::string ("\x81\x00\x00\x80", 4) + std::string (200 * (size_t) mebibyte, '\0');
    const auto big = element ({ 0x1f, 0x43, 0xb6, 0x75 }, element ({ 0xe7 }, std::string (1, '\0')) + element ({ 0xa3 }, blockBytes));
    const auto file = t.dir.getChildFile ("bigblock.a3mkv");
    {
        const auto bytes = ebmlBytes + element ({ 0x18, 0x53, 0x80, 0x67 }, body + big);
        ASSERT_TRUE (file.replaceWithData (bytes.data(), bytes.size()));
    }
    const auto baseline = baselinePeakKb (t);
    for (const auto* command : { "info", "verify" })
    {
        const auto m = runMeasured (t, { command, file.getFullPathName() });
        EXPECT_EQ (m.exitCode, 2) << command << ": " << m.err;
        EXPECT_TRUE (m.err.contains ("the cap is " + juce::String (maxClusterBytes))) << m.err;
        EXPECT_LT (m.peakKb, baseline + allowedGrowthKb) << command << " peaked at " << m.peakKb << " KB";
        EXPECT_LT (m.seconds, 2.0);
    }
    file.deleteFile();
}

// libav may keep any FileData of an AttachedFile that has two; the largest is the one that counts.
TEST (Limits, TheLargestFileDataOfAnAttachmentCounts)
{
    TempDir t;
    const auto file = element ({ 0x61, 0xa7 }, element ({ 0x46, 0x6e }, "cover.jpg") + element ({ 0x46, 0x5c }, std::string (15000000, 'd'))
                                                   + element ({ 0x46, 0x5c }, "\xff\xd8\xff"));
    const auto sizes = scanContainer (written (t, ebmlHeader() + unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + attachments (file)));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_EQ (sizeOf (*sizes, "cover.jpg"), 15000000);
    EXPECT_TRUE (checkContainerSizes (*sizes).contains ("cover.jpg is 15000000 bytes")) << checkContainerSizes (*sizes);
}

// ---- the writer's source audio ----

// The reviewer's case: a "stem.wav" that is an ffconcat list makes libav open the file it names itself, outside the
// scan and the budget (a3t build peaked at 2.3 GB). Sources may only be audio formats, and no demuxer may open
// another file.
TEST (Limits, ASourceThatOpensAnotherFileIsRefused)
{
    TempDir t;
    writeRawA3mkv (t.dir, "hostile.mkv", { { "notes.txt", zeros (maxOtherAttachmentBytes + 1), false } });
    const auto list = t.dir.getChildFile ("stem.wav");
    ASSERT_TRUE (list.replaceWithText ("ffconcat version 1.0\nfile hostile.mkv\n"));
    juce::String why;
    EXPECT_EQ (av::openFormat (list, &why), nullptr);
    EXPECT_TRUE (why.contains ("audio formats")) << why;
    EXPECT_FALSE (probeAudio (list).has_value());

    WriteRequest r;
    r.original = list;
    r.stems = { writeTestWav (t.dir, "s.wav", 44100, 2, 16, 4000, 220.0) };
    r.data.uuid = uuid;
    r.output = t.dir.getChildFile ("out.a3mkv");
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("audio formats")) << result.error;
}

// A source with a cover larger than the open budget: the writer says why it cannot read it.
TEST (Limits, TheWriterSaysWhyItCannotReadASource)
{
    TempDir t;
    const auto bytes = mp4WithCover ((size_t) openBudgetBytes + 1000000);
    const auto source = t.dir.getChildFile ("cover.m4a");
    ASSERT_TRUE (source.replaceWithData (bytes.data(), bytes.size()));
    WriteRequest r;
    r.original = source;
    r.stems = { writeTestWav (t.dir, "s.wav", 44100, 2, 16, 4000, 220.0) };
    r.data.uuid = uuid;
    r.output = t.dir.getChildFile ("out.a3mkv");
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("before the first audio")) << result.error;
}

// ---- counting frames: bounded, and without decoding where the codec allows ----

// The count by packet headers (FLAC) and sizes (PCM) is the decoder's count, to the frame.
TEST (Limits, TheQuickCountIsTheDecodersCount)
{
    TempDir t;
    const auto file = writeTestA3mkv (t.dir, 4, false, 44100 * 3 + 777);
    for (int track = 0; track <= 4; ++track)
    {
        const auto decoded = countFrames (file, track);
        ASSERT_TRUE (decoded.has_value()) << track;
        EXPECT_EQ (countFramesQuickly (file, track), decoded) << track;
    }
}

// Past the cap a count gives up (nullopt), whether it decodes or reads headers; the default cap is six hours.
TEST (Limits, ACountStopsAtItsCap)
{
    TempDir t;
    const auto file = writeTestA3mkv (t.dir, 1, false, 20000);
    EXPECT_EQ (countFramesUpTo (file, 1, 20000), std::optional<juce::int64> (20000));
    EXPECT_FALSE (countFramesUpTo (file, 1, 19999).has_value());
    EXPECT_EQ (countFramesQuickly (file, 1, 20000), std::optional<juce::int64> (20000));
    EXPECT_FALSE (countFramesQuickly (file, 1, 19999).has_value());
    EXPECT_FALSE (countFramesQuickly (file, 0, 19999).has_value());   // the PCM track 0
    EXPECT_EQ (maxCountedSeconds, 6 * 60 * 60);
}

// A file whose container says it is longer than a count may run (and whose a3t.json does not give the length) is
// not opened: counting it would take time in proportion to the audio, not the file.
TEST (Limits, AFileLongerThanTheCountCapIsRefused)
{
    TempDir t;
    const auto file = writeRawA3mkv (t.dir, "long.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false } });
    juce::MemoryBlock bytes;
    ASSERT_TRUE (file.loadFileAsData (bytes));
    std::string b ((const char*) bytes.getData(), bytes.getSize());
    const auto at = b.find ("\x44\x89\x88");   // Info/Duration, an 8-byte float in milliseconds
    ASSERT_NE (at, std::string::npos);
    const double sevenHours = 7.0 * 3600.0 * 1000.0;
    juce::uint64 raw;
    std::memcpy (&raw, &sevenHours, 8);
    for (int i = 0; i < 8; ++i)
        b[at + 3 + (size_t) i] = (char) (raw >> (56 - 8 * i));
    ASSERT_TRUE (file.replaceWithData (b.data(), b.size()));
    const auto opened = openTrack (file);
    EXPECT_EQ (opened.status, Status::none);
    EXPECT_TRUE (opened.error.contains ("six hours")) << opened.error;
}

// ---- third round: Cues, and FLAC headers that lie ----

namespace
{
    std::string uintElement (std::initializer_list<unsigned char> id, juce::uint64 value)
    {
        std::string bytes;
        for (int i = 7; i >= 0; --i)
            bytes += (char) ((value >> (8 * i)) & 0xff);
        return element (id, bytes);
    }

    std::string cuesTo (juce::uint64 position)
    {
        const auto trackPositions = element ({ 0xb7 }, uintElement ({ 0xf7 }, 1) + uintElement ({ 0xf1 }, position));
        return element ({ 0x1c, 0x53, 0xbb, 0x6b }, element ({ 0xbb }, uintElement ({ 0xb3 }, 0) + trackPositions));
    }

    std::string smallCluster() { return element ({ 0x1f, 0x43, 0xb6, 0x75 }, element ({ 0xe7 }, std::string (1, '\0')) + element ({ 0xa3 }, std::string (20, '\0'))); }
}

// The reviewer's I-1: libav seeks to the cluster a Cue names, wherever that is; a cluster hidden in a Void (or inside
// another block's payload) never meets the scan's cluster cap. A Cue must name the start of a cluster the scan walked.
TEST (Limits, ACueMustPointAtAClusterTheScanSaw)
{
    TempDir t;
    const auto segment = unknownSize ({ 0x18, 0x53, 0x80, 0x67 });
    const auto cuesLength = cuesTo (0).size();
    // Cues, then a Void that hides a cluster (its payload starts 9 bytes in), then a real cluster.
    const auto hidden = unknownSize ({ 0x1f, 0x43, 0xb6, 0x75 }) + element ({ 0xe7 }, std::string (1, '\0'))
                        + header ({ 0xa3 }, (juce::uint64) maxClusterBytes * 4);
    const auto voidElement = element ({ 0xec }, hidden + std::string (64, '\0'));
    auto sizes = scanContainer (written (t, ebmlHeader() + segment + cuesTo (cuesLength + 9) + voidElement + smallCluster()));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.contains ("cue")) << sizes->structureProblem;

    // A Cue at the real cluster is fine.
    sizes = scanContainer (written (t, ebmlHeader() + segment + cuesTo (cuesLength + voidElement.size()) + voidElement + smallCluster()));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.isEmpty()) << sizes->structureProblem;
}

namespace
{
    // A Matroska file of one FLAC track made from `wav`, each packet passed through `change` first.
    template <typename Change>
    juce::File flacWithPackets (const juce::File& dir, const juce::File& wav, juce::int64 frames, Change change)
    {
        auto source = encodeFlac (wav, 44100, 16, frames);
        const auto out = dir.getChildFile ("flac.mkv");
        MkvMuxer muxer;
        EXPECT_TRUE (muxer.create (out));
        const auto stream = muxer.addAudio (source->parameters(), source->timeBase(), trackName (0), true);
        EXPECT_TRUE (muxer.start());
        std::vector<std::string> packets;
        std::vector<juce::int64> pts;
        av::Packet packet (av_packet_alloc());
        while (source->next (*packet))
        {
            packets.emplace_back ((const char*) packet->data, (size_t) packet->size);
            pts.push_back (packet->pts);
            av_packet_unref (packet.get());
        }
        packets = change (packets);
        for (size_t i = 0; i < packets.size(); ++i)
        {
            av::Packet p (av_packet_alloc());
            av_new_packet (p.get(), (int) packets[i].size());
            std::memcpy (p->data, packets[i].data(), packets[i].size());
            p->pts = p->dts = i < pts.size() ? pts[i] : pts.back() + (juce::int64) (i - pts.size() + 1) * 4096;
            EXPECT_TRUE (muxer.write (*p, stream, source->timeBase()));
        }
        EXPECT_TRUE (muxer.finish());
        return out;
    }
}

// The reviewer's I-2: a FLAC frame header's block size is trusted only if its CRC-8 holds, it is within STREAMINFO's
// largest block, and the packet is exactly that one frame (its CRC-16 holds). Otherwise the count decodes.
TEST (Limits, TheQuickCountDoesNotTrustAFlacHeaderThatLies)
{
    TempDir t;
    const auto wav = writeTestWav (t.dir, "f.wav", 44100, 2, 16, 44100, 330.0);
    using Packets = std::vector<std::string>;

    const auto lying = flacWithPackets (t.dir, wav, 44100, [] (const Packets&) {
        Packets fake;
        for (int i = 0; i < 2000; ++i)   // header: 65536 frames a block, a wrong CRC-8, then garbage
            fake.push_back (std::string ("\xff\xf8\x79\x18", 4) + (char) (i % 128) + std::string ("\xff\xff\x00", 3) + std::string (16, 'g'));
        return fake;
    });
    EXPECT_EQ (countFramesQuickly (lying, 0), countFrames (lying, 0));
    if (const auto decoder = TrackDecoder::open (lying, 0))   // the container's own length, not 2000 x 65536
        EXPECT_LT (decoder->lengthFrames(), (juce::int64) 2000 * 65536);

    const auto twoInOne = flacWithPackets (t.dir, wav, 44100, [] (const Packets& in) {
        Packets out;
        for (size_t i = 0; i < in.size(); i += 2)
            out.push_back (in[i] + (i + 1 < in.size() ? in[i + 1] : std::string()));
        return out;
    });
    EXPECT_EQ (countFramesQuickly (twoInOne, 0), countFrames (twoInOne, 0));

    const auto damaged = flacWithPackets (t.dir, wav, 44100, [] (Packets in) {
        for (auto& p : in)
            p[p.size() / 2] = (char) (p[p.size() / 2] ^ 0x5a);
        return in;
    });
    EXPECT_EQ (countFramesQuickly (damaged, 0), countFrames (damaged, 0));

    const auto plain = flacWithPackets (t.dir, wav, 44100, [] (Packets in) { return in; });
    EXPECT_EQ (countFramesQuickly (plain, 0), std::optional<juce::int64> (44100));
}

// TrackDecoder takes the container's length as it is (the deck sizes a stem's buffer from it), so a declared
// length past maxCountedSeconds does not open, as openTrack already refuses it.
TEST (Limits, TheDecoderRefusesADeclaredLengthPastTheCap)
{
    TempDir t;
    const auto file = writeRawA3mkv (t.dir, "long.a3mkv", { { "a3t.json", blockOf (jsonOfSize (2000)), false } });
    juce::MemoryBlock bytes;
    ASSERT_TRUE (file.loadFileAsData (bytes));
    std::string b ((const char*) bytes.getData(), bytes.getSize());
    const auto at = b.find ("\x44\x89\x88");
    ASSERT_NE (at, std::string::npos);
    const double sevenHours = 7.0 * 3600.0 * 1000.0;
    juce::uint64 raw;
    std::memcpy (&raw, &sevenHours, 8);
    for (int i = 0; i < 8; ++i)
        b[at + 3 + (size_t) i] = (char) (raw >> (56 - 8 * i));
    ASSERT_TRUE (file.replaceWithData (b.data(), b.size()));
    EXPECT_EQ (TrackDecoder::open (file, 0), nullptr);
}

// ---- fourth round: a Cue position as libav computes it, and the packet cap ----

namespace
{
    // An EBML header whose payload ends in a Void of `voidBytes` (where a cluster could hide before the segment).
    std::string ebmlHeaderWithVoid (size_t voidBytes)
    {
        const auto fields = element ({ 0x42, 0x82 }, "matroska");
        const auto voidElement = element ({ 0xec }, std::string (voidBytes, '\0'));
        return element ({ 0x1a, 0x45, 0xdf, 0xa3 }, fields + voidElement);
    }
}

// The reviewer's I-3: libav adds a CueClusterPosition to the segment start as uint64, so a value of
// 2^64 - segmentStart + X lands on X, before the segment. The scan computes it the same way: X is no walked cluster.
TEST (Limits, ACuePositionThatWrapsIsCheckedWhereLibavLands)
{
    TempDir t;
    const auto ebml = ebmlHeaderWithVoid (200);
    const auto segment = unknownSize ({ 0x18, 0x53, 0x80, 0x67 });
    const auto segmentStart = (juce::uint64) (ebml.size() + segment.size());
    const auto hiddenAt = (juce::uint64) ebml.size() - 100;   // inside the EBML header's Void
    const auto cues = cuesTo (~(juce::uint64) 0 - segmentStart + 1 + hiddenAt);
    auto sizes = scanContainer (written (t, ebml + segment + cues + smallCluster()));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.contains ("cue")) << sizes->structureProblem;

    // A position of size 0 is 0, the segment start (as libav reads it): no cluster starts there either.
    const auto zero = element ({ 0x1c, 0x53, 0xbb, 0x6b }, element ({ 0xbb }, uintElement ({ 0xb3 }, 0)
                                                                + element ({ 0xb7 }, uintElement ({ 0xf7 }, 1) + element ({ 0xf1 }, ""))));
    sizes = scanContainer (written (t, ebmlHeader() + segment + zero + smallCluster()));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.contains ("cue")) << sizes->structureProblem;
}

// The only place before the segment is the EBML header; the real one is about 40 bytes.
TEST (Limits, AnEbmlHeaderAboveFourKibIsRefused)
{
    TempDir t;
    const auto segment = unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + smallCluster();
    auto sizes = scanContainer (written (t, ebmlHeaderWithVoid (5000) + segment));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.contains ("EBML header")) << sizes->structureProblem;
    sizes = scanContainer (written (t, ebmlHeaderWithVoid (1000) + segment));
    ASSERT_TRUE (sizes.has_value());
    EXPECT_TRUE (sizes->structureProblem.isEmpty()) << sizes->structureProblem;
}

namespace
{
    // The reviewer's b3 at a smaller scale: a clean known-size cluster whose second SimpleBlock names track 2 (there
    // is none), so libav resyncs inside it and finds a cluster hidden in that block's payload; the hidden block
    // claims three times the cluster cap and runs on over the following legitimate 7 MiB clusters.
    juce::File resyncFile (const juce::File& dir)
    {
        const auto info = element ({ 0x15, 0x49, 0xa9, 0x66 }, uintElement ({ 0x2a, 0xd7, 0xb1 }, 1000000));
        const auto audio = element ({ 0xe1 }, element ({ 0xb5 }, std::string ("\x40\xe5\x88\x80\x00\x00\x00\x00", 8))
                                                  + uintElement ({ 0x9f }, 1) + uintElement ({ 0x62, 0x64 }, 8));
        const auto tracks = element ({ 0x16, 0x54, 0xae, 0x6b }, element ({ 0xae }, uintElement ({ 0xd7 }, 1) + uintElement ({ 0x73, 0xc5 }, 1)
                                                                                + uintElement ({ 0x83 }, 2) + element ({ 0x86 }, "A_PCM/INT/LIT") + audio));
        const auto block = [] (char track, const std::string& data) {
            return element ({ 0xa3 }, std::string (1, track) + std::string ("\x00\x00\x80", 3) + data);
        };
        const auto cluster = [&] (int ms, const std::string& blocks) {
            return element ({ 0x1f, 0x43, 0xb6, 0x75 }, uintElement ({ 0xe7 }, (juce::uint64) ms) + blocks);
        };
        const auto hiddenBlock = (juce::uint64) maxClusterBytes * 3;
        const auto hidden = unknownSize ({ 0x1f, 0x43, 0xb6, 0x75 }) + uintElement ({ 0xe7 }, 2000)
                            + header ({ 0xa3 }, hiddenBlock) + std::string ("\x81\x00\x00\x80", 4);
        std::string bytes = ebmlHeader() + unknownSize ({ 0x18, 0x53, 0x80, 0x67 }) + info + tracks
                            + cluster (0, block ('\x81', std::string (44100, '\x80')))
                            + cluster (1000, block ('\x81', std::string (44100, '\x80')) + block ('\x82', std::string (16, '\x80') + hidden + std::string (16, '\x80')));
        for (int k = 0; k < 4; ++k)
            bytes += cluster (3000 + k * 166000, block ('\x81', std::string (7 * (size_t) mebibyte, '\x80')));
        const auto file = dir.getChildFile ("resync.mkv");
        EXPECT_TRUE (file.replaceWithData (bytes.data(), bytes.size()));
        return file;
    }
}

// The reviewer's I-4: after a block error libav resyncs byte by byte and can read a cluster the scan never walked.
// The scan cannot model that; the bound is that no reader decodes or copies a packet above maxClusterBytes.
TEST (Limits, NoReaderDecodesAPacketAboveTheClusterCap)
{
    TempDir t;
    const auto file = resyncFile (t.dir);
    EXPECT_FALSE (countFramesQuickly (file, 0).has_value());
    EXPECT_FALSE (countFrames (file, 0).has_value());
    if (auto decoder = TrackDecoder::open (file, 0))
    {
        decoder->seek (88200);
        std::vector<float> buffer (4096);
        float* planes[] = { buffer.data() };
        for (int i = 0; i < 4096 && decoder->read (planes, 4096) > 0; ++i) {}
        EXPECT_TRUE (decoder->failed());
    }
    const auto baseline = baselinePeakKb (t);
    for (const auto* command : { "info", "verify" })
    {
        const auto m = runMeasured (t, { command, file.getFullPathName() });
        EXPECT_GT (m.peakKb, 0);
        // libav still allocates the raw packet (here up to the 24 MiB the block claims); nothing is decoded from it.
        EXPECT_LT (m.peakKb, baseline + 48 * 1024) << command << " peaked at " << m.peakKb << " KB";
    }
}

// ---- event paths (format v1.5) ----

namespace
{
    Event setposWithPoints (int stem, double beat, int points)
    {
        Event e;
        e.type = EventType::setpos;
        e.stem = stem;
        e.beat = beat;
        for (int i = 1; i <= points; ++i)
            e.path.push_back ({ (double) i, 1.0, 2.0 });
        return e;
    }

    std::string jsonWithPathEvents (int events, int pointsEach)
    {
        std::string path = "[";
        for (int i = 1; i <= pointsEach; ++i)
            path += std::string (i > 1 ? "," : "") + "{\"beat\":" + std::to_string (i) + ",\"azimuth\":1,\"elevation\":2}";
        path += "]";
        std::string list = "[";
        for (int i = 0; i < events; ++i)
            list += std::string (i ? "," : "") + "{\"type\":\"setpos\",\"stem\":0,\"beat\":" + std::to_string (i * 300)
                    + ",\"azimuth\":0,\"elevation\":0,\"path\":" + path + "}";
        return std::string (R"({"version":1,"uuid":")") + uuid + "\",\"events\":" + list + "]}";
    }
}

TEST (Limits, AFileWithTooManyPathPointsIsRefusedByVerify)
{
    TempDir t;
    const auto json = jsonWithPathEvents (65, maxPathPoints);   // 16640 points
    const auto file = fileWithJson (t, json);
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok) << opened.error;
    ASSERT_EQ (opened.overLimit.size(), 1);
    EXPECT_TRUE (opened.overLimit[0].contains ("16640")) << opened.overLimit[0];
    EXPECT_TRUE (opened.overLimit[0].contains (juce::String (maxPathPointsPerFile))) << opened.overLimit[0];
    EXPECT_FALSE (verifyTrack (file).ok);

    const auto atCap = parse (juce::String (jsonWithPathEvents (64, maxPathPoints)));
    ASSERT_EQ (atCap.status, Status::ok);
    EXPECT_TRUE (atCap.overLimit.isEmpty()) << atCap.overLimit.joinIntoString ("; ");
}

TEST (Limits, TheWriterRefusesAnUnsortedPath)
{
    A3tData d;
    d.uuid = uuid;
    auto e = setposWithPoints (0, 0.0, 3);
    e.path[2].beatOffset = 2.0;   // repeats
    d.events = { e };
    EXPECT_TRUE (checkValues (d).contains ("path")) << checkValues (d);
    d.events[0].path[2].beatOffset = 1.5;   // backwards
    EXPECT_FALSE (checkValues (d).isEmpty());
    d.events[0].path = { { 0.0, 1.0, 2.0 } };   // first not above 0
    EXPECT_FALSE (checkValues (d).isEmpty());
    d.events[0].path = { { maxPathBeats + 1.0, 1.0, 2.0 } };
    EXPECT_FALSE (checkValues (d).isEmpty());
    d.events[0].path = { { std::numeric_limits<double>::quiet_NaN(), 1.0, 2.0 } };
    EXPECT_FALSE (checkValues (d).isEmpty());
    d.events[0].path = { { 1.0, std::numeric_limits<double>::infinity(), 2.0 } };
    EXPECT_FALSE (checkValues (d).isEmpty());
    d.events[0].path = setposWithPoints (0, 0.0, maxPathPoints + 1).path;
    EXPECT_TRUE (checkValues (d).contains (juce::String (maxPathPoints))) << checkValues (d);
}

TEST (Limits, TheWriterRefusesWidthOutsideZeroTo360Degrees)
{
    A3tData d;
    d.uuid = uuid;
    Event e;
    e.type = EventType::setwidth;
    e.width = 361.0;
    d.events = { e };
    EXPECT_TRUE (checkValues (d).contains ("width")) << checkValues (d);
    d.events[0].width = -20.0;
    EXPECT_FALSE (checkValues (d).isEmpty());
    d.events[0].width = 360.0;
    EXPECT_TRUE (checkValues (d).isEmpty()) << checkValues (d);
    d.events[0].width = 90.0;
    d.events[0].widthPath = { { 1.0, 361.0 } };
    EXPECT_TRUE (checkValues (d).contains ("width")) << checkValues (d);
    d.events[0].widthPath = { { 1.0, 45.0 } };
    EXPECT_TRUE (checkValues (d).isEmpty()) << checkValues (d);
}

TEST (Limits, TheWriterRefusesMorePathPointsThanAFileMayCarry)
{
    A3tData d;
    d.uuid = uuid;
    for (int i = 0; i < 65; ++i)
        d.events.push_back (setposWithPoints (0, i * 300.0, maxPathPoints));
    EXPECT_TRUE (checkValues (d).contains (juce::String (maxPathPointsPerFile))) << checkValues (d);
}

TEST (Limits, A256PointPathIsAccepted)
{
    A3tData d;
    d.uuid = uuid;
    d.events = { setposWithPoints (0, 0.0, maxPathPoints) };
    EXPECT_TRUE (checkValues (d).isEmpty()) << checkValues (d);
    const auto r = parse (serialise (d));
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_EQ (r.data.events.size(), 1u);
    EXPECT_EQ (r.data.events[0].path.size(), (size_t) maxPathPoints);
}
