// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "WriteSteps.h"

#include "MkvMuxer.h"
#include "a3t/Attachments.h"
#include "a3t/Derived.h"
#include "a3t/Json.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace a3t::writing
{

TemporaryFile::TemporaryFile (const juce::File& target)
{
    constexpr int attempts = 16;
    for (int i = 0; i < attempts && ! created; ++i)
    {
        const auto random = juce::String::toHexString (juce::Random::getSystemRandom().nextInt64());
        const juce::File candidate (target.getFullPathName() + "." + random + ".a3tmp");
        const auto fd = ::open (candidate.getFullPathName().toRawUTF8(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0)
        {
            ::close (fd);
            file = candidate;
            created = true;
        }
        else if (errno != EEXIST)
            return;
    }
}

TemporaryFile::~TemporaryFile()
{
    if (created)
        file.deleteFile();
}

// On disk first, then rename(2), which replaces the target in one step (JUCE's moveFileTo
// deletes it first). FAT, as on most USB sticks, is not atomic about it anyway.
juce::String TemporaryFile::moveTo (const juce::File& target)
{
    struct stat existing {};
    const bool targetExists = ::stat (target.getFullPathName().toRawUTF8(), &existing) == 0;
    if (! flushToDisk (targetExists ? &existing : nullptr))
        return "cannot flush " + file.getFullPathName() + ": " + juce::String (std::strerror (errno));
    if (std::rename (file.getFullPathName().toRawUTF8(), target.getFullPathName().toRawUTF8()) != 0)
        return "cannot rename into place: " + juce::String (std::strerror (errno));
    created = false;
    return {};
}

bool TemporaryFile::flushToDisk (const struct stat* keep) const
{
    const auto fd = ::open (file.getFullPathName().toRawUTF8(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    if (keep != nullptr)
    {
        // Owner first: changing it can clear set-id bits that the mode then restores. Only root may
        // give a file away, so a failed chown is not an error.
        if (::fchown (fd, keep->st_uid, keep->st_gid) != 0) {}
        if (::fchmod (fd, keep->st_mode & 07777) != 0)
        {
            ::close (fd);
            return false;
        }
    }
    const auto synced = ::fsync (fd) == 0;
    return ::close (fd) == 0 && synced;
}

juce::File resolvedTarget (const juce::File& target)
{
    char* real = ::realpath (target.getFullPathName().toRawUTF8(), nullptr);
    if (real == nullptr)
        return target;
    const juce::File resolved (juce::String::fromUTF8 (real));
    std::free (real);
    return resolved;
}

juce::String cannotCreateTemporary (const juce::File& target)
{
    return "cannot create a temporary file beside " + target.getFullPathName() + ": " + juce::String (std::strerror (errno));
}

void setMeasuredFacts (AudioInfo& audio, const SourceInfo& info, juce::int64 frames)
{
    audio.sampleRate = info.sampleRate;
    audio.bitDepth = info.bitDepth;
    audio.channels = info.channels;
    audio.bitrate = info.bitrate;
    audio.codec = info.codecName;
    audio.lengthSeconds = info.sampleRate > 0 ? (double) frames / info.sampleRate : 0.0;
}

juce::String lossyCopyAdvice (const juce::String& codec, juce::int64 copiedFrames, juce::int64 stemFrames)
{
    return "the original (" + codec + ") decodes to " + juce::String (copiedFrames)
           + " frames once copied into Matroska, the stems to " + juce::String (stemFrames)
           + " (encoder delay and padding cannot be copied); write with conversion (ConvertTarget::flac44k24())";
}

WriteResult failure (const juce::String& error)
{
    return { false, error };
}

void putAnalysis (const AnalysisAttachments& analysis, std::vector<Attachment>& attachments)
{
    const auto put = [&attachments] (const juce::String& filename, const juce::MemoryBlock& bytes,
                                     const char* mimetype = "application/octet-stream")
    {
        attachments.erase (std::remove_if (attachments.begin(), attachments.end(),
                                           [&] (const Attachment& a) { return a.filename == filename; }),
                           attachments.end());
        attachments.push_back ({ filename, mimetype, bytes });
    };
    if (analysis.waveform)
        put (waveformAttachment, encodeWaveform (*analysis.waveform));
    if (analysis.sections)
        put (sectionsAttachment, encodeSectionFeatures (*analysis.sections));
    if (analysis.levels)
        put (levelsAttachment, { analysis.levels->toRawUTF8(), analysis.levels->getNumBytesAsUTF8() }, "application/json");
}

juce::String checkAnalysisFits (const AnalysisAttachments& analysis, int audioTracks, juce::int64 frames, int rate)
{
    if (analysis.waveform)
        if (const auto error = checkWaveform (*analysis.waveform, audioTracks, frames, rate); error.isNotEmpty())
            return error;
    if (analysis.sections)
        if (const auto error = checkSectionFeatures (*analysis.sections, frames, rate); error.isNotEmpty())
            return error;
    if (analysis.levels
        && ! decodeLevels ({ analysis.levels->toRawUTF8(), analysis.levels->getNumBytesAsUTF8() }))
        return juce::String (levelsAttachment) + " is not a JSON object within its limits";
    return {};
}

namespace
{
    // Packets go to the muxer in time order across the tracks, so it never holds more than a few.
    juce::String interleave (MkvMuxer& muxer, Sources& sources, const std::vector<int>& streams)
    {
        std::vector<av::Packet> packets (sources.size());
        std::vector<bool> pending (sources.size());
        const auto refill = [&] (size_t i)
        {
            pending[i] = sources[i]->next (*packets[i]);
            return ! sources[i]->failed();
        };
        for (size_t i = 0; i < packets.size(); ++i)
        {
            packets[i].reset (av_packet_alloc());
            if (packets[i] == nullptr || ! refill (i))
                return "cannot read " + trackName ((int) i);
        }
        for (;;)
        {
            int earliest = -1;
            for (int i = 0; i < (int) sources.size(); ++i)
                if (pending[(size_t) i]
                    && (earliest < 0
                        || av_compare_ts (packets[(size_t) i]->pts, sources[(size_t) i]->timeBase(),
                                          packets[(size_t) earliest]->pts, sources[(size_t) earliest]->timeBase())
                               < 0))
                    earliest = i;
            if (earliest < 0)
                return {};
            const auto e = (size_t) earliest;
            if (! muxer.write (*packets[e], streams[e], sources[e]->timeBase()))
                return muxer.error();
            if (! refill (e))
                return "cannot read " + trackName ((int) e);
        }
    }

    juce::String addMetadata (MkvMuxer& muxer, const A3tData& data, const std::vector<Attachment>& attachments,
                              double lengthSeconds)
    {
        const auto json = serialise (data).toStdString();
        if (! muxer.addAttachment ("a3t.json", "application/json", juce::MemoryBlock (json.data(), json.size())))
            return muxer.error();
        for (const auto& a : attachments)
            if (! muxer.addAttachment (a.filename, a.mimetype, a.bytes))
                return muxer.error();
        const auto chapters = chaptersFor (data, lengthSeconds);
        for (size_t i = 0; i < chapters.size(); ++i)
            if (! muxer.addChapter ((juce::int64) i + 1, chapters[i].start, chapters[i].end, chapters[i].title))
                return muxer.error();
        for (const auto& [key, value] : tagsFor (data))
            if (! muxer.setTag (key, value))
                return muxer.error();
        return {};
    }

    juce::String writeFile (const juce::File& file, Sources& sources, const A3tData& data,
                            const std::vector<Attachment>& attachments, double lengthSeconds, juce::int64 headReserve)
    {
        MkvMuxer muxer;
        if (! muxer.create (file))
            return muxer.error();
        std::vector<int> streams (sources.size());
        for (size_t i = 0; i < sources.size(); ++i)
        {
            streams[i] = muxer.addAudio (sources[i]->parameters(), sources[i]->timeBase(), trackName ((int) i), i == 0);
            if (streams[i] < 0)
                return muxer.error();
        }
        if (const auto error = addMetadata (muxer, data, attachments, lengthSeconds); error.isNotEmpty())
            return error;
        if (! muxer.start (headReserve))
            return muxer.error();
        if (const auto error = interleave (muxer, sources, streams); error.isNotEmpty())
            return error;
        return muxer.finish() ? juce::String() : muxer.error();
    }

    juce::String checkTrack (const AVStream& stream, size_t i)
    {
        const auto expected = trackName ((int) i);
        if (av::metadata (stream.metadata, "title") != expected)
            return "track " + juce::String ((int) i + 1) + " is not named " + expected;
        if (((stream.disposition & AV_DISPOSITION_DEFAULT) != 0) != (i == 0))
            return expected + " has the wrong default flag";
        if (i > 0 && stream.codecpar->codec_id != AV_CODEC_ID_FLAC)
            return expected + " is not FLAC";
        return {};
    }

    juce::String checkJson (const AVStream* stream, const A3tData& data)
    {
        if (stream == nullptr)
            return "a3t.json is missing";
        const auto& p = *stream->codecpar;
        const auto text = juce::String::fromUTF8 ((const char*) p.extradata, p.extradata_size);
        if (parse (text).status != Status::ok)
            return "a3t.json does not parse";
        return text == serialise (data) ? juce::String() : "a3t.json is not what was written";
    }

    // Every track as long as the target; a copied original that alone differs gets the conversion advice.
    juce::String checkLengths (const juce::File& file, int audioTracks, juce::int64 frames,
                               const std::optional<juce::String>& copiedCodec)
    {
        std::vector<juce::int64> counted ((size_t) audioTracks);
        for (int i = 0; i < audioTracks; ++i)
            counted[(size_t) i] = countFrames (file, i).value_or (-1);
        const auto stemsRight = std::all_of (counted.begin() + 1, counted.end(),
                                             [frames] (juce::int64 n) { return n == frames; });
        if (copiedCodec && stemsRight && counted[0] != frames && counted[0] >= 0)
            return lossyCopyAdvice (*copiedCodec, counted[0], frames);
        for (size_t i = 0; i < counted.size(); ++i)
            if (counted[i] != frames)
                return trackName ((int) i) + " is " + juce::String (counted[i]) + " frames long, not "
                       + juce::String (frames);
        return {};
    }

    // 1 to maxAudioTracks named audio tracks in order, flagged and coded as written; `json` is the a3t.json
    // stream, if any, and `audioTracks` how many audio tracks there are.
    juce::String checkStreams (const AVFormatContext& format, const AVStream*& json, int& audioTracks)
    {
        std::vector<const AVStream*> audio;
        json = nullptr;
        for (unsigned i = 0; i < format.nb_streams; ++i)
        {
            const auto* stream = format.streams[i];
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                audio.push_back (stream);
            else if (av::metadata (stream->metadata, "filename") == "a3t.json")
                json = stream;
        }
        audioTracks = (int) audio.size();
        if (audio.empty() || audio.size() > (size_t) maxAudioTracks)
            return "the file has " + juce::String (audioTracks) + " audio tracks, not 1 to " + juce::String (maxAudioTracks);
        for (size_t i = 0; i < audio.size(); ++i)
            if (const auto error = checkTrack (*audio[i], i); error.isNotEmpty())
                return error;
        return {};
    }

    // An analysis attachment, if the file has one, decodes and fits the file, and a3t.json points to it by its
    // name and version; a pointer needs its attachment.
    template <typename Blob, typename Decode, typename Check>
    juce::String checkAnalysisAttachment (const AVFormatContext& format, const std::optional<AttachmentRef>& pointer,
                                          const char* filename, int version, Decode decode, Check fits)
    {
        const auto bytes = av::attachment (format, filename);
        if (! bytes)
            return pointer ? "a3t.json points to " + juce::String (filename) + ", which the file does not carry"
                           : juce::String();
        const std::optional<Blob> blob = decode (*bytes);
        if (! blob)
            return juce::String (filename) + " does not decode as version " + juce::String (version)
                   + " (damaged, or from a newer version of the format)";
        if (const auto error = fits (*blob); error.isNotEmpty())
            return error;
        if (! pointer || pointer->attachment != filename || pointer->version != version)
            return "a3t.json does not point to " + juce::String (filename) + " (version " + juce::String (version) + ")";
        return {};
    }

    juce::String checkAnalysis (const AVFormatContext& format, const Analysis& analysis, int audioTracks,
                                juce::int64 frames)
    {
        const auto rate = format.streams[av::audioStreamIndex (format, 0)]->codecpar->sample_rate;
        const auto waveformError = checkAnalysisAttachment<Waveform> (
            format, analysis.waveform, waveformAttachment, waveformVersion,
            [] (const juce::MemoryBlock& b) { return decodeWaveform (b); },
            [&] (const Waveform& w) { return checkWaveform (w, audioTracks, frames, rate); });
        if (waveformError.isNotEmpty())
            return waveformError;
        const auto sectionsError = checkAnalysisAttachment<SectionFeatures> (
            format, analysis.sections, sectionsAttachment, sectionsVersion,
            [] (const juce::MemoryBlock& b) { return decodeSectionFeatures (b); },
            [&] (const SectionFeatures& f) { return checkSectionFeatures (f, frames, rate); });
        if (sectionsError.isNotEmpty())
            return sectionsError;
        // The levels belong to the stems' audio, which a3t cannot judge: a document that decodes is all it asks.
        return checkAnalysisAttachment<juce::String> (
            format, analysis.levels, levelsAttachment, levelsVersion,
            [] (const juce::MemoryBlock& b) { return decodeLevels (b); },
            [] (const juce::String&) { return juce::String(); });
    }

    // What a reader relies on: named audio tracks in order, equally long, a3t.json, and the analysis attachments.
    juce::String verify (const juce::File& file, juce::int64 frames, const A3tData& data,
                         const std::optional<juce::String>& copiedCodec)
    {
        const auto format = av::openFormat (file, nullptr, av::Input::a3mkv);
        if (format == nullptr)
            return "the written file cannot be opened";
        const AVStream* json = nullptr;
        int audioTracks = 0;
        if (const auto error = checkStreams (*format, json, audioTracks); error.isNotEmpty())
            return error;
        if (const auto error = checkJson (json, data); error.isNotEmpty())
            return error;
        if (const auto error = checkLengths (file, audioTracks, frames, copiedCodec); error.isNotEmpty())
            return error;
        if (const auto error = checkValues (data); error.isNotEmpty())
            return error;
        return checkAnalysis (*format, data.analysis, audioTracks, frames);
    }

    juce::String notReadable (const juce::File& file, const juce::String& refusal)
    {
        return "not a readable Matroska file: " + file.getFullPathName() + (refusal.isEmpty() ? juce::String() : " (" + refusal + ")");
    }

    // What a reader takes: a3t.json, every attachment and their total within their caps (Limits.h).
    juce::String checkWrittenSizes (const A3tData& data, const std::vector<Attachment>& attachments)
    {
        const auto json = serialise (data);
        if (const auto error = jsonLimitProblem (json); error.isNotEmpty())
            return "a3t.json: " + error;
        ContainerSizes sizes;
        sizes.attachments.emplace_back ("a3t.json", (juce::int64) json.getNumBytesAsUTF8());
        for (const auto& a : attachments)
            sizes.attachments.emplace_back (a.filename, (juce::int64) a.bytes.getSize());
        for (const auto& [name, bytes] : sizes.attachments)
            sizes.metadataBytes += bytes;
        return checkContainerSizes (sizes);
    }

    juce::String checkStoredJson (const AVStream* stream, A3tData& data)
    {
        if (stream == nullptr)
            return "a3t.json is missing";
        const auto& p = *stream->codecpar;
        const auto loaded = parse (juce::String::fromUTF8 ((const char*) p.extradata, p.extradata_size));
        data = loaded.data;
        switch (loaded.status)
        {
            case Status::ok:    return loaded.overLimit.isEmpty() ? juce::String() : "a3t.json: " + loaded.overLimit[0];
            case Status::newer: return "a3t.json is from a newer version of the format";
            default:            return "a3t.json does not parse";
        }
    }
}

juce::String checkAudioStreams (const juce::File& file)
{
    juce::String refusal;
    const auto format = av::openFormat (file, &refusal, av::Input::a3mkv);
    if (format == nullptr)
        return notReadable (file, refusal);
    const AVStream* json = nullptr;
    int audioTracks = 0;
    return checkStreams (*format, json, audioTracks);
}

WriteResult verifyExisting (const juce::File& file)
{
    juce::String refusal;
    const auto format = av::openFormat (file, &refusal, av::Input::a3mkv);
    if (format == nullptr)
        return failure (notReadable (file, refusal));
    const AVStream* json = nullptr;
    int audioTracks = 0;
    if (const auto error = checkStreams (*format, json, audioTracks); error.isNotEmpty())
        return failure (error);
    A3tData data;
    if (const auto error = checkStoredJson (json, data); error.isNotEmpty())
        return failure (error);
    const auto frames = countFrames (file, 0);
    if (! frames)
        return failure ("the original cannot be decoded");
    if (const auto error = checkLengths (file, audioTracks, *frames, std::nullopt); error.isNotEmpty())
        return failure (error);
    if (const auto error = checkValues (data); error.isNotEmpty())
        return failure (error);
    if (const auto error = checkAnalysis (*format, data.analysis, audioTracks, *frames); error.isNotEmpty())
        return failure (error);
    return { true, {} };
}

namespace
{
    // The pointers are file facts: present exactly for the analysis attachments written.
    A3tData withAnalysisPointers (A3tData data, const std::vector<Attachment>& attachments)
    {
        const auto pointerTo = [&attachments] (const char* filename, int version) -> std::optional<AttachmentRef>
        {
            for (const auto& a : attachments)
                if (a.filename == filename)
                    return AttachmentRef { filename, version, {} };
            return std::nullopt;
        };
        data.analysis.waveform = pointerTo (waveformAttachment, waveformVersion);
        data.analysis.sections = pointerTo (sectionsAttachment, sectionsVersion);
        data.analysis.levels = pointerTo (levelsAttachment, levelsVersion);
        return data;
    }
}

juce::String checkedData (const A3tData& given, const std::vector<Attachment>& attachments, A3tData& data)
{
    data = withAnalysisPointers (given, attachments);
    // A reader keeps maxEvents; more would be written, verified against the same text, and cut on the next read.
    if (data.events.size() > (size_t) maxEvents)
        return juce::String ((juce::int64) data.events.size()) + " events; the cap is " + juce::String (maxEvents);
    if (const auto error = checkValues (data); error.isNotEmpty())
        return error;
    return checkWrittenSizes (data, attachments);
}

juce::String writeHeadOnly (const juce::File& file, const AVCodecParameters& original, AVRational timeBase, const A3tData& data,
                            const std::vector<Attachment>& attachments, double lengthSeconds)
{
    MkvMuxer muxer;
    if (! muxer.create (file))
        return muxer.error();
    if (muxer.addAudio (original, timeBase, trackName (0), true) < 0)
        return muxer.error();
    if (const auto error = addMetadata (muxer, data, attachments, lengthSeconds); error.isNotEmpty())
        return error;
    if (! muxer.start())
        return muxer.error();
    return muxer.finish() ? juce::String() : muxer.error();
}

WriteResult writeVerified (TemporaryFile& temporary, const juce::File& target, Sources& sources, const A3tData& given,
                           const std::vector<Attachment>& attachments, juce::int64 frames, int rate,
                           const std::optional<juce::String>& copiedCodec, juce::int64 headReserve)
{
    A3tData data;
    if (const auto error = checkedData (given, attachments, data); error.isNotEmpty())
        return failure (error);
    if (const auto error = writeFile (temporary.path(), sources, data, attachments, (double) frames / rate, headReserve);
        error.isNotEmpty())
        return failure (error);
    if (const auto error = verify (temporary.path(), frames, data, copiedCodec); error.isNotEmpty())
        return failure ("verification failed: " + error);
    if (const auto error = temporary.moveTo (target); error.isNotEmpty())
        return failure (error);
    return { true, {} };
}
}
