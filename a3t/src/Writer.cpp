// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Writer.h"

#include "WriteSteps.h"
#include "WriterTesting.h"

namespace a3t
{
bool testing::refuseLossyCopyUpFront = true;

namespace
{
    using namespace writing;

    struct Input
    {
        juce::File file;
        SourceInfo info;
        juce::int64 frames = 0;   // counted by decoding: a declared duration can be rounded
        bool silent = false;      // an empty File in the request: generated, no file behind it
    };
    // The given files in track order; `firstTrack` is the track the first of them becomes (1 when track 0 is silence).
    struct Inputs
    {
        std::vector<Input> files;
        int firstTrack = 0;
        bool hasOriginal() const { return firstTrack == 0; }
        // What rate, depth, channels and length are taken from: the first real stem, else the original.
        const Input* reference() const
        {
            for (size_t i = (size_t) (hasOriginal() ? 1 : 0); i < files.size(); ++i)
                if (! files[i].silent)
                    return &files[i];
            return hasOriginal() ? &files[0] : nullptr;
        }
    };

    juce::String readInputs (const WriteRequest& request, Inputs& inputs)
    {
        std::vector<juce::File> files;
        if (! request.noOriginal)
            files.push_back (request.original);
        files.insert (files.end(), request.stems.begin(), request.stems.end());
        inputs.firstTrack = request.noOriginal ? 1 : 0;
        inputs.files.resize (files.size());
        for (size_t i = 0; i < files.size(); ++i)
        {
            if (files[i] == juce::File() && (inputs.firstTrack + (int) i) > 0)
            {
                inputs.files[i].silent = true;
                continue;
            }
            const auto info = probeAudio (files[i]);
            const auto frames = info ? countFrames (files[i]) : std::nullopt;
            if (! frames)
            {
                const auto why = av::whyNotOpened (files[i]);
                return "cannot read " + trackName (inputs.firstTrack + (int) i) + ": " + files[i].getFullPathName()
                       + (why.isEmpty() ? juce::String() : " (" + why + ")");
            }
            inputs.files[i] = { files[i], *info, *frames };
        }
        return {};
    }

    juce::int64 framesAt (const Input& in, int rate)
    {
        return av_rescale_rnd (in.frames, rate, in.info.sampleRate, AV_ROUND_NEAR_INF);
    }

    juce::String describe (const Inputs& inputs)
    {
        juce::StringArray parts;
        for (size_t i = 0; i < inputs.files.size(); ++i)
        {
            const auto& in = inputs.files[i];
            parts.add (trackName (inputs.firstTrack + (int) i)
                       + (in.silent ? juce::String (" silent")
                                    : " " + juce::String (in.frames) + " frames at " + juce::String (in.info.sampleRate) + " Hz"));
        }
        return parts.joinIntoString (", ");
    }

    // Tracks at one rate must match frame for frame; tracks at different rates (conversion only)
    // must match once both are at the target rate.
    bool lengthsAgree (const Input& a, const Input& b, int targetRate)
    {
        if (a.info.sampleRate == b.info.sampleRate)
            return a.frames == b.frames;
        return framesAt (a, targetRate) == framesAt (b, targetRate);
    }

    // The length every written track gets, or an error naming every given track (a silent track 0 has none of its own).
    juce::String commonLength (const Inputs& inputs, const ConvertTarget& convert, juce::int64& frames)
    {
        const auto* reference = inputs.reference();
        if (reference == nullptr)
            return "no audio to take length and format from (every stem is empty and there is no original)";
        const auto& first = *reference;
        std::vector<const Input*> real;
        for (const auto& in : inputs.files)
            if (! in.silent)
                real.push_back (&in);
        for (const auto* in : real)
            if (convert.keep && in->info.sampleRate != first.info.sampleRate)
                return "sample rates differ (convert to one rate, or give every track at the same rate): " + describe (inputs);
        for (size_t i = 0; i < real.size(); ++i)
            for (size_t j = i + 1; j < real.size(); ++j)
                if (! lengthsAgree (*real[i], *real[j], convert.sampleRate))
                    return "track lengths differ: " + describe (inputs);
        frames = convert.keep ? first.frames : framesAt (first, convert.sampleRate);
        return {};
    }

    juce::String loadCover (const juce::File& file, std::vector<Attachment>& attachments)
    {
        if (file == juce::File())
            return {};
        juce::MemoryBlock bytes;
        if (! file.loadFileAsData (bytes))
            return "cannot read the cover: " + file.getFullPathName();
        const auto* b = static_cast<const unsigned char*> (bytes.getData());
        const auto size = bytes.getSize();
        if (size >= 8 && std::memcmp (b, "\x89PNG\r\n\x1a\n", 8) == 0)
            attachments.push_back ({ "cover.png", "image/png", bytes });
        else if (size >= 3 && b[0] == 0xff && b[1] == 0xd8 && b[2] == 0xff)
            attachments.push_back ({ "cover.jpg", "image/jpeg", bytes });
        else
            return "the cover is neither JPEG nor PNG: " + file.getFullPathName();
        return {};
    }

    // FLAC keeps 16 bit as 16; anything deeper is stored as 24.
    int keptDepth (int bits)
    {
        return bits <= 16 ? 16 : 24;
    }

    // A generated silent track (track 0 without an original, or a stem named empty): the reference's channels, at its
    // rate and kept depth or at the target.
    SourceInfo silenceFor (const Input& firstStem, const ConvertTarget& convert, juce::int64 frames)
    {
        SourceInfo info;
        info.sampleRate = convert.keep ? firstStem.info.sampleRate : convert.sampleRate;
        info.bitDepth = convert.keep ? keptDepth (firstStem.info.bitDepth) : convert.bitDepth;
        info.channels = firstStem.info.channels;
        info.lengthFrames = frames;
        info.codecName = "flac";
        return info;
    }

    // What a3t.json says about the file itself: its identity and track 0 as it came in, or as generated. A silent
    // track 0 has no source file, so its source is noOriginalSource whatever the caller gave.
    A3tData withFileFacts (A3tData data, const Inputs& inputs, const ConvertTarget& convert, juce::int64 frames)
    {
        if (data.uuid.isEmpty())
            data.uuid = newUuid();
        auto& audio = data.track.audio;
        if (! inputs.hasOriginal())
        {
            setMeasuredFacts (audio, silenceFor (*inputs.reference(), convert, frames), frames);
            audio.source = noOriginalSource;
            return data;
        }
        const auto& original = inputs.files[0];
        setMeasuredFacts (audio, original.info, original.frames);
        // "none" from data of a file without an original would deny the original this file has.
        if (audio.source.isEmpty() || audio.source == noOriginalSource)
            audio.source = original.file.getFileName();
        return data;
    }

    std::unique_ptr<TrackSource> sourceFor (const Input& in, bool isOriginal, const ConvertTarget& convert,
                                            juce::int64 frames)
    {
        if (isOriginal && convert.keep)
            return copyPackets (in.file);
        const auto rate = convert.keep ? in.info.sampleRate : convert.sampleRate;
        const auto depth = convert.keep ? keptDepth (in.info.bitDepth) : convert.bitDepth;
        const auto atTarget = convert.keep || (in.info.sampleRate == rate && in.info.bitDepth == depth);
        if (in.info.codecName == "flac" && atTarget && hasMillisecondFlacBlocks (in.file))
            return copyPackets (in.file);
        return encodeFlac (in.file, rate, depth, frames);
    }

    juce::String openSources (const Inputs& inputs, const ConvertTarget& convert, juce::int64 frames,
                              Sources& sources)
    {
        const auto silence = silenceFor (*inputs.reference(), convert, frames);
        const auto silentSource = [&] { return silentFlac (silence.sampleRate, silence.bitDepth, silence.channels, frames); };
        if (! inputs.hasOriginal())
        {
            sources.push_back (silentSource());
            if (sources.back() == nullptr)
                return "cannot prepare the silent " + trackName (0);
        }
        for (size_t i = 0; i < inputs.files.size(); ++i)
        {
            const auto track = inputs.firstTrack + (int) i;
            const auto& in = inputs.files[i];
            sources.push_back (in.silent ? silentSource() : sourceFor (in, track == 0, convert, frames));
            if (sources.back() == nullptr)
                return in.silent ? "cannot prepare the silent " + trackName (track)
                                 : "cannot prepare " + trackName (track) + " from " + in.file.getFullPathName();
        }
        return {};
    }

    // Keep mode copies the original's packets; a gapless lossy original would come out longer.
    juce::String checkOriginalCopy (const Input& original, juce::int64 frames)
    {
        if (! testing::refuseLossyCopyUpFront)
            return {};
        const auto lost = startTrimLostByCopy (original.file);
        return lost > 0 ? lossyCopyAdvice (original.info.codecName, frames + lost, frames) : juce::String();
    }

    // Position is meaning: exactly one track 0, and stems 1..N (an empty File is a silent stem) and no more than maxStems.
    juce::String checkTracks (const WriteRequest& request)
    {
        const auto hasOriginal = request.original != juce::File();
        if (hasOriginal && request.noOriginal)
            return "both an original and no original requested";
        if (! hasOriginal && ! request.noOriginal)
            return "no original given (give one, or ask for no original)";
        if (request.stems.size() > (size_t) maxStems)
            return juce::String ((int) request.stems.size()) + " stems; the cap is " + juce::String (maxStems);
        if (request.noOriginal && request.stems.empty())
            return "a file without an original needs at least one stem";
        return {};
    }

    juce::String checkRequest (const WriteRequest& request)
    {
        if (request.output == juce::File())
            return "no output file given";
        if (const auto error = checkTracks (request); error.isNotEmpty())
            return error;
        const auto& c = request.convert;
        if (! c.keep && (c.sampleRate <= 0 || (c.bitDepth != 16 && c.bitDepth != 24)))
            return "conversion needs a positive rate and 16 or 24 bit";
        return {};
    }
}

WriteResult verifyTrack (const juce::File& file)
{
    return verifyExisting (file);
}

WriteResult writeTrack (const WriteRequest& request)
{
    if (const auto error = checkRequest (request); error.isNotEmpty())
        return failure (error);
    const auto output = resolvedTarget (request.output);
    // First, so that it is cleaned up whatever fails after it.
    TemporaryFile temporary (output);
    if (! temporary.exists())
        return failure (cannotCreateTemporary (output));

    Inputs inputs;
    if (const auto error = readInputs (request, inputs); error.isNotEmpty())
        return failure (error);
    juce::int64 frames = 0;
    if (const auto error = commonLength (inputs, request.convert, frames); error.isNotEmpty())
        return failure (error);
    if (frames == 0)
        return failure ("the stems are empty (0 frames): " + describe (inputs));
    const auto copiesOriginal = request.convert.keep && inputs.hasOriginal();
    if (copiesOriginal)
        if (const auto error = checkOriginalCopy (inputs.files[0], frames); error.isNotEmpty())
            return failure (error);
    const auto rate = request.convert.keep ? inputs.reference()->info.sampleRate : request.convert.sampleRate;
    const auto audioTracks = 1 + (int) request.stems.size();
    if (const auto error = checkAnalysisFits (request.attachments, audioTracks, frames, rate); error.isNotEmpty())
        return failure (error);
    std::vector<Attachment> attachments;
    if (const auto error = loadCover (request.cover, attachments); error.isNotEmpty())
        return failure (error);
    putAnalysis (request.attachments, attachments);

    Sources sources;
    if (const auto error = openSources (inputs, request.convert, frames, sources); error.isNotEmpty())
        return failure (error);
    const auto data = withFileFacts (request.data, inputs, request.convert, frames);

    const auto copiedCodec = copiesOriginal ? std::optional<juce::String> (inputs.files[0].info.codecName) : std::nullopt;
    return writeVerified (temporary, output, sources, data, attachments, frames, rate, copiedCodec, request.headReserve);
}
}
