// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Built as its own executable, a3t-read-check, linked against a3t-read only: if the reader needed
// anything from the writer side (or from libswresample), this would not link.
#include "a3t/Audio.h"
#include "a3t/Reader.h"
#include "TestAudio.h"

#include <gtest/gtest.h>

using namespace a3t;

TEST (ReadTarget, ReaderLinksWithoutTheWriter)
{
    const juce::File missing ("/nonexistent/a3t-read-check.a3mkv");
    EXPECT_EQ (openTrack (missing).status, Status::none);
    EXPECT_EQ (openTrackWithSidecar (missing).status, Status::none);
    EXPECT_EQ (TrackDecoder::open (missing, 1), nullptr);
}

TEST (ReadTarget, DecoderReadsAWavWithoutTheWriter)
{
    TempDir t;
    auto d = TrackDecoder::open (writeTestWav (t.dir, "s.wav", 44100, 2, 16, 1000, 440.0), 0);
    ASSERT_NE (d, nullptr);
    std::vector<float> left (1000), right (1000);
    float* planes[] = { left.data(), right.data() };
    EXPECT_EQ (d->read (planes, 1000), 1000);
    EXPECT_FALSE (d->failed());
}
