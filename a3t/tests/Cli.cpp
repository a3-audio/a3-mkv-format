// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Audio.h"
#include "a3t/Json.h"
#include "a3t/Reader.h"
#include "a3t/Sidecar.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

using namespace a3t;

namespace
{
    struct Run
    {
        int exitCode = -1;
        juce::String out, err;
    };

    // stderr goes to a file so it stays apart from stdout (ChildProcess would merge them).
    // `inDir`: run with that working directory, so relative paths are the CLI's to resolve.
    Run runWith (const TempDir& t, const juce::StringArray& args, bool inDir)
    {
        const auto errFile = t.dir.getChildFile ("stderr.txt");
        const juce::String script = inDir ? "cd \"$1\" && err=$2 && shift 2 && exec \"$@\" 2>\"$err\""
                                          : "err=$2; shift 2; exec \"$@\" 2>\"$err\"";
        juce::StringArray command { "/bin/sh", "-c", script, "sh", t.dir.getFullPathName(),
                                    errFile.getFullPathName(), A3T_CLI_PATH };
        command.addArray (args);
        juce::ChildProcess child;
        Run result;
        if (! child.start (command, juce::ChildProcess::wantStdOut))
            return result;
        result.out = child.readAllProcessOutput();
        child.waitForProcessToFinish (60000);
        result.exitCode = (int) child.getExitCode();
        result.err = errFile.loadFileAsString();
        return result;
    }

    Run run (const TempDir& t, const juce::StringArray& args) { return runWith (t, args, false); }
    Run runIn (const TempDir& t, const juce::StringArray& args) { return runWith (t, args, true); }

    juce::String path (const juce::File& f) { return f.getFullPathName(); }

    juce::File writeMeta (const TempDir& t, const juce::String& json)
    {
        const auto f = t.dir.getChildFile ("meta.json");
        f.replaceWithText (json);
        return f;
    }

    juce::StringArray buildArgs (const TempDir& t, const juce::File& out, juce::int64 stem3Frames = 20000)
    {
        const auto original = writeTestWav (t.dir, "original.wav", 48000, 2, 16, 20000, 440.0);
        juce::StringArray args { "build", "--original", path (original) };
        for (int s = 1; s <= 4; ++s)
            args.addArray ({ "--stem" + juce::String (s),
                             path (writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", 48000, 2, 16,
                                                 s == 3 ? stem3Frames : 20000, 220.0 * s)) });
        args.addArray ({ "--meta", path (writeMeta (t, R"({"track":{"title":"Cli Title"}})")), "--out", path (out) });
        return args;
    }

    juce::File built (const TempDir& t)
    {
        const auto out = t.dir.getChildFile ("song.a3mkv");
        const auto r = run (t, buildArgs (t, out));
        EXPECT_EQ (r.exitCode, 0) << r.err;
        return out;
    }

    // The rig changed the rating of the track beside `file`.
    juce::File rigSet (const juce::File& file, const juce::String& field, int value, const juce::String& basedOn = {})
    {
        Sidecar s;
        s.basedOnUuid = basedOn.isEmpty() ? openTrack (file).data.uuid : basedOn;
        s.basedOnRevision = 1;
        s.trackFields.set (field, value);
        const auto side = sidecarFileFor (file);
        EXPECT_TRUE (saveSidecar (side, s));
        return side;
    }

    juce::File rigRated (const juce::File& file, int rating, const juce::String& basedOn = {})
    {
        return rigSet (file, "rating", rating, basedOn);
    }

    // Runs `args` and expects a usage error that leaves the file and its sidecar byte-identical.
    void expectUsageErrorAndNothingWritten (const TempDir& t, const juce::File& file, const juce::File& side,
                                            const juce::StringArray& args)
    {
        const auto fileBefore = bytesOf (file);
        const auto sideBefore = bytesOf (side);
        const auto r = run (t, args);
        EXPECT_EQ (r.exitCode, 1) << args.joinIntoString (" ");
        EXPECT_FALSE (r.err.isEmpty());
        EXPECT_EQ (bytesOf (file), fileBefore);
        ASSERT_TRUE (side.existsAsFile());
        EXPECT_EQ (bytesOf (side), sideBefore);
    }
}

TEST (Cli, BuildThenInfoThenVerify)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    const auto b = run (t, buildArgs (t, out));
    EXPECT_EQ (b.exitCode, 0) << b.err;
    EXPECT_EQ (b.out.trim(), path (out));
    ASSERT_TRUE (out.existsAsFile());

    const auto info = run (t, { "info", path (out) });
    EXPECT_EQ (info.exitCode, 0) << info.err;
    EXPECT_TRUE (info.out.contains ("Cli Title"));
    EXPECT_TRUE (info.out.contains ("\"revision\": 1"));

    const auto v = run (t, { "verify", path (out) });
    EXPECT_EQ (v.exitCode, 0) << v.err;
}

TEST (Cli, VerifyFailsOnAFileThatIsNotAnA3mkv)
{
    TempDir t;
    const auto junk = t.dir.getChildFile ("junk.a3mkv");
    junk.replaceWithText ("this is not matroska");
    const auto r = run (t, { "verify", path (junk) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_FALSE (r.err.isEmpty());
}

TEST (Cli, BuildRefusesUnequalStems)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    const auto r = run (t, buildArgs (t, out, 19990));
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("19990")) << r.err;
    EXPECT_TRUE (r.err.contains ("20000")) << r.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, MergeListShowsTheRigsChange)
{
    TempDir t;
    const auto file = built (t);
    rigRated (file, 5);
    const auto r = run (t, { "merge", path (file), "--list" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.contains ("trackField:rating")) << r.out;
}

TEST (Cli, MergeTakeAllAppliesAndDeletesTheSidecar)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5);
    const auto r = run (t, { "merge", path (file), "--take", "all" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_FALSE (side.exists());

    const auto info = run (t, { "info", path (file) });
    EXPECT_TRUE (info.out.contains ("\"rating\": 5")) << info.out;
    EXPECT_EQ (openTrack (file).data.revision, 2);
}

TEST (Cli, MergeTakeNoneKeepsTheFile)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5);
    const auto fileBefore = bytesOf (file);
    const auto sideBefore = bytesOf (side);
    const auto r = run (t, { "merge", path (file), "--take", "none" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_EQ (bytesOf (file), fileBefore);
    ASSERT_TRUE (side.existsAsFile());
    EXPECT_EQ (bytesOf (side), sideBefore);
}

TEST (Cli, UsageErrorIsExitOne)
{
    TempDir t;
    EXPECT_EQ (run (t, {}).exitCode, 1);
    EXPECT_EQ (run (t, { "frobnicate" }).exitCode, 1);
    EXPECT_EQ (run (t, { "info" }).exitCode, 1);
    EXPECT_EQ (run (t, { "build", "--original", "x" }).exitCode, 1);
    EXPECT_EQ (run (t, { "info", "f", "--nope", "1" }).exitCode, 1);
    const auto r = run (t, { "frobnicate" });
    EXPECT_FALSE (r.err.isEmpty());
    EXPECT_TRUE (r.out.isEmpty());
}

TEST (Cli, ConvertOptionIsParsed)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("converted.a3mkv");
    auto args = buildArgs (t, out);
    auto bad = args;
    bad.addArray ({ "--convert", "abc" });
    EXPECT_EQ (run (t, bad).exitCode, 1);
    EXPECT_FALSE (out.exists());

    args.addArray ({ "--convert", "44100/24" });
    const auto r = run (t, args);
    ASSERT_EQ (r.exitCode, 0) << r.err;
    const auto info = probeAudio (out, 0);
    ASSERT_TRUE (info.has_value());
    EXPECT_EQ (info->sampleRate, 44100);
    EXPECT_EQ (info->bitDepth, 24);
}

TEST (Cli, MergeUnknownKeyWritesNothing)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5);
    const auto fileBefore = bytesOf (file);
    const auto sideBefore = bytesOf (side);
    const auto r = run (t, { "merge", path (file), "--take", "trackField:rating,trackField:nonsense" });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("trackField:nonsense")) << r.err;
    EXPECT_EQ (bytesOf (file), fileBefore);
    EXPECT_EQ (bytesOf (side), sideBefore);
}

TEST (Cli, MergeWithAForeignSidecarFails)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5, "99999999-9999-9999-9999-999999999999");
    const auto fileBefore = bytesOf (file);
    const auto r = run (t, { "merge", path (file), "--take", "all" });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_FALSE (r.err.isEmpty());
    EXPECT_EQ (bytesOf (file), fileBefore);
    EXPECT_TRUE (side.existsAsFile());
}

TEST (Cli, InfoOnADamagedFilePrintsStatusAndExitsZero)
{
    TempDir t;
    const auto file = built (t);
    patchBytes (file, "\"version\": 2", "\"version\": x");
    ASSERT_EQ (openTrack (file).status, Status::damaged);
    const auto r = run (t, { "info", path (file) });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.contains ("damaged")) << r.out;
}

TEST (Cli, MergeTakeWithoutKeysIsAUsageErrorAndWritesNothing)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5);
    for (const char* take : { "", "  ", ",", "trackField:rating,,trackField:rating", ",trackField:rating" })
        expectUsageErrorAndNothingWritten (t, file, side, { "merge", path (file), "--take", take });
}

TEST (Cli, MergeTakeWithListIsAUsageError)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5);
    expectUsageErrorAndNothingWritten (t, file, side, { "merge", path (file), "--take", "all", "--list" });
}

TEST (Cli, MergeListAndTakeNoneLeaveFileAndSidecarIdentical)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 5);
    const auto fileBefore = bytesOf (file);
    const auto sideBefore = bytesOf (side);
    EXPECT_EQ (run (t, { "merge", path (file), "--list" }).exitCode, 0);
    EXPECT_EQ (bytesOf (file), fileBefore);
    EXPECT_EQ (bytesOf (side), sideBefore);
}

TEST (Cli, InfoSaysWhetherASidecarWasApplied)
{
    TempDir t;
    const auto file = built (t);
    EXPECT_TRUE (run (t, { "info", path (file) }).out.contains ("sidecar: none"));

    const auto side = rigRated (file, 5);
    const auto applied = run (t, { "info", path (file) });
    EXPECT_TRUE (applied.out.contains ("sidecar: applied (" + path (side) + ")")) << applied.out;

    rigRated (file, 5, "99999999-9999-9999-9999-999999999999");
    const auto ignored = run (t, { "info", path (file) });
    EXPECT_TRUE (ignored.out.contains ("sidecar: ignored (")) << ignored.out;
    EXPECT_TRUE (ignored.out.contains ("another track")) << ignored.out;
}

TEST (Cli, ConvertOptionRejectsOddValues)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("converted.a3mkv");
    for (const char* bad : { "44100//24", "44100", "/24", "44100/", "0/24", "44100/32", "-1/24", "+44100/24",
                             "12345678/24", "768001/24", "44100/24/1", "44.1/24", "abc/24", "" })
    {
        auto args = buildArgs (t, out);
        args.addArray ({ "--convert", bad });
        EXPECT_EQ (run (t, args).exitCode, 1) << bad;
        EXPECT_FALSE (out.exists()) << bad;
    }
    for (const char* good : { "48000/16", "768000/24" })
    {
        auto args = buildArgs (t, out);
        args.addArray ({ "--convert", good });
        EXPECT_EQ (run (t, args).exitCode, 0) << good;
        out.deleteFile();
    }
}

TEST (Cli, OptionValueStartingWithDashesIsRefused)
{
    TempDir t;
    const auto r = run (t, { "build", "--out", "--stem1", "x" });
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_TRUE (r.err.contains ("--out")) << r.err;
}

TEST (Cli, RepeatedOptionIsRefused)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.addArray ({ "--stem1", path (t.dir.getChildFile ("stem2.wav")) });
    const auto r = run (t, args);
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_TRUE (r.err.contains ("--stem1")) << r.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, MergeWithNothingToMergeIsANoOp)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigRated (file, 0);   // the file's own rating: no difference
    const auto fileBefore = bytesOf (file);
    const auto r = run (t, { "merge", path (file), "--take", "all" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    // A sidecar equal to the file would later override newer laptop edits on the rig.
    EXPECT_TRUE (r.err.contains ("nothing to merge; the sidecar matched the file and was removed")) << r.err;
    EXPECT_EQ (bytesOf (file), fileBefore);
    EXPECT_FALSE (side.exists());
    EXPECT_EQ (openTrack (file).data.revision, 1);
}

TEST (Cli, MergeAppliesAnAutomaticChangeOnItsOwn)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigSet (file, "playCount", 7);
    const auto r = run (t, { "merge", path (file), "--take", "none" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_EQ (openTrack (file).data.revision, 1);   // none writes nothing

    EXPECT_EQ (run (t, { "merge", path (file), "--take", "all" }).exitCode, 0);
    EXPECT_EQ (openTrack (file).data.track.playCount, 7);
    EXPECT_EQ (openTrack (file).data.revision, 2);
    EXPECT_FALSE (side.exists());
}

TEST (Cli, VerifyFailsOnUnequalLengths)
{
    TempDir t;
    const auto file = handBuiltFile (t.dir, 44100, 30000, 7, "11111111-2222-3333-4444-555555555555");
    const auto r = run (t, { "verify", path (file) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("30007")) << r.err;
}

TEST (Cli, BuildFailsOnMissingOrBadMeta)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto missing = buildArgs (t, out);
    missing.set (missing.indexOf ("--meta") + 1, path (t.dir.getChildFile ("nope.json")));
    EXPECT_EQ (run (t, missing).exitCode, 2);

    auto bad = buildArgs (t, out);
    bad.set (bad.indexOf ("--meta") + 1, path (writeMeta (t, "{ not json")));
    const auto r = run (t, bad);
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_FALSE (r.err.isEmpty());
    EXPECT_FALSE (out.exists());
}

TEST (Cli, MergeFindsTheSidecarByUuidAfterARename)
{
    TempDir t;
    const auto file = built (t);
    rigRated (file, 5);
    const auto renamed = t.dir.getChildFile ("renamed.a3mkv");
    ASSERT_TRUE (file.moveFileTo (renamed));
    const auto r = run (t, { "merge", path (renamed), "--take", "all" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_EQ (openTrack (renamed).data.track.rating, 5);
    EXPECT_TRUE (t.dir.findChildFiles (juce::File::findFiles, false, "*.a3events.json").isEmpty());
}

namespace
{
    // True when `text` has a line that starts with `label` and continues with a number.
    bool hasNumberLine (const juce::String& text, const juce::String& label)
    {
        for (const auto& line : juce::StringArray::fromLines (text))
            if (line.startsWith (label) && line.substring (label.length()).trim().containsOnly ("0123456789."))
                return line.substring (label.length()).trim().isNotEmpty();
        return false;
    }
}

TEST (Cli, SeekbenchPrintsMedianAndMax)
{
    TempDir t;
    const auto file = built (t);
    const auto r = run (t, { "seekbench", path (file), "--seeks", "20" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.contains ("seeks: 20\n"));
    EXPECT_TRUE (hasNumberLine (r.out, "median ms:")) << r.out;
    EXPECT_TRUE (hasNumberLine (r.out, "p95 ms:")) << r.out;
    EXPECT_TRUE (hasNumberLine (r.out, "max ms:")) << r.out;
    EXPECT_TRUE (r.out.contains ("bytes read per second of audio:"));
}

TEST (Cli, SeekbenchRefusesBadArguments)
{
    TempDir t;
    const auto file = built (t);
    EXPECT_EQ (run (t, { "seekbench", path (file), "--seeks", "0" }).exitCode, 1);
    EXPECT_EQ (run (t, { "seekbench", path (file), "--seeks", "abc" }).exitCode, 1);
    EXPECT_EQ (run (t, { "seekbench", path (file), "--seeks", "100001" }).exitCode, 1);
    EXPECT_EQ (run (t, { "seekbench" }).exitCode, 1);

    const auto notMkv = writeTestWav (t.dir, "plain.wav", 48000, 2, 16, 1000, 440.0);
    const auto r = run (t, { "seekbench", path (notMkv) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_FALSE (r.err.isEmpty());
}

TEST (Cli, SeekbenchCompareReadsLooseStems)
{
    TempDir t;
    const auto file = built (t);
    const auto loose = t.dir.getChildFile ("loose");
    loose.createDirectory();
    // The decoder probes content, not names, so WAV bytes under the .flac names stand in for FLAC files.
    for (int s = 1; s <= 4; ++s)
        writeTestWav (loose, "stem" + juce::String (s) + ".flac", 48000, 2, 16, 20000, 220.0 * s);

    const auto r = run (t, { "seekbench", path (file), "--seeks", "5", "--compare", path (loose) });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.contains ("separate files:\nseeks: 5\n"));
    EXPECT_TRUE (hasNumberLine (r.out, "median ms:")) << r.out;
    EXPECT_TRUE (r.out.fromFirstOccurrenceOf ("separate files:", false, false).contains ("max ms:"));

    const auto missing = run (t, { "seekbench", path (file), "--compare", path (t.dir.getChildFile ("nope")) });
    EXPECT_EQ (missing.exitCode, 2);
    EXPECT_FALSE (missing.err.isEmpty());
}

TEST (Cli, HugeFiniteValuesSurviveBuildAndInfo)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.set (args.indexOf ("--meta") + 1, path (writeMeta (t, R"({"cues":[{"kind":"memory","time":1e300}],
        "events":[{"type":"setpos","stem":1,"beat":2,"azimuth":1e305,"elevation":0}]})")));
    const auto b = run (t, args);
    ASSERT_EQ (b.exitCode, 0) << b.err;
    const auto data = openTrack (out).data;
    ASSERT_EQ (data.cues.size(), 1u);
    EXPECT_EQ (data.cues[0].time, 1e300);
    ASSERT_EQ (data.events.size(), 1u);
    EXPECT_EQ (data.events[0].azimuth, 1e305);
    const auto info = run (t, { "info", path (out) });
    EXPECT_EQ (info.exitCode, 0) << info.err;
    // info prints a3t.json first; read it back rather than matching JUCE's number text.
    const auto shown = parse (info.out.upToFirstOccurrenceOf ("\nstatus:", false, false));
    ASSERT_EQ (shown.status, Status::ok) << info.out;
    ASSERT_EQ (shown.data.cues.size(), 1u);
    EXPECT_EQ (shown.data.cues[0].time, 1e300);
    ASSERT_EQ (shown.data.events.size(), 1u);
    EXPECT_EQ (shown.data.events[0].azimuth, 1e305);
}

namespace
{
    // `count` resetpos events on one stem, beats 0, 1, 2, ... as a JSON array.
    juce::String resetposJson (int count, int stem)
    {
        juce::StringArray items;
        for (int i = 0; i < count; ++i)
            items.add (R"({"type":"resetpos","stem":)" + juce::String (stem) + R"(,"beat":)" + juce::String (i) + "}");
        return "[" + items.joinIntoString (",") + "]";
    }
}

TEST (Cli, BuildRefusesMoreEventsThanTheCap)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.set (args.indexOf ("--meta") + 1, path (writeMeta (t, R"({"events":)" + resetposJson (maxEvents + 1, 0) + "}")));
    const auto r = run (t, args);
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("513")) << r.err;
    EXPECT_FALSE (out.exists());
}

// The rig dropped 100 of the laptop's 500 events and added 112; taking only the additions gives 612.
TEST (Cli, MergeThatWouldExceedTheEventCapWritesNothing)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.set (args.indexOf ("--meta") + 1, path (writeMeta (t, R"({"events":)" + resetposJson (500, 0) + "}")));
    ASSERT_EQ (run (t, args).exitCode, 0);
    const auto side = sidecarFileFor (out);
    side.replaceWithText (R"({"version":2,"based_on":{"uuid":")" + openTrack (out).data.uuid
                          + R"(","revision":1},"events":)" + resetposJson (400, 0).dropLastCharacters (1) + ","
                          + resetposJson (112, 1).substring (1) + "}");
    juce::StringArray added;
    for (const auto& line : juce::StringArray::fromLines (run (t, { "merge", path (out), "--list" }).out))
        if (line.contains ("\tadded\t"))
            added.add (line.upToFirstOccurrenceOf ("\t", false, false));
    ASSERT_EQ (added.size(), 112);

    const auto fileBefore = bytesOf (out);
    const auto sideBefore = bytesOf (side);
    const auto r = run (t, { "merge", path (out), "--take", added.joinIntoString (",") });
    EXPECT_EQ (r.exitCode, 2) << r.err;
    EXPECT_TRUE (r.err.contains ("612 events")) << r.err;
    EXPECT_EQ (bytesOf (out), fileBefore);
    ASSERT_TRUE (side.existsAsFile());
    EXPECT_EQ (bytesOf (side), sideBefore);
}

TEST (Cli, BuildRefusesNestingBehindASingleQuotedString)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.set (args.indexOf ("--meta") + 1, path (writeMeta (t, R"({"version":1,"x":['"',)"
                                                                     + juce::String::repeatedString ("[", 300000))));
    const auto r = run (t, args);
    EXPECT_EQ (r.exitCode, 2) << r.err;
    EXPECT_TRUE (r.err.contains ("nests too deeply")) << r.err;
    EXPECT_FALSE (out.exists());
}

namespace
{
    // The rig's sidecar with `body` added at the top level (after based_on).
    juce::File rigSidecarWith (const juce::File& file, const juce::String& body)
    {
        const auto side = sidecarFileFor (file);
        side.replaceWithText (R"({"version":2,"based_on":{"uuid":")" + openTrack (file).data.uuid
                              + R"(","revision":1},)" + body + "}");
        return side;
    }
}

TEST (Cli, MergeKeepsASidecarWithUnknownKeys)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigSidecarWith (file, R"("track":{"rating":5},"future":{"a":1},"analysis":{"later":2})");
    const auto r = run (t, { "merge", path (file), "--take", "all" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_EQ (openTrack (file).data.track.rating, 5);
    EXPECT_EQ (openTrack (file).data.revision, 2);
    ASSERT_TRUE (side.existsAsFile());
    EXPECT_TRUE (r.err.contains ("merged; sidecar kept: it holds keys this a3t does not know: future, analysis.later"))
        << r.err;
}

TEST (Cli, NothingToMergeKeepsASidecarWithUnknownKeys)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigSidecarWith (file, R"("track":{"rating":0},"future":1)");
    const auto fileBefore = bytesOf (file);
    const auto sideBefore = bytesOf (side);
    const auto r = run (t, { "merge", path (file), "--take", "all" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.err.contains ("nothing to merge; sidecar kept: it holds keys this a3t does not know: future")) << r.err;
    EXPECT_EQ (bytesOf (file), fileBefore);
    ASSERT_TRUE (side.existsAsFile());
    EXPECT_EQ (bytesOf (side), sideBefore);
}

TEST (Cli, MergeTakesTheRigsStems)
{
    TempDir t;
    const auto file = built (t);
    const auto side = rigSidecarWith (file, R"("stems":[{"label":"Drums","colour":"#ff0000"}])");
    const auto list = run (t, { "merge", path (file), "--list" });
    EXPECT_TRUE (list.out.startsWith ("stems\tchanged\t")) << list.out;
    const auto r = run (t, { "merge", path (file), "--take", "stems" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_EQ (openTrack (file).data.stems[0].label, "Drums");
    EXPECT_FALSE (side.exists());
}

// verify checks what the writer's own verification checks, not only lengths.
TEST (Cli, VerifyFailsOnMisnamedOrNonFlacStems)
{
    {
        TempDir t;
        const auto file = handBuiltPcmFile (t.dir, { "Original", "Stem 1", "Stem 2", "Stem 3", "Stem 4" },
                                            "11111111-2222-3333-4444-555555555555");
        const auto r = run (t, { "verify", path (file) });
        EXPECT_EQ (r.exitCode, 2);
        EXPECT_TRUE (r.err.contains ("Stem 1 is not FLAC")) << r.err;
    }
    {
        TempDir t;
        const auto file = handBuiltPcmFile (t.dir, { "Original", "Drums", "Stem 2", "Stem 3", "Stem 4" },
                                            "11111111-2222-3333-4444-555555555555");
        const auto r = run (t, { "verify", path (file) });
        EXPECT_EQ (r.exitCode, 2);
        EXPECT_TRUE (r.err.contains ("track 2 is not named Stem 1")) << r.err;
    }
}

// A copy cut off at 60% (a stick pulled mid-copy): nothing crashes and verify says it is broken.
TEST (Cli, ATruncatedFileFailsVerifyAndDoesNotCrash)
{
    TempDir t;
    const auto file = built (t);
    const auto whole = bytesOf (file);
    const auto cut = t.dir.getChildFile ("cut.a3mkv");
    ASSERT_TRUE (cut.replaceWithData (whole.getData(), whole.getSize() * 6 / 10));
    const auto opened = openTrack (cut);
    juce::ignoreUnused (opened);   // any status; reaching this line is the point
    const auto r = run (t, { "verify", path (cut) });
    EXPECT_EQ (r.exitCode, 2) << r.err;
    EXPECT_FALSE (r.err.isEmpty());
    EXPECT_NE (run (t, { "info", path (cut) }).exitCode, 139);
}

namespace
{
    // build, info, verify and merge on `name`, relative to the working directory `t.dir`.
    void roundTripUnder (const TempDir& t, const juce::String& name)
    {
        const auto file = t.dir.getChildFile (name);
        auto args = buildArgs (t, file);
        args.set (args.indexOf ("--out") + 1, name);   // as typed, so the CLI resolves it
        const auto b = runIn (t, args);
        ASSERT_EQ (b.exitCode, 0) << name << ": " << b.err;
        ASSERT_TRUE (file.existsAsFile()) << name;
        EXPECT_EQ (runIn (t, { "info", name }).exitCode, 0) << name;
        EXPECT_EQ (runIn (t, { "verify", name }).exitCode, 0) << name;
        const auto side = rigRated (file, 4);
        const auto m = runIn (t, { "merge", name, "--take", "all" });
        EXPECT_EQ (m.exitCode, 0) << name << ": " << m.err;
        EXPECT_EQ (openTrack (file).data.track.rating, 4) << name;
        EXPECT_FALSE (side.exists()) << name;
    }
}

TEST (Cli, RoundTripWithSpacesUnicodeAndALeadingDash)
{
    TempDir t;
    roundTripUnder (t, juce::String (juce::CharPointer_UTF8 ("\xc3\x9c" "ber Song \xe2\x80\x93 1.a3mkv")));
    roundTripUnder (t, "./-dash.a3mkv");
}

TEST (Cli, SeekbenchCompareRefusesLooseStemsOfDifferentFormats)
{
    TempDir t;
    const auto file = built (t);
    const auto loose = t.dir.getChildFile ("loose");
    loose.createDirectory();
    for (int s = 1; s <= 4; ++s)
        writeTestWav (loose, "stem" + juce::String (s) + ".flac", s == 3 ? 44100 : 48000, s == 4 ? 1 : 2, 16, 20000,
                      220.0 * s);
    const auto r = run (t, { "seekbench", path (file), "--seeks", "2", "--compare", path (loose) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("stem3.flac")) << r.err;
    EXPECT_TRUE (r.err.contains ("44100")) << r.err;
}

// --- any number of tracks (D6, D9) -----------------------------------------------------------------

namespace
{
    // `build` arguments for `stems` stems (--stem1..), plus whatever `lead` starts with (--original F or --no-original).
    juce::StringArray tracksArgs (const TempDir& t, const juce::StringArray& lead, int stems, const juce::File& out)
    {
        juce::StringArray args { "build" };
        args.addArray (lead);
        for (int s = 1; s <= stems; ++s)
            args.addArray ({ "--stem" + juce::String (s),
                             path (writeTestWav (t.dir, "s" + juce::String (s) + ".wav", 48000, 2, 16, 20000, 110.0 * s)) });
        args.addArray ({ "--out", path (out) });
        return args;
    }

    juce::StringArray withOriginal (const TempDir& t)
    {
        return { "--original", path (writeTestWav (t.dir, "o.wav", 48000, 2, 16, 20000, 440.0)) };
    }

    // True when `info` prints exactly this line.
    bool infoHas (const Run& info, const juce::String& line)
    {
        return juce::StringArray::fromLines (info.out).contains (line);
    }
}

TEST (Cli, BuildShorthandUnchanged)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, withOriginal (t), 4, out));
    ASSERT_EQ (r.exitCode, 0) << r.err;
    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (infoHas (info, "tracks: 5")) << info.out;
    EXPECT_TRUE (infoHas (info, "stems: 4")) << info.out;
    EXPECT_TRUE (infoHas (info, "original: yes")) << info.out;
}

TEST (Cli, BuildNoOriginalTwoStems)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, { "--no-original" }, 2, out));
    ASSERT_EQ (r.exitCode, 0) << r.err;
    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (infoHas (info, "tracks: 3")) << info.out;
    EXPECT_TRUE (infoHas (info, "stems: 2")) << info.out;
    EXPECT_TRUE (infoHas (info, "original: none")) << info.out;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);
}

TEST (Cli, BuildOriginalOnly)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, withOriginal (t), 0, out));
    ASSERT_EQ (r.exitCode, 0) << r.err;
    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (infoHas (info, "tracks: 1")) << info.out;
    EXPECT_TRUE (infoHas (info, "stems: 0")) << info.out;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);
}

TEST (Cli, BuildSixStems)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, withOriginal (t), 6, out));
    ASSERT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (infoHas (run (t, { "info", path (out) }), "tracks: 7"));
}

TEST (Cli, OriginalAndNoOriginalIsAUsageError)
{
    TempDir t;
    auto lead = withOriginal (t);
    lead.add ("--no-original");
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, lead, 1, out));
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_FALSE (out.exists());
}

TEST (Cli, NeitherIsAUsageError)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, {}, 2, out));
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_TRUE (r.err.contains ("--original")) << r.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, StemGapIsAUsageError)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    auto args = withOriginal (t);
    args.insert (0, "build");
    for (int s : { 1, 3 })
        args.addArray ({ "--stem" + juce::String (s),
                         path (writeTestWav (t.dir, "g" + juce::String (s) + ".wav", 48000, 2, 16, 20000, 220.0)) });
    args.addArray ({ "--out", path (out) });
    const auto r = run (t, args);
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_TRUE (r.err.contains ("--stem2")) << r.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, StemNamedEmptyIsASilentStem)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto s1 = writeTestWav (t.dir, "e1.wav", 48000, 2, 16, 20000, 220.0);
    const auto s3 = writeTestWav (t.dir, "e3.wav", 48000, 2, 16, 20000, 330.0);
    const auto r = run (t, { "build", "--original", path (writeTestWav (t.dir, "o.wav", 48000, 2, 16, 20000, 440.0)),
                             "--stem1", path (s1), "--stem2", "empty", "--stem3", path (s3), "--out", path (out) });
    ASSERT_EQ (r.exitCode, 0) << r.err;
    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (infoHas (info, "tracks: 4")) << info.out;
    EXPECT_TRUE (infoHas (info, "stems: 3")) << info.out;
    EXPECT_TRUE (infoHas (info, "original: yes")) << info.out;
    const auto v = run (t, { "verify", path (out) });
    EXPECT_EQ (v.exitCode, 0) << v.err;
    EXPECT_TRUE (v.out.isEmpty());
}

TEST (Cli, EmptyIsCaseSensitiveAndAnOmittedSlotStaysAnError)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto s1 = writeTestWav (t.dir, "c1.wav", 48000, 2, 16, 20000, 220.0);
    const auto s3 = writeTestWav (t.dir, "c3.wav", 48000, 2, 16, 20000, 330.0);
    const auto o = path (writeTestWav (t.dir, "o.wav", 48000, 2, 16, 20000, 440.0));
    const auto gap = run (t, { "build", "--original", o, "--stem1", path (s1), "--stem3", path (s3), "--out", path (out) });
    EXPECT_EQ (gap.exitCode, 1);
    EXPECT_TRUE (gap.err.contains ("--stem2")) << gap.err;
    const auto upper = run (t, { "build", "--original", o, "--stem1", path (s1), "--stem2", "Empty", "--out", path (out) });
    EXPECT_EQ (upper.exitCode, 2);   // a file named Empty, which does not exist
    EXPECT_FALSE (out.exists());
}

TEST (Cli, AllEmptyWithoutAnOriginalIsRefused)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    out.replaceWithText ("old");
    const auto r = run (t, { "build", "--no-original", "--stem1", "empty", "--stem2", "empty", "--out", path (out) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("no audio to take length and format from")) << r.err;
    EXPECT_EQ (out.loadFileAsString(), "old");
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Cli, NoOriginalWithoutStemsIsAUsageError)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, { "--no-original" }, 0, out));
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_FALSE (out.exists());
}

TEST (Cli, Stem17IsAUsageError)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    const auto r = run (t, tracksArgs (t, withOriginal (t), 17, out));
    EXPECT_EQ (r.exitCode, 1);
    EXPECT_TRUE (r.err.contains ("--stem17")) << r.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, HostileFileNames)
{
    TempDir t;
    const auto dashDir = t.dir.getChildFile ("--x");
    ASSERT_TRUE (dashDir.createDirectory());
    const auto original = writeTestWav (t.dir, "a, b (c).flac", 48000, 2, 16, 20000, 440.0);
    const auto stem1 = writeTestWav (t.dir, juce::String (juce::CharPointer_UTF8 ("\xc3\x9c" "n\xc3\xaf.flac")), 48000, 2, 16, 20000, 220.0);
    const auto stem2 = writeTestWav (dashDir, "s.flac", 48000, 2, 16, 20000, 330.0);
    const auto out = t.dir.getChildFile ("h.a3mkv");
    const auto r = run (t, { "build", "--original", path (original), "--stem1", path (stem1), "--stem2", path (stem2),
                             "--out", path (out) });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);

    // A value that looks like an option is still refused, as before.
    const auto refused = run (t, { "build", "--original", "--stem1", path (stem1), "--out", path (out) });
    EXPECT_EQ (refused.exitCode, 1) << refused.err;
}

TEST (Cli, VerifyOnSixTracksIsSilent)
{
    TempDir t;
    const auto out = writeTestA3mkv (t.dir, 5);
    const auto r = run (t, { "verify", path (out) });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.isEmpty()) << r.out;
}

TEST (Cli, VerifyOnAWrongNameFails)
{
    TempDir t;
    TrackFault fault;
    fault.track = 3;
    fault.name = "Drums";
    const auto out = writeTestA3mkv (t.dir, 5, false, 20000, fault);
    const auto r = run (t, { "verify", path (out) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("track 4 is not named Stem 3")) << r.err;   // 1-based "track N", as before
}

TEST (Cli, SeekbenchOnTwoStems)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    ASSERT_EQ (run (t, tracksArgs (t, { "--no-original" }, 2, out)).exitCode, 0);
    const auto r = run (t, { "seekbench", path (out), "--seeks", "5" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (infoHas (r, "stems: 2")) << r.out;
    EXPECT_TRUE (r.out.contains ("seeks: 5\n"));
}

TEST (Cli, SeekbenchRefusesOriginalOnly)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    ASSERT_EQ (run (t, tracksArgs (t, withOriginal (t), 0, out)).exitCode, 0);
    const auto r = run (t, { "seekbench", path (out) });
    EXPECT_EQ (r.exitCode, 2);
    EXPECT_TRUE (r.err.contains ("no stems to read")) << r.err;
}

TEST (Cli, MergeTakeAllOnASilentOriginalFile)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("a.a3mkv");
    ASSERT_EQ (run (t, tracksArgs (t, { "--no-original" }, 2, out)).exitCode, 0);
    const auto side = rigRated (out, 4);
    const auto r = run (t, { "merge", path (out), "--take", "all" });
    EXPECT_EQ (r.exitCode, 0) << r.err;
    EXPECT_FALSE (side.existsAsFile());
    const auto opened = openTrack (out);
    ASSERT_EQ (opened.status, Status::ok);
    EXPECT_EQ (opened.data.track.rating, 4);
    EXPECT_EQ (opened.data.track.audio.source, noOriginalSource);
    EXPECT_EQ (opened.layout.audioTracks, 3);
    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (infoHas (info, "original: none")) << info.out;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);
}

// ---- waveform and sections ----

namespace
{
    // buildArgs' file: five tracks of 20000 frames at 48 kHz.
    constexpr juce::int64 builtFrames = 20000;
    constexpr int builtRate = 48000;

    juce::File blobFile (const TempDir& t, const juce::String& name, const juce::MemoryBlock& bytes)
    {
        const auto f = t.dir.getChildFile (name);
        f.replaceWithData (bytes.getData(), bytes.getSize());
        return f;
    }

    juce::File waveformFile (const TempDir& t, int tracks = 5)
    {
        return blobFile (t, "waveform.bin", encodeWaveform (testWaveform (tracks, 150, builtFrames, builtRate)));
    }

    juce::File featuresFile (const TempDir& t)
    {
        return blobFile (t, "sections.bin", encodeSectionFeatures (testFeatures (3)));
    }
}

TEST (Cli, BuildTakesWaveformAndFeatures)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.addArray ({ "--waveform", path (waveformFile (t)), "--features", path (featuresFile (t)) });
    const auto b = run (t, args);
    ASSERT_EQ (b.exitCode, 0) << b.err;
    EXPECT_EQ (readWaveform (out), testWaveform (5, 150, builtFrames, builtRate));
    EXPECT_EQ (readSectionFeatures (out), testFeatures (3));
    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (info.out.contains ("\"attachment\": \"waveform.bin\"")) << info.out;
    EXPECT_TRUE (info.out.contains ("waveform: waveform.bin, version 1")) << info.out;
    EXPECT_TRUE (info.out.contains ("sections: sections.bin, version 1")) << info.out;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);
}

TEST (Cli, BuildRefusesABlobThatIsNotOne)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.addArray ({ "--waveform", path (writeMeta (t, "{}")) });
    const auto b = run (t, args);
    EXPECT_EQ (b.exitCode, 2);
    EXPECT_TRUE (b.err.contains ("waveform")) << b.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, AddAppendsWithoutTouchingTheAudio)
{
    TempDir t;
    const auto file = built (t);
    std::vector<std::vector<std::string>> packets;
    for (int i = 0; i < 5; ++i)
        packets.push_back (packetsOf (file, i, 100000));
    const auto plain = run (t, { "info", path (file) });
    EXPECT_TRUE (plain.out.contains ("waveform: none")) << plain.out;

    const auto a = run (t, { "add", path (file), "--waveform", path (waveformFile (t)), "--features", path (featuresFile (t)) });
    ASSERT_EQ (a.exitCode, 0) << a.err;
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ (packetsOf (file, i, 100000), packets[(size_t) i]) << "track " << i;
    const auto info = run (t, { "info", path (file) });
    EXPECT_TRUE (info.out.contains ("waveform: waveform.bin, version 1")) << info.out;
    EXPECT_TRUE (info.out.contains ("sections: sections.bin, version 1")) << info.out;
    EXPECT_EQ (run (t, { "verify", path (file) }).exitCode, 0);
}

TEST (Cli, AddStoresALevelsDocumentAndInfoNamesIt)
{
    TempDir t;
    const auto file = built (t);
    EXPECT_TRUE (run (t, { "info", path (file) }).out.contains ("levels: none"));
    const auto levels = writeMeta (t, "{\"version\":1,\"key\":\"k\",\"window\":0.1,\"stems\":[]}");
    const auto a = run (t, { "add", path (file), "--levels", path (levels) });
    ASSERT_EQ (a.exitCode, 0) << a.err;
    EXPECT_TRUE (run (t, { "info", path (file) }).out.contains ("levels: levels.json, version 1"));
    EXPECT_EQ (run (t, { "verify", path (file) }).exitCode, 0);

    const auto before = bytesOf (file);
    const auto bad = run (t, { "add", path (file), "--levels", path (writeMeta (t, "[1]")) });
    EXPECT_EQ (bad.exitCode, 2);
    EXPECT_TRUE (bad.err.contains ("--levels")) << bad.err;
    EXPECT_EQ (bytesOf (file), before);
}

TEST (Cli, AddWithoutAnythingToAddIsAUsageError)
{
    TempDir t;
    const auto file = built (t);
    const auto before = bytesOf (file);
    EXPECT_EQ (run (t, { "add", path (file) }).exitCode, 1);
    EXPECT_EQ (run (t, { "add", "--waveform", path (waveformFile (t)) }).exitCode, 1);
    EXPECT_EQ (bytesOf (file), before);
}

TEST (Cli, AddOfAWaveformThatDoesNotFitFailsAndWritesNothing)
{
    TempDir t;
    const auto file = built (t);
    const auto before = bytesOf (file);
    const auto a = run (t, { "add", path (file), "--waveform", path (waveformFile (t, 3)) });
    EXPECT_EQ (a.exitCode, 2);
    EXPECT_TRUE (a.err.contains ("3 tracks")) << a.err;
    EXPECT_EQ (bytesOf (file), before);
}

// ---- stem source and grid method (v1.2) ----

namespace
{
    const juce::StringArray separatorOptions { "--stem-source", "a3-stem-separator", "--model-set", "space4",
                                               "--separator-version", "v0.3-12-gabc1234",
                                               "--created-at", "2026-10-29T19:24:10Z" };
}

TEST (Cli, BuildRecordsTheStemSourceAndTheGridMethod)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    writeMeta (t, R"({"track":{"title":"Cli Title"},"analysis":{"grid":{"firstBeat":0.1,"bpm":120}}})");
    args.addArray (separatorOptions);
    args.addArray ({ "--grid-method", "btrack" });
    const auto b = run (t, args);
    ASSERT_EQ (b.exitCode, 0) << b.err;
    const auto info = run (t, { "info", path (out) });
    for (const auto* expected : { "\"method\": \"a3-stem-separator\"", "\"modelSet\": \"space4\"",
                                  "\"separatorVersion\": \"v0.3-12-gabc1234\"", "\"createdAt\": \"2026-10-29T19:24:10Z\"",
                                  "\"method\": \"btrack\"" })
        EXPECT_TRUE (info.out.contains (expected)) << expected << "\n" << info.out;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);
}

TEST (Cli, BuildRefusesBadStemSourceOptions)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    const auto base = buildArgs (t, out);
    const std::vector<juce::StringArray> usageErrors {
        { "--stem-source", "demucs-x" },
        { "--model-set", "space4" },
        { "--separator-version", "v1" },
        { "--created-at", "2026-10-29T19:24:10Z" },
        { "--stem-source", "ni-stems" },
        { "--stem-source", "loose-files", "--model-set", "space4" },
        { "--stem-source", "artist-stems", "--model-set", "space4" },
        { "--stem-source", "unknown", "--created-at", "2026-10-29 19:24" },
        { "--stem-source", "a3-stem-separator", "--model-set", "" },
        { "--grid-method", "madmom" },
    };
    for (const auto& extra : usageErrors)
    {
        auto args = base;
        args.addArray (extra);
        const auto b = run (t, args);
        EXPECT_EQ (b.exitCode, 1) << extra.joinIntoString (" ") << "\n" << b.err;
        EXPECT_FALSE (out.exists()) << extra.joinIntoString (" ");
    }
    auto noGrid = base;   // the meta file has no analysis.grid
    noGrid.addArray ({ "--grid-method", "manual" });
    const auto b = run (t, noGrid);
    EXPECT_EQ (b.exitCode, 2) << b.err;
    EXPECT_TRUE (b.err.contains ("grid")) << b.err;
    EXPECT_FALSE (out.exists());
}

TEST (Cli, AddSetsTheStemSourceAloneWithoutTouchingTheAudio)
{
    TempDir t;
    const auto file = built (t);
    const auto packets = packetsOfAll (file, 5);
    const auto before = openTrack (file).data;

    auto args = juce::StringArray { "add", path (file) };
    args.addArray (separatorOptions);
    const auto a = run (t, args);
    ASSERT_EQ (a.exitCode, 0) << a.err;
    EXPECT_EQ (packetsOfAll (file, 5), packets);
    const auto after = openTrack (file).data;
    ASSERT_TRUE (after.stemSource.has_value());
    EXPECT_EQ (after.stemSource->method, "a3-stem-separator");
    EXPECT_EQ (after.stemSource->createdAt, juce::String ("2026-10-29T19:24:10Z"));
    EXPECT_EQ (after.revision, before.revision);
    EXPECT_EQ (run (t, { "verify", path (file) }).exitCode, 0);
}

TEST (Cli, AddAcceptsArtistStems)
{
    TempDir t;
    const auto file = built (t);
    const auto a = run (t, { "add", path (file), "--stem-source", "artist-stems" });
    ASSERT_EQ (a.exitCode, 0) << a.err;
    EXPECT_EQ (openTrack (file).data.stemSource->method, "artist-stems");
    EXPECT_EQ (run (t, { "verify", path (file) }).exitCode, 0);
}

TEST (Cli, BuildAcceptsArtistStems)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.addArray ({ "--stem-source", "artist-stems" });
    const auto b = run (t, args);
    ASSERT_EQ (b.exitCode, 0) << b.err;
    EXPECT_EQ (openTrack (out).data.stemSource->method, "artist-stems");
}

TEST (Cli, AddCombinesTheStemSourceWithTheAttachments)
{
    TempDir t;
    const auto file = built (t);
    const auto a = run (t, { "add", path (file), "--features", path (featuresFile (t)), "--stem-source", "loose-files" });
    ASSERT_EQ (a.exitCode, 0) << a.err;
    const auto info = run (t, { "info", path (file) });
    EXPECT_TRUE (info.out.contains ("sections: sections.bin, version 1")) << info.out;
    EXPECT_TRUE (info.out.contains ("\"method\": \"loose-files\"")) << info.out;
}

TEST (Cli, AddRefusesBadStemSourceOptionsAndWritesNothing)
{
    TempDir t;
    const auto file = built (t);
    const auto before = bytesOf (file);
    EXPECT_EQ (run (t, { "add", path (file), "--stem-source", "demucs-x" }).exitCode, 1);
    EXPECT_EQ (run (t, { "add", path (file), "--model-set", "space4" }).exitCode, 1);
    EXPECT_EQ (run (t, { "add", path (file), "--grid-method", "madmom" }).exitCode, 1);
    const auto noGrid = run (t, { "add", path (file), "--grid-method", "manual" });
    EXPECT_EQ (noGrid.exitCode, 2);
    EXPECT_TRUE (noGrid.err.contains ("grid")) << noGrid.err;
    EXPECT_EQ (bytesOf (file), before);
}

// ---- source tags (v1.3) ----

TEST (Cli, BuildRecordsEveryTagInOrderSplitAtTheFirstEquals)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.addArray ({ "--tag", "A=b=c", "--tag", "COMMENT=", "--tag", "a=lower", "--tag", "A=again" });
    const auto b = run (t, args);
    ASSERT_EQ (b.exitCode, 0) << b.err;
    const auto tags = openTrack (out).data.track.tags;
    ASSERT_EQ (tags.size(), 4u);
    EXPECT_EQ (tags[0].name, "A");
    EXPECT_EQ (tags[0].value, "b=c");
    EXPECT_EQ (tags[1].name, "COMMENT");
    EXPECT_EQ (tags[1].value, "");
    EXPECT_EQ (tags[2].name, "a");
    EXPECT_EQ (tags[3].value, "again");

    const auto info = run (t, { "info", path (out) });
    EXPECT_TRUE (info.out.contains ("tags: 4")) << info.out;
    EXPECT_TRUE (info.out.contains ("\"value\": \"b=c\"")) << info.out;
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);
}

TEST (Cli, BuildTagsReplaceThoseOfTheMetaFile)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    writeMeta (t, R"({"track":{"title":"Cli Title","tags":[{"name":"OLD","value":"x"}]}})");
    const auto keep = run (t, args);
    ASSERT_EQ (keep.exitCode, 0) << keep.err;
    ASSERT_EQ (openTrack (out).data.track.tags.size(), 1u);

    out.deleteFile();
    args.addArray ({ "--tag", "NEW=y" });
    const auto replaced = run (t, args);
    ASSERT_EQ (replaced.exitCode, 0) << replaced.err;
    const auto tags = openTrack (out).data.track.tags;
    ASSERT_EQ (tags.size(), 1u);
    EXPECT_EQ (tags[0].name, "NEW");
}

TEST (Cli, InfoCountsNoTagsOnAFileWithout)
{
    TempDir t;
    const auto info = run (t, { "info", path (built (t)) });
    EXPECT_TRUE (info.out.contains ("tags: 0")) << info.out;
}

TEST (Cli, BuildRefusesBadTags)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    const auto base = buildArgs (t, out);
    const std::vector<juce::StringArray> usageErrors {
        { "--tag", "NOEQUALS" },
        { "--tag", "=value" },
        { "--tag", "A\tB=v" },
        { "--tag", "A=line\nbreak" },
        { "--tag", juce::String::repeatedString ("n", 257) + "=v" },
        { "--tag", "N=" + juce::String::repeatedString ("v", 4097) },
    };
    for (const auto& extra : usageErrors)
    {
        auto args = base;
        args.addArray (extra);
        const auto b = run (t, args);
        EXPECT_EQ (b.exitCode, 1) << extra.joinIntoString (" ") << "\n" << b.err;
        EXPECT_FALSE (out.exists()) << extra.joinIntoString (" ");
    }
    auto tooMany = base;
    for (int i = 0; i < 257; ++i)
        tooMany.addArray ({ "--tag", "N=" + juce::String (i) });
    EXPECT_EQ (run (t, tooMany).exitCode, 1);
    EXPECT_FALSE (out.exists());
}

TEST (Cli, AddReplacesTheTagsWithoutTouchingTheAudioOrTheRevision)
{
    TempDir t;
    const auto out = t.dir.getChildFile ("song.a3mkv");
    auto args = buildArgs (t, out);
    args.addArray ({ "--tag", "OLD1=x", "--tag", "OLD2=y" });
    ASSERT_EQ (run (t, args).exitCode, 0);
    const auto packets = packetsOfAll (out, 5);
    const auto before = openTrack (out).data;

    const auto a = run (t, { "add", path (out), "--tag", "COPYRIGHT=(c) 2026", "--tag", "URL=https://x.org/?a=b" });
    ASSERT_EQ (a.exitCode, 0) << a.err;
    EXPECT_EQ (packetsOfAll (out, 5), packets);
    const auto after = openTrack (out).data;
    ASSERT_EQ (after.track.tags.size(), 2u);
    EXPECT_EQ (after.track.tags[0].name, "COPYRIGHT");
    EXPECT_EQ (after.track.tags[1].value, "https://x.org/?a=b");
    EXPECT_EQ (after.revision, before.revision);
    EXPECT_EQ (run (t, { "verify", path (out) }).exitCode, 0);

    // Without --tag, add leaves them alone.
    ASSERT_EQ (run (t, { "add", path (out), "--stem-source", "loose-files" }).exitCode, 0);
    EXPECT_EQ (openTrack (out).data.track.tags.size(), 2u);
}

TEST (Cli, AddRefusesBadTagsAndWritesNothing)
{
    TempDir t;
    const auto file = built (t);
    const auto before = bytesOf (file);
    EXPECT_EQ (run (t, { "add", path (file), "--tag", "NOEQUALS" }).exitCode, 1);
    EXPECT_EQ (run (t, { "add", path (file), "--tag", "A=ok", "--tag", "=v" }).exitCode, 1);
    EXPECT_EQ (run (t, { "add", path (file), "--tag", "A=x\ny" }).exitCode, 1);
    EXPECT_EQ (bytesOf (file), before);
}

// `fill` sets the artist, album and year of a track that has none (2026-12-15): the library's files carry only a title.
TEST (Cli, FillSetsEmptyFieldsAndKeepsTheAudio)
{
    TempDir t;
    const auto file = built (t);
    std::vector<std::vector<std::string>> packets;
    for (int i = 0; i < 5; ++i)
        packets.push_back (packetsOf (file, i, 100000));

    const auto r = run (t, { "fill", path (file), "--artist", "An Artist", "--album", "An Album", "--year", "2019" });
    ASSERT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.contains ("artist")) << "it says what it set: " << r.out;
    const auto data = openTrack (file).data;
    EXPECT_EQ (data.track.artist, "An Artist");
    EXPECT_EQ (data.track.album, "An Album");
    EXPECT_EQ (data.track.year, 2019);
    EXPECT_EQ (data.track.title, "Cli Title") << "nothing else changes";
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ (packetsOf (file, i, 100000), packets[(size_t) i]) << "track " << i;
    EXPECT_EQ (run (t, { "verify", path (file) }).exitCode, 0);
}

TEST (Cli, FillNeverOverwritesAValue)
{
    TempDir t;
    const auto file = built (t);
    ASSERT_EQ (run (t, { "fill", path (file), "--artist", "First" }).exitCode, 0);
    const auto before = bytesOf (file);
    const auto r = run (t, { "fill", path (file), "--artist", "Second", "--album", "Fresh" });
    ASSERT_EQ (r.exitCode, 0) << r.err;
    const auto data = openTrack (file).data;
    EXPECT_EQ (data.track.artist, "First") << "kept: it was not empty";
    EXPECT_EQ (data.track.album, "Fresh") << "the empty one is filled";

    const auto same = run (t, { "fill", path (file), "--artist", "Third", "--album", "Other" });
    ASSERT_EQ (same.exitCode, 0) << same.err;
    EXPECT_TRUE (same.out.contains ("nothing to fill")) << same.out;
    EXPECT_NE (bytesOf (file), before);   // the second run wrote; the third did not (below)
    const auto afterSecond = bytesOf (file);
    EXPECT_EQ (run (t, { "fill", path (file), "--artist", "Fourth" }).exitCode, 0);
    EXPECT_EQ (bytesOf (file), afterSecond) << "nothing to fill writes nothing";
}

TEST (Cli, FillDryRunWritesNothing)
{
    TempDir t;
    const auto file = built (t);
    const auto before = bytesOf (file);
    const auto r = run (t, { "fill", path (file), "--artist", "An Artist", "--dry-run" });
    ASSERT_EQ (r.exitCode, 0) << r.err;
    EXPECT_TRUE (r.out.contains ("artist")) << r.out;
    EXPECT_EQ (bytesOf (file), before);
}

TEST (Cli, FillWithoutAnythingToSetIsAUsageError)
{
    TempDir t;
    const auto file = built (t);
    const auto before = bytesOf (file);
    EXPECT_EQ (run (t, { "fill", path (file) }).exitCode, 1);
    EXPECT_EQ (run (t, { "fill", path (file), "--year", "nineteen" }).exitCode, 1);
    EXPECT_EQ (run (t, { "fill", path (file), "--year", "1800" }).exitCode, 1) << "a year from 1900 to 2100";
    EXPECT_EQ (bytesOf (file), before);
}

TEST (Cli, FillOfAFileThatIsNotAnA3mkvFailsAndWritesNothing)
{
    TempDir t;
    const auto notOne = t.dir.getChildFile ("plain.txt");
    notOne.replaceWithText ("not a file of ours");
    const auto before = bytesOf (notOne);
    EXPECT_EQ (run (t, { "fill", path (notOne), "--artist", "A" }).exitCode, 2);
    EXPECT_EQ (bytesOf (notOne), before);
}
