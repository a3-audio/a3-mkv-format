// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Internal: RAII handles for libav objects and the two lookups every reader needs.
#pragma once
#include "a3t/Limits.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <memory>
#include <optional>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

namespace a3t::av
{
// Also frees the budgeted reader openFormat gives the context (and closes its file).
struct FormatCloser { void operator() (AVFormatContext* c) const; };
struct CodecCloser  { void operator() (AVCodecContext* c) const  { avcodec_free_context (&c); } };
struct PacketFree   { void operator() (AVPacket* p) const        { av_packet_free (&p); } };
struct FrameFree    { void operator() (AVFrame* f) const         { av_frame_free (&f); } };

using Format = std::unique_ptr<AVFormatContext, FormatCloser>;
using Codec = std::unique_ptr<AVCodecContext, CodecCloser>;
using Packet = std::unique_ptr<AVPacket, PacketFree>;
using Frame = std::unique_ptr<AVFrame, FrameFree>;

// Containers and muxers make libav warn about harmless things on every call; only errors may speak.
inline void quietLogs()
{
    static const bool quiet = [] { av_log_set_level (AV_LOG_ERROR); return true; }();
    juce::ignoreUnused (quiet);
}

// A metadata entry as text; empty when the key is not there.
inline juce::String metadata (const AVDictionary* dictionary, const char* key)
{
    const auto* entry = av_dict_get (dictionary, key, nullptr, 0);
    return entry != nullptr ? juce::String::fromUTF8 (entry->value) : juce::String();
}

// How openFormat picks the demuxer: `a3mkv` takes the file as Matroska and nothing else (a reader of the format);
// `byName` does so for a file named *.a3mkv and lets libav probe anything else (the writer's source audio).
enum class Input { a3mkv, byName };

// Opens a container and reads its stream info; empty on failure, and `refusal` says why when a limit refused it.
// The file is opened once, read-only; the container scan (checkContainerSizes) and libav read that one descriptor.
// libav reads through a counting reader that ends the open once it has read openBudgetBytes (Limits.h) before the
// first audio, so whatever the scan missed, libav cannot read more than that while it opens the file; reads stop at
// the size the file had when it was opened. After the open the budget is lifted for the audio (packetTooLarge bounds
// what a reader decodes from it).
Format openFormat (const juce::File& file, juce::String* refusal = nullptr, Input input = Input::byName);

// A packet larger than any cluster a reader takes (maxClusterBytes). libav's resynchronisation after a damaged block
// can read a cluster the container scan never walked, so every reader refuses such a packet before it decodes or
// copies it: what is left is the packet libav already holds, at most its own 256 MiB binary-element cap.
inline bool packetTooLarge (const AVPacket& packet) { return (juce::int64) packet.size > maxClusterBytes; }

// Why openFormat refuses the file (empty if it opens): for an error message after another reader failed on it.
juce::String whyNotOpened (const juce::File& file, Input input = Input::byName);

// The stream index of the `track`-th audio stream (attachments and video do not count); -1 if none.
inline int audioStreamIndex (const AVFormatContext& format, int track)
{
    if (track < 0)
        return -1;
    int audio = 0;
    for (unsigned i = 0; i < format.nb_streams; ++i)
        if (format.streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && audio++ == track)
            return (int) i;
    return -1;
}

// The bytes of the first non-image attachment of that file name (libav hands an image out as a picture
// stream, anything else as extradata); nothing if there is none, or if it is above its cap (which openFormat has
// refused already, unless the container scan missed it).
inline std::optional<juce::MemoryBlock> attachment (const AVFormatContext& format, const char* filename)
{
    for (unsigned i = 0; i < format.nb_streams; ++i)
    {
        const auto& stream = *format.streams[i];
        if (stream.codecpar->codec_type != AVMEDIA_TYPE_ATTACHMENT || metadata (stream.metadata, "filename") != filename)
            continue;
        const auto& p = *stream.codecpar;
        if ((juce::int64) p.extradata_size > attachmentCap (filename))
            return std::nullopt;
        return juce::MemoryBlock (p.extradata, (size_t) std::max (p.extradata_size, 0));
    }
    return std::nullopt;
}

// Samples in the stream: its own duration, else the container's; 0 if neither is known.
inline juce::int64 declaredLength (const AVFormatContext& format, const AVStream& stream)
{
    const auto rate = stream.codecpar->sample_rate;
    if (rate <= 0)
        return 0;
    if (stream.duration > 0)
        return av_rescale_q_rnd (stream.duration, stream.time_base, AVRational { 1, rate }, AV_ROUND_NEAR_INF);
    return format.duration > 0 ? av_rescale_rnd (format.duration, rate, AV_TIME_BASE, AV_ROUND_NEAR_INF) : 0;
}
}
