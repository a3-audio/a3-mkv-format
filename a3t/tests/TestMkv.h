// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Looking inside written .a3mkv files: streams, attachments, packets, decoded samples.
#pragma once
#include "a3t/Attachments.h"
#include "a3t/Audio.h"
#include "a3t/Json.h"
#include "a3t/Model.h"
#include "AvPtr.h"
#include "MkvMuxer.h"
#include "TestAudio.h"
#include "TrackSource.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

using Channels = std::vector<std::vector<float>>;

// The writer's temporary files are <output>.<random>.a3tmp beside the output.
inline bool noTemporaryIn (const juce::File& dir)
{
    return dir.findChildFiles (juce::File::findFiles, false, "*.a3tmp").isEmpty();
}

inline Channels decodeAll (const juce::File& file, int track)
{
    const auto d = a3t::TrackDecoder::open (file, track);
    if (d == nullptr)
        return {};
    Channels all ((size_t) d->channels());
    Channels block ((size_t) d->channels(), std::vector<float> (1000));
    std::vector<float*> planes;
    for (auto& b : block)
        planes.push_back (b.data());
    for (int n; (n = d->read (planes.data(), 1000)) > 0;)
        for (size_t c = 0; c < all.size(); ++c)
            all[c].insert (all[c].end(), block[c].begin(), block[c].begin() + n);
    return all;
}

struct StreamView
{
    AVMediaType type = AVMEDIA_TYPE_UNKNOWN;
    std::string codec, title, filename, mimetype, bytes;
    bool isDefault = false;
};

inline std::string metadata (const AVDictionary* dict, const char* key)
{
    const auto* entry = av_dict_get (dict, key, nullptr, 0);
    return entry != nullptr ? entry->value : "";
}

inline std::vector<StreamView> streamsOf (const juce::File& file)
{
    const auto format = a3t::av::openFormat (file);
    std::vector<StreamView> views;
    if (format == nullptr)
        return views;
    for (unsigned i = 0; i < format->nb_streams; ++i)
    {
        const auto& s = *format->streams[i];
        StreamView v;
        v.type = s.codecpar->codec_type;
        v.codec = avcodec_get_name (s.codecpar->codec_id);
        v.title = metadata (s.metadata, "title");
        v.filename = metadata (s.metadata, "filename");
        v.mimetype = metadata (s.metadata, "mimetype");
        v.isDefault = (s.disposition & AV_DISPOSITION_DEFAULT) != 0;
        if (s.codecpar->extradata_size > 0)
            v.bytes.assign ((const char*) s.codecpar->extradata, (size_t) s.codecpar->extradata_size);
        else if (s.attached_pic.size > 0)
            v.bytes.assign ((const char*) s.attached_pic.data, (size_t) s.attached_pic.size);
        views.push_back (std::move (v));
    }
    return views;
}

inline std::vector<StreamView> audioStreamsOf (const juce::File& file)
{
    std::vector<StreamView> audio;
    for (auto& v : streamsOf (file))
        if (v.type == AVMEDIA_TYPE_AUDIO)
            audio.push_back (v);
    return audio;
}

inline const StreamView* attachmentNamed (const std::vector<StreamView>& streams, const std::string& name)
{
    for (const auto& v : streams)
        if (v.filename == name)
            return &v;
    return nullptr;
}

// The first `count` packets of one audio track, as raw bytes.
inline std::vector<std::string> packetsOf (const juce::File& file, int track, int count)
{
    const auto format = a3t::av::openFormat (file);
    std::vector<std::string> packets;
    if (format == nullptr)
        return packets;
    const auto index = a3t::av::audioStreamIndex (*format, track);
    a3t::av::Packet packet { av_packet_alloc() };
    while ((int) packets.size() < count && av_read_frame (format.get(), packet.get()) >= 0)
    {
        if (packet->stream_index == index)
            packets.emplace_back ((const char*) packet->data, (size_t) packet->size);
        av_packet_unref (packet.get());
    }
    return packets;
}

// Every packet of the first `tracks` audio tracks.
inline std::vector<std::vector<std::string>> packetsOfAll (const juce::File& file, int tracks)
{
    std::vector<std::vector<std::string>> all;
    for (int i = 0; i < tracks; ++i)
        all.push_back (packetsOf (file, i, 100000));
    return all;
}

inline juce::MemoryBlock bytesOf (const juce::File& f)
{
    juce::MemoryBlock block;
    f.loadFileAsData (block);
    return block;
}

inline a3t::Cue hotCue (int slot, double time, const char* name)
{
    a3t::Cue c;
    c.kind = a3t::Cue::Kind::hot;
    c.slot = slot;
    c.time = time;
    c.name = name;
    return c;
}

// a3t.json sits in the file as plain text, so a same-length replacement edits it in place.
inline void patchBytes (const juce::File& file, const juce::String& from, const juce::String& to)
{
    ASSERT_EQ (from.length(), to.length());
    juce::MemoryBlock bytes;
    ASSERT_TRUE (file.loadFileAsData (bytes));
    const auto needle = from.toStdString();
    const std::string text ((const char*) bytes.getData(), bytes.getSize());
    const auto at = text.find (needle);
    ASSERT_NE (at, std::string::npos);
    bytes.copyFrom (to.toRawUTF8(), (int) at, (size_t) to.getNumBytesAsUTF8());
    ASSERT_TRUE (file.replaceWithData (bytes.getData(), bytes.getSize()));
}

// Stems are what StemDeck seeks in: every seek on a stereo `track` of `frames` lands on the exact sample.
inline void expectSampleExactSeeks (const juce::File& file, int track, juce::int64 frames,
                                    std::initializer_list<juce::int64> targets)
{
    const auto straight = decodeAll (file, track);
    ASSERT_EQ (straight.size(), 2u);
    ASSERT_EQ (straight[0].size(), (size_t) frames);
    for (const auto frame : targets)
    {
        auto d = a3t::TrackDecoder::open (file, track);
        ASSERT_NE (d, nullptr);
        ASSERT_TRUE (d->seek (frame)) << frame;
        std::vector<float> left (64), right (64);
        float* planes[] = { left.data(), right.data() };
        const auto n = d->read (planes, 64);
        ASSERT_EQ (n, (int) std::min<juce::int64> (64, frames - frame)) << frame;
        ASSERT_FALSE (d->failed());
        for (int i = 0; i < n; ++i)
        {
            EXPECT_EQ (left[(size_t) i], straight[0][(size_t) (frame + i)]) << frame << "+" << i;
            EXPECT_EQ (right[(size_t) i], straight[1][(size_t) (frame + i)]) << frame << "+" << i;
        }
    }
    auto d = a3t::TrackDecoder::open (file, track);
    ASSERT_NE (d, nullptr);
    EXPECT_FALSE (d->seek (frames + 1));
}

constexpr unsigned char tinyPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde, 0x00,
    0x00, 0x00, 0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0x00, 0x00, 0x03, 0x01,
    0x01, 0x00, 0xc9, 0xfe, 0x92, 0xef, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60,
    0x82
};

// A five-track file put together by hand, as another tool could: a PCM original, FLAC stems (one of
// them `stemExtra` frames longer), a3t.json with no audio facts, and an attachment a3t knows nothing of.
inline juce::File handBuiltFile (const juce::File& dir, int rate, juce::int64 frames, juce::int64 stemExtra,
                                 const juce::String& uuid)
{
    const auto wav = writeTestWav (dir, "hand.wav", rate, 2, 16, frames, 440.0);
    std::array<std::unique_ptr<a3t::TrackSource>, 1 + a3t::numStems> sources;
    sources[0] = a3t::copyPackets (wav);
    for (size_t s = 1; s < sources.size(); ++s)
        sources[s] = a3t::encodeFlac (wav, rate, 16, s == 2 ? frames + stemExtra : frames);
    const auto out = dir.getChildFile ("hand.a3mkv");
    a3t::A3tData data;
    data.uuid = uuid;
    data.track.title = "Hand";
    const auto json = a3t::serialise (data).toStdString();
    a3t::MkvMuxer muxer;
    EXPECT_TRUE (muxer.create (out));
    const char* names[] = { "Original", "Stem 1", "Stem 2", "Stem 3", "Stem 4" };
    std::array<int, 1 + a3t::numStems> streams {};
    for (size_t i = 0; i < sources.size(); ++i)
        streams[i] = muxer.addAudio (sources[i]->parameters(), sources[i]->timeBase(), names[i], i == 0);
    EXPECT_TRUE (muxer.addAttachment ("a3t.json", "application/json", juce::MemoryBlock (json.data(), json.size())));
    EXPECT_TRUE (muxer.addAttachment ("notes.txt", "text/plain", juce::MemoryBlock ("kept as is", 10)));
    EXPECT_TRUE (muxer.start());
    for (size_t i = 0; i < sources.size(); ++i)
    {
        a3t::av::Packet packet (av_packet_alloc());
        while (sources[i]->next (*packet))
            EXPECT_TRUE (muxer.write (*packet, streams[i], sources[i]->timeBase()));
    }
    EXPECT_TRUE (muxer.finish());
    return out;
}

// Five PCM tracks (copied from one WAV) with the given names and a3t.json: what the writer would never
// produce, for the checks a reader-side verify must make too.
inline juce::File handBuiltPcmFile (const juce::File& dir, const std::array<const char*, 1 + a3t::numStems>& names,
                                    const juce::String& uuid)
{
    const auto wav = writeTestWav (dir, "pcm.wav", 44100, 2, 16, 20000, 440.0);
    const auto out = dir.getChildFile ("pcm.a3mkv");
    a3t::A3tData data;
    data.uuid = uuid;
    const auto json = a3t::serialise (data).toStdString();
    a3t::MkvMuxer muxer;
    EXPECT_TRUE (muxer.create (out));
    std::array<std::unique_ptr<a3t::TrackSource>, 1 + a3t::numStems> sources;
    std::array<int, 1 + a3t::numStems> streams {};
    for (size_t i = 0; i < sources.size(); ++i)
    {
        sources[i] = a3t::copyPackets (wav);
        streams[i] = muxer.addAudio (sources[i]->parameters(), sources[i]->timeBase(), names[i], i == 0);
    }
    EXPECT_TRUE (muxer.addAttachment ("a3t.json", "application/json", juce::MemoryBlock (json.data(), json.size())));
    EXPECT_TRUE (muxer.start());
    for (size_t i = 0; i < sources.size(); ++i)
    {
        a3t::av::Packet packet (av_packet_alloc());
        while (sources[i]->next (*packet))
            EXPECT_TRUE (muxer.write (*packet, streams[i], sources[i]->timeBase()));
    }
    EXPECT_TRUE (muxer.finish());
    return out;
}

// One deliberate fault in a test file, on one audio track: a wrong name, a flipped default flag, a PCM
// copy instead of FLAC (stems only matter), or a stem `frameDelta` frames longer (negative: shorter).
struct TrackFault
{
    int track = -1;
    std::optional<juce::String> name;
    std::optional<bool> isDefault;
    bool pcm = false;
    juce::int64 frameDelta = 0;
};

// An extra attachment for a hand-built file; `pointer`: a3t.json points to it, as the writer makes it
// do for waveform.bin and sections.bin (version 1).
struct TestAttachment
{
    juce::String name;
    juce::MemoryBlock bytes;
    bool pointer = true;
};

// A waveform as the format wants it for a file of `tracks` audio tracks and `frames` at `rate`: one column per
// started 1/columnsPerSecond, plus `columnDelta`; the peaks are a recognisable pattern.
inline a3t::Waveform testWaveform (int tracks, int columnsPerSecond, juce::int64 frames, int rate, int columnDelta = 0)
{
    a3t::Waveform w;
    w.tracks = tracks;
    w.columnsPerSecond = columnsPerSecond;
    const auto columns = (frames * columnsPerSecond + rate - 1) / rate + columnDelta;
    for (int t = 0; t < tracks; ++t)
        for (juce::int64 c = 0; c < columns; ++c)
        {
            w.peaks.push_back ((int8_t) -((c + t) % 128));
            w.peaks.push_back ((int8_t) ((c * 3 + t) % 128));
        }
    return w;
}

// Section features of `frames` beats of `hopSeconds` from `startSeconds`, every value distinct.
inline a3t::SectionFeatures testFeatures (int frames, double startSeconds = 0.05, double hopSeconds = 0.1)
{
    a3t::SectionFeatures f;
    f.startSeconds = startSeconds;
    f.hopSeconds = hopSeconds;
    for (int i = 0; i < frames * a3t::sectionStems; ++i)
    {
        f.rms.push_back (0.01f * (float) (i + 1));
        f.onsets.push_back ((float) (i % 5));
    }
    return f;
}

// One PCM track 0 and the given attachments as they are, in order, a3t.json too if it is among them: for files
// the writer would refuse (a3t.json beyond a limit, an oversized blob).
inline juce::File writeRawA3mkv (const juce::File& dir, const juce::String& fileName,
                                 const std::vector<TestAttachment>& attachments)
{
    const auto wav = writeTestWav (dir, "raw.wav", 44100, 2, 16, 2000, 440.0);
    const auto source = a3t::copyPackets (wav);
    const auto out = dir.getChildFile (fileName);
    a3t::MkvMuxer muxer;
    EXPECT_TRUE (muxer.create (out));
    const auto stream = muxer.addAudio (source->parameters(), source->timeBase(), a3t::trackName (0), true);
    for (const auto& a : attachments)
        EXPECT_TRUE (muxer.addAttachment (a.name, "application/octet-stream", a.bytes));
    EXPECT_TRUE (muxer.start());
    a3t::av::Packet packet (av_packet_alloc());
    while (source->next (*packet))
        EXPECT_TRUE (muxer.write (*packet, stream, source->timeBase()));
    EXPECT_TRUE (muxer.finish());
    return out;
}

inline juce::MemoryBlock blockOf (const std::string& text) { return { text.data(), text.size() }; }

// A file of track 0 plus `stems` stems, muxed by hand (not by the writer) and named by position
// (a3t::trackName). `silentOriginal`: track 0 is digital silence and a3t.json says source "none".
// Track 0 is always a PCM copy, the stems FLAC, all `frames` long unless `fault` says otherwise.
inline juce::File writeTestA3mkv (const juce::File& dir, int stems, bool silentOriginal = false,
                                  juce::int64 frames = 20000, const TrackFault& fault = {},
                                  const juce::String& fileName = "tracks.a3mkv",
                                  const std::vector<TestAttachment>& attachments = {})
{
    constexpr int rate = 44100;
    const auto original = writeTestWav (dir, "t-original.wav", rate, 2, 16, frames, silentOriginal ? 0.0 : 440.0);
    const auto stemWav = writeTestWav (dir, "t-stem.wav", rate, 2, 16, frames, 330.0);
    std::vector<std::unique_ptr<a3t::TrackSource>> sources;
    sources.push_back (a3t::copyPackets (original));
    for (int s = 1; s <= stems; ++s)
    {
        const auto length = frames + (fault.track == s ? fault.frameDelta : 0);
        sources.push_back (fault.track == s && fault.pcm ? a3t::copyPackets (stemWav)
                                                          : a3t::encodeFlac (stemWav, rate, 16, length));
    }
    a3t::A3tData data;
    data.uuid = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
    data.track.audio.source = silentOriginal ? a3t::noOriginalSource : "original.wav";
    for (const auto& a : attachments)
    {
        if (! a.pointer)
            continue;
        if (a.name == a3t::waveformAttachment)
            data.analysis.waveform = a3t::AttachmentRef { a.name, a3t::waveformVersion, {} };
        if (a.name == a3t::sectionsAttachment)
            data.analysis.sections = a3t::AttachmentRef { a.name, a3t::sectionsVersion, {} };
        if (a.name == a3t::levelsAttachment)
            data.analysis.levels = a3t::AttachmentRef { a.name, a3t::levelsVersion, {} };
    }
    const auto json = a3t::serialise (data).toStdString();
    const auto out = dir.getChildFile (fileName);
    a3t::MkvMuxer muxer;
    EXPECT_TRUE (muxer.create (out));
    std::vector<int> streams;
    for (size_t i = 0; i < sources.size(); ++i)
    {
        const auto faulty = fault.track == (int) i;
        const auto name = faulty && fault.name ? *fault.name : a3t::trackName ((int) i);
        const auto isDefault = faulty && fault.isDefault ? *fault.isDefault : i == 0;
        streams.push_back (muxer.addAudio (sources[i]->parameters(), sources[i]->timeBase(), name, isDefault));
    }
    EXPECT_TRUE (muxer.addAttachment ("a3t.json", "application/json", juce::MemoryBlock (json.data(), json.size())));
    for (const auto& a : attachments)
        EXPECT_TRUE (muxer.addAttachment (a.name, "application/octet-stream", a.bytes));
    EXPECT_TRUE (muxer.start());
    for (size_t i = 0; i < sources.size(); ++i)
    {
        a3t::av::Packet packet (av_packet_alloc());
        while (sources[i]->next (*packet))
            EXPECT_TRUE (muxer.write (*packet, streams[i], sources[i]->timeBase()));
    }
    EXPECT_TRUE (muxer.finish());
    return out;
}
