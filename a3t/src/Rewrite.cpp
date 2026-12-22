// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Cache.h"
#include "a3t/Writer.h"

#include "WriteSteps.h"
#include "a3t/Reader.h"

#include <algorithm>
#include <array>
#include <cstdlib>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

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

WriteResult rewriteMetadataWholeWith (const juce::File& given, const A3tData& data, const AnalysisAttachments& attachments)
{
    return rewrite (given, data, attachments, false);
}

WriteResult addAttachments (const juce::File& given, const AnalysisAttachments& analysis)
{
    if (analysis.empty())
        return failure ("nothing to add to " + given.getFullPathName() + " (give a waveform, section features, levels or several)");
    return addToTrack (given, { analysis, std::nullopt, std::nullopt, std::nullopt });
}

WriteResult addToTrack (const juce::File& given, const TrackAdditions& additions)
{
    if (additions.empty())
        return failure ("nothing to add to " + given.getFullPathName()
                        + " (give a waveform, section features, levels, a stem source, a grid method or tags)");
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

namespace
{
    // flock on the set's lock in the cache (lockPathFor), as a3-analysis' FileLock takes it in Tunes: waits for the
    // holder, lets go with the process. Never a lock beside the set: without the cache folder, held() is false and
    // the write is refused.
    class FileLockGuard
    {
    public:
        explicit FileLockGuard (const juce::File& file) : path (lockPathFor (file))
        {
            if (path == juce::File())
                return;
            descriptor = ::open (path.getFullPathName().toRawUTF8(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
            if (descriptor >= 0 && ::flock (descriptor, LOCK_EX) != 0)
            {
                ::close (descriptor);
                descriptor = -1;
            }
        }
        ~FileLockGuard()
        {
            if (descriptor < 0)
                return;
            ::flock (descriptor, LOCK_UN);
            ::close (descriptor);
        }
        FileLockGuard (const FileLockGuard&) = delete;
        FileLockGuard& operator= (const FileLockGuard&) = delete;
        bool held() const { return descriptor >= 0; }
        // Why it is not held, for the refusal.
        juce::String why() const
        {
            return path == juce::File() ? "the cache folder " + cacheDir().getFullPathName() + " cannot be made"
                                        : "cannot open " + path.getFullPathName();
        }

    private:
        juce::File path;
        int descriptor = -1;
    };

    struct StemInput
    {
        SourceInfo info;
        juce::int64 frames = 0;
    };
    using StemInputs = std::array<StemInput, numStems>;

    // Every stem readable, at the file's rate and within the tolerance of its length.
    juce::String readStems (const AddStemsRequest& request, int rate, juce::int64 frames, StemInputs& inputs)
    {
        for (int s = 0; s < numStems; ++s)
        {
            const auto& file = request.stems[(size_t) s];
            const auto name = trackName (s + 1);
            if (file == juce::File())
                return "no file given for " + name + " (all four stems are needed)";
            const auto info = probeAudio (file);
            const auto counted = info ? countFrames (file) : std::nullopt;
            if (! counted)
                return "cannot read " + name + ": " + file.getFullPathName();
            if (info->sampleRate != rate)
                return name + " is at " + juce::String (info->sampleRate) + " Hz, the file at " + juce::String (rate)
                       + " Hz; add stems at the file's rate";
            if (std::abs (*counted - frames) > request.lengthToleranceFrames)
                return name + " is " + juce::String (*counted) + " frames long, the original " + juce::String (frames)
                       + " (tolerance " + juce::String (request.lengthToleranceFrames) + ")";
            inputs[(size_t) s] = { *info, *counted };
        }
        return {};
    }

    // As the writer does it in keep mode: FLAC with millisecond blocks of the exact length is copied, anything else
    // encoded at its kept depth and cut or padded to the length.
    std::unique_ptr<TrackSource> stemSourceFor (const juce::File& file, const StemInput& in, int rate, juce::int64 frames)
    {
        if (in.info.codecName == "flac" && in.frames == frames && hasMillisecondFlacBlocks (file))
            return copyPackets (file);
        return encodeFlac (file, rate, in.info.bitDepth <= 16 ? 16 : 24, frames);
    }

    AddStemsResult addStemsLocked (const juce::File& a3mkv, const AddStemsRequest& request)
    {
        const auto fail = [&] (const juce::String& why)
        {
            AddStemsResult result;
            result.error = "cannot add stems to " + a3mkv.getFullPathName() + ": " + why;
            return result;
        };
        const auto existing = openTrack (a3mkv);
        if (const auto error = checkRewritable (a3mkv, existing, existing.data); error.isNotEmpty())
            return fail (error);
        if (existing.layout.audioTracks != 1)
            return fail ("the file holds " + juce::String (existing.layout.stemCount()) + " stems already");
        const auto rate = existing.layout.sampleRate;
        const auto frames = countFrames (a3mkv, 0);
        if (! frames)
            return fail ("cannot count the frames of the original");
        StemInputs inputs;
        if (const auto error = readStems (request, rate, *frames, inputs); error.isNotEmpty())
            return fail (error);
        constexpr int audioTracks = 1 + numStems;
        if (const auto error = checkAnalysisFits (request.attachments, audioTracks, *frames, rate); error.isNotEmpty())
            return fail (error);

        std::vector<Attachment> attachments;
        if (const auto error = readAttachments (a3mkv, attachments); error.isNotEmpty())
            return fail (error);
        const auto isWaveform = [] (const Attachment& a) { return a.filename == waveformAttachment; };
        const auto hadWaveform = std::any_of (attachments.begin(), attachments.end(), isWaveform);
        attachments.erase (std::remove_if (attachments.begin(), attachments.end(), isWaveform), attachments.end());
        // The levels are of the stems the file held before (none): they cannot stay either.
        const auto isLevels = [] (const Attachment& a) { return a.filename == levelsAttachment; };
        attachments.erase (std::remove_if (attachments.begin(), attachments.end(), isLevels), attachments.end());
        putAnalysis (request.attachments, attachments);

        TemporaryFile temporary (a3mkv);
        if (! temporary.exists())
            return fail (cannotCreateTemporary (a3mkv));
        Sources sources;
        sources.push_back (copyPackets (a3mkv, 0));
        for (int s = 0; s < numStems; ++s)
            sources.push_back (stemSourceFor (request.stems[(size_t) s], inputs[(size_t) s], rate, *frames));
        for (size_t i = 0; i < sources.size(); ++i)
            if (sources[i] == nullptr)
                return fail ("cannot prepare " + trackName ((int) i));

        auto data = existing.data;
        data.revision += 1;
        if (request.labels)
            for (size_t s = 0; s < numStems; ++s)
                data.stems[s].label = (*request.labels)[s];
        if (request.stemSource)
            data.stemSource = request.stemSource;
        if (const auto error = fileFacts (a3mkv, existing.data.track.audio, *frames, rate, data.track.audio); error.isNotEmpty())
            return fail (error);

        AddStemsResult result;
        static_cast<WriteResult&> (result) = writeVerified (temporary, a3mkv, sources, data, attachments, *frames, rate,
                                                            std::nullopt, defaultHeadReserve);
        result.droppedWaveform = result.ok && hadWaveform && ! request.attachments.waveform;
        return result;
    }
}

AddStemsResult addStems (const juce::File& given, const AddStemsRequest& request)
{
    const auto a3mkv = resolvedTarget (given);
    const FileLockGuard lock (a3mkv);
    if (! lock.held())
    {
        AddStemsResult refused;
        refused.error = "cannot add stems to " + a3mkv.getFullPathName() + ": no write lock outside the library ("
                        + lock.why() + "); nothing written";
        return refused;
    }
    return addStemsLocked (a3mkv, request);
}
}
