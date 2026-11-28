// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Internal: one audio track of the file being written, as a stream of packets — either the
// input's own packets, copied, its audio encoded to FLAC, or generated silence encoded to FLAC.
#pragma once
#include "AvPtr.h"

#include <memory>

extern "C"
{
#include <libswresample/swresample.h>
}

// Writer side only: the reader (a3t-read) does not link libswresample.
namespace a3t::av
{
struct SwrFree { void operator() (SwrContext* s) const { swr_free (&s); } };
using Swr = std::unique_ptr<SwrContext, SwrFree>;
}

namespace a3t
{
class TrackSource
{
public:
    virtual ~TrackSource() = default;
    virtual const AVCodecParameters& parameters() const = 0;
    virtual AVRational timeBase() const = 0;
    // The next packet, timestamps from 0 in timeBase(); false at the end or on an error (failed()).
    virtual bool next (AVPacket&) = 0;
    bool failed() const { return broken; }

protected:
    bool broken = false;
};

// The audioTrack-th audio stream's packets, unchanged; nullptr if the file cannot be read.
std::unique_ptr<TrackSource> copyPackets (const juce::File&, int audioTrack = 0);

// The first audio stream decoded, converted to `sampleRate` and `bitDepth` (16 or 24) and encoded
// to FLAC, exactly `frames` long (cut or padded with silence); nullptr if it cannot be set up.
std::unique_ptr<TrackSource> encodeFlac (const juce::File&, int sampleRate, int bitDepth, juce::int64 frames);

// Digital silence, `channels` wide and exactly `frames` long, encoded to FLAC at `sampleRate` and `bitDepth` (16 or 24):
// track 0 of a file without an original. nullptr if it cannot be set up.
std::unique_ptr<TrackSource> silentFlac (int sampleRate, int bitDepth, int channels, juce::int64 frames);

// Matroska stamps packets in whole milliseconds; a FLAC frame that starts between two of them gets a
// rounded timestamp and a seek lands a few samples off. A block of this size always starts on one.
int millisecondBlockSize (int sampleRate);

// The first audio stream is FLAC whose fixed block size starts every frame on a whole millisecond.
bool hasMillisecondFlacBlocks (const juce::File&);

// Frames a packet copy into Matroska would add at the start: the decoder skips them in the source
// (an MP3's LAME delay, as skip-samples side data), but Matroska carries only what initial_padding
// says (its CodecDelay). 0 when nothing is lost or the file cannot be read.
juce::int64 startTrimLostByCopy (const juce::File&);
}
