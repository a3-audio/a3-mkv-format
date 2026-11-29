// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Audio.h"
#include "AvPtr.h"

#include <algorithm>
#include <vector>

namespace a3t
{
namespace
{
    juce::int64 defaultCap (int rate) { return (juce::int64) maxCountedSeconds * std::max (rate, 1); }

    // The block size in a FLAC frame header (each packet of a FLAC stream holds one frame); 0 if it is not one.
    int flacBlockSize (const uint8_t* d, int size)
    {
        if (size < 6 || d[0] != 0xff || (d[1] & 0xfe) != 0xf8)
            return 0;
        int numberBytes = 1;   // the frame or sample number, UTF-8 coded, from byte 4
        if ((d[4] & 0x80) != 0)
        {
            numberBytes = 0;
            for (auto b = d[4]; (b & 0x80) != 0; b = (uint8_t) (b << 1))
                ++numberBytes;
            if (numberBytes < 2 || numberBytes > 7)
                return 0;
        }
        const auto at = 4 + numberBytes;
        const int code = d[2] >> 4;
        if (code == 1) return 192;
        if (code >= 2 && code <= 5) return 576 << (code - 2);
        if (code == 6) return at < size ? d[at] + 1 : 0;
        if (code == 7) return at + 1 < size ? ((d[at] << 8) | d[at + 1]) + 1 : 0;
        if (code >= 8) return 256 << (code - 8);
        return 0;
    }

    // Frames in one packet, read from its header or size; nothing for a codec that has to be decoded.
    std::optional<int> framesInPacket (const AVCodecParameters& p, const AVPacket& packet)
    {
        if (p.codec_id == AV_CODEC_ID_FLAC)
        {
            const auto n = flacBlockSize (packet.data, packet.size);
            return n > 0 ? std::optional<int> (n) : std::nullopt;
        }
        const auto bits = av_get_exact_bits_per_sample (p.codec_id);
        const auto pcm = avcodec_descriptor_get (p.codec_id) != nullptr
                         && juce::String (avcodec_descriptor_get (p.codec_id)->name).startsWith ("pcm_");
        const auto frameBytes = bits * p.ch_layout.nb_channels / 8;
        if (! pcm || bits <= 0 || bits % 8 != 0 || frameBytes <= 0 || packet.size % frameBytes != 0)
            return std::nullopt;
        return packet.size / frameBytes;
    }

    // The frame count from packet headers or sizes; `needsDecoding` when the codec (or a packet) does not tell.
    std::optional<juce::int64> countByPackets (const juce::File& file, int audioTrack, juce::int64 maxFrames,
                                               bool& needsDecoding)
    {
        needsDecoding = false;
        const auto format = av::openFormat (file);
        if (format == nullptr)
            return std::nullopt;
        const auto index = av::audioStreamIndex (*format, audioTrack);
        if (index < 0)
            return std::nullopt;
        for (unsigned i = 0; i < format->nb_streams; ++i)
            format->streams[i]->discard = (int) i == index ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        const auto& parameters = *format->streams[index]->codecpar;
        if (maxFrames < 0)
            maxFrames = defaultCap (parameters.sample_rate);
        av::Packet packet { av_packet_alloc() };
        juce::int64 total = 0;
        while (packet != nullptr && av_read_frame (format.get(), packet.get()) >= 0)
        {
            const auto ours = packet->stream_index == index;
            const auto frames = ours ? framesInPacket (parameters, *packet) : std::optional<int> (0);
            av_packet_unref (packet.get());
            if (! frames)
            {
                needsDecoding = true;
                return std::nullopt;
            }
            if ((total += *frames) > maxFrames)
                return std::nullopt;
        }
        return total;
    }

    int bitDepthOf (const AVCodecParameters& p)
    {
        if (p.bits_per_raw_sample > 0)
            return p.bits_per_raw_sample;
        if (p.bits_per_coded_sample > 0)
            return p.bits_per_coded_sample;
        return av_get_bytes_per_sample ((AVSampleFormat) p.format) * 8;
    }

    template <typename Sample, typename Scale>
    void channelToFloat (const AVFrame& f, bool planar, int channel, int first, int count, float* out, Scale scale)
    {
        const auto* samples = reinterpret_cast<const Sample*> (planar ? f.extended_data[channel] : f.extended_data[0]);
        const int stride = planar ? 1 : f.ch_layout.nb_channels;
        const int offset = planar ? 0 : channel;
        for (int i = 0; i < count; ++i)
            out[i] = scale (samples[(first + i) * stride + offset]);
    }

    // One channel of a decoded frame as float, scaled exactly as libswresample scales it, which the
    // reader does not link (a player should not carry it): integers / 2^(bits-1), unsigned 8 bit
    // around 128. False for a sample format libav does not define.
    bool toFloat (const AVFrame& f, int channel, int first, int count, float* out)
    {
        const auto format = (AVSampleFormat) f.format;
        const bool planar = av_sample_fmt_is_planar (format) != 0;
        switch (av_get_packed_sample_fmt (format))
        {
            case AV_SAMPLE_FMT_U8:
                channelToFloat<uint8_t> (f, planar, channel, first, count, out,
                                         [] (uint8_t v) { return (float) ((int) v - 0x80) * (1.0f / (1 << 7)); });
                return true;
            case AV_SAMPLE_FMT_S16:
                channelToFloat<int16_t> (f, planar, channel, first, count, out,
                                         [] (int16_t v) { return (float) v * (1.0f / (1 << 15)); });
                return true;
            case AV_SAMPLE_FMT_S32:
                channelToFloat<int32_t> (f, planar, channel, first, count, out,
                                         [] (int32_t v) { return (float) v * (1.0f / (1U << 31)); });
                return true;
            case AV_SAMPLE_FMT_S64:
                channelToFloat<int64_t> (f, planar, channel, first, count, out,
                                         [] (int64_t v) { return (float) v * (1.0f / (float) (UINT64_C (1) << 63)); });
                return true;
            case AV_SAMPLE_FMT_FLT:
                channelToFloat<float> (f, planar, channel, first, count, out, [] (float v) { return v; });
                return true;
            case AV_SAMPLE_FMT_DBL:
                channelToFloat<double> (f, planar, channel, first, count, out, [] (double v) { return (float) v; });
                return true;
            default:
                return false;
        }
    }
}

struct TrackDecoder::Impl
{
    av::Format format;
    av::Codec codec;
    av::Packet packet { av_packet_alloc() };
    av::Frame frame { av_frame_alloc() };
    int streamIndex = -1, rate = 0, numChannels = 0;
    juce::int64 length = 0;

    std::vector<std::vector<float>> pending;   // decoded, not yet handed out
    size_t pendingStart = 0;
    juce::int64 skip = 0;                      // frames to drop to reach a seek target
    bool aligned = true;                       // false after a seek until the first frame's position is known
    juce::int64 target = 0;
    bool flushed = false;
    bool alignFailed = false;                  // a seek could not be placed exactly
    bool failed = false;                       // sticky: a frame could not be converted

    bool init (const juce::File& file, int track)
    {
        format = av::openFormat (file);
        if (format == nullptr || packet == nullptr || frame == nullptr)
            return false;
        streamIndex = av::audioStreamIndex (*format, track);
        if (streamIndex < 0)
            return false;
        for (unsigned i = 0; i < format->nb_streams; ++i)
            format->streams[i]->discard = (int) i == streamIndex ? AVDISCARD_DEFAULT : AVDISCARD_ALL;

        const auto& stream = *format->streams[streamIndex];
        const auto* decoder = avcodec_find_decoder (stream.codecpar->codec_id);
        codec.reset (decoder != nullptr ? avcodec_alloc_context3 (decoder) : nullptr);
        if (codec == nullptr || avcodec_parameters_to_context (codec.get(), stream.codecpar) < 0
            || avcodec_open2 (codec.get(), decoder, nullptr) < 0)
            return false;
        rate = stream.codecpar->sample_rate;
        numChannels = codec->ch_layout.nb_channels;
        if (rate <= 0 || numChannels <= 0)
            return false;
        pending.assign ((size_t) numChannels, {});
        length = av::declaredLength (*format, stream);
        return true;
    }

    int bufferedFrames() const { return (int) (pending[0].size() - pendingStart); }

    // Drops the consumed prefix once it is a sizeable part of the buffer, so memory stays bounded
    // by a small multiple of the read size plus one codec frame, while moves stay amortised.
    void compact()
    {
        constexpr size_t threshold = 8192;
        if (pendingStart < threshold && pendingStart != pending[0].size())
            return;
        if (pendingStart == 0)
            return;
        for (auto& c : pending)
            c.erase (c.begin(), c.begin() + (long) pendingStart);
        pendingStart = 0;
    }

    // Stores the decoded frame as planar float, minus the frames a seek is skipping.
    void convert (const AVFrame& in)
    {
        if (in.ch_layout.nb_channels != numChannels)
        {
            failed = true;
            return;
        }
        const auto dropped = (int) std::min<juce::int64> (skip, in.nb_samples);
        skip -= dropped;
        const auto count = in.nb_samples - dropped;
        if (count <= 0)
            return;
        compact();
        for (int c = 0; c < numChannels; ++c)
        {
            auto& channel = pending[(size_t) c];
            const auto at = channel.size();
            channel.resize (at + (size_t) count);
            if (! toFloat (in, c, dropped, count, channel.data() + at))
                failed = true;
        }
    }

    // Where a decoded frame starts, in samples from the stream's start; -1 if it carries no timestamp.
    juce::int64 positionOf (const AVFrame& f) const
    {
        const auto pts = f.pts != AV_NOPTS_VALUE ? f.pts : f.best_effort_timestamp;
        if (pts == AV_NOPTS_VALUE)
            return -1;
        const auto& stream = *format->streams[streamIndex];
        const auto start = stream.start_time == AV_NOPTS_VALUE ? 0 : stream.start_time;
        return av_rescale_q (pts - start, stream.time_base, AVRational { 1, rate });
    }

    void onDecodedFrame()
    {
        if (! aligned)
        {
            aligned = true;
            const auto position = positionOf (*frame);
            // No timestamp is only acceptable when the target is the start; landing after the target cannot be undone.
            alignFailed = position < 0 ? target > 0 : position > target;
            skip = position >= 0 ? std::max<juce::int64> (target - position, 0) : 0;
        }
        convert (*frame);
    }

    // Hands every frame the decoder has ready to the converter.
    void receiveFrames()
    {
        while (avcodec_receive_frame (codec.get(), frame.get()) >= 0)
        {
            onDecodedFrame();
            av_frame_unref (frame.get());
        }
    }

    void finish()
    {
        if (flushed)
            return;
        flushed = true;
        avcodec_send_packet (codec.get(), nullptr);
        receiveFrames();
    }

    // One more packet's worth of audio into `pending`; false when nothing more will come.
    bool decodeSome()
    {
        if (flushed || failed)
            return false;
        while (av_read_frame (format.get(), packet.get()) >= 0)
        {
            const auto mine = packet->stream_index == streamIndex;
            const auto sent = mine && avcodec_send_packet (codec.get(), packet.get()) >= 0;
            av_packet_unref (packet.get());
            if (! sent)
                continue;
            receiveFrames();
            return true;
        }
        finish();
        return true;
    }

    // The declared length is no limit here: Matroska rounds it to whole milliseconds, so the last few
    // frames of a stem lie past it. Decoding decides whether the target exists.
    bool seekTo (juce::int64 frameIndex)
    {
        const auto& stream = *format->streams[streamIndex];
        const auto start = stream.start_time == AV_NOPTS_VALUE ? 0 : stream.start_time;
        // Rounded down: a coarse time base (Matroska's milliseconds) rounded up can name a block that starts after the target.
        const auto ts = start + av_rescale_q_rnd (frameIndex, AVRational { 1, rate }, stream.time_base, AV_ROUND_DOWN);
        if (av_seek_frame (format.get(), streamIndex, ts, AVSEEK_FLAG_BACKWARD) < 0)
            return false;
        avcodec_flush_buffers (codec.get());
        for (auto& c : pending)
            c.clear();
        pendingStart = 0;
        flushed = false;
        target = frameIndex;
        skip = 0;
        aligned = false;
        alignFailed = false;
        // Decode up to the first frame now: only its position says whether the target can be met.
        while (! aligned && decodeSome()) {}
        if (! aligned)
            return frameIndex == 0 || frameIndex == length;   // nothing left to decode is a valid place to stand
        if (alignFailed)
            return false;
        // Then up to the target itself: the end of the stream before it means the target is past the end.
        while (skip > 0 && decodeSome()) {}
        return skip == 0;
    }

    int read (float* const* out, int numFrames)
    {
        while (bufferedFrames() < numFrames && decodeSome()) {}
        if (failed)
            return 0;
        const auto n = std::min (numFrames, bufferedFrames());
        for (int c = 0; c < numChannels; ++c)
            std::copy_n (pending[(size_t) c].begin() + (long) pendingStart, n, out[c]);
        pendingStart += (size_t) n;
        return n;
    }

    // Decodes to the end; -1 past `maxFrames`.
    juce::int64 countFrames (juce::int64 maxFrames)
    {
        juce::int64 total = 0;
        std::vector<std::vector<float>> block ((size_t) numChannels, std::vector<float> (4096));
        std::vector<float*> planes;
        for (auto& b : block)
            planes.push_back (b.data());
        for (int n; (n = read (planes.data(), 4096)) > 0;)
            if ((total += n) > maxFrames)
                return -1;
        return total;
    }
};

TrackDecoder::TrackDecoder (std::unique_ptr<Impl> i) : impl (std::move (i)) {}
TrackDecoder::~TrackDecoder() = default;

std::unique_ptr<TrackDecoder> TrackDecoder::open (const juce::File& file, int audioTrack)
{
    auto impl = std::make_unique<Impl>();
    if (! impl->init (file, audioTrack))
        return nullptr;
    std::unique_ptr<TrackDecoder> decoder (new TrackDecoder (std::move (impl)));
    // A container that does not state its length (some raw PCM): count it (by headers where the codec allows,
    // else by decoding, then back to the start); past the cap the file is not opened.
    if (decoder->impl->length <= 0)
    {
        bool needsDecoding = false;
        const auto counted = countByPackets (file, audioTrack, -1, needsDecoding);
        if (counted)
            decoder->impl->length = *counted;
        else if (! needsDecoding)
            return nullptr;   // unreadable, or past the cap
        else if ((decoder->impl->length = decoder->impl->countFrames (defaultCap (decoder->impl->rate))) < 0
                 || ! decoder->seek (0))
            return nullptr;
    }
    return decoder;
}

int TrackDecoder::sampleRate() const { return impl->rate; }
bool TrackDecoder::failed() const { return impl->failed; }
int TrackDecoder::bufferedFramesForTest() const { return (int) impl->pending[0].size(); }
int TrackDecoder::channels() const { return impl->numChannels; }
juce::int64 TrackDecoder::lengthFrames() const { return impl->length; }
bool TrackDecoder::seek (juce::int64 frame) { return impl->seekTo (std::max<juce::int64> (frame, 0)); }
int TrackDecoder::read (float* const* channelData, int numFrames) { return impl->read (channelData, numFrames); }

std::optional<juce::int64> countFrames (const juce::File& file, int audioTrack)
{
    return countFramesUpTo (file, audioTrack, -1);
}

std::optional<juce::int64> countFramesUpTo (const juce::File& file, int audioTrack, juce::int64 maxFrames)
{
    const auto decoder = TrackDecoder::open (file, audioTrack);
    if (decoder == nullptr)
        return std::nullopt;
    if (maxFrames < 0)
        maxFrames = defaultCap (decoder->sampleRate());
    if (decoder->lengthFrames() > maxFrames + decoder->sampleRate())   // a declared length far past the cap
        return std::nullopt;
    std::vector<std::vector<float>> block ((size_t) decoder->channels(), std::vector<float> (4096));
    std::vector<float*> planes;
    for (auto& b : block)
        planes.push_back (b.data());
    juce::int64 total = 0;
    for (int n; (n = decoder->read (planes.data(), 4096)) > 0;)
        if ((total += n) > maxFrames)
            return std::nullopt;
    if (decoder->failed())
        return std::nullopt;
    return total;
}

std::optional<juce::int64> countFramesQuickly (const juce::File& file, int audioTrack, juce::int64 maxFrames)
{
    bool needsDecoding = false;
    const auto counted = countByPackets (file, audioTrack, maxFrames, needsDecoding);
    return needsDecoding ? countFramesUpTo (file, audioTrack, maxFrames) : counted;
}

std::optional<SourceInfo> probeAudio (const juce::File& file, int audioTrack)
{
    const auto format = av::openFormat (file);
    if (format == nullptr)
        return std::nullopt;
    const auto index = av::audioStreamIndex (*format, audioTrack);
    if (index < 0)
        return std::nullopt;

    const auto& parameters = *format->streams[index]->codecpar;
    SourceInfo info;
    info.sampleRate = parameters.sample_rate;
    info.channels = parameters.ch_layout.nb_channels;
    info.bitDepth = bitDepthOf (parameters);
    info.codecName = avcodec_get_name (parameters.codec_id);
    info.bitrate = parameters.bit_rate > 0 ? parameters.bit_rate : format->bit_rate;
    info.lengthFrames = av::declaredLength (*format, *format->streams[index]);
    if (info.lengthFrames <= 0)
    {
        const auto decoder = TrackDecoder::open (file, audioTrack);
        if (decoder == nullptr)
            return std::nullopt;
        info.lengthFrames = decoder->lengthFrames();
    }
    return info;
}
}
