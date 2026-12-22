// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Reader.h"

#include "AvPtr.h"
#include "a3t/Audio.h"
#include "a3t/Sidecar.h"

#include <cmath>

namespace a3t
{
    namespace
    {
        using av::audioStreamIndex;
        using av::declaredLength;

        bool isMatroska (const AVFormatContext& format)
        {
            return format.iformat != nullptr && juce::String (format.iformat->name).contains ("matroska");
        }

        juce::String attachedJson (const AVFormatContext& format)
        {
            const auto bytes = av::attachment (format, "a3t.json");
            return bytes ? juce::String::fromUTF8 ((const char*) bytes->getData(), (int) bytes->getSize()) : juce::String();
        }

        int countAudioTracks (const AVFormatContext& format)
        {
            int count = 0;
            while (audioStreamIndex (format, count) >= 0)
                ++count;
            return count;
        }

        // a3t.json's number is trusted only if it agrees with the container's own (millisecond) duration.
        bool agreesWithContainer (juce::int64 frames, juce::int64 declared, int rate)
        {
            return frames > 0 && std::llabs (frames - declared) <= rate / 100 + 2;
        }

        // The layout as far as the open container tells it; lengthFrames is a3t.json's number if the container
        // agrees with it, else 0 (openTrack counts the frames then).
        TrackLayout declaredLayout (const AVFormatContext& format, const A3tData* data, juce::int64& declared)
        {
            TrackLayout layout;
            layout.audioTracks = countAudioTracks (format);
            const auto& stream = *format.streams[audioStreamIndex (format, 0)];
            layout.sampleRate = stream.codecpar->sample_rate;
            declared = declaredLength (format, stream);
            const auto fromJson = data != nullptr ? lengthFramesAt (data->track.audio, layout.sampleRate) : 0;
            layout.lengthFrames = agreesWithContainer (fromJson, declared, layout.sampleRate) ? fromJson : 0;
            return layout;
        }
    }

    OpenResult openTrack (const juce::File& file)
    {
        OpenResult result;
        try
        {
            if (! file.existsAsFile())
                return result;
            auto format = av::openFormat (file, &result.error, av::Input::a3mkv);
            if (format == nullptr || ! isMatroska (*format) || audioStreamIndex (*format, 0) < 0)
                return result;

            auto loaded = parse (attachedJson (*format));
            const auto usable = loaded.status == Status::ok;
            result.status = loaded.status == Status::none ? Status::damaged : loaded.status;
            if (usable)
            {
                result.data = std::move (loaded.data);
                result.overLimit = loaded.overLimit;
            }
            juce::int64 declared = 0;
            result.layout = declaredLayout (*format, usable ? &result.data : nullptr, declared);
            // Closed before a count opens the file again: libav holds the attachments once per open.
            format.reset();
            if (result.layout.lengthFrames == 0)
            {
                if (declared > (juce::int64) maxCountedSeconds * result.layout.sampleRate)
                {
                    OpenResult refused;
                    refused.error = "the container says the audio is longer than six hours, and a3t.json does not give "
                                    "its length; counting it would take as long as decoding it";
                    return refused;
                }
                result.layout.lengthFrames = countFramesQuickly (file, 0).value_or (declared);
            }
        }
        catch (...)
        {
            return {};
        }
        return result;
    }

    namespace
    {
        // The sidecar named by the file's name if it is ours, else the one that names our uuid.
        std::optional<juce::File> ownSidecar (const juce::File& file, const A3tData& data, juce::String& error)
        {
            const auto beside = sidecarFileFor (file);
            if (beside.existsAsFile())
            {
                const auto loaded = loadSidecar (beside);
                if (loaded.status != Status::ok)
                {
                    error = "the sidecar " + beside.getFileName() + " is unreadable or newer";
                    return std::nullopt;
                }
                if (belongsTo (loaded.sidecar, data))
                    return beside;
                error = "the sidecar " + beside.getFileName() + " belongs to another track";
            }
            if (auto byUuid = findSidecarByUuid (file.getParentDirectory(), data.uuid))
            {
                error.clear();
                return byUuid;
            }
            return std::nullopt;
        }
    }

    OpenResult openTrackWithSidecar (const juce::File& file)
    {
        auto result = openTrack (file);
        if (result.status != Status::ok)
            return result;
        const auto found = ownSidecar (file, result.data, result.error);
        if (! found.has_value())
            return result;
        const auto loaded = loadSidecar (*found);
        if (loaded.status == Status::ok && belongsTo (loaded.sidecar, result.data))
        {
            result.data = overlay (result.data, loaded.sidecar);
            result.appliedSidecar = *found;
        }
        return result;
    }

std::optional<juce::String> audioIdentity (const juce::File& file)
{
    try
    {
        const auto opened = openTrack (file);
        if (opened.status != Status::ok)
            return std::nullopt;
        const auto format = av::openFormat (file, nullptr, av::Input::a3mkv);
        if (format == nullptr)
            return std::nullopt;
        juce::String identity;
        identity << "a3mkv-audio 1|uuid=" << opened.data.uuid << "|frames=" << opened.layout.lengthFrames
                 << "|tracks=" << opened.layout.audioTracks;
        for (int track = 0; track < opened.layout.audioTracks; ++track)
        {
            const auto& p = *format->streams[audioStreamIndex (*format, track)]->codecpar;
            identity << "|" << track << ":" << avcodec_get_name (p.codec_id) << "," << p.sample_rate << ","
                     << p.ch_layout.nb_channels << ","
                     << (p.extradata_size > 0 ? juce::String::toHexString (p.extradata, p.extradata_size, 0)
                                              : juce::String());
        }
        return identity;
    }
    catch (...)
    {
        return std::nullopt;
    }
}
}
