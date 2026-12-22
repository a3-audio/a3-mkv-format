// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace a3t
{
    juce::String trackName (int audioTrack)
    {
        return audioTrack == 0 ? juce::String ("Original") : "Stem " + juce::String (audioTrack);
    }

    namespace
    {
        bool same (const juce::var& a, const juce::var& b)
        {
            return juce::JSON::toString (a, true) == juce::JSON::toString (b, true);
        }

        bool same (const Key& a, const Key& b)
        {
            return a.camelot == b.camelot && a.musical == b.musical && a.confidence == b.confidence
                && same (a.extra, b.extra);
        }

        bool same (const Grid& a, const Grid& b)
        {
            return a.firstBeat == b.firstBeat && a.bpm == b.bpm && a.beatsPerBar == b.beatsPerBar
                && a.gridVersion == b.gridVersion && a.corrected == b.corrected && a.method == b.method
                && same (a.extra, b.extra);
        }

        bool same (const Loudness& a, const Loudness& b)
        {
            return a.lufs == b.lufs && a.peakDb == b.peakDb && same (a.extra, b.extra);
        }

        bool same (const AudioInfo& a, const AudioInfo& b)
        {
            return a.sampleRate == b.sampleRate && a.bitDepth == b.bitDepth && a.channels == b.channels
                && a.bitrate == b.bitrate && a.codec == b.codec && a.source == b.source
                && a.lengthSeconds == b.lengthSeconds;
        }

        bool sameStrings (const TrackInfo& a, const TrackInfo& b)
        {
            return a.title == b.title && a.artist == b.artist && a.album == b.album
                && a.albumArtist == b.albumArtist && a.genre == b.genre && a.label == b.label
                && a.remixer == b.remixer && a.composer == b.composer && a.lyricist == b.lyricist
                && a.comment == b.comment && a.isrc == b.isrc && a.colour == b.colour
                && a.dateAdded == b.dateAdded && a.sourceService == b.sourceService
                && a.sourceId == b.sourceId;
        }

        bool same (const SourceTag& a, const SourceTag& b)
        {
            return a.name == b.name && a.value == b.value && same (a.extra, b.extra);
        }

        template <typename Seq>
        bool sameAll (const Seq& a, const Seq& b);

        bool same (const TrackInfo& a, const TrackInfo& b)
        {
            return sameStrings (a, b) && a.year == b.year && a.trackNo == b.trackNo
                && a.discNo == b.discNo && a.rating == b.rating && a.playCount == b.playCount
                && a.gainDb == b.gainDb && a.myTags == b.myTags && same (a.audio, b.audio)
                && sameAll (a.tags, b.tags) && same (a.trackExtra, b.trackExtra);
        }

        bool same (const Cue& a, const Cue& b)
        {
            return a.kind == b.kind && a.slot == b.slot && a.time == b.time
                && a.colour == b.colour && a.name == b.name && same (a.extra, b.extra);
        }

        bool same (const Loop& a, const Loop& b)
        {
            return a.slot == b.slot && a.in == b.in && a.out == b.out && a.colour == b.colour
                && a.name == b.name && a.active == b.active && same (a.extra, b.extra);
        }

        bool same (const Phrase& a, const Phrase& b)
        {
            return a.kind == b.kind && a.mood == b.mood && a.start == b.start && a.end == b.end
                && a.label == b.label && same (a.extra, b.extra);
        }

        bool same (const StemLabel& a, const StemLabel& b)
        {
            return a.label == b.label && a.colour == b.colour && same (a.extra, b.extra);
        }

        bool same (const AttachmentRef& a, const AttachmentRef& b)
        {
            return a.attachment == b.attachment && a.version == b.version && same (a.extra, b.extra);
        }

        bool same (const StemSource& a, const StemSource& b)
        {
            return a.method == b.method && a.modelSet == b.modelSet && a.separatorVersion == b.separatorVersion
                && a.createdAt == b.createdAt && same (a.extra, b.extra);
        }

        bool same (const Event& a, const Event& b) { return a == b; }

        template <typename T>
        bool same (const std::optional<T>& a, const std::optional<T>& b)
        {
            if (a.has_value() != b.has_value())
                return false;
            return ! a || same (*a, *b);
        }

        bool same (const std::optional<double>& a, const std::optional<double>& b)
        {
            return a == b;
        }

        template <typename Seq>
        bool sameAll (const Seq& a, const Seq& b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (! same (a[i], b[i]))
                    return false;
            return true;
        }

        bool same (const Analysis& a, const Analysis& b)
        {
            return same (a.bpm, b.bpm) && same (a.key, b.key) && same (a.grid, b.grid)
                && same (a.loudness, b.loudness) && same (a.waveform, b.waveform) && same (a.sections, b.sections)
                && same (a.levels, b.levels)
                && same (a.extra, b.extra);
        }
    }

    juce::String newUuid()
    {
        return juce::Uuid().toDashedString().toLowerCase();
    }

    void canonicalOrder (A3tData& d)
    {
        std::stable_sort (d.cues.begin(), d.cues.end(), [] (const Cue& a, const Cue& b)
        {
            if (a.time != b.time) return a.time < b.time;
            if (a.kind != b.kind) return static_cast<int> (a.kind) < static_cast<int> (b.kind);
            return a.slot < b.slot;
        });
        std::stable_sort (d.loops.begin(), d.loops.end(), [] (const Loop& a, const Loop& b)
        {
            return a.in != b.in ? a.in < b.in : a.slot < b.slot;
        });
        std::stable_sort (d.phrases.begin(), d.phrases.end(), [] (const Phrase& a, const Phrase& b)
        {
            return a.start < b.start;
        });
        sortEvents (d.events);
    }

    bool operator== (const A3tData& a, const A3tData& b)
    {
        return a.uuid == b.uuid && a.revision == b.revision && same (a.track, b.track)
            && same (a.analysis, b.analysis) && same (a.stemSource, b.stemSource) && sameAll (a.stems, b.stems)
            && sameAll (a.cues, b.cues) && sameAll (a.loops, b.loops)
            && sameAll (a.phrases, b.phrases) && sameAll (a.events, b.events)
            && same (a.extra, b.extra);
    }

    namespace
    {
        template <size_t N>
        bool oneOf (const juce::String& value, const char* const (&allowed)[N])
        {
            return std::any_of (std::begin (allowed), std::end (allowed), [&value] (const char* a) { return value == a; });
        }

        template <size_t N>
        juce::String listed (const char* const (&allowed)[N])
        {
            juce::StringArray names;
            for (const auto* a : allowed)
                names.add (juce::String ("\"") + a + "\"");
            return names.joinIntoString (", ");
        }

        // The reader keeps a value of the wrong type among the unknown keys, under its own name.
        bool keptAsUnknown (const juce::var& extra, const char* key)
        {
            const auto* object = extra.getDynamicObject();
            return object != nullptr && object->hasProperty (key);
        }

        bool digitsAt (const juce::String& text, int start, int count, int low, int high)
        {
            const auto part = text.substring (start, start + count);
            if (part.length() != count || ! part.containsOnly ("0123456789"))
                return false;
            const auto value = part.getIntValue();
            return value >= low && value <= high;
        }

        juce::String checkStemSource (const A3tData& d)
        {
            if (keptAsUnknown (d.extra, "stemSource"))
                return "stemSource is not an object";
            if (! d.stemSource)
                return {};
            const auto& s = *d.stemSource;
            for (const auto* key : { "method", "modelSet", "separatorVersion", "createdAt" })
                if (keptAsUnknown (s.extra, key))
                    return "stemSource." + juce::String (key) + " is not a string";
            if (s.method.isEmpty())
                return "stemSource.method is missing";
            if (! isStemSourceMethod (s.method))
                return "stemSource.method \"" + s.method + "\" is not one of " + listed (stemSourceMethods);
            if (s.createdAt && ! isUtcTimestamp (*s.createdAt))
                return "stemSource.createdAt \"" + *s.createdAt + "\" is not an ISO-8601 UTC time such as 2026-10-29T19:24:10Z";
            return {};
        }

        // The length of a strict UTF-8 sequence starting at `bytes`, or 0 where none starts.
        int utf8SequenceLength (const unsigned char* bytes)
        {
            const auto lead = bytes[0];
            if (lead < 0x80) return 1;
            const auto continuation = [bytes] (int i) { return (bytes[i] & 0xc0) == 0x80; };
            // The second byte's range rules out overlong forms (E0, F0), surrogates (ED) and code points above U+10FFFF (F4).
            const auto secondIn = [bytes] (unsigned char low, unsigned char high) { return bytes[1] >= low && bytes[1] <= high; };
            if (lead >= 0xc2 && lead <= 0xdf) return continuation (1) ? 2 : 0;
            if (lead == 0xe0) return secondIn (0xa0, 0xbf) && continuation (2) ? 3 : 0;
            if (lead == 0xed) return secondIn (0x80, 0x9f) && continuation (2) ? 3 : 0;
            if (lead >= 0xe1 && lead <= 0xef) return continuation (1) && continuation (2) ? 3 : 0;
            if (lead == 0xf0) return secondIn (0x90, 0xbf) && continuation (2) && continuation (3) ? 4 : 0;
            if (lead == 0xf4) return secondIn (0x80, 0x8f) && continuation (2) && continuation (3) ? 4 : 0;
            if (lead >= 0xf1 && lead <= 0xf3) return continuation (1) && continuation (2) && continuation (3) ? 4 : 0;
            return 0;
        }

        bool isControl (juce::juce_wchar c) { return c < 0x20 || (c >= 0x7f && c <= 0x9f); }

        // What is wrong with one name or value (`what`), or empty. The bytes are checked as stored, before JUCE decodes them.
        juce::String checkTagText (const juce::String& text, const juce::String& what, size_t minBytes, size_t maxBytes)
        {
            const auto* raw = text.toRawUTF8();
            const auto bytes = std::strlen (raw);
            if (bytes < minBytes || bytes > maxBytes)
                return what + " has " + juce::String ((juce::int64) bytes) + " bytes; it takes " + juce::String ((juce::int64) minBytes)
                       + " to " + juce::String ((juce::int64) maxBytes);
            if (! isValidUtf8 (raw))
                return what + " is not valid UTF-8";
            for (auto p = text.getCharPointer(); ! p.isEmpty(); ++p)
                if (isControl (*p))
                    return what + " holds a control character (U+" + juce::String::toHexString ((int) *p).paddedLeft ('0', 4).toUpperCase() + ")";
            return {};
        }

        juce::String checkTag (const SourceTag& tag, size_t index)
        {
            const auto entry = "track.tags[" + juce::String ((juce::int64) index) + "]";
            if (const auto error = checkTagText (tag.name, entry + " name", 1, (size_t) maxTagNameBytes); error.isNotEmpty())
                return error;
            if (tag.name.containsChar ('='))
                return entry + " name \"" + tag.name + "\" holds '='";
            return checkTagText (tag.value, entry + " value", 0, (size_t) maxTagValueBytes);
        }

        juce::String checkGridMethod (const Analysis& a)
        {
            if (! a.grid)
                return {};
            if (keptAsUnknown (a.grid->extra, "method"))
                return "analysis.grid.method is not a string";
            if (a.grid->method && ! isGridMethod (*a.grid->method))
                return "analysis.grid.method \"" + *a.grid->method + "\" is not one of " + listed (gridMethods);
            return {};
        }
    }

    bool isStemSourceMethod (const juce::String& method) { return oneOf (method, stemSourceMethods); }
    bool isGridMethod (const juce::String& method) { return oneOf (method, gridMethods); }

    bool isUtcTimestamp (const juce::String& text)
    {
        const auto separatorsAt = [&text] (std::initializer_list<std::pair<int, char>> expected)
        {
            return std::all_of (expected.begin(), expected.end(), [&text] (const auto& e) { return text[e.first] == e.second; });
        };
        if (text.length() < 20 || ! text.endsWithChar ('Z')
            || ! separatorsAt ({ { 4, '-' }, { 7, '-' }, { 10, 'T' }, { 13, ':' }, { 16, ':' } }))
            return false;
        if (! digitsAt (text, 0, 4, 0, 9999) || ! digitsAt (text, 5, 2, 1, 12) || ! digitsAt (text, 8, 2, 1, 31)
            || ! digitsAt (text, 11, 2, 0, 23) || ! digitsAt (text, 14, 2, 0, 59) || ! digitsAt (text, 17, 2, 0, 60))
            return false;
        const auto fraction = text.substring (19, text.length() - 1);
        return fraction.isEmpty()
            || (fraction.length() > 1 && fraction[0] == '.' && fraction.substring (1).containsOnly ("0123456789"));
    }

    juce::String checkProvenance (const A3tData& d)
    {
        if (const auto error = checkStemSource (d); error.isNotEmpty())
            return error;
        return checkGridMethod (d.analysis);
    }

    bool isValidUtf8 (const char* bytes)
    {
        const auto* p = reinterpret_cast<const unsigned char*> (bytes);
        while (*p != 0)
        {
            const auto length = utf8SequenceLength (p);
            if (length == 0)
                return false;
            p += length;
        }
        return true;
    }

    juce::String checkTags (const TrackInfo& t)
    {
        if (keptAsUnknown (t.trackExtra, "tags"))
            return "track.tags is not a list of {\"name\", \"value\"} strings";
        if (t.tags.size() > (size_t) maxSourceTags)
            return "track.tags has " + juce::String ((juce::int64) t.tags.size()) + " entries; the cap is "
                   + juce::String (maxSourceTags);
        for (size_t i = 0; i < t.tags.size(); ++i)
            if (const auto error = checkTag (t.tags[i], i); error.isNotEmpty())
                return error;
        return {};
    }

    void replaceTags (TrackInfo& t, std::vector<SourceTag> tags)
    {
        t.tags = std::move (tags);
        const auto* extra = t.trackExtra.getDynamicObject();
        if (extra == nullptr || ! extra->hasProperty ("tags"))
            return;
        auto rest = extra->clone();
        rest->removeProperty ("tags");
        t.trackExtra = rest->getProperties().isEmpty() ? juce::var() : juce::var (rest.release());
    }

    juce::String checkListSizes (const A3tData& d)
    {
        const auto over = [] (size_t count, int cap, const juce::String& what) {
            return count > (size_t) cap ? juce::String ((juce::int64) count) + " " + what + "; the cap is " + juce::String (cap)
                                        : juce::String();
        };
        for (const auto& error : { over (d.cues.size(), maxCues, "cues"), over (d.loops.size(), maxLoops, "loops"),
                                   over (d.phrases.size(), maxPhrases, "phrases"), over (d.events.size(), maxEvents, "events"),
                                   over ((size_t) d.track.myTags.size(), maxMyTags, "entries in track.myTags") })
            if (error.isNotEmpty())
                return error;
        return {};
    }

    namespace
    {
        template <typename Point, typename ValueOk>
        juce::String checkPath (const std::vector<Point>& path, ValueOk valueOk)
        {
            if (path.size() > (size_t) maxPathPoints)
                return juce::String ((juce::int64) path.size()) + " path points; the cap is " + juce::String (maxPathPoints);
            double previous = 0.0;
            for (const auto& point : path)
            {
                if (! std::isfinite (point.beatOffset) || point.beatOffset <= previous || point.beatOffset > maxPathBeats)
                    return "path offsets must be finite, increasing, above 0 and at most " + juce::String (maxPathBeats);
                if (! valueOk (point))
                    return "path values out of range (finite angles, width within 0 and 360 degrees)";
                previous = point.beatOffset;
            }
            return {};
        }

        juce::String checkEvent (const Event& e)
        {
            const auto finite = [] (double x) { return std::isfinite (x); };
            const auto widthOk = [] (double w) { return w >= minWidthDegrees && w <= maxWidthDegrees; };   // false for NaN too
            if (e.type == EventType::setpos)
                return checkPath (e.path, [&] (const PathPoint& p) { return finite (p.azimuth) && finite (p.elevation); });
            if (e.type == EventType::setwidth)
            {
                if (! widthOk (e.width))
                    return "width must be within 0 and 360 degrees";
                return checkPath (e.widthPath, [&] (const WidthPoint& p) { return widthOk (p.width); });
            }
            return {};
        }
    }

    juce::String checkEventPaths (const A3tData& d)
    {
        size_t points = 0;
        for (size_t i = 0; i < d.events.size(); ++i)
        {
            if (const auto error = checkEvent (d.events[i]); error.isNotEmpty())
                return "events[" + juce::String ((juce::int64) i) + "]: " + error;
            points += d.events[i].path.size() + d.events[i].widthPath.size();
        }
        if (points > (size_t) maxPathPointsPerFile)
            return juce::String ((juce::int64) points) + " path points in events; the cap is " + juce::String (maxPathPointsPerFile);
        return {};
    }

    juce::String checkValues (const A3tData& d)
    {
        if (const auto error = checkProvenance (d); error.isNotEmpty())
            return error;
        if (const auto error = checkTags (d.track); error.isNotEmpty())
            return error;
        if (const auto error = checkListSizes (d); error.isNotEmpty())
            return error;
        return checkEventPaths (d);
    }

    juce::int64 lengthFramesAt (const AudioInfo& audio, int sampleRate)
    {
        if (audio.sampleRate <= 0 || audio.lengthSeconds <= 0.0 || sampleRate <= 0)
            return 0;
        const auto sourceFrames = (juce::int64) std::llround (audio.lengthSeconds * audio.sampleRate);
        // av_rescale_rnd with AV_ROUND_NEAR_INF, for a positive count; Model stays free of libav.
        return (sourceFrames * sampleRate + audio.sampleRate / 2) / audio.sampleRate;
    }
}
