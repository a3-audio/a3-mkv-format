// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Writer.h"

#include "WriteSteps.h"
#include "a3t/Reader.h"

#include <algorithm>

namespace a3t
{
namespace
{
    using namespace writing;

    // A rewrite never repairs: only a file whose a3t.json reads cleanly, as this very track, and whose audio
    // tracks pass the writer's stream checks is rewritten.
    juce::String checkRewritable (const juce::File& file, const OpenResult& existing, const A3tData& data)
    {
        switch (existing.status)
        {
            case Status::none:    return "not a readable Matroska file with audio";
            case Status::damaged: return "its a3t.json is missing or damaged; a rewrite does not repair it";
            case Status::newer:   return "its a3t.json is from a newer version of the format";
            case Status::ok:      break;
        }
        if (! existing.overLimit.isEmpty())
            return "its a3t.json's " + existing.overLimit[0] + "; a rewrite would drop the rest";
        if (data.uuid != existing.data.uuid)
            return "the data belongs to another track (uuid " + data.uuid + ", the file's is "
                   + existing.data.uuid + ")";
        return checkAudioStreams (file);
    }

    // libav hands an image attachment (the cover) out as a picture stream, anything else as extradata.
    juce::MemoryBlock attachedBytes (const AVStream& stream)
    {
        const auto& p = *stream.codecpar;
        if (p.extradata_size > 0)
            return { p.extradata, (size_t) p.extradata_size };
        return { stream.attached_pic.data, (size_t) std::max (stream.attached_pic.size, 0) };
    }

    // Every attachment except a3t.json, which is written anew. Any other kind of stream would be lost
    // by the copy, so such a file is refused.
    juce::String readAttachments (const juce::File& file, std::vector<Attachment>& attachments)
    {
        juce::String refusal;
        const auto format = av::openFormat (file, &refusal, av::Input::a3mkv);
        if (format == nullptr)
            return "cannot open " + file.getFullPathName() + (refusal.isEmpty() ? juce::String() : " (" + refusal + ")");
        for (unsigned i = 0; i < format->nb_streams; ++i)
        {
            const auto& stream = *format->streams[i];
            if (stream.codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                continue;
            const auto filename = av::metadata (stream.metadata, "filename");
            if (filename.isEmpty())
                return "stream " + juce::String (i) + " is neither audio nor an attachment; a rewrite would drop it";
            if (filename != "a3t.json")
                attachments.push_back ({ filename, av::metadata (stream.metadata, "mimetype"), attachedBytes (stream) });
        }
        return {};
    }

    juce::String openCopies (const juce::File& file, int audioTracks, Sources& sources)
    {
        sources.resize ((size_t) audioTracks);
        for (size_t i = 0; i < sources.size(); ++i)
        {
            sources[i] = copyPackets (file, (int) i);
            if (sources[i] == nullptr)
                return "cannot read " + trackName ((int) i) + " of " + file.getFullPathName();
        }
        return {};
    }

    // a3t.json records the original as the writer measured it, before any conversion; that record stays
    // while it agrees with the file to the frame. Otherwise the file's own first track is measured.
    juce::String fileFacts (const juce::File& file, const AudioInfo& recorded, juce::int64 frames, int rate,
                            AudioInfo& facts)
    {
        facts = recorded;
        if (lengthFramesAt (recorded, rate) == frames)
            return {};
        const auto info = probeAudio (file, 0);
        if (! info)
            return "cannot read the original of " + file.getFullPathName();
        setMeasuredFacts (facts, *info, frames);
        return {};
    }
}

namespace
{
    // rewriteMetadata, with `analysis` put in place of attachments of the same name.
    WriteResult rewrite (const juce::File& given, const A3tData& data, const AnalysisAttachments& analysis,
                         bool inPlace = true)
    {
        const auto a3mkv = resolvedTarget (given);
        const auto existing = openTrack (a3mkv);
        if (const auto error = checkRewritable (a3mkv, existing, data); error.isNotEmpty())
            return failure ("cannot rewrite " + a3mkv.getFullPathName() + ": " + error);
        std::vector<Attachment> attachments;
        if (const auto error = readAttachments (a3mkv, attachments); error.isNotEmpty())
            return failure (error);
        // The audio is not changing, so the file's recorded facts stand and no frame is counted: a head that fits
        // before the first cluster is written in place; otherwise the whole file is rewritten below.
        if (const auto& recorded = existing.data.track.audio;
            inPlace && recorded.sampleRate > 0 && recorded.lengthSeconds > 0.0)
        {
            const auto recordedFrames = lengthFramesAt (recorded, recorded.sampleRate);
            if (checkAnalysisFits (analysis, existing.layout.audioTracks, recordedFrames, recorded.sampleRate).isEmpty())
            {
                auto inPlace = attachments;
                putAnalysis (analysis, inPlace);
                auto meant = data;
                meant.track.audio = recorded;
                A3tData checked;
                if (const auto error = checkedData (meant, inPlace, checked); error.isNotEmpty())
                    return failure (error);
                if (const auto done = rewriteHeadInPlace (a3mkv, checked, inPlace))
                    return *done;
            }
        }
        const auto frames = countFrames (a3mkv, 0);
        if (! frames)
            return failure ("cannot count the frames of " + a3mkv.getFullPathName());

        TemporaryFile temporary (a3mkv);
        if (! temporary.exists())
            return failure (cannotCreateTemporary (a3mkv));
        Sources sources;
        if (const auto error = openCopies (a3mkv, existing.layout.audioTracks, sources); error.isNotEmpty())
            return failure (error);
        const auto rate = sources[0]->parameters().sample_rate;
        if (const auto error = checkAnalysisFits (analysis, existing.layout.audioTracks, *frames, rate); error.isNotEmpty())
            return failure ("cannot add to " + a3mkv.getFullPathName() + ": " + error);
        putAnalysis (analysis, attachments);
        auto written = data;
        if (const auto error = fileFacts (a3mkv, existing.data.track.audio, *frames, rate, written.track.audio);
            error.isNotEmpty())
            return failure (error);
        return writeVerified (temporary, a3mkv, sources, written, attachments, *frames, rate, std::nullopt, defaultHeadReserve);
    }
}

WriteResult rewriteMetadata (const juce::File& given, const A3tData& data)
{
    return rewrite (given, data, {});
}

WriteResult rewriteMetadataWhole (const juce::File& given, const A3tData& data)
{
    return rewrite (given, data, {}, false);
}

WriteResult addAttachments (const juce::File& given, const AnalysisAttachments& analysis)
{
    if (analysis.empty())
        return failure ("nothing to add to " + given.getFullPathName() + " (give a waveform, section features or both)");
    return addToTrack (given, { analysis, std::nullopt, std::nullopt, std::nullopt });
}

WriteResult addToTrack (const juce::File& given, const TrackAdditions& additions)
{
    if (additions.empty())
        return failure ("nothing to add to " + given.getFullPathName()
                        + " (give a waveform, section features, a stem source, a grid method or tags)");
    auto data = openTrack (resolvedTarget (given)).data;
    if (additions.stemSource)
        data.stemSource = additions.stemSource;
    if (additions.gridMethod)
    {
        if (! data.analysis.grid)
            return failure ("cannot set the grid method of " + given.getFullPathName() + ": its a3t.json has no analysis.grid");
        data.analysis.grid->method = additions.gridMethod;
    }
    if (additions.tags)
        replaceTags (data.track, *additions.tags);
    if (const auto error = checkValues (data); error.isNotEmpty())
        return failure ("cannot add to " + given.getFullPathName() + ": " + error);
    return rewrite (given, data, additions.attachments);
}
}
