// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Format v1.3: every tag of the source file, verbatim and in order (track.tags).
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

    std::vector<SourceTag> sourceTags()
    {
        return { { "REPLAYGAIN_TRACK_GAIN", "-7.64 dB", {} },
                 { "Artist", juce::String::fromUTF8 ("Björk ✓"), {} },
                 { "ARTIST", "Second", {} },
                 { "Artist", juce::String::fromUTF8 ("Björk ✓"), {} },
                 { "COMMENT", "", {} } };
    }

    A3tData withTags()
    {
        A3tData d;
        d.uuid = "0a1b2c3d-0000-4000-8000-123456789abc";
        d.revision = 2;
        d.track.title = "Tagged";
        d.track.tags = sourceTags();
        return d;
    }

    juce::var parsed (const juce::String& s) { return juce::JSON::parse (s); }

    // Raw bytes, unchecked: a juce::String that holds exactly these bytes (invalid UTF-8 included).
    juce::String rawBytes (const char* bytes) { return juce::String (juce::CharPointer_UTF8 (bytes)); }

    juce::String checkOne (const juce::String& name, const juce::String& value)
    {
        TrackInfo t;
        t.tags = { { name, value, {} } };
        return checkTags (t);
    }

    WriteRequest requestFor (const TempDir& t)
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, 2, 16, frames, 440.0);
        for (int s = 0; s < numStems; ++s)
            r.stems.push_back (writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, 16, frames, 220.0 + 110.0 * s));
        r.data.uuid = newUuid();
        r.data.revision = 3;
        r.data.track.title = "Tags";
        r.output = t.dir.getChildFile ("song.a3mkv");
        return r;
    }

    juce::File writtenWith (const TempDir& t, const std::vector<SourceTag>& tags)
    {
        auto r = requestFor (t);
        r.data.track.tags = tags;
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << result.error;
        return r.output;
    }

    std::string storedJson (const juce::File& file)
    {
        const auto streams = streamsOf (file);
        const auto* json = attachmentNamed (streams, "a3t.json");
        return json != nullptr ? json->bytes : std::string();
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

TEST (TrackTags, RoundTripKeepsOrderDuplicatesAndCase)
{
    const auto d = withTags();
    const auto text = serialise (d);
    const auto r = parse (text);
    ASSERT_EQ (r.status, Status::ok);
    EXPECT_TRUE (r.data == d);
    EXPECT_EQ (serialise (r.data), text);

    const auto json = parsed (text);
    const auto* tags = json["track"]["tags"].getArray();
    ASSERT_NE (tags, nullptr);
    ASSERT_EQ (tags->size(), 5);
    const char* names[] = { "REPLAYGAIN_TRACK_GAIN", "Artist", "ARTIST", "Artist", "COMMENT" };
    for (int i = 0; i < 5; ++i)
    {
        EXPECT_EQ ((*tags)[i]["name"].toString(), names[i]);
        EXPECT_EQ ((*tags)[i].getDynamicObject()->getProperties().size(), 2);
    }
    EXPECT_EQ ((*tags)[1]["value"].toString(), juce::String::fromUTF8 ("Björk ✓"));
    EXPECT_EQ ((*tags)[4]["value"].toString(), "");
}

// Where an older reader's rewrite puts the key it does not know: after "audio", the track's last key.
TEST (TrackTags, AreTheTracksLastKeyWhereAnOlderReaderKeepsThem)
{
    const auto track = parsed (serialise (withTags()))["track"];
    const auto& properties = track.getDynamicObject()->getProperties();
    EXPECT_EQ (properties.getName (properties.size() - 1).toString(), "tags");
    EXPECT_EQ (properties.getName (properties.size() - 2).toString(), "audio");
}

TEST (TrackTags, AFileWithoutTagsReadsAndIsWrittenWithoutTheKey)
{
    const juce::String old = R"({"version":1,"uuid":"u","track":{"title":"Old","audio":{"sampleRate":44100}}})";
    const auto r = parse (old);
    ASSERT_EQ (r.status, Status::ok);
    EXPECT_TRUE (r.data.track.tags.empty());
    EXPECT_EQ (r.data.track.title, "Old");
    const auto text = serialise (r.data);
    EXPECT_FALSE (parsed (text)["track"].hasProperty ("tags"));
    EXPECT_EQ (serialise (parse (text).data), text);

    const auto emptyList = parse (R"({"version":1,"track":{"tags":[]}})");
    ASSERT_EQ (emptyList.status, Status::ok);
    EXPECT_TRUE (emptyList.data.track.tags.empty());
    EXPECT_FALSE (parsed (serialise (emptyList.data))["track"].hasProperty ("tags"));
}

TEST (TrackTags, EqualityComparesTheTags)
{
    const auto d = withTags();
    auto other = d;
    other.track.tags[1].value = "Bjork";
    EXPECT_FALSE (other == d);
    other = d;
    std::swap (other.track.tags[1], other.track.tags[2]);
    EXPECT_FALSE (other == d);
    other = d;
    other.track.tags.pop_back();
    EXPECT_FALSE (other == d);
}

TEST (TrackTags, UnknownKeysOfAnEntryAreKept)
{
    const auto r = parse (R"({"version":1,"track":{"tags":[{"name":"A","value":"b","lang":"de"}]}})");
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_EQ (r.data.track.tags.size(), 1u);
    EXPECT_EQ (r.data.track.tags[0].name, "A");
    EXPECT_EQ (parsed (serialise (r.data))["track"]["tags"][0]["lang"].toString(), "de");
    EXPECT_TRUE (checkTags (r.data.track).isEmpty()) << checkTags (r.data.track);
}

TEST (TrackTags, AMalformedListIsKeptAsStoredAndNamedByTheCheck)
{
    for (const auto* json : { R"({"version":1,"track":{"tags":"A=b"}})",
                              R"({"version":1,"track":{"tags":["A=b"]}})",
                              R"({"version":1,"track":{"tags":[{"name":1,"value":"b"}]}})",
                              R"({"version":1,"track":{"tags":[{"name":"A"}]}})",
                              R"({"version":1,"track":{"tags":[{"name":"A","value":"b"},{"name":"B","value":2}]}})" })
    {
        const auto r = parse (json);
        ASSERT_EQ (r.status, Status::ok) << json;
        EXPECT_TRUE (r.data.track.tags.empty()) << json;
        EXPECT_EQ (juce::JSON::toString (parsed (serialise (r.data))["track"]["tags"], true),
                   juce::JSON::toString (parsed (json)["track"]["tags"], true)) << json;
        EXPECT_TRUE (checkTags (r.data.track).contains ("track.tags")) << json;
        EXPECT_TRUE (checkValues (r.data).contains ("track.tags")) << json;
    }
}

// ---- limits ----

TEST (TrackTags, TheCheckAcceptsWhatTheLimitsAllow)
{
    EXPECT_TRUE (checkTags (TrackInfo {}).isEmpty());
    EXPECT_TRUE (checkTags (withTags().track).isEmpty()) << checkTags (withTags().track);
    EXPECT_TRUE (checkValues (withTags()).isEmpty());

    TrackInfo full;
    full.tags.assign (256, SourceTag { "N", "v", {} });
    EXPECT_TRUE (checkTags (full).isEmpty()) << checkTags (full);

    EXPECT_TRUE (checkOne (juce::String::repeatedString ("a", 256), "").isEmpty());
    EXPECT_TRUE (checkOne (juce::String::repeatedString (juce::String::fromUTF8 ("ä"), 128), "x").isEmpty());
    EXPECT_TRUE (checkOne ("N", juce::String::repeatedString ("v", 4096)).isEmpty());
    EXPECT_TRUE (checkOne ("URL", "https://example.org/a=b?c=d").isEmpty());
}

TEST (TrackTags, TheCheckRefusesWhatTheLimitsDoNotAllow)
{
    TrackInfo tooMany;
    tooMany.tags.assign (257, SourceTag { "N", "v", {} });
    EXPECT_TRUE (checkTags (tooMany).contains ("257")) << checkTags (tooMany);

    const std::vector<std::pair<juce::String, juce::String>> bad {
        { "", "v" },
        { juce::String::repeatedString ("a", 257), "v" },
        { juce::String::repeatedString (juce::String::fromUTF8 ("ä"), 128) + "a", "v" },   // 257 bytes, 129 characters
        { "A=B", "v" },
        { "N", juce::String::repeatedString ("v", 4097) },
        { "N", "line\nbreak" }, { "N", "tab\there" }, { "N", "cr\rhere" }, { "N", juce::String ("\x01") },
        { "N", juce::String ("del\x7f") }, { "N", juce::String::fromUTF8 ("c1\xc2\x85") },
        { "NA\nME", "v" }, { "NA\tME", "v" },
        { rawBytes ("A\xff"), "v" }, { "N", rawBytes ("\xff") }, { "N", rawBytes ("\xc3\x28") },
        { "N", rawBytes ("\xed\xa0\x80") },   // a surrogate
    };
    for (const auto& [name, value] : bad)
    {
        const auto error = checkOne (name, value);
        EXPECT_TRUE (error.contains ("track.tags[0]")) << name << " = " << value << ": " << error;
    }

    TrackInfo second;
    second.tags = { { "A", "ok", {} }, { "B=C", "x", {} } };
    EXPECT_TRUE (checkTags (second).contains ("track.tags[1]")) << checkTags (second);
}

// Readers tolerate: what the limits refuse is read and kept as stored, up to maxSourceTags entries (the rest is
// reported in overLimit, which verify and a rewrite refuse).
TEST (TrackTags, TheReaderKeepsTagsTheLimitsRefuse)
{
    juce::Array<juce::var> list;
    for (int i = 0; i < 257; ++i)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", i == 0 ? "A=B" : "N");
        o->setProperty ("value", i == 1 ? "x\ny" : "v");
        list.add (juce::var (o));
    }
    auto* track = new juce::DynamicObject();
    track->setProperty ("tags", list);
    auto* root = new juce::DynamicObject();
    root->setProperty ("version", 1);
    root->setProperty ("track", juce::var (track));
    const auto r = parse (juce::JSON::toString (juce::var (root)));
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_EQ (r.data.track.tags.size(), (size_t) maxSourceTags);
    EXPECT_EQ (r.data.track.tags[0].name, "A=B");
    EXPECT_EQ (r.data.track.tags[1].value, "x\ny");
    EXPECT_FALSE (checkTags (r.data.track).isEmpty());
    ASSERT_EQ (r.overLimit.size(), 1);
    EXPECT_TRUE (r.overLimit[0].contains ("track.tags has 257 entries")) << r.overLimit[0];
}

// ---- writing, verifying, rewriting, adding ----

TEST (TrackTags, AWrittenFileCarriesThemAndVerifies)
{
    TempDir t;
    const auto file = writtenWith (t, sourceTags());
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    ASSERT_EQ (opened.data.track.tags.size(), 5u);
    EXPECT_EQ (opened.data.track.tags[0].value, "-7.64 dB");
    EXPECT_EQ (opened.data.track.tags[2].name, "ARTIST");
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
}

TEST (TrackTags, AWriteBeyondTheLimitsIsRefused)
{
    TempDir t;
    for (const auto& tags : { std::vector<SourceTag> (257, SourceTag { "N", "v", {} }),
                              std::vector<SourceTag> { { "N", "a\nb", {} } } })
    {
        auto r = requestFor (t);
        r.data.track.tags = tags;
        const auto result = writeTrack (r);
        EXPECT_FALSE (result.ok);
        EXPECT_TRUE (result.error.contains ("track.tags")) << result.error;
        EXPECT_FALSE (r.output.exists());
        EXPECT_TRUE (noTemporaryIn (t.dir));
    }
}

TEST (TrackTags, VerifyNamesABadTagInAStoredFile)
{
    TempDir t;
    const auto file = writtenWith (t, { { "GOOD", "v", {} } });
    ASSERT_TRUE (verifyTrack (file).ok);
    patchBytes (file, "\"GOOD\"", "\"GO=D\"");
    const auto opened = openTrack (file);
    ASSERT_EQ (opened.status, Status::ok);
    EXPECT_EQ (opened.data.track.tags[0].name, "GO=D");
    const auto v = verifyTrack (file);
    EXPECT_FALSE (v.ok);
    EXPECT_TRUE (v.error.contains ("track.tags[0]")) << v.error;
}

TEST (TrackTags, ARewriteKeepsTheTags)
{
    TempDir t;
    const auto file = writtenWith (t, sourceTags());
    auto data = openTrack (file).data;
    data.track.title = "Renamed";
    data.revision += 1;
    ASSERT_TRUE (rewriteMetadata (file, data).ok);
    const auto after = openTrack (file).data;
    EXPECT_EQ (after.track.title, "Renamed");
    EXPECT_TRUE (after == data);

    TrackAdditions add;
    add.stemSource = StemSource { "loose-files", {}, {}, {}, {} };
    ASSERT_TRUE (addToTrack (file, add).ok);
    EXPECT_EQ (openTrack (file).data.track.tags.size(), 5u);
    EXPECT_TRUE (openTrack (file).data.track.tags[1].value == juce::String::fromUTF8 ("Björk ✓"));
}

// The files in the library carry no tags: a rewrite that does not give any leaves a3t.json byte for byte. (The
// container itself is not byte-identical across rewrites, with or without this feature.)
TEST (TrackTags, AFileWithoutTagsKeepsItsJsonThroughARewrite)
{
    TempDir t;
    const auto file = writtenWith (t, {});
    const auto before = storedJson (file);
    ASSERT_FALSE (before.empty());
    EXPECT_EQ (before.find ("\"tags\""), std::string::npos);
    ASSERT_TRUE (rewriteMetadata (file, openTrack (file).data).ok);
    EXPECT_EQ (storedJson (file), before);

    TrackAdditions add;
    add.attachments.sections = SectionFeatures { 0.0, 0.5, std::vector<float> (8, 0.1f), std::vector<float> (8, 0.0f) };
    ASSERT_TRUE (addToTrack (file, add).ok);
    EXPECT_EQ (storedJson (file).find ("\"tags\""), std::string::npos);
}

TEST (TrackTags, AddReplacesTheWholeListAndKeepsTheRevisionAndTheAudio)
{
    TempDir t;
    const auto file = writtenWith (t, sourceTags());
    const auto before = openTrack (file).data;
    const auto packets = packetsOfAll (file, 5);

    TrackAdditions add;
    add.tags = std::vector<SourceTag> { { "COPYRIGHT", "(c) 2026", {} } };
    const auto result = addToTrack (file, add);
    ASSERT_TRUE (result.ok) << result.error;

    EXPECT_EQ (packetsOfAll (file, 5), packets);
    auto expected = before;
    expected.track.tags = *add.tags;
    EXPECT_TRUE (openTrack (file).data == expected);   // revision too
    const auto v = verifyTrack (file);
    EXPECT_TRUE (v.ok) << v.error;
}

TEST (TrackTags, AddRefusesTagsBeyondTheLimitsAndLeavesTheFileAlone)
{
    TempDir t;
    const auto file = writtenWith (t, sourceTags());
    TrackAdditions add;
    add.tags = std::vector<SourceTag> { { "A=B", "v", {} } };
    expectAddRefusedAndUntouched (file, add, "track.tags[0]");
    add.tags = std::vector<SourceTag> (257, SourceTag { "N", "v", {} });
    expectAddRefusedAndUntouched (file, add, "track.tags");
}

TEST (TrackTags, ReplacingTheTagsDropsAMalformedStoredList)
{
    auto r = parse (R"({"version":1,"track":{"tags":"A=b","other":1}})");
    ASSERT_EQ (r.status, Status::ok);
    ASSERT_FALSE (checkTags (r.data.track).isEmpty());
    replaceTags (r.data.track, { { "A", "b", {} } });
    EXPECT_TRUE (checkTags (r.data.track).isEmpty()) << checkTags (r.data.track);
    const auto track = parsed (serialise (r.data))["track"];
    EXPECT_EQ (track["tags"][0]["name"].toString(), "A");
    EXPECT_EQ ((int) track["other"], 1);
}
