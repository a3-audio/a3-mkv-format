// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Internal: the steps every .a3mkv write shares, whether it builds a file from source audio
// (writeTrack) or copies an existing one with new metadata (rewriteMetadata).
#pragma once
#include "TrackSource.h"
#include "a3t/Audio.h"
#include "a3t/Writer.h"

#include <sys/stat.h>

#include <memory>
#include <optional>
#include <vector>

namespace a3t::writing
{
using Sources = std::vector<std::unique_ptr<TrackSource>>;

struct Attachment
{
    juce::String filename, mimetype;
    juce::MemoryBlock bytes;
};

// A file beside the target under a random name, created exclusively so that no existing file is
// ever taken over, and removed again unless it was renamed into place. Only a file this object
// created is ever deleted.
class TemporaryFile
{
public:
    explicit TemporaryFile (const juce::File& target);
    ~TemporaryFile();
    TemporaryFile (const TemporaryFile&) = delete;
    TemporaryFile& operator= (const TemporaryFile&) = delete;

    bool exists() const { return created; }
    const juce::File& path() const { return file; }
    // Flushed to disk, then renamed over target in one step; an error text, or empty. An existing
    // target's mode (and, where permitted, owner) is given to the temporary first, so it survives.
    juce::String moveTo (const juce::File& target);

private:
    bool flushToDisk (const struct stat* keep) const;

    juce::File file;
    bool created = false;
};

// What a write replaces: the file a symlink points to (so the link stays a link and the temporary sits
// beside the real file), or the path itself when it does not exist yet.
juce::File resolvedTarget (const juce::File&);

// The error for a TemporaryFile that does not exist, while errno still says why.
juce::String cannotCreateTemporary (const juce::File& target);

// The facts a3t.json records about the original, measured from `info` and an exact frame count.
void setMeasuredFacts (AudioInfo&, const SourceInfo& info, juce::int64 frames);

juce::String lossyCopyAdvice (const juce::String& codec, juce::int64 copiedFrames, juce::int64 stemFrames);

// The given analysis blobs as attachments, each replacing one of the same name in `attachments`.
void putAnalysis (const AnalysisAttachments&, std::vector<Attachment>& attachments);

// Whether the given analysis blobs fit a file of `audioTracks` tracks, `frames` long at `rate`: an error text, or empty.
juce::String checkAnalysisFits (const AnalysisAttachments&, int audioTracks, juce::int64 frames, int rate);

// The sources (track 0 and its stems), a3t.json from `data` (its analysis pointers set from `attachments`), the other attachments, and the tags and chapters derived from
// `data`, into `temporary`; then the verification (every track `frames` long at `rate`, a3t.json exactly
// as serialised) and the rename over `target`. `copiedCodec`: the original was packet-copied from that codec.
// More than maxEvents events are refused before anything is written.
WriteResult writeVerified (TemporaryFile& temporary, const juce::File& target, Sources&, const A3tData& data,
                           const std::vector<Attachment>& attachments, juce::int64 frames, int rate,
                           const std::optional<juce::String>& copiedCodec, juce::int64 headReserve);

// What a write refuses before anything is written: `data` is `given` with its analysis pointers set from `attachments`;
// an error text (too many events, a value that breaks the format, a size over the limits), or empty.
juce::String checkedData (const A3tData& given, const std::vector<Attachment>& attachments, A3tData& data);

// A Matroska file of track 0's codec parameters and no packets: the attachments, chapters and tags `data` derives, as
// the writer lays them out. The head of a save in place is cut from it.
juce::String writeHeadOnly (const juce::File& file, const AVCodecParameters& original, AVRational timeBase, const A3tData& data,
                            const std::vector<Attachment>& attachments, double lengthSeconds);

// The head of `target` rewritten in place when the new one fits before its first cluster (see InPlace.cpp): a result
// when it was done or failed, none when the head does not fit or the file's layout is not one it knows, and the
// caller then rewrites the whole file. Nothing is changed in the none case.
std::optional<WriteResult> rewriteHeadInPlace (const juce::File& target, const A3tData& data,
                                               const std::vector<Attachment>& attachments);

// The writer's checks on the audio streams alone (count, names, default flag, codecs): an error text, or empty.
juce::String checkAudioStreams (const juce::File&);

// verifyTrack's checks (see Writer.h), sharing the steps of writeVerified's verification.
WriteResult verifyExisting (const juce::File&);

WriteResult failure (const juce::String& error);
}
