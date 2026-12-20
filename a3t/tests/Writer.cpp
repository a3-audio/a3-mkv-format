// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Audio.h"
#include "a3t/Json.h"
#include "a3t/Reader.h"
#include "a3t/Writer.h"
#include "AvPtr.h"
#include "WriterTesting.h"
#include "TestAudio.h"
#include "TestMkv.h"

#include <gtest/gtest.h>

#include <sys/stat.h>
#include <unistd.h>

using namespace a3t;

namespace
{
    constexpr std::array<double, numStems> stemFrequencies { 220.0, 330.0, 550.0, 770.0 };

    // Five WAVs of equal length; the stems are sines at different pitches so a swap would show.
    WriteRequest requestFor (const TempDir& t, int rate, int bits, juce::int64 frames, int originalChannels = 2,
                             const juce::String& outputName = "out.a3mkv")
    {
        WriteRequest r;
        r.original = writeTestWav (t.dir, "original.wav", rate, originalChannels, bits, frames, 440.0);
        r.stems.resize (numStems);
        for (int s = 0; s < numStems; ++s)
            r.stems[(size_t) s] = writeTestWav (t.dir, "stem" + juce::String (s) + ".wav", rate, 2, bits, frames,
                                                stemFrequencies[(size_t) s]);
        r.data.track.title = "Test Title";
        r.output = t.dir.getChildFile (outputName);
        return r;
    }

    // The 330 Hz test sine into an interleaved S32 or S16, or a planar float, stereo frame.
    void fillSine (AVFrame& frame, juce::int64 position)
    {
        for (int i = 0; i < frame.nb_samples; ++i)
        {
            const auto phase = 2.0 * juce::MathConstants<double>::pi * 330.0 * (double) (position + i) / frame.sample_rate;
            const auto value = 0.5 * std::sin (phase);
            if (frame.format == AV_SAMPLE_FMT_S32)
            {
                auto* samples = reinterpret_cast<int32_t*> (frame.data[0]);
                samples[2 * i] = samples[2 * i + 1] = (int32_t) std::lround (value * 8388607.0) * 256;
                continue;
            }
            if (frame.format == AV_SAMPLE_FMT_S16)
            {
                auto* samples = reinterpret_cast<int16_t*> (frame.data[0]);
                samples[2 * i] = samples[2 * i + 1] = (int16_t) std::lround (value * 32767.0);
                continue;
            }
            for (int c = 0; c < 2; ++c)
                reinterpret_cast<float*> (frame.data[c])[i] = (float) value;
        }
    }

    // A stereo sine encoded straight through libav with an opened encoder into `muxer`'s format.
    juce::File encodeSine (const juce::File& file, const char* muxer, AVCodecContext& encoder, juce::int64 frames)
    {
        const auto path = file.getFullPathName().toStdString();
        AVFormatContext* out = nullptr;
        if (avformat_alloc_output_context2 (&out, nullptr, muxer, path.c_str()) < 0)
            return {};
        auto* stream = avformat_new_stream (out, nullptr);
        avcodec_parameters_from_context (stream->codecpar, &encoder);
        stream->time_base = encoder.time_base;
        if (avio_open (&out->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 || avformat_write_header (out, nullptr) < 0)
        {
            avio_closep (&out->pb);
            avformat_free_context (out);
            return {};
        }

        av::Frame frame { av_frame_alloc() };
        av::Packet packet { av_packet_alloc() };
        const auto drain = [&]
        {
            while (avcodec_receive_packet (&encoder, packet.get()) >= 0)
            {
                av_packet_rescale_ts (packet.get(), encoder.time_base, stream->time_base);
                av_interleaved_write_frame (out, packet.get());
            }
        };
        const auto blockSize = encoder.frame_size;
        for (juce::int64 position = 0; position < frames; position += blockSize)
        {
            av_frame_unref (frame.get());
            frame->nb_samples = (int) std::min<juce::int64> (blockSize, frames - position);
            frame->format = encoder.sample_fmt;
            frame->sample_rate = encoder.sample_rate;
            frame->pts = position;
            av_channel_layout_copy (&frame->ch_layout, &encoder.ch_layout);
            av_frame_get_buffer (frame.get(), 0);
            fillSine (*frame, position);
            avcodec_send_frame (&encoder, frame.get());
            drain();
        }
        avcodec_send_frame (&encoder, nullptr);
        drain();
        av_write_trailer (out);
        avio_closep (&out->pb);
        avformat_free_context (out);
        return file;
    }

    // A stereo 24-bit FLAC at compression level 0, which the writer's encoder (default level) never
    // produces: packets equal to these were copied, not re-encoded.
    juce::File writeTestFlac (const juce::File& dir, const juce::String& name, int rate, juce::int64 frames,
                              int blockSize)
    {
        const auto* codec = avcodec_find_encoder (AV_CODEC_ID_FLAC);
        av::Codec encoder { avcodec_alloc_context3 (codec) };
        encoder->sample_fmt = AV_SAMPLE_FMT_S32;
        encoder->bits_per_raw_sample = 24;
        encoder->sample_rate = rate;
        encoder->time_base = { 1, rate };
        encoder->frame_size = blockSize;
        encoder->compression_level = 0;
        av_channel_layout_default (&encoder->ch_layout, 2);
        if (avcodec_open2 (encoder.get(), codec, nullptr) < 0)
            return {};
        return encodeSine (dir.getChildFile (name), "flac", *encoder, frames);
    }

    // A stereo MP3 through libmp3lame, whose muxer writes the LAME header with the encoder delay and
    // padding (gapless); an invalid File when no such encoder is built in.
    juce::File writeTestMp3 (const juce::File& dir, const juce::String& name, int rate, juce::int64 frames)
    {
        const auto* codec = avcodec_find_encoder_by_name ("libmp3lame");
        if (codec == nullptr)
            return {};
        av::Codec encoder { avcodec_alloc_context3 (codec) };
        encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
        encoder->sample_rate = rate;
        encoder->time_base = { 1, rate };
        encoder->bit_rate = 192000;
        av_channel_layout_default (&encoder->ch_layout, 2);
        if (avcodec_open2 (encoder.get(), codec, nullptr) < 0)
            return {};
        return encodeSine (dir.getChildFile (name), "mp3", *encoder, frames);
    }
}

TEST (Writer, WritesFiveAudioTracksInOrder)
{
    TempDir t;
    const auto r = requestFor (t, 44100, 24, 10000);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    const auto audio = audioStreamsOf (r.output);
    ASSERT_EQ (audio.size(), 5u);
    const char* names[] = { "Original", "Stem 1", "Stem 2", "Stem 3", "Stem 4" };
    for (size_t i = 0; i < 5; ++i)
    {
        EXPECT_EQ (audio[i].title, names[i]);
        EXPECT_EQ (audio[i].isDefault, i == 0) << i;
    }
}

TEST (Writer, StemsAreFlacAndOriginalIsCopied)
{
    TempDir t;
    const auto r = requestFor (t, 44100, 24, 10000);
    ASSERT_TRUE (writeTrack (r).ok);
    const auto audio = audioStreamsOf (r.output);
    ASSERT_EQ (audio.size(), 5u);
    EXPECT_EQ (audio[0].codec, probeAudio (r.original)->codecName.toStdString());
    EXPECT_EQ (audio[0].codec, "pcm_s24le");
    for (size_t i = 1; i < 5; ++i)
        EXPECT_EQ (audio[i].codec, "flac") << i;
    EXPECT_EQ (decodeAll (r.output, 0), decodeAll (r.original, 0));
}

TEST (Writer, AudioSurvivesBitExactInKeepMode)
{
    for (const int bits : { 16, 24 })
    {
        TempDir t;
        const auto r = requestFor (t, 44100, bits, 10000);
        ASSERT_TRUE (writeTrack (r).ok) << bits;
        for (int s = 0; s < numStems; ++s)
        {
            const auto written = decodeAll (r.output, s + 1);
            ASSERT_EQ (written.size(), 2u);
            EXPECT_EQ (written, decodeAll (r.stems[(size_t) s], 0)) << bits << " stem " << s;
            EXPECT_EQ (probeAudio (r.output, s + 1)->bitDepth, bits) << s;
        }
    }
}

TEST (Writer, ConvertGivesFlac44k24ForAll)
{
    TempDir t;
    auto r = requestFor (t, 48000, 16, 24000);
    r.convert = ConvertTarget::flac44k24();
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    const auto audio = audioStreamsOf (r.output);
    ASSERT_EQ (audio.size(), 5u);
    for (int i = 0; i < 5; ++i)
    {
        const auto info = probeAudio (r.output, i);
        ASSERT_TRUE (info.has_value());
        EXPECT_EQ (info->sampleRate, 44100) << i;
        EXPECT_EQ (info->bitDepth, 24) << i;
        EXPECT_EQ (info->codecName, "flac") << i;
        EXPECT_EQ (countFrames (r.output, i), juce::int64 (22050)) << i;
    }
}

TEST (Writer, UnequalLengthsAreRefusedAndNothingIsWritten)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.stems[2] = writeTestWav (t.dir, "long.wav", 44100, 2, 16, 10007, 550.0);
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("10000")) << result.error;
    EXPECT_TRUE (result.error.contains ("10007")) << result.error;
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Writer, DifferentRatesAreRefusedWhenKeeping)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.stems[1] = writeTestWav (t.dir, "fast.wav", 48000, 2, 16, 10000, 330.0);
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("48000")) << result.error;
    EXPECT_FALSE (r.output.exists());
}

TEST (Writer, AFailingVerifyLeavesTheOldFileUntouched)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.output.replaceWithText ("the old file");
    const auto before = bytesOf (r.output);
    r.stems[3] = t.dir.getChildFile ("missing.wav");
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_FALSE (result.error.isEmpty());
    EXPECT_EQ (bytesOf (r.output), before);
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

// "<output>.tmp" may be the user's own file: the writer never touches it.
TEST (Writer, AnOwnTmpBesideTheOutputIsUntouched)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000, 2, "song");
    const auto own = t.dir.getChildFile ("song.tmp");
    own.replaceWithText ("the user's own file");
    ASSERT_TRUE (writeTrack (r).ok);
    EXPECT_EQ (own.loadFileAsString(), "the user's own file");
    EXPECT_TRUE (noTemporaryIn (t.dir));

    r.stems[1] = t.dir.getChildFile ("missing.wav");
    EXPECT_FALSE (writeTrack (r).ok);
    EXPECT_EQ (own.loadFileAsString(), "the user's own file");
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Writer, AFailureAtTheFirstStepLeavesNoTemporary)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.original = t.dir.getChildFile ("missing.wav");
    EXPECT_FALSE (writeTrack (r).ok);
    EXPECT_TRUE (noTemporaryIn (t.dir));
    EXPECT_FALSE (r.output.exists());
}

// The file is complete and verified, and the last step still fails: the temporary file goes too.
TEST (Writer, AFailedRenameRemovesTheTmp)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.output = t.dir.getChildFile ("taken");
    ASSERT_TRUE (r.output.createDirectory());
    ASSERT_TRUE (r.output.getChildFile ("inside").replaceWithText ("a directory that is not empty"));
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("rename")) << result.error;
    EXPECT_TRUE (r.output.getChildFile ("inside").existsAsFile());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Writer, A3tJsonIsAnAttachmentAndParses)
{
    TempDir t;
    auto r = requestFor (t, 44100, 24, 10000);
    r.data.track.artist = "Someone";
    r.data.revision = 3;
    r.data.cues = { hotCue (0, 0.1, "drop") };
    ASSERT_TRUE (r.data.uuid.isEmpty());
    ASSERT_TRUE (writeTrack (r).ok);

    const auto streams = streamsOf (r.output);
    const auto* json = attachmentNamed (streams, "a3t.json");
    ASSERT_NE (json, nullptr);
    EXPECT_EQ (json->type, AVMEDIA_TYPE_ATTACHMENT);
    EXPECT_EQ (json->mimetype, "application/json");
    const auto loaded = parse (juce::String::fromUTF8 (json->bytes.data(), (int) json->bytes.size()));
    ASSERT_EQ (loaded.status, Status::ok);

    const auto& audio = loaded.data.track.audio;
    EXPECT_EQ (loaded.data.uuid.length(), 36);
    EXPECT_EQ (audio.sampleRate, 44100);
    EXPECT_EQ (audio.bitDepth, 24);
    EXPECT_EQ (audio.channels, 2);
    EXPECT_EQ (audio.codec, "pcm_s24le");
    EXPECT_NEAR (audio.lengthSeconds, 10000.0 / 44100.0, 1e-9);

    auto expected = r.data;
    expected.uuid = loaded.data.uuid;
    EXPECT_EQ (audio.source, "original.wav");
    expected.track.audio = audio;
    EXPECT_TRUE (loaded.data == expected);
}

TEST (Writer, AGivenUuidIsKept)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.data.uuid = "01234567-89ab-cdef-0123-456789abcdef";
    ASSERT_TRUE (writeTrack (r).ok);
    const auto streams = streamsOf (r.output);
    const auto* json = attachmentNamed (streams, "a3t.json");
    ASSERT_NE (json, nullptr);
    EXPECT_EQ (parse (juce::String::fromUTF8 (json->bytes.data(), (int) json->bytes.size())).data.uuid,
               r.data.uuid);
}

TEST (Writer, TagsAndChaptersAreWritten)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.data.cues = { hotCue (0, 0.05, "in"), hotCue (1, 0.1, "drop") };
    ASSERT_TRUE (writeTrack (r).ok);
    const auto format = av::openFormat (r.output);
    ASSERT_NE (format, nullptr);
    EXPECT_EQ (metadata (format->metadata, "TITLE"), "Test Title");
    ASSERT_EQ (format->nb_chapters, 2u);
    EXPECT_EQ (metadata (format->chapters[0]->metadata, "title"), "A: in");
    EXPECT_EQ (metadata (format->chapters[1]->metadata, "title"), "B: drop");
    EXPECT_NEAR (format->chapters[0]->start * av_q2d (format->chapters[0]->time_base), 0.05, 1e-6);
}

TEST (Writer, ChaptersStayInsideTheTrack)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);   // 0.2268 s
    r.data.cues = { hotCue (0, 0.05, "in"), hotCue (1, 5.0, "past the end"), hotCue (20, 0.2265, "odd slot") };
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    const auto format = av::openFormat (r.output);
    ASSERT_NE (format, nullptr);
    ASSERT_EQ (format->nb_chapters, 2u);
    EXPECT_EQ (metadata (format->chapters[1]->metadata, "title"), "odd slot");
    for (unsigned i = 0; i < format->nb_chapters; ++i)
        EXPECT_LE (format->chapters[i]->end * av_q2d (format->chapters[i]->time_base), 10000.0 / 44100.0 + 1e-9);
}

TEST (Writer, MonoOriginalAnd96kAreAccepted)
{
    TempDir t;
    const auto r = requestFor (t, 96000, 24, 20000, 1);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    const auto original = probeAudio (r.output, 0);
    ASSERT_TRUE (original.has_value());
    EXPECT_EQ (original->channels, 1);
    EXPECT_EQ (original->sampleRate, 96000);
    for (int i = 1; i < 5; ++i)
        EXPECT_EQ (probeAudio (r.output, i)->sampleRate, 96000) << i;
    EXPECT_EQ (decodeAll (r.output, 0), decodeAll (r.original, 0));
}

TEST (Writer, OddOutputNamesWork)
{
    TempDir t;
    const auto r = requestFor (t, 44100, 16, 10000, 2, juce::String::fromUTF8 ("a b.c.d \xc3\xa9"));
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_TRUE (r.output.existsAsFile());
    EXPECT_EQ (audioStreamsOf (r.output).size(), 5u);
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

TEST (Writer, CoverIsAnAttachment)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.cover = t.dir.getChildFile ("folder art.png");
    r.cover.replaceWithData (tinyPng, sizeof (tinyPng));
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    const auto streams = streamsOf (r.output);
    const auto* cover = attachmentNamed (streams, "cover.png");
    ASSERT_NE (cover, nullptr);
    EXPECT_EQ (cover->mimetype, "image/png");
    EXPECT_EQ (cover->bytes, std::string ((const char*) tinyPng, sizeof (tinyPng)));
    EXPECT_EQ (audioStreamsOf (r.output).size(), 5u);
}

TEST (Writer, ACoverThatIsNoImageIsRefused)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.cover = t.dir.getChildFile ("cover.jpg");
    r.cover.replaceWithText ("not a picture");
    EXPECT_FALSE (writeTrack (r).ok);
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

// Stems are what StemDeck seeks in; FLAC in Matroska must land on the exact sample.
TEST (Writer, FlacStemsSeekSampleExactly)
{
    TempDir t;
    const auto r = requestFor (t, 44100, 24, 30000);
    ASSERT_TRUE (writeTrack (r).ok);
    // 3968 is one frame before a block that starts at exactly 90 ms; 29990 lies past Matroska's
    // millisecond-rounded duration (29988 frames) but inside the audio.
    expectSampleExactSeeks (r.output, 1, 30000, { 1, 3968, 3969, 7777, 29990, 30000 });
}

TEST (Writer, AFlacStemWithMillisecondBlocksIsCopied)
{
    for (const bool convert : { false, true })
    {
        TempDir t;
        auto r = requestFor (t, 44100, 24, 20000);
        r.stems[0] = writeTestFlac (t.dir, "stem.flac", 44100, 20000, 3969);   // 90 ms blocks
        if (convert)
            r.convert = ConvertTarget::flac44k24();
        const auto result = writeTrack (r);
        ASSERT_TRUE (result.ok) << result.error;
        EXPECT_EQ (packetsOf (r.output, 1, 5), packetsOf (r.stems[0], 0, 5)) << convert;
        EXPECT_EQ (decodeAll (r.output, 1), decodeAll (r.stems[0], 0)) << convert;
    }
}

// Blocks that start between two milliseconds would make the stem unseekable to the sample: re-encoded, losslessly.
TEST (Writer, AFlacStemWithOtherBlocksIsReEncoded)
{
    TempDir t;
    auto r = requestFor (t, 44100, 24, 20000);
    r.stems[0] = writeTestFlac (t.dir, "stem.flac", 44100, 20000, 4096);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_NE (packetsOf (r.output, 1, 5), packetsOf (r.stems[0], 0, 5));
    EXPECT_EQ (decodeAll (r.output, 1), decodeAll (r.stems[0], 0));
}

// The encoder delay and padding of a gapless MP3 cannot be copied into Matroska: the copied original
// would be longer than the stems. Refused, with advice to convert; conversion trims it and works.
TEST (Writer, AGaplessMp3OriginalIsRefusedWhenKeeping)
{
    TempDir t;
    const auto mp3 = writeTestMp3 (t.dir, "original.mp3", 44100, 88200);
    if (mp3 == juce::File())
        GTEST_SKIP() << "no libmp3lame encoder in this FFmpeg build";
    const auto frames = countFrames (mp3);
    ASSERT_TRUE (frames.has_value());
    auto r = requestFor (t, 44100, 16, *frames);
    r.original = mp3;
    r.output.replaceWithText ("the old file");
    const auto before = bytesOf (r.output);

    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("conversion")) << result.error;
    EXPECT_TRUE (result.error.contains ("mp3")) << result.error;
    EXPECT_EQ (bytesOf (r.output), before);
    EXPECT_TRUE (noTemporaryIn (t.dir));

    r.convert = ConvertTarget::flac44k24();
    const auto converted = writeTrack (r);
    ASSERT_TRUE (converted.ok) << converted.error;
    EXPECT_EQ (countFrames (r.output, 0), frames);
}

// The same file with the up-front check off: a complete temporary file reaches the verification, is
// rejected there with the same advice, and is removed; the old target keeps its bytes.
TEST (Writer, VerificationRejectsACompleteFileAndGivesTheSameAdvice)
{
    TempDir t;
    const auto mp3 = writeTestMp3 (t.dir, "original.mp3", 44100, 88200);
    if (mp3 == juce::File())
        GTEST_SKIP() << "no libmp3lame encoder in this FFmpeg build";
    auto r = requestFor (t, 44100, 16, countFrames (mp3).value_or (0));
    r.original = mp3;
    r.output.replaceWithText ("the old file");
    const auto before = bytesOf (r.output);

    const a3t::testing::UpFrontLossyCheckOff off;
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.startsWith ("verification failed")) << result.error;
    EXPECT_TRUE (result.error.contains ("conversion")) << result.error;
    EXPECT_EQ (bytesOf (r.output), before);
    EXPECT_TRUE (noTemporaryIn (t.dir));
}

namespace
{
    // A keep-mode file whose original is the libav `name` encoder's (aac, mp2) output; ok on success.
    WriteRequest keptLossyOriginal (const TempDir& t, const char* name)
    {
        const auto* codec = avcodec_find_encoder_by_name (name);
        EXPECT_NE (codec, nullptr) << name;
        if (codec == nullptr)
            return {};
        av::Codec encoder { avcodec_alloc_context3 (codec) };
        encoder->sample_fmt = codec->id == AV_CODEC_ID_AAC ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_S16;
        encoder->sample_rate = 44100;
        encoder->time_base = { 1, 44100 };
        encoder->bit_rate = 192000;
        av_channel_layout_default (&encoder->ch_layout, 2);
        EXPECT_GE (avcodec_open2 (encoder.get(), codec, nullptr), 0) << name;
        const auto original = encodeSine (t.dir.getChildFile (juce::String ("original.") + (codec->id == AV_CODEC_ID_AAC ? "m4a" : "mp2")),
                                          codec->id == AV_CODEC_ID_AAC ? "ipod" : "mp2", *encoder, 88200);
        EXPECT_NE (original, juce::File()) << name;
        auto r = requestFor (t, 44100, 16, countFrames (original).value_or (0));
        r.original = original;
        const auto result = writeTrack (r);
        EXPECT_TRUE (result.ok) << name << ": " << result.error;
        return r;
    }
}

TEST (Writer, AacAndMp2OriginalsAreStillKept)
{
    for (const auto* name : { "aac", "mp2" })
    {
        TempDir t;
        keptLossyOriginal (t, name);
    }
}

// rewriteMetadata copies a lossy original's packets too: same codec, same decoded samples.
TEST (Writer, KeptAacAndMp2OriginalsSurviveARewrite)
{
    for (const auto* name : { "aac", "mp2" })
    {
        TempDir t;
        const auto r = keptLossyOriginal (t, name);
        ASSERT_TRUE (r.output.existsAsFile()) << name;
        const auto codecBefore = audioStreamsOf (r.output)[0].codec;
        const auto samplesBefore = decodeAll (r.output, 0);
        const auto opened = openTrack (r.output);
        ASSERT_EQ (opened.status, Status::ok) << name;
        auto data = opened.data;
        data.revision += 1;
        data.track.comment = "rewritten";
        const auto result = rewriteMetadata (r.output, data);
        ASSERT_TRUE (result.ok) << name << ": " << result.error;
        EXPECT_EQ (audioStreamsOf (r.output)[0].codec, codecBefore) << name;
        EXPECT_EQ (decodeAll (r.output, 0), samplesBefore) << name;
        EXPECT_EQ (openTrack (r.output).data.track.comment, "rewritten") << name;
    }
}

namespace
{
    std::vector<Event> resetposEvents (int count, int stem = 0)
    {
        std::vector<Event> events;
        for (int i = 0; i < count; ++i)
        {
            Event e;
            e.type = EventType::resetpos;
            e.stem = stem;
            e.beat = i;
            events.push_back (e);
        }
        return events;
    }
}

// A file must read back as written: the reader keeps maxEvents, so more are refused up front.
TEST (Writer, MoreEventsThanTheCapAreRefused)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    r.data.events = resetposEvents (maxEvents + 1);
    const auto result = writeTrack (r);
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("513 events; the cap is 512")) << result.error;
    EXPECT_FALSE (r.output.exists());
    EXPECT_TRUE (noTemporaryIn (t.dir));

    r.data.events = resetposEvents (maxEvents);
    EXPECT_TRUE (writeTrack (r).ok);
}

// Writing over an existing output through a link replaces what the link points to, not the link.
TEST (Writer, WritingOverASymlinkKeepsTheLinkAndTheMode)
{
    TempDir t;
    auto r = requestFor (t, 44100, 16, 10000);
    const auto real = t.dir.getChildFile ("real.a3mkv");
    real.replaceWithText ("old");
    ASSERT_EQ (::chmod (real.getFullPathName().toRawUTF8(), 0640), 0);
    const auto linkDir = t.dir.getChildFile ("links");
    ASSERT_TRUE (linkDir.createDirectory());
    r.output = linkDir.getChildFile ("song.a3mkv");
    ASSERT_EQ (::symlink (real.getFullPathName().toRawUTF8(), r.output.getFullPathName().toRawUTF8()), 0);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_TRUE (r.output.isSymbolicLink());
    EXPECT_EQ (audioStreamsOf (real).size(), 5u);
    struct stat st {};
    ASSERT_EQ (::stat (real.getFullPathName().toRawUTF8(), &st), 0);
    EXPECT_EQ (st.st_mode & 07777, 0640u);
    EXPECT_TRUE (noTemporaryIn (t.dir));
    EXPECT_TRUE (noTemporaryIn (linkDir));
}

TEST (Writer, VerifyAcceptsOneTwoSixAndSeventeenTracks)
{
    for (const int stems : { 0, 1, 5, 16 })
    {
        TempDir t;
        const auto result = verifyTrack (writeTestA3mkv (t.dir, stems));
        EXPECT_TRUE (result.ok) << stems << " stems: " << result.error;
    }
}

TEST (Writer, VerifyAcceptsASilentOriginalFile)
{
    TempDir t;
    const auto result = verifyTrack (writeTestA3mkv (t.dir, 2, true));
    EXPECT_TRUE (result.ok) << result.error;
}

TEST (Writer, VerifyRefusesEighteenTracks)
{
    TempDir t;
    const auto result = verifyTrack (writeTestA3mkv (t.dir, 17));
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("18 audio tracks")) << result.error;
}

TEST (Writer, VerifyRefusesAStemNamedWrong)
{
    for (const int track : { 2, 6, 16 })
    {
        TempDir t;
        TrackFault fault;
        fault.track = track;
        fault.name = "Track " + juce::String (track);
        const auto result = verifyTrack (writeTestA3mkv (t.dir, 16, false, 20000, fault));
        EXPECT_FALSE (result.ok) << track;
        const auto expected = "track " + juce::String (track + 1) + " is not named " + trackName (track);   // 1-based
        EXPECT_TRUE (result.error.contains (expected)) << result.error;
    }
}

TEST (Writer, VerifyRefusesTheOriginalNamedWrong)
{
    TempDir t;
    TrackFault fault;
    fault.track = 0;
    fault.name = "Stem 0";
    const auto result = verifyTrack (writeTestA3mkv (t.dir, 1, false, 20000, fault));
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("Original")) << result.error;
}

TEST (Writer, VerifyRefusesADefaultFlagOnAStem)
{
    for (const int track : { 1, 7 })
    {
        TempDir t;
        TrackFault fault;
        fault.track = track;
        fault.isDefault = true;
        const auto result = verifyTrack (writeTestA3mkv (t.dir, 8, false, 20000, fault));
        EXPECT_FALSE (result.ok) << track;
        EXPECT_TRUE (result.error.contains (trackName (track))) << result.error;
        EXPECT_TRUE (result.error.contains ("default flag")) << result.error;
    }
}

TEST (Writer, VerifyRefusesAMissingDefaultFlagOnTrackZero)
{
    TempDir t;
    TrackFault fault;
    fault.track = 0;
    fault.isDefault = false;
    const auto result = verifyTrack (writeTestA3mkv (t.dir, 1, false, 20000, fault));
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("default flag")) << result.error;
}

TEST (Writer, VerifyRefusesANonFlacStem)
{
    for (const int track : { 1, 9 })
    {
        TempDir t;
        TrackFault fault;
        fault.track = track;
        fault.pcm = true;
        const auto result = verifyTrack (writeTestA3mkv (t.dir, 10, false, 20000, fault));
        EXPECT_FALSE (result.ok) << track;
        EXPECT_TRUE (result.error.contains (trackName (track))) << result.error;
        EXPECT_TRUE (result.error.contains ("FLAC")) << result.error;
    }
}

TEST (Writer, VerifyAcceptsANonFlacTrackZero)
{
    TempDir t;
    const auto file = writeTestA3mkv (t.dir, 1);   // track 0 is a PCM copy
    ASSERT_EQ (audioStreamsOf (file)[0].codec.substr (0, 3), "pcm");
    EXPECT_TRUE (verifyTrack (file).ok);
}

TEST (Writer, VerifyRefusesAStemOneFrameShort)
{
    TempDir t;
    TrackFault fault;
    fault.track = 13;
    fault.frameDelta = -1;
    const auto result = verifyTrack (writeTestA3mkv (t.dir, 14, false, 20000, fault));
    EXPECT_FALSE (result.ok);
    EXPECT_TRUE (result.error.contains ("Stem 13")) << result.error;
    EXPECT_TRUE (result.error.contains ("19999")) << result.error;
    EXPECT_TRUE (result.error.contains ("20000")) << result.error;
}

// --- any number of stems, silent original (spec 3a) ------------------------------------------------

namespace
{
    // An original (or none, with noOriginal set) plus `stems` stem WAVs of equal length; stems are sines at
    // distinct pitches. `firstStemChannels` lets the first stem differ, to tell whose channels the silence takes.
    WriteRequest stemsRequest (const TempDir& t, int stems, bool withOriginal, int rate = 44100, int bits = 16,
                               juce::int64 frames = 10000, int firstStemChannels = 2)
    {
        WriteRequest r;
        if (withOriginal)
            r.original = writeTestWav (t.dir, "original.wav", rate, 2, bits, frames, 440.0);
        else
            r.noOriginal = true;
        for (int s = 0; s < stems; ++s)
            r.stems.push_back (writeTestWav (t.dir, "stem" + juce::String (s + 1) + ".wav", rate,
                                             s == 0 ? firstStemChannels : 2, bits, frames, 220.0 + 55.0 * s));
        r.data.track.title = "Test Title";
        r.output = t.dir.getChildFile ("out.a3mkv");
        return r;
    }

    std::vector<juce::File> missingStems (const TempDir& t, int count)
    {
        std::vector<juce::File> files;
        for (int s = 0; s < count; ++s)
            files.push_back (t.dir.getChildFile ("missing" + juce::String (s + 1) + ".wav"));
        return files;
    }

    // Track names and default flags by position, the way verify expects them.
    void expectTracksByPosition (const juce::File& file, size_t count)
    {
        const auto audio = audioStreamsOf (file);
        ASSERT_EQ (audio.size(), count);
        for (size_t i = 0; i < count; ++i)
        {
            EXPECT_EQ (audio[i].title, trackName ((int) i).toStdString()) << i;
            EXPECT_EQ (audio[i].isDefault, i == 0) << i;
            if (i > 0)
                EXPECT_EQ (audio[i].codec, "flac") << i;
        }
        const auto verified = verifyTrack (file);
        EXPECT_TRUE (verified.ok) << verified.error;
    }

    // A refusal must come before anything is touched: an existing output keeps its bytes, no temporary is left.
    void expectRefusedUntouched (WriteRequest r, const TempDir& t, const juce::String& needle)
    {
        r.output.replaceWithText ("the old file");
        const auto before = bytesOf (r.output);
        const auto result = writeTrack (r);
        EXPECT_FALSE (result.ok);
        EXPECT_TRUE (result.error.contains (needle)) << result.error;
        EXPECT_EQ (bytesOf (r.output), before);
        EXPECT_TRUE (noTemporaryIn (t.dir));
    }

    A3tData storedData (const juce::File& file)
    {
        const auto streams = streamsOf (file);
        const auto* json = attachmentNamed (streams, "a3t.json");
        if (json == nullptr)
            return {};
        return parse (juce::String::fromUTF8 (json->bytes.data(), (int) json->bytes.size())).data;
    }

    juce::var storedJson (const juce::File& file)
    {
        const auto streams = streamsOf (file);
        const auto* json = attachmentNamed (streams, "a3t.json");
        if (json == nullptr)
            return {};
        return juce::JSON::parse (juce::String::fromUTF8 (json->bytes.data(), (int) json->bytes.size()));
    }

    bool allZero (const Channels& channels)
    {
        for (const auto& c : channels)
            for (const auto v : c)
                if (v != 0.0f)
                    return false;
        return true;
    }
}

TEST (Writer, FiveTracksAsBefore)
{
    TempDir t;
    const auto r = stemsRequest (t, 4, true);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 5));
    const char* names[] = { "Original", "Stem 1", "Stem 2", "Stem 3", "Stem 4" };
    const auto audio = audioStreamsOf (r.output);
    for (size_t i = 0; i < audio.size(); ++i)
        EXPECT_EQ (audio[i].title, names[i]);
    EXPECT_EQ ((int) storedJson (r.output)["version"], formatVersion);
    EXPECT_EQ (storedData (r.output).track.audio.source, "original.wav");
    for (int s = 0; s < 4; ++s)
        EXPECT_EQ (decodeAll (r.output, s + 1), decodeAll (r.stems[(size_t) s], 0)) << s;
}

TEST (Writer, OriginalOnly)
{
    TempDir t;
    const auto r = stemsRequest (t, 0, true);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 1));
    EXPECT_EQ (decodeAll (r.output, 0), decodeAll (r.original, 0));
}

TEST (Writer, OriginalAndTwoStems)
{
    TempDir t;
    const auto r = stemsRequest (t, 2, true);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 3));
    EXPECT_EQ (decodeAll (r.output, 2), decodeAll (r.stems[1], 0));
}

TEST (Writer, OriginalAndFiveStems)
{
    TempDir t;
    const auto r = stemsRequest (t, 5, true);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 6));
    EXPECT_EQ (audioStreamsOf (r.output)[5].title, "Stem 5");
    EXPECT_EQ (decodeAll (r.output, 5), decodeAll (r.stems[4], 0));
}

TEST (Writer, SixteenStemsOkSeventeenRefused)
{
    TempDir t;
    auto r = stemsRequest (t, maxStems, true, 44100, 16, 2000);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, (size_t) maxAudioTracks));
    EXPECT_EQ (decodeAll (r.output, 16), decodeAll (r.stems[15], 0));

    // Refused on the count alone: the extra stem does not even exist, so no audio was read.
    r.stems.push_back (t.dir.getChildFile ("missing17.wav"));
    expectRefusedUntouched (r, t, "17 stems; the cap is 16");
}

TEST (Writer, NoOriginalFourStems)
{
    TempDir t;
    const auto r = stemsRequest (t, 4, false, 44100, 16, 10000, 1);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 5));
    const auto silent = probeAudio (r.output, 0);
    ASSERT_TRUE (silent.has_value());
    EXPECT_EQ (silent->codecName, "flac");
    EXPECT_EQ (silent->channels, 1);   // the first stem's
    EXPECT_EQ (silent->sampleRate, 44100);
    EXPECT_EQ (silent->bitDepth, 16);
    EXPECT_EQ (countFrames (r.output, 0), juce::int64 (10000));
    const auto samples = decodeAll (r.output, 0);
    ASSERT_EQ (samples.size(), 1u);
    EXPECT_EQ (samples[0].size(), 10000u);
    EXPECT_TRUE (allZero (samples));
    for (int s = 0; s < 4; ++s)
        EXPECT_EQ (decodeAll (r.output, s + 1), decodeAll (r.stems[(size_t) s], 0)) << s;

    const auto audio = storedData (r.output).track.audio;
    EXPECT_EQ (audio.codec, "flac");
    EXPECT_EQ (audio.source, noOriginalSource);
    EXPECT_EQ (audio.channels, 1);
    EXPECT_EQ (audio.sampleRate, 44100);
    EXPECT_EQ (audio.bitDepth, 16);
    EXPECT_EQ (audio.bitrate, 0);
    EXPECT_NEAR (audio.lengthSeconds, 10000.0 / 44100.0, 1e-9);
    EXPECT_EQ ((int) storedJson (r.output)["version"], formatVersion);
}

TEST (Writer, NoOriginalOneStem)
{
    TempDir t;
    const auto r = stemsRequest (t, 1, false, 48000, 24, 7777);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 2));
    EXPECT_EQ (probeAudio (r.output, 0)->bitDepth, 24);
    EXPECT_EQ (probeAudio (r.output, 0)->sampleRate, 48000);
    EXPECT_EQ (countFrames (r.output, 0), juce::int64 (7777));
    EXPECT_TRUE (allZero (decodeAll (r.output, 0)));
}

TEST (Writer, NoOriginalForcesSourceNone)
{
    TempDir t;
    auto r = stemsRequest (t, 2, false);
    r.data.track.audio.source = "x.wav";
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_EQ (storedData (r.output).track.audio.source, "none");
}

TEST (Writer, NoOriginalAtTheTargetRateAndDepth)
{
    TempDir t;
    auto r = stemsRequest (t, 3, false, 48000, 16, 24000);
    r.convert = ConvertTarget::flac44k24();
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 4));
    for (int i = 0; i < 4; ++i)
    {
        const auto info = probeAudio (r.output, i);
        ASSERT_TRUE (info.has_value());
        EXPECT_EQ (info->sampleRate, 44100) << i;
        EXPECT_EQ (info->bitDepth, 24) << i;
        EXPECT_EQ (countFrames (r.output, i), juce::int64 (22050)) << i;
    }
    EXPECT_TRUE (allZero (decodeAll (r.output, 0)));
    const auto audio = storedData (r.output).track.audio;
    EXPECT_EQ (audio.sampleRate, 44100);
    EXPECT_EQ (audio.bitDepth, 24);
    EXPECT_EQ (audio.source, "none");
}

TEST (Writer, NoOriginalWithoutStemsIsRefused)
{
    TempDir t;
    expectRefusedUntouched (stemsRequest (t, 0, false), t, "needs at least one stem");
}

TEST (Writer, OriginalAndNoOriginalIsRefused)
{
    TempDir t;
    auto r = stemsRequest (t, 2, true);
    r.noOriginal = true;
    r.original = t.dir.getChildFile ("missing.wav");   // the refusal comes before any audio is read
    r.stems = missingStems (t, 2);
    expectRefusedUntouched (r, t, "both an original and no original");
}

TEST (Writer, NeitherIsRefused)
{
    TempDir t;
    auto r = stemsRequest (t, 2, true);
    r.original = juce::File();
    r.stems = missingStems (t, 2);
    expectRefusedUntouched (r, t, "no original given");
}

namespace
{
    // `silent` (0-based) stems of a request of `count` stems are replaced by an empty File; the rest stay real.
    void expectSilentStems (int count, bool withOriginal, std::initializer_list<int> silent)
    {
        TempDir t;
        auto r = stemsRequest (t, count, withOriginal);
        const auto real = r.stems;
        for (const auto s : silent)
            r.stems[(size_t) s] = juce::File();
        const auto result = writeTrack (r);
        ASSERT_TRUE (result.ok) << result.error;
        ASSERT_NO_FATAL_FAILURE (expectTracksByPosition (r.output, 1 + count));
        EXPECT_TRUE (verifyTrack (r.output).ok);
        const auto frames = decodeAll (r.output, withOriginal ? 0 : 1)[0].size();
        for (int s = 0; s < count; ++s)
        {
            const auto written = decodeAll (r.output, s + 1);
            EXPECT_EQ (written[0].size(), frames) << s;
            if (std::find (silent.begin(), silent.end(), s) != silent.end())
                EXPECT_TRUE (allZero (written)) << s;
            else
                EXPECT_EQ (written, decodeAll (real[(size_t) s], 0)) << s;
        }
        EXPECT_EQ (audioStreamsOf (r.output)[(size_t) silent.begin()[0] + 1].title, "Stem " + juce::String (silent.begin()[0] + 1));
    }
}

TEST (Writer, ASilentStemInTheMiddle) { expectSilentStems (4, true, { 1 }); }
TEST (Writer, ASilentFirstStemTakesItsFormatFromTheNextOnes) { expectSilentStems (3, false, { 0 }); }
TEST (Writer, ATrailingSilentStem) { expectSilentStems (3, true, { 2 }); }

TEST (Writer, AllSilentStemsWithARealOriginalAreFine)
{
    TempDir t;
    auto r = stemsRequest (t, 2, true);
    r.stems = { juce::File(), juce::File() };
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_TRUE (allZero (decodeAll (r.output, 1)));
    EXPECT_TRUE (allZero (decodeAll (r.output, 2)));
    EXPECT_EQ (decodeAll (r.output, 0), decodeAll (r.original, 0));
    EXPECT_TRUE (verifyTrack (r.output).ok);
}

TEST (Writer, AllSilentStemsWithoutAnOriginalAreRefused)
{
    TempDir t;
    auto r = stemsRequest (t, 2, false);
    r.stems = { juce::File(), juce::File() };
    expectRefusedUntouched (r, t, "no audio to take length and format from");
}

TEST (Writer, ASilentStemDoesNotHideALengthMismatchOfTheRealOnes)
{
    TempDir t;
    auto r = stemsRequest (t, 3, true);
    r.stems[0] = juce::File();
    r.stems[2] = writeTestWav (t.dir, "long.wav", 44100, 2, 16, 10007, 550.0);
    expectRefusedUntouched (r, t, "track lengths differ");
}

TEST (Writer, DifferentLengthsRefusedNamingEveryTrack)
{
    for (const bool withOriginal : { true, false })
    {
        TempDir t;
        auto r = stemsRequest (t, 5, withOriginal);
        r.stems[3] = writeTestWav (t.dir, "long.wav", 44100, 2, 16, 10007, 550.0);
        expectRefusedUntouched (r, t, "track lengths differ");
        const auto result = writeTrack (r);
        for (int i = withOriginal ? 0 : 1; i <= 5; ++i)
            EXPECT_TRUE (result.error.contains (trackName (i) + " ")) << i << ": " << result.error;
        EXPECT_EQ (result.error.contains ("Original"), withOriginal) << result.error;
        EXPECT_TRUE (result.error.contains ("10007")) << result.error;
        EXPECT_TRUE (result.error.contains ("10000")) << result.error;

        r.output.deleteFile();
        EXPECT_FALSE (writeTrack (r).ok);
        EXPECT_FALSE (r.output.exists());
        EXPECT_TRUE (noTemporaryIn (t.dir));
    }
}

TEST (Writer, DifferentRatesRefusedInKeepMode)
{
    TempDir t;
    auto r = stemsRequest (t, 2, false);
    r.stems[1] = writeTestWav (t.dir, "fast.wav", 48000, 2, 16, 10000, 330.0);
    expectRefusedUntouched (r, t, "48000");
    EXPECT_TRUE (writeTrack (r).error.contains ("sample rates differ"));
}

// Guards against an encoder that stores zeros verbatim: a minute of 24-bit stereo silence stays tiny.
TEST (Writer, SilentTrackIsSmall)
{
    TempDir t;
    const auto r = stemsRequest (t, 1, false, 44100, 24, 60 * 44100);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    size_t bytes = 0;
    for (const auto& p : packetsOf (r.output, 0, 1 << 20))
        bytes += p.size();
    EXPECT_GT (bytes, 0u);
    EXPECT_LT (bytes, 50u * 1024u);
    EXPECT_EQ (countFrames (r.output, 0), juce::int64 (60 * 44100));
    EXPECT_TRUE (allZero (decodeAll (r.output, 0)));
}

// What an older StemDeck checks (D12): exactly five audio tracks and the a3t.json version it knows. Since format 2
// (note-value speeds, 2026-12-20) a StemDeck that knows only 1 refuses a new file as newer.
TEST (Writer, SilentFileOpensAsFiveTracksAndTheFormatVersion)
{
    TempDir t;
    const auto r = stemsRequest (t, 4, false);
    ASSERT_TRUE (writeTrack (r).ok);
    const auto opened = openTrack (r.output);
    ASSERT_EQ (opened.status, Status::ok) << opened.error;
    EXPECT_EQ (opened.layout.audioTracks, 5);
    EXPECT_EQ (opened.layout.lengthFrames, 10000);
    EXPECT_EQ ((int) storedJson (r.output)["version"], formatVersion);
}

// A caller's data taken from a file without an original must not make a real original claim "none".
TEST (Writer, RealOriginalNeverClaimsNone)
{
    TempDir t;
    auto r = stemsRequest (t, 2, true);
    r.data.track.audio.source = noOriginalSource;
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << result.error;
    EXPECT_EQ (storedData (r.output).track.audio.source, "original.wav");
}

// Silence is padded block by block: lengths around the encoder's and the padding's block sizes come out exact.
class SilentTrackLength : public ::testing::TestWithParam<juce::int64> {};

TEST_P (SilentTrackLength, IsExactAndZero)
{
    const auto frames = GetParam();
    TempDir t;
    const auto r = stemsRequest (t, 1, false, 44100, 16, frames);
    const auto result = writeTrack (r);
    ASSERT_TRUE (result.ok) << frames << ": " << result.error;
    EXPECT_EQ (countFrames (r.output, 0), frames);
    const auto samples = decodeAll (r.output, 0);
    ASSERT_EQ (samples.size(), 2u);
    EXPECT_EQ ((juce::int64) samples[0].size(), frames);
    EXPECT_TRUE (allZero (samples));
}

INSTANTIATE_TEST_SUITE_P (Writer, SilentTrackLength,
                          ::testing::Values (juce::int64 (1), juce::int64 (4091), juce::int64 (4092),
                                             juce::int64 (4093), juce::int64 (4096), juce::int64 (8184)));

TEST (Writer, EmptyStemsAreRefused)
{
    for (const bool withOriginal : { true, false })
    {
        TempDir t;
        expectRefusedUntouched (stemsRequest (t, 2, withOriginal, 44100, 16, 0), t, "the stems are empty");
        auto r = stemsRequest (t, 2, withOriginal, 44100, 16, 0);
        r.output.deleteFile();   // left by expectRefusedUntouched
        EXPECT_FALSE (writeTrack (r).ok);
        EXPECT_FALSE (r.output.exists());
        EXPECT_TRUE (noTemporaryIn (t.dir));
    }
}
