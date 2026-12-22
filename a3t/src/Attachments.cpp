// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Attachments.h"

#include "AvPtr.h"
#include "a3t/Limits.h"

#include <cmath>
#include <cstring>

namespace a3t
{
namespace
{
    constexpr size_t waveformHeaderBytes = 16, sectionsHeaderBytes = 32;
    constexpr int valuesPerFrame = 2 * sectionStems;   // rms[4], then onsets[4]

    // Little-endian, byte by byte, so the layout does not depend on the host.
    class Out
    {
    public:
        void bytes (const void* data, size_t size) { block.append (data, size); }
        void u16 (juce::uint32 v) { unsigned char b[] = { (unsigned char) v, (unsigned char) (v >> 8) }; bytes (b, 2); }
        void u32 (juce::uint32 v)
        {
            unsigned char b[4];
            for (int i = 0; i < 4; ++i)
                b[i] = (unsigned char) (v >> (8 * i));
            bytes (b, 4);
        }
        void u64 (juce::uint64 v)
        {
            unsigned char b[8];
            for (int i = 0; i < 8; ++i)
                b[i] = (unsigned char) (v >> (8 * i));
            bytes (b, 8);
        }
        void f32 (float f) { juce::uint32 v; std::memcpy (&v, &f, 4); u32 (v); }
        void f64 (double d) { juce::uint64 v; std::memcpy (&v, &d, 8); u64 (v); }
        juce::MemoryBlock block;
    };

    class In
    {
    public:
        explicit In (const juce::MemoryBlock& b) : data (static_cast<const unsigned char*> (b.getData())), size (b.getSize()) {}

        size_t remaining() const { return size - at; }
        bool tag (const char* fourCC)
        {
            if (remaining() < 4 || std::memcmp (data + at, fourCC, 4) != 0)
                return false;
            at += 4;
            return true;
        }
        juce::uint64 unsignedOf (int count)
        {
            juce::uint64 v = 0;
            for (int i = count - 1; i >= 0; --i)
                v = (v << 8) | data[at + (size_t) i];
            at += (size_t) count;
            return v;
        }
        juce::uint32 u16() { return (juce::uint32) unsignedOf (2); }
        juce::uint32 u32() { return (juce::uint32) unsignedOf (4); }
        float f32() { const auto v = u32(); float f; std::memcpy (&f, &v, 4); return f; }
        double f64() { const auto v = unsignedOf (8); double d; std::memcpy (&d, &v, 8); return d; }
        const unsigned char* here() const { return data + at; }

    private:
        const unsigned char* data;
        size_t size, at = 0;
    };

    int audioTracksOf (const AVFormatContext& format)
    {
        int count = 0;
        while (av::audioStreamIndex (format, count) >= 0)
            ++count;
        return count;
    }

    bool allFiniteAndNonNegative (const std::vector<float>& values)
    {
        for (const auto v : values)
            if (! std::isfinite (v) || v < 0.0f)
                return false;
        return true;
    }

    double fileSeconds (juce::int64 frames, int rate)
    {
        return rate > 0 ? (double) frames / rate : 0.0;
    }
}

int Waveform::columns() const
{
    return tracks > 0 ? (int) (peaks.size() / (2 * (size_t) tracks)) : 0;
}

bool operator== (const Waveform& a, const Waveform& b)
{
    return a.tracks == b.tracks && a.columnsPerSecond == b.columnsPerSecond && a.peaks == b.peaks;
}

bool operator== (const SectionFeatures& a, const SectionFeatures& b)
{
    return a.startSeconds == b.startSeconds && a.hopSeconds == b.hopSeconds && a.rms == b.rms && a.onsets == b.onsets;
}

juce::String waveformShape (const Waveform& w)
{
    if (w.tracks < 1 || w.tracks > maxAudioTracks)
        return "waveform.bin covers " + juce::String (w.tracks) + " tracks, not 1 to " + juce::String (maxAudioTracks);
    if (w.columnsPerSecond < 1 || w.columnsPerSecond > maxColumnsPerSecond)
        return "waveform.bin has " + juce::String (w.columnsPerSecond) + " columns per second, not 1 to "
               + juce::String (maxColumnsPerSecond);
    if (w.peaks.size() % (2 * (size_t) w.tracks) != 0)
        return "waveform.bin's peaks are not a min/max pair per column of every track";
    if (w.peaks.size() / (2 * (size_t) w.tracks) > 0xffffffffu)
        return "waveform.bin has too many columns";
    return {};
}

juce::String sectionFeaturesShape (const SectionFeatures& f)
{
    if (f.rms.size() != f.onsets.size() || f.rms.size() % sectionStems != 0)
        return "sections.bin needs rms and onsets of the four stems for every frame";
    if (f.frames() > maxSectionFrames)
        return "sections.bin has " + juce::String (f.frames()) + " frames; the cap is " + juce::String (maxSectionFrames);
    if (! std::isfinite (f.startSeconds) || ! std::isfinite (f.hopSeconds) || f.hopSeconds <= 0.0)
        return "sections.bin needs a finite start and a positive hop";
    if (! allFiniteAndNonNegative (f.rms) || ! allFiniteAndNonNegative (f.onsets))
        return "sections.bin holds a negative or non-finite value";
    return {};
}

// Layout: README, "waveform.bin".
juce::MemoryBlock encodeWaveform (const Waveform& w)
{
    Out out;
    out.bytes ("A3WF", 4);
    out.u16 ((juce::uint32) waveformVersion);
    out.u16 ((juce::uint32) w.tracks);
    out.u32 ((juce::uint32) w.columnsPerSecond);
    out.u32 ((juce::uint32) w.columns());
    out.bytes (w.peaks.data(), w.peaks.size());
    return out.block;
}

std::optional<Waveform> decodeWaveform (const juce::MemoryBlock& bytes)
{
    In in (bytes);
    if (bytes.getSize() < waveformHeaderBytes || ! in.tag ("A3WF") || in.u16() != (juce::uint32) waveformVersion)
        return std::nullopt;
    Waveform w;
    w.tracks = (int) in.u16();
    const auto cps = in.u32();
    const auto columns = (juce::uint64) in.u32();
    if (cps > (juce::uint32) maxColumnsPerSecond || w.tracks < 1)
        return std::nullopt;
    w.columnsPerSecond = (int) cps;
    if ((juce::uint64) in.remaining() != columns * 2 * (juce::uint64) w.tracks)
        return std::nullopt;
    const auto* peaks = reinterpret_cast<const int8_t*> (in.here());
    w.peaks.assign (peaks, peaks + in.remaining());
    return waveformShape (w).isEmpty() ? std::optional<Waveform> (std::move (w)) : std::nullopt;
}

// Layout: README, "sections.bin".
juce::MemoryBlock encodeSectionFeatures (const SectionFeatures& f)
{
    Out out;
    out.bytes ("A3SF", 4);
    out.u16 ((juce::uint32) sectionsVersion);
    out.u16 ((juce::uint32) sectionStems);
    out.u32 ((juce::uint32) f.frames());
    out.u32 (0);   // reserved
    out.f64 (f.startSeconds);
    out.f64 (f.hopSeconds);
    for (int i = 0; i < f.frames(); ++i)
    {
        for (int s = 0; s < sectionStems; ++s)
            out.f32 (f.rms[(size_t) (i * sectionStems + s)]);
        for (int s = 0; s < sectionStems; ++s)
            out.f32 (f.onsets[(size_t) (i * sectionStems + s)]);
    }
    return out.block;
}

std::optional<SectionFeatures> decodeSectionFeatures (const juce::MemoryBlock& bytes)
{
    In in (bytes);
    if (bytes.getSize() < sectionsHeaderBytes || ! in.tag ("A3SF") || in.u16() != (juce::uint32) sectionsVersion
        || in.u16() != (juce::uint32) sectionStems)
        return std::nullopt;
    const auto frames = (juce::uint64) in.u32();
    in.u32();   // reserved
    if (frames > (juce::uint64) maxSectionFrames || (juce::uint64) in.remaining() != 16 + frames * valuesPerFrame * 4)
        return std::nullopt;
    SectionFeatures f;
    f.startSeconds = in.f64();
    f.hopSeconds = in.f64();
    for (juce::uint64 i = 0; i < frames; ++i)
    {
        for (int s = 0; s < sectionStems; ++s)
            f.rms.push_back (in.f32());
        for (int s = 0; s < sectionStems; ++s)
            f.onsets.push_back (in.f32());
    }
    return sectionFeaturesShape (f).isEmpty() ? std::optional<SectionFeatures> (std::move (f)) : std::nullopt;
}

juce::String checkWaveform (const Waveform& w, int audioTracks, juce::int64 frames, int rate)
{
    if (const auto error = waveformShape (w); error.isNotEmpty())
        return error;
    if (w.tracks != audioTracks)
        return "waveform.bin covers " + juce::String (w.tracks) + " tracks; the file has " + juce::String (audioTracks);
    const auto expected = fileSeconds (frames, rate) * w.columnsPerSecond;
    if (std::abs ((double) w.columns() - expected) > 1.0)
        return "waveform.bin has " + juce::String (w.columns()) + " columns; the file's length makes "
               + juce::String (expected, 2) + " at " + juce::String (w.columnsPerSecond) + " per second";
    return {};
}

juce::String checkSectionFeatures (const SectionFeatures& f, juce::int64 frames, int rate)
{
    if (const auto error = sectionFeaturesShape (f); error.isNotEmpty())
        return error;
    if (f.frames() == 0)
        return {};
    const auto lastStart = f.startSeconds + (f.frames() - 1) * f.hopSeconds;
    if (lastStart > fileSeconds (frames, rate))
        return "sections.bin's last frame starts at " + juce::String (lastStart, 3) + " s, after the file's end at "
               + juce::String (fileSeconds (frames, rate), 3) + " s";
    return {};
}

std::optional<Waveform> readWaveform (const juce::File& file)
{
    try
    {
        const auto format = av::openFormat (file, nullptr, av::Input::a3mkv);
        if (format == nullptr)
            return std::nullopt;
        const auto bytes = av::attachment (*format, waveformAttachment);
        auto waveform = bytes ? decodeWaveform (*bytes) : std::nullopt;
        if (waveform && waveform->tracks != audioTracksOf (*format))
            return std::nullopt;
        return waveform;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::optional<SectionFeatures> readSectionFeatures (const juce::File& file)
{
    try
    {
        const auto format = av::openFormat (file, nullptr, av::Input::a3mkv);
        if (format == nullptr)
            return std::nullopt;
        const auto bytes = av::attachment (*format, sectionsAttachment);
        return bytes ? decodeSectionFeatures (*bytes) : std::nullopt;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::optional<juce::String> decodeLevels (const juce::MemoryBlock& bytes)
{
    if ((juce::int64) bytes.getSize() > maxLevelsBytes
        || ! juce::CharPointer_UTF8::isValidString (static_cast<const char*> (bytes.getData()), (int) bytes.getSize()))
        return std::nullopt;
    auto text = juce::String::fromUTF8 (static_cast<const char*> (bytes.getData()), (int) bytes.getSize());
    if (levelsShapeProblem (text).isNotEmpty())
        return std::nullopt;
    juce::var parsed;
    if (juce::JSON::parse (text, parsed).failed() || parsed.getDynamicObject() == nullptr)
        return std::nullopt;
    return text;
}

std::optional<juce::String> readLevels (const juce::File& file)
{
    try
    {
        const auto format = av::openFormat (file, nullptr, av::Input::a3mkv);
        if (format == nullptr)
            return std::nullopt;
        const auto bytes = av::attachment (*format, levelsAttachment);
        return bytes ? decodeLevels (*bytes) : std::nullopt;
    }
    catch (...)
    {
        return std::nullopt;
    }
}
}
