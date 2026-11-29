// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <juce_core/juce_core.h>

#include <memory>
#include <optional>

namespace a3t
{
struct SourceInfo
{
    int sampleRate = 0, channels = 0, bitDepth = 0;
    juce::int64 lengthFrames = 0;
    juce::String codecName;
    juce::int64 bitrate = 0;
};

// The audioTrack-th audio stream (0-based among audio streams only); nullopt if unreadable.
std::optional<SourceInfo> probeAudio (const juce::File&, int audioTrack = 0);

// A count gives up past six hours of audio: silence compresses so well that a small file could otherwise keep a
// count busy for minutes (one hour of silent FLAC is 3.5 MB and took 3 s to decode).
constexpr int maxCountedSeconds = 6 * 60 * 60;

// The exact number of frames, by decoding the stream (declared durations can be rounded); nothing past
// maxCountedSeconds at the stream's rate, or past `maxFrames`.
std::optional<juce::int64> countFrames (const juce::File&, int audioTrack = 0);
std::optional<juce::int64> countFramesUpTo (const juce::File&, int audioTrack, juce::int64 maxFrames);

// The same number without decoding where the codec allows it: FLAC from each frame header's block size, PCM from the
// packet sizes (the file is read, not decoded); any other codec is decoded as countFrames does. Nothing past the cap
// (maxCountedSeconds, or `maxFrames` when given).
std::optional<juce::int64> countFramesQuickly (const juce::File&, int audioTrack = 0, juce::int64 maxFrames = -1);

// Decodes one audio stream to planar float at the stream's own rate and channel count.
class TrackDecoder
{
public:
    static std::unique_ptr<TrackDecoder> open (const juce::File&, int audioTrack);
    ~TrackDecoder();

    int sampleRate() const;
    int channels() const;
    juce::int64 lengthFrames() const;

    // Sample-exact for LOSSLESS sources (PCM, FLAC): lands on the container's nearest earlier point,
    // then decodes up to `frame`. Lossy preroll is not handled. False when the target is past the
    // end, or the landing position cannot be placed exactly (no timestamp, or after the target).
    bool seek (juce::int64 frame);
    // Frames read; 0 at the end (and on every call after it).
    int read (float* const* channelData, int numFrames);
    bool failed() const;   // sticky: a conversion error ended the stream; read returns 0
    int bufferedFramesForTest() const;   // frames held in the internal buffer, for the memory-bound test

private:
    struct Impl;
    explicit TrackDecoder (std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl;
};
}
