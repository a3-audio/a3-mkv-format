// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Format v1.2: how the stems were made (stemSource) and how the grid was found (analysis.grid.method).
#include "a3t/Json.h"
#include "a3t/Reader.h"
#include "a3t/Writer.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

using namespace a3t;

namespace
{
    constexpr int rate = 44100;
    constexpr juce::int64 frames = 30000;

    StemSource separated()
    {
        StemSource s;
        s.method = "a3-stem-separator";
        s.modelSet = "space4";
        s.separatorVersion = "v0.3-12-gabc1234";
        s.createdAt = "2026-10-29T19:24:10Z";
        return s;
    }

    Grid aGrid()
    {
        Grid g;
        g.firstBeat = 0.1;
        g.bpm = 126.0;
        return g;
    }

    A3tData withProvenance()
    {
        A3tData d;
        d.uuid = "0a1b2c3d-0000-4000-8000-123456789abc";
        d.revision = 2;
        d.stemSource = separated();
        auto g = aGrid();
        g.method = "btrack";
        d.analysis.grid = g;
        return d;
    }

    juce::var parsed (const juce::String& s) { return juce::JSON::parse (s); }

    WriteRequest requestFor (const TempDir& t)
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, 2, 16, frames, 440.0);
        for (int s = 0; s < numStems; ++s)
            r.stems.push_back (writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, 16, frames, 220.0 + 110.0 * s));
        r.data.uuid = newUuid();
        r.data.revision = 3;
        r.data.track.title = "Provenance";
        r.output = t.dir.getChildFile ("song.a3mkv");
        return r;
    }

    juce::File writtenWith (const TempDir& t, const A3tData& provenance)
    {
        auto r = requestFor (t);
        r.data.stemSource = provenance.stemSource;
        r.data.analysis.grid = provenance.analysis.grid;
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << result.error;
        return r.output;
    }

    void expectAddRefusedAndUntouched (const juce::File& file, const TrackAdditions& add, const char* naming)
    {
        const auto before = bytesOf (file);
        const auto result = addToTrack (file, add);
        EXPECT_FALSE (result.ok);
        EXPECT_TRUE (result.error.contains (naming)) << result.error;
        EXPECT_EQ (bytesOf (file), before);
        EXPECT_TRUE (noTemporaryIn (file.getParentDirectory()));
    }
}

// ---- a3t.json ----

TEST (StemSource, RoundTripsAndIsWrittenUnderItsNames)
{
    const auto d = withProvenance();
    const auto text = serialise (d);
    const auto r = parse (text);
    ASSERT_EQ (r.status, Status::ok);
    EXPECT_TRUE (r.data == d);
    EXPECT_EQ (serialise (r.data), text);

    const auto json = parsed (text);
    EXPECT_EQ (json["stemSource"]["method"].toString(), "a3-stem-separator");
    EXPECT_EQ (json["stemSource"]["modelSet"].toString(), "space4");
    EXPECT_EQ (json["stemSource"]["separatorVersion"].toString(), "v0.3-12-gabc1234");
    EXPECT_EQ (json["stemSource"]["createdAt"].toString(), "2026-10-29T19:24:10Z");
    EXPECT_EQ (json["analysis"]["grid"]["method"].toString(), "btrack");
    EXPECT_FALSE (json["analysis"]["grid"].hasProperty ("extra"));
}

TEST (StemSource, AbsentFieldsStayAbsent)
{
    const juce::String v1 = R"({"version":1,"uuid":"u","analysis":{"grid":{"firstBeat":0.5,"bpm":120}},
                                "stemSource":{"method":"loose-files"}})";
    const auto r = parse (v1);
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_TRUE (r.data.stemSource.has_value());
    EXPECT_FALSE (r.data.stemSource->modelSet.has_value());
    EXPECT_FALSE (r.data.stemSource->separatorVersion.has_value());
    EXPECT_FALSE (r.data.stemSource->createdAt.has_value());
    ASSERT_TRUE (r.data.analysis.grid.has_value());
    EXPECT_FALSE (r.data.analysis.grid->method.has_value());
    const auto json = parsed (serialise (r.data));
    EXPECT_FALSE (json["stemSource"].hasProperty ("modelSet"));
    EXPECT_FALSE (json["analysis"]["grid"].hasProperty ("method"));

    A3tData plain;
    plain.uuid = "u";
    const auto text = serialise (plain);
    EXPECT_FALSE (text.contains ("stemSource"));
    EXPECT_FALSE (text.contains ("method"));
    EXPECT_EQ (serialise (parse (text).data), text);
}

TEST (StemSource, EqualityComparesTheNewFields)
{
    const auto d = withProvenance();
    auto other = d;
    other.stemSource->modelSet = "space6";
    EXPECT_FALSE (other == d);
    other = d;
    other.stemSource.reset();
    EXPECT_FALSE (other == d);
    other = d;
    other.analysis.grid->method = "manual";
    EXPECT_FALSE (other == d);
}

TEST (StemSource, AnUnknownMethodIsKeptOnReadAndNamedByTheCheck)
{
    const auto r = parse (R"({"version":1,"stemSource":{"method":"demucs-x","future":1},
                             "analysis":{"grid":{"method":"madmom"}}})");
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_TRUE (r.data.stemSource.has_value());
    EXPECT_EQ (r.data.stemSource->method, "demucs-x");
    const auto json = parsed (serialise (r.data));
    EXPECT_EQ (json["stemSource"]["method"].toString(), "demucs-x");
    EXPECT_EQ ((int) json["stemSource"]["future"], 1);
    EXPECT_EQ (json["analysis"]["grid"]["method"].toString(), "madmom");

    auto d = r.data;
    EXPECT_TRUE (checkProvenance (d).contains ("stemSource.method")) << checkProvenance (d);
    d.stemSource->method = "unknown";
    EXPECT_TRUE (checkProvenance (d).contains ("analysis.grid.method")) << checkProvenance (d);
    d.analysis.grid->method = "unknown";
    EXPECT_TRUE (checkProvenance (d).isEmpty()) << checkProvenance (d);
}

TEST (StemSource, TheCheckAcceptsEveryListedValueAndNothingAbsent)
{
    EXPECT_TRUE (checkProvenance (A3tData {}).isEmpty());
    EXPECT_TRUE (checkProvenance (withProvenance()).isEmpty());
    for (const auto* method : { "a3-stem-separator", "loose-files", "artist-stems", "unknown" })
    {
        A3tData d;
        d.stemSource = StemSource { method, {}, {}, {}, {} };
        EXPECT_TRUE (checkProvenance (d).isEmpty()) << method;
    }
    for (const auto* method : { "btrack", "manual", "unknown" })
    {
        A3tData d;
        d.analysis.grid = aGrid();
        d.analysis.grid->method = method;
        EXPECT_TRUE (checkProvenance (d).isEmpty()) << method;
    }
}

// "ni-stems" was a method until 2026-12: files in libraries may still carry it. They open, it reads as "unknown",
// and nothing new is written with it.
TEST (StemSource, TheRetiredNiStemsMethodIsReadAsUnknown)
{
    const auto r = parse (R"({"version":1,"stemSource":{"method":"ni-stems","createdAt":"2026-10-29T19:24:10Z"}})");
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_TRUE (r.data.stemSource.has_value());
    EXPECT_EQ (r.data.stemSource->method, "unknown");
    EXPECT_EQ (r.data.stemSource->createdAt, juce::String ("2026-10-29T19:24:10Z"));
    EXPECT_TRUE (checkProvenance (r.data).isEmpty()) << checkProvenance (r.data);
}

TEST (StemSource, TheCheckRefusesTheRetiredNiStemsMethod)
{
    A3tData d;
    d.stemSource = StemSource { "ni-stems", {}, {}, {}, {} };
    EXPECT_TRUE (checkProvenance (d).contains ("stemSource.method")) << checkProvenance (d);
}

TEST (StemSource, TheCheckNamesAMissingMethodAndABadTimestamp)
{
    A3tData d;
    d.stemSource = StemSource {};
    EXPECT_TRUE (checkProvenance (d).contains ("stemSource.method")) << checkProvenance (d);

    d.stemSource = separated();
    for (const auto* bad : { "2026-10-29 19:24:10Z", "2026-10-29T19:24:10", "2026-13-29T19:24:10Z",
                             "2026-10-29T19:24:10+01:00", "yesterday", "" })
    {
        d.stemSource->createdAt = bad;
        EXPECT_TRUE (checkProvenance (d).contains ("stemSource.createdAt")) << bad;
    }
    d.stemSource->createdAt = "2026-10-29T19:24:10.250Z";
    EXPECT_TRUE (checkProvenance (d).isEmpty()) << checkProvenance (d);
}

TEST (StemSource, ValuesOfTheWrongTypeAreKeptAndNamed)
{
    const auto number = parse (R"({"version":1,"stemSource":{"method":5,"modelSet":["a"]}})");
    ASSERT_EQ (number.status, Status::ok);
    const auto json = parsed (serialise (number.data));
    EXPECT_EQ ((int) json["stemSource"]["method"], 5);
    EXPECT_TRUE (json["stemSource"]["modelSet"].isArray());
    EXPECT_TRUE (checkProvenance (number.data).contains ("stemSource.method")) << checkProvenance (number.data);

    const auto modelSet = parse (R"({"version":1,"stemSource":{"method":"loose-files","modelSet":3}})");
    EXPECT_TRUE (checkProvenance (modelSet.data).contains ("stemSource.modelSet")) << checkProvenance (modelSet.data);

    const auto notAnObject = parse (R"({"version":1,"stemSource":"demucs"})");
    ASSERT_EQ (notAnObject.status, Status::ok);
    EXPECT_FALSE (notAnObject.data.stemSource.has_value());
    EXPECT_EQ (parsed (serialise (notAnObject.data))["stemSource"].toString(), "demucs");
    EXPECT_TRUE (checkProvenance (notAnObject.data).contains ("stemSource")) << checkProvenance (notAnObject.data);

    const auto grid = parse (R"({"version":1,"analysis":{"grid":{"bpm":120,"method":2}}})");
    EXPECT_EQ ((int) parsed (serialise (grid.data))["analysis"]["grid"]["method"], 2);
    EXPECT_TRUE (checkProvenance (grid.data).contains ("analysis.grid.method")) << checkProvenance (grid.data);
}

// ---- writing, verifying, adding ----

TEST (StemSource, AWrittenFileCarriesThemAndVerifies)
{
    TempDir t;
    const auto file = writtenWith (t, withProvenance());
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    ASSERT_TRUE (opened.data.stemSource.has_value());
    EXPECT_EQ (opened.data.stemSource->modelSet, juce::String ("space4"));
    EXPECT_EQ (opened.data.analysis.grid->method, juce::String ("btrack"));
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
}

TEST (StemSource, AWriteWithAnUnknownMethodIsRefused)
{
    TempDir t;
    auto r = requestFor (t);
    r.data.stemSource = separated();
    r.data.stemSource->method = "demucs-x";
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("stemSource.method")) << result.error;
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (StemSource, VerifyNamesAnUnknownMethodInAStoredFile)
{
    TempDir t;
    auto provenance = withProvenance();
    provenance.stemSource->method = "loose-files";
    const auto file = writtenWith (t, provenance);
    ASSERT_TRUE (verifyTrack (file).ok);
    patchBytes (file, "\"loose-files\"", "\"loose-filez\"");
    ASSERT_EQ (openTrack (file).status, Status::ok);
    const auto v = verifyTrack (file);
    EXPECT_FALSE (v.ok);
    EXPECT_TRUE (v.error.contains ("stemSource.method")) << v.error;
}

TEST (StemSource, AWriteWithTheRetiredNiStemsMethodIsRefused)
{
    TempDir t;
    auto r = requestFor (t);
    r.data.stemSource = StemSource { "ni-stems", {}, {}, {}, {} };
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("stemSource.method")) << result.error;
    EXPECT_FALSE (r.output.exists());
}

TEST (StemSource, AStoredFileWithTheRetiredNiStemsMethodOpensAndIsLeftAsItIs)
{
    TempDir t;
    auto provenance = withProvenance();
    provenance.stemSource = StemSource { "loose-files", {}, {}, {}, {} };
    const auto file = writtenWith (t, provenance);
    patchBytes (file, "\"loose-files\"", "\"ni-stems\"   ");   // JSON whitespace keeps the length
    const auto before = bytesOf (file);

    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    ASSERT_TRUE (opened.data.stemSource.has_value());
    EXPECT_EQ (opened.data.stemSource->method, "unknown");
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
    EXPECT_EQ (bytesOf (file), before) << "reading never rewrites the file";
}

TEST (StemSource, VerifyAcceptsArtistStemsAndRefusesItMisspelled)
{
    TempDir t;
    auto provenance = withProvenance();
    provenance.stemSource->method = "artist-stems";
    const auto file = writtenWith (t, provenance);
    ASSERT_TRUE (verifyTrack (file).ok);
    EXPECT_EQ (openTrack (file).data.stemSource->method, "artist-stems");
    patchBytes (file, "\"artist-stems\"", "\"artist-stemz\"");
    ASSERT_EQ (openTrack (file).status, Status::ok);
    const auto v = verifyTrack (file);
    EXPECT_FALSE (v.ok);
    EXPECT_TRUE (v.error.contains ("stemSource.method")) << v.error;
}

TEST (StemSource, AddSetsTheStemSourceAloneAndCopiesTheAudio)
{
    TempDir t;
    const auto file = writtenWith (t, {});
    const auto before = openTrack (file).data;
    const auto packets = packetsOfAll (file, 5);

    TrackAdditions add;
    add.stemSource = StemSource { "loose-files", {}, {}, {}, {} };
    const auto result = addToTrack (file, add);
    ASSERT_TRUE (result.ok) << result.error;

    EXPECT_EQ (packetsOfAll (file, 5), packets);
    auto expected = before;
    expected.stemSource = add.stemSource;
    EXPECT_TRUE (openTrack (file).data == expected);   // revision too
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (StemSource, AddReplacesTheStemSourceAsAWholeAndKeepsTheGridMethod)
{
    TempDir t;
    const auto file = writtenWith (t, withProvenance());
    TrackAdditions add;
    add.stemSource = StemSource { "loose-files", {}, {}, {}, {} };
    ASSERT_TRUE (addToTrack (file, add).ok);
    const auto after = openTrack (file).data;
    EXPECT_EQ (after.stemSource->method, "loose-files");
    EXPECT_FALSE (after.stemSource->modelSet.has_value());
    EXPECT_EQ (after.analysis.grid->method, juce::String ("btrack"));
}

TEST (StemSource, AddSetsTheGridMethodOnTheFilesGrid)
{
    TempDir t;
    A3tData gridOnly;
    gridOnly.analysis.grid = aGrid();
    const auto file = writtenWith (t, gridOnly);
    const auto before = openTrack (file).data;

    TrackAdditions add;
    add.gridMethod = "manual";
    ASSERT_TRUE (addToTrack (file, add).ok);
    auto expected = before;
    expected.analysis.grid->method = "manual";
    EXPECT_TRUE (openTrack (file).data == expected);
}

TEST (StemSource, AddCombinesWithTheAttachments)
{
    TempDir t;
    const auto file = writtenWith (t, {});
    TrackAdditions add;
    add.attachments.sections = SectionFeatures { 0.0, 0.5, std::vector<float> (8, 0.1f), std::vector<float> (8, 0.0f) };
    add.stemSource = separated();
    const auto result = addToTrack (file, add);
    ASSERT_TRUE (result.ok) << result.error;
    const auto after = openTrack (file).data;
    EXPECT_TRUE (after.analysis.sections.has_value());
    EXPECT_EQ (after.stemSource->modelSet, juce::String ("space4"));
}

TEST (StemSource, AddRefusesWhatItCannotStoreAndLeavesTheFileAlone)
{
    TempDir t;
    const auto file = writtenWith (t, {});

    expectAddRefusedAndUntouched (file, {}, "nothing");

    TrackAdditions noGrid;
    noGrid.gridMethod = "btrack";
    expectAddRefusedAndUntouched (file, noGrid, "grid");

    TrackAdditions badMethod;
    badMethod.stemSource = StemSource { "demucs-x", {}, {}, {}, {} };
    expectAddRefusedAndUntouched (file, badMethod, "stemSource.method");

    TempDir withGrid;
    A3tData gridOnly;
    gridOnly.analysis.grid = aGrid();
    TrackAdditions badGridMethod;
    badGridMethod.gridMethod = "madmom";
    expectAddRefusedAndUntouched (writtenWith (withGrid, gridOnly), badGridMethod, "analysis.grid.method");
}
