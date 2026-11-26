// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Audio.h"
#include "TestAudio.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

using namespace a3t;

namespace
{
    // The whole stream, channel 0, read in odd-sized blocks.
    std::vector<float> readAll (TrackDecoder& d)
    {
        std::vector<float> all;
        std::vector<std::vector<float>> buf ((size_t) d.channels(), std::vector<float> (777));
        std::vector<float*> planes;
        for (auto& b : buf)
            planes.push_back (b.data());
        for (int n; (n = d.read (planes.data(), 777)) > 0;)
            all.insert (all.end(), buf[0].begin(), buf[0].begin() + n);
        return all;
    }

    // A two-channel WAV of the given sample bytes (interleaved, little-endian) in any WAVE format.
    juce::File writeRawWav (const juce::File& dir, const juce::String& name, int formatTag, int bits,
                            const std::vector<char>& data)
    {
        constexpr int channels = 2, rate = 44100;
        const int blockAlign = channels * bits / 8;
        std::vector<char> out;
        const auto put32 = [&out] (juce::uint32 v) { for (int i = 0; i < 4; ++i) out.push_back ((char) (v >> (8 * i))); };
        const auto put16 = [&out] (juce::uint16 v) { for (int i = 0; i < 2; ++i) out.push_back ((char) (v >> (8 * i))); };
        const auto putTag = [&out] (const char* t) { out.insert (out.end(), t, t + 4); };
        putTag ("RIFF"); put32 ((juce::uint32) (36 + data.size())); putTag ("WAVE");
        putTag ("fmt "); put32 (16); put16 ((juce::uint16) formatTag); put16 (channels);
        put32 (rate); put32 ((juce::uint32) (rate * blockAlign));
        put16 ((juce::uint16) blockAlign); put16 ((juce::uint16) bits);
        putTag ("data"); put32 ((juce::uint32) data.size());
        out.insert (out.end(), data.begin(), data.end());
        const auto file = dir.getChildFile (name);
        file.replaceWithData (out.data(), out.size());
        return file;
    }

    template <typename T>
    void putLittleEndian (std::vector<char>& out, T value, int bytes = (int) sizeof (T))
    {
        char raw[sizeof (T)];
        std::memcpy (raw, &value, sizeof (T));
        out.insert (out.end(), raw, raw + bytes);
    }

    // Decodes a two-channel file and checks every frame against the expected (left, right) pairs.
    void expectFrames (const juce::File& f, const std::vector<std::pair<float, float>>& expected)
    {
        auto d = TrackDecoder::open (f, 0);
        ASSERT_NE (d, nullptr);
        ASSERT_EQ (d->channels(), 2);
        std::vector<float> left (expected.size() + 4), right (expected.size() + 4);
        float* planes[] = { left.data(), right.data() };
        ASSERT_EQ (d->read (planes, (int) left.size()), (int) expected.size());
        for (size_t n = 0; n < expected.size(); ++n)
        {
            EXPECT_EQ (left[n], expected[n].first) << n;
            EXPECT_EQ (right[n], expected[n].second) << n;
        }
    }
}

// Every sample format libav's PCM decoders hand out, to planar float exactly as libswresample
// scales it (integer / 2^(bits-1), unsigned 8 bit around 128), on both channels.
TEST (Audio, DecoderConvertsEverySampleFormatExactly)
{
    TempDir t;
    {
        std::vector<char> data;
        std::vector<std::pair<float, float>> expected;
        for (const int v : { 0, 1, 127, 128, 200, 255 })
        {
            putLittleEndian (data, (juce::uint8) v);
            putLittleEndian (data, (juce::uint8) (255 - v));
            expected.emplace_back ((float) (v - 128) / 128.0f, (float) (127 - v) / 128.0f);
        }
        SCOPED_TRACE ("u8");
        expectFrames (writeRawWav (t.dir, "u8.wav", 1, 8, data), expected);
    }
    {
        std::vector<char> data;
        std::vector<std::pair<float, float>> expected;
        for (const int v : { -32768, -1, 0, 1, 12345, 32767 })
        {
            putLittleEndian (data, (juce::int16) v);
            putLittleEndian (data, (juce::int16) -(v + 1));
            expected.emplace_back ((float) v / 32768.0f, (float) -(v + 1) / 32768.0f);
        }
        SCOPED_TRACE ("s16");
        expectFrames (writeRawWav (t.dir, "s16.wav", 1, 16, data), expected);
    }
    {
        std::vector<char> data;
        std::vector<std::pair<float, float>> expected;
        for (const int v : { -8388608, -1, 0, 1, 1234567, 8388607 })
        {
            putLittleEndian (data, (juce::int32) v, 3);
            putLittleEndian (data, (juce::int32) -(v + 1), 3);
            expected.emplace_back ((float) v / 8388608.0f, (float) -(v + 1) / 8388608.0f);
        }
        SCOPED_TRACE ("s24");
        expectFrames (writeRawWav (t.dir, "s24.wav", 1, 24, data), expected);
    }
    {
        std::vector<char> data;
        std::vector<std::pair<float, float>> expected;
        for (const juce::int64 v : { (juce::int64) INT32_MIN, (juce::int64) -1, (juce::int64) 0, (juce::int64) 1,
                                     (juce::int64) 123456789, (juce::int64) INT32_MAX })
        {
            putLittleEndian (data, (juce::int32) v);
            putLittleEndian (data, (juce::int32) (-v - 1));
            expected.emplace_back ((float) (juce::int32) v * (1.0f / 2147483648.0f),
                                   (float) (juce::int32) (-v - 1) * (1.0f / 2147483648.0f));
        }
        SCOPED_TRACE ("s32");
        expectFrames (writeRawWav (t.dir, "s32.wav", 1, 32, data), expected);
    }
    {
        std::vector<char> data;
        std::vector<std::pair<float, float>> expected;
        for (const float v : { -1.0f, -0.25f, 0.0f, 0.1f, 0.999f, 1.5f })
        {
            putLittleEndian (data, v);
            putLittleEndian (data, -v);
            expected.emplace_back (v, -v);
        }
        SCOPED_TRACE ("f32");
        expectFrames (writeRawWav (t.dir, "f32.wav", 3, 32, data), expected);
    }
    {
        std::vector<char> data;
        std::vector<std::pair<float, float>> expected;
        for (const double v : { -1.0, -0.3, 0.0, 0.1, 0.123456789, 2.0 })
        {
            putLittleEndian (data, v);
            putLittleEndian (data, -v);
            expected.emplace_back ((float) v, (float) -v);
        }
        SCOPED_TRACE ("f64");
        expectFrames (writeRawWav (t.dir, "f64.wav", 3, 64, data), expected);
    }
}

TEST (Audio, ProbeReadsRateChannelsLengthDepth)
{
    TempDir t;
    const auto info = probeAudio (writeTestWav (t.dir, "a.wav", 44100, 2, 24, 10000, 440.0));
    ASSERT_TRUE (info.has_value());
    EXPECT_EQ (info->sampleRate, 44100);
    EXPECT_EQ (info->channels, 2);
    EXPECT_EQ (info->bitDepth, 24);
    EXPECT_EQ (info->lengthFrames, 10000);
    EXPECT_FALSE (info->codecName.isEmpty());
}

TEST (Audio, ProbeOfGarbageIsNullopt)
{
    TempDir t;
    const auto f = t.dir.getChildFile ("junk.wav");
    f.replaceWithText ("this is not audio at all, not even close");
    EXPECT_FALSE (probeAudio (f).has_value());
    EXPECT_FALSE (probeAudio (t.dir.getChildFile ("missing.wav")).has_value());
}

TEST (Audio, ProbeOfMonoAndOf96k)
{
    TempDir t;
    const auto mono = probeAudio (writeTestWav (t.dir, "m.wav", 48000, 1, 16, 4800, 100.0));
    ASSERT_TRUE (mono.has_value());
    EXPECT_EQ (mono->channels, 1);
    EXPECT_EQ (mono->bitDepth, 16);
    const auto hi = probeAudio (writeTestWav (t.dir, "h.wav", 96000, 2, 32, 9600, 100.0));
    ASSERT_TRUE (hi.has_value());
    EXPECT_EQ (hi->sampleRate, 96000);
    EXPECT_EQ (hi->bitDepth, 32);
    EXPECT_EQ (hi->lengthFrames, 9600);
}

TEST (Audio, ProbeOfASecondAudioTrackIsNulloptWhenThereIsNone)
{
    TempDir t;
    EXPECT_FALSE (probeAudio (writeTestWav (t.dir, "a.wav", 44100, 2, 16, 100, 440.0), 1).has_value());
}

TEST (Audio, DecoderReadsTheSineBack)
{
    TempDir t;
    auto d = TrackDecoder::open (writeTestWav (t.dir, "s.wav", 44100, 2, 24, 10000, 1000.0), 0);
    ASSERT_NE (d, nullptr);
    EXPECT_EQ (d->sampleRate(), 44100);
    EXPECT_EQ (d->channels(), 2);
    EXPECT_EQ (d->lengthFrames(), 10000);
    float left[100], right[100];
    float* planes[] = { left, right };
    ASSERT_EQ (d->read (planes, 100), 100);
    for (int n = 0; n < 100; ++n)
    {
        const auto expected = 0.5 * std::sin (2.0 * juce::MathConstants<double>::pi * 1000.0 * n / 44100.0);
        EXPECT_NEAR (left[n], expected, 1e-3) << n;
        EXPECT_NEAR (right[n], expected, 1e-3) << n;
    }
}

TEST (Audio, DecoderSeekIsSampleExact)
{
    TempDir t;
    const auto f = writeTestWav (t.dir, "s.wav", 44100, 2, 16, 10000, 1000.0);
    auto straight = TrackDecoder::open (f, 0);
    ASSERT_NE (straight, nullptr);
    const auto all = readAll (*straight);
    ASSERT_EQ (all.size(), 10000u);

    auto d = TrackDecoder::open (f, 0);
    ASSERT_NE (d, nullptr);
    float a[8], b[8];
    float* planes[] = { a, b };
    ASSERT_TRUE (d->seek (5000));
    ASSERT_EQ (d->read (planes, 8), 8);
    for (int n = 0; n < 8; ++n)
        EXPECT_EQ (a[n], all[(size_t) (5000 + n)]);
    ASSERT_TRUE (d->seek (0));
    ASSERT_EQ (d->read (planes, 8), 8);
    EXPECT_EQ (a[3], all[3]);
}

TEST (Audio, DecoderReadsToTheEndThenReturnsZero)
{
    TempDir t;
    auto d = TrackDecoder::open (writeTestWav (t.dir, "s.wav", 44100, 1, 16, 5000, 1000.0), 0);
    ASSERT_NE (d, nullptr);
    EXPECT_EQ (readAll (*d).size(), 5000u);
    float x[16];
    float* planes[] = { x };
    EXPECT_EQ (d->read (planes, 16), 0);
    EXPECT_EQ (d->read (planes, 16), 0);
}

TEST (Audio, OpenOfAMissingFileIsNull)
{
    TempDir t;
    EXPECT_EQ (TrackDecoder::open (t.dir.getChildFile ("nope.wav"), 0), nullptr);
    EXPECT_EQ (TrackDecoder::open (writeTestWav (t.dir, "a.wav", 44100, 1, 16, 10, 1.0), 3), nullptr);
}

TEST (Audio, BufferStaysBoundedOverAFullRead)
{
    TempDir t;
    const auto f = writeTestWav (t.dir, "long.wav", 44100, 2, 16, 44100 * 30, 300.0);
    auto d = TrackDecoder::open (f, 0);
    ASSERT_NE (d, nullptr);
    std::vector<std::vector<float>> buf (2, std::vector<float> (777));
    float* planes[] = { buf[0].data(), buf[1].data() };
    int peak = 0;
    juce::int64 total = 0;
    for (int n; (n = d->read (planes, 777)) > 0;)
    {
        total += n;
        peak = std::max (peak, d->bufferedFramesForTest());
    }
    EXPECT_EQ (total, 44100 * 30);
    EXPECT_LT (peak, 8192 + 4 * 777 + 8192);
    auto straight = TrackDecoder::open (f, 0);
    EXPECT_EQ (readAll (*straight).size(), (size_t) total);
}

TEST (Audio, CountFramesIsExactForEveryDepthAndLayout)
{
    TempDir t;
    for (int bits : { 16, 24, 32 })
        for (int ch : { 1, 2 })
        {
            const auto f = writeTestWav (t.dir, "c.wav", 44100, ch, bits, 12345, 440.0);
            const auto n = countFrames (f);
            ASSERT_TRUE (n.has_value());
            EXPECT_EQ (*n, 12345) << bits << "/" << ch;
        }
    const auto junk = t.dir.getChildFile ("junk.wav");
    junk.replaceWithText ("not audio");
    EXPECT_FALSE (countFrames (junk).has_value());
}

TEST (Audio, SeekPastTheEndFailsAndSeekToTheEndReadsZero)
{
    TempDir t;
    auto d = TrackDecoder::open (writeTestWav (t.dir, "s.wav", 44100, 1, 16, 5000, 100.0), 0);
    ASSERT_NE (d, nullptr);
    EXPECT_FALSE (d->seek (5001));
    float x[16];
    float* planes[] = { x };
    ASSERT_TRUE (d->seek (5000));
    EXPECT_EQ (d->read (planes, 16), 0);
}

TEST (Audio, ReadLargerThanTheFileReturnsTheWholeFile)
{
    TempDir t;
    auto d = TrackDecoder::open (writeTestWav (t.dir, "s.wav", 44100, 1, 16, 300, 100.0), 0);
    ASSERT_NE (d, nullptr);
    std::vector<float> big (10000);
    float* planes[] = { big.data() };
    EXPECT_EQ (d->read (planes, 10000), 300);
    EXPECT_EQ (d->read (planes, 10000), 0);
}

TEST (Audio, SeekIsExactIn24BitOnBothChannels)
{
    TempDir t;
    const auto f = writeTestWav (t.dir, "s.wav", 48000, 2, 24, 20000, 777.0);
    auto straight = TrackDecoder::open (f, 0);
    std::vector<std::vector<float>> ref (2, std::vector<float> (20000));
    float* refPlanes[] = { ref[0].data(), ref[1].data() };
    ASSERT_EQ (straight->read (refPlanes, 20000), 20000);

    auto d = TrackDecoder::open (f, 0);
    float a[16], b[16];
    float* planes[] = { a, b };
    for (juce::int64 at : { 7777, 1, 19990 })
    {
        ASSERT_TRUE (d->seek (at));
        ASSERT_EQ (d->read (planes, 10), 10);
        for (int n = 0; n < 10; ++n)
        {
            EXPECT_EQ (a[n], ref[0][(size_t) (at + n)]);
            EXPECT_EQ (b[n], ref[1][(size_t) (at + n)]);
        }
    }
}
