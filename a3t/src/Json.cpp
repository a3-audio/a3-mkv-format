// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Json.h"

#include "a3t/Limits.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace a3t
{
    namespace
    {
        // ---- reading helpers: a bad or missing field gives the fallback ----

        bool isNumber (const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

        bool isFiniteNumber (const juce::var& v)
        {
            return isNumber (v) && std::isfinite (static_cast<double> (v));
        }

        double numberOr (const juce::var& v, double fallback)
        {
            return isFiniteNumber (v) ? quantised (static_cast<double> (v)) : fallback;
        }

        bool boolOr (const juce::var& v, bool fallback) { return v.isBool() ? static_cast<bool> (v) : fallback; }

        juce::String stringOr (const juce::var& v) { return v.isString() ? v.toString() : juce::String(); }

        juce::var makeObject (juce::DynamicObject* o) { return juce::var (o); }

        // v1.2 strings: present only when stored as a string. A value of another type is not read; it stays
        // among the unknown keys (see withStringKeys), so it survives a rewrite and checkProvenance can name it.
        std::optional<juce::String> optionalString (const juce::var& v, const char* key)
        {
            const auto value = v[key];
            return value.isString() ? std::optional<juce::String> (value.toString()) : std::nullopt;
        }

        // `known`, plus those of `strings` the object holds as strings.
        juce::StringArray withStringKeys (juce::StringArray known, const juce::var& v,
                                          std::initializer_list<const char*> strings)
        {
            for (const auto* key : strings)
                if (v[key].isString())
                    known.add (key);
            return known;
        }

        bool keptAsUnknown (const juce::var& extra, const char* key)
        {
            const auto* object = extra.getDynamicObject();
            return object != nullptr && object->hasProperty (key);
        }

        void setIfPresent (juce::DynamicObject& o, const char* key, const std::optional<juce::String>& value)
        {
            if (value)
                o.setProperty (key, *value);
        }

        // ---- enums ----

        const char* kindName (Cue::Kind k)
        {
            switch (k)
            {
                case Cue::Kind::hot: return "hot";
                case Cue::Kind::memory: return "memory";
                case Cue::Kind::load: return "load";
            }
            return "memory";
        }

        const juce::StringArray phraseKinds { "intro", "up", "down", "chorus", "bridge", "outro" };
        const juce::StringArray phraseMoods { "high", "mid", "low" };

        // ---- audio ----

        juce::var audioToVar (const AudioInfo& a)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("sampleRate", a.sampleRate);
            o->setProperty ("bitDepth", a.bitDepth);
            o->setProperty ("channels", a.channels);
            o->setProperty ("bitrate", a.bitrate);
            o->setProperty ("codec", a.codec);
            o->setProperty ("source", a.source);
            o->setProperty ("lengthSeconds", quantised (a.lengthSeconds));
            return makeObject (o);
        }

        AudioInfo audioFromVar (const juce::var& v)
        {
            AudioInfo a;
            a.sampleRate = intOr (v["sampleRate"], 0);
            a.bitDepth = intOr (v["bitDepth"], 0);
            a.channels = intOr (v["channels"], 0);
            a.bitrate = static_cast<juce::int64> (std::clamp (numberOr (v["bitrate"], 0.0), -9e18, 9e18));
            a.codec = stringOr (v["codec"]);
            a.source = stringOr (v["source"]);
            a.lengthSeconds = numberOr (v["lengthSeconds"], 0.0);
            return a;
        }

        // ---- track ----

        const juce::StringArray knownTrackKeys {
            "title", "artist", "album", "albumArtist", "genre", "label", "remixer", "composer",
            "lyricist", "year", "trackNo", "discNo", "comment", "isrc", "rating", "colour",
            "playCount", "dateAdded", "myTags", "source", "audio", "gainDb" };

        juce::var tagsToVar (const juce::StringArray& tags)
        {
            juce::Array<juce::var> arr;
            for (const auto& t : tags)
                arr.add (t);
            return arr;
        }

        juce::StringArray tagsFromVar (const juce::var& v)
        {
            juce::StringArray tags;
            if (auto* arr = v.getArray())
                for (const auto& t : *arr)
                    if (t.isString() && tags.size() < maxMyTags)
                        tags.add (t.toString());
            return tags;
        }

        // ---- source tags (v1.3) ----

        juce::var sourceTagsToVar (const std::vector<SourceTag>& tags)
        {
            juce::Array<juce::var> arr;
            for (const auto& tag : tags)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty ("name", tag.name);
                o->setProperty ("value", tag.value);
                copyUnknown (*o, tag.extra);
                arr.add (makeObject (o));
            }
            return arr;
        }

        // The list as stored, or nothing when it is not a list of objects with a string name and a string value; then
        // the whole key stays among the track's unknown keys, so it survives a rewrite and checkTags can name it.
        std::optional<std::vector<SourceTag>> sourceTagsFromVar (const juce::var& v)
        {
            const auto* arr = v.getArray();
            if (arr == nullptr)
                return std::nullopt;
            std::vector<SourceTag> tags;
            for (int i = 0; i < std::min (arr->size(), maxSourceTags); ++i)
            {
                const auto& entry = arr->getReference (i);
                if (entry.getDynamicObject() == nullptr || ! entry["name"].isString() || ! entry["value"].isString())
                    return std::nullopt;
                tags.push_back ({ entry["name"].toString(), entry["value"].toString(), unknownKeys (entry, { "name", "value" }) });
            }
            return tags;
        }

        juce::var sourceToVar (const TrackInfo& t)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("service", t.sourceService);
            o->setProperty ("id", t.sourceId);
            return makeObject (o);
        }

        void setTrackStrings (juce::DynamicObject& o, const TrackInfo& t)
        {
            o.setProperty ("title", t.title);
            o.setProperty ("artist", t.artist);
            o.setProperty ("album", t.album);
            o.setProperty ("albumArtist", t.albumArtist);
            o.setProperty ("genre", t.genre);
            o.setProperty ("label", t.label);
            o.setProperty ("remixer", t.remixer);
            o.setProperty ("composer", t.composer);
            o.setProperty ("lyricist", t.lyricist);
            o.setProperty ("comment", t.comment);
            o.setProperty ("isrc", t.isrc);
            o.setProperty ("colour", t.colour);
            o.setProperty ("dateAdded", t.dateAdded);
        }

        void setTrackNumbers (juce::DynamicObject& o, const TrackInfo& t)
        {
            o.setProperty ("year", t.year);
            o.setProperty ("trackNo", t.trackNo);
            o.setProperty ("discNo", t.discNo);
            o.setProperty ("rating", t.rating);
            o.setProperty ("playCount", t.playCount);
            o.setProperty ("gainDb", quantised (t.gainDb));
        }

        void readTrackStrings (TrackInfo& t, const juce::var& v)
        {
            t.title = stringOr (v["title"]);
            t.artist = stringOr (v["artist"]);
            t.album = stringOr (v["album"]);
            t.albumArtist = stringOr (v["albumArtist"]);
            t.genre = stringOr (v["genre"]);
            t.label = stringOr (v["label"]);
            t.remixer = stringOr (v["remixer"]);
            t.composer = stringOr (v["composer"]);
            t.lyricist = stringOr (v["lyricist"]);
            t.comment = stringOr (v["comment"]);
            t.isrc = stringOr (v["isrc"]);
            t.colour = stringOr (v["colour"]);
            t.dateAdded = stringOr (v["dateAdded"]);
        }

        void readTrackNumbers (TrackInfo& t, const juce::var& v)
        {
            t.year = intOr (v["year"], 0);
            t.trackNo = intOr (v["trackNo"], 0);
            t.discNo = intOr (v["discNo"], 0);
            t.rating = std::clamp (intOr (v["rating"], 0), 0, 5);
            t.playCount = intOr (v["playCount"], 0);
            t.gainDb = numberOr (v["gainDb"], 0.0);
        }

        // ---- analysis ----

        juce::var keyToVar (const Key& k)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("camelot", k.camelot);
            o->setProperty ("musical", k.musical);
            o->setProperty ("confidence", quantised (k.confidence));
            copyUnknown (*o, k.extra);
            return makeObject (o);
        }

        Key keyFromVar (const juce::var& v)
        {
            Key k;
            k.camelot = stringOr (v["camelot"]);
            k.musical = stringOr (v["musical"]);
            k.confidence = numberOr (v["confidence"], 0.0);
            k.extra = unknownKeys (v, { "camelot", "musical", "confidence" });
            return k;
        }

        juce::var gridToVar (const Grid& g)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("firstBeat", quantised (g.firstBeat));
            o->setProperty ("bpm", quantised (g.bpm));
            o->setProperty ("beatsPerBar", g.beatsPerBar);
            o->setProperty ("gridVersion", g.gridVersion);
            o->setProperty ("corrected", g.corrected);
            setIfPresent (*o, "method", g.method);
            copyUnknown (*o, g.extra);
            return makeObject (o);
        }

        Grid gridFromVar (const juce::var& v)
        {
            Grid g;
            g.firstBeat = numberOr (v["firstBeat"], g.firstBeat);
            g.bpm = numberOr (v["bpm"], g.bpm);
            g.beatsPerBar = intOr (v["beatsPerBar"], g.beatsPerBar);
            g.gridVersion = intOr (v["gridVersion"], g.gridVersion);
            g.corrected = boolOr (v["corrected"], g.corrected);
            g.method = optionalString (v, "method");
            g.extra = unknownKeys (v, withStringKeys ({ "firstBeat", "bpm", "beatsPerBar", "gridVersion", "corrected" },
                                                      v, { "method" }));
            return g;
        }

        juce::var loudnessToVar (const Loudness& l)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("lufs", quantised (l.lufs));
            o->setProperty ("peakDb", quantised (l.peakDb));
            copyUnknown (*o, l.extra);
            return makeObject (o);
        }

        Loudness loudnessFromVar (const juce::var& v)
        {
            Loudness l;
            l.lufs = numberOr (v["lufs"], 0.0);
            l.peakDb = numberOr (v["peakDb"], 0.0);
            l.extra = unknownKeys (v, { "lufs", "peakDb" });
            return l;
        }

        juce::var attachmentRefToVar (const AttachmentRef& r)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("attachment", r.attachment);
            o->setProperty ("version", r.version);
            copyUnknown (*o, r.extra);
            return makeObject (o);
        }

        AttachmentRef attachmentRefFromVar (const juce::var& v)
        {
            AttachmentRef r;
            r.attachment = stringOr (v["attachment"]);
            r.version = intOr (v["version"], 0);
            r.extra = unknownKeys (v, { "attachment", "version" });
            return r;
        }

        juce::var analysisToVarImpl (const Analysis& a)
        {
            auto* o = new juce::DynamicObject();
            if (a.bpm)
                o->setProperty ("bpm", quantised (*a.bpm));
            if (a.key)
                o->setProperty ("key", keyToVar (*a.key));
            if (a.grid)
                o->setProperty ("grid", gridToVar (*a.grid));
            if (a.loudness)
                o->setProperty ("loudness", loudnessToVar (*a.loudness));
            if (a.waveform)
                o->setProperty ("waveform", attachmentRefToVar (*a.waveform));
            if (a.sections)
                o->setProperty ("sections", attachmentRefToVar (*a.sections));
            if (a.levels)
                o->setProperty ("levels", attachmentRefToVar (*a.levels));
            copyUnknown (*o, a.extra);
            return makeObject (o);
        }

        Analysis analysisFromVarImpl (const juce::var& v)
        {
            Analysis a;
            if (isFiniteNumber (v["bpm"]))
                a.bpm = numberOr (v["bpm"], 0.0);
            if (v["key"].getDynamicObject() != nullptr)
                a.key = keyFromVar (v["key"]);
            if (v["grid"].getDynamicObject() != nullptr)
                a.grid = gridFromVar (v["grid"]);
            if (v["loudness"].getDynamicObject() != nullptr)
                a.loudness = loudnessFromVar (v["loudness"]);
            if (v["waveform"].getDynamicObject() != nullptr)
                a.waveform = attachmentRefFromVar (v["waveform"]);
            if (v["sections"].getDynamicObject() != nullptr)
                a.sections = attachmentRefFromVar (v["sections"]);
            if (v["levels"].getDynamicObject() != nullptr)
                a.levels = attachmentRefFromVar (v["levels"]);
            a.extra = unknownKeys (v, { "bpm", "key", "grid", "loudness", "waveform", "sections", "levels" });
            return a;
        }

        // ---- stem source (v1.2) ----

        juce::var stemSourceToVar (const StemSource& s)
        {
            auto* o = new juce::DynamicObject();
            // A method of another type was kept among the unknown keys; copyUnknown writes it back.
            if (! keptAsUnknown (s.extra, "method"))
                o->setProperty ("method", s.method);
            setIfPresent (*o, "modelSet", s.modelSet);
            setIfPresent (*o, "separatorVersion", s.separatorVersion);
            setIfPresent (*o, "createdAt", s.createdAt);
            copyUnknown (*o, s.extra);
            return makeObject (o);
        }

        StemSource stemSourceFromVar (const juce::var& v)
        {
            StemSource s;
            s.method = stringOr (v["method"]);
            if (s.method == retiredStemSourceMethod)
                s.method = "unknown";
            s.modelSet = optionalString (v, "modelSet");
            s.separatorVersion = optionalString (v, "separatorVersion");
            s.createdAt = optionalString (v, "createdAt");
            s.extra = unknownKeys (v, withStringKeys ({}, v, { "method", "modelSet", "separatorVersion", "createdAt" }));
            return s;
        }

        // ---- cues, loops, phrases ----

        bool validSlot (int slot) { return slot >= 0 && slot < 16; }

        juce::var cueToVar (const Cue& c)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("kind", kindName (c.kind));
            if (c.kind == Cue::Kind::hot)
                o->setProperty ("slot", c.slot);
            o->setProperty ("time", quantised (c.time));
            if (c.kind != Cue::Kind::load)
            {
                o->setProperty ("colour", c.colour);
                o->setProperty ("name", c.name);
            }
            copyUnknown (*o, c.extra);
            return makeObject (o);
        }

        std::optional<Cue> cueFromVar (const juce::var& v)
        {
            if (! isFiniteNumber (v["time"]))
                return std::nullopt;
            const auto kind = v["kind"].toString();
            Cue c;
            if (kind == "hot") c.kind = Cue::Kind::hot;
            else if (kind == "memory") c.kind = Cue::Kind::memory;
            else if (kind == "load") c.kind = Cue::Kind::load;
            else return std::nullopt;

            if (c.kind == Cue::Kind::hot)
            {
                c.slot = intOr (v["slot"], -1);
                if (! validSlot (c.slot))
                    return std::nullopt;
            }
            c.time = numberOr (v["time"], 0.0);
            c.colour = stringOr (v["colour"]);
            c.name = stringOr (v["name"]);
            c.extra = unknownKeys (v, { "kind", "slot", "time", "colour", "name" });
            return c;
        }

        juce::var loopToVar (const Loop& l)
        {
            auto* o = new juce::DynamicObject();
            if (l.slot >= 0)
                o->setProperty ("slot", l.slot);
            o->setProperty ("in", quantised (l.in));
            o->setProperty ("out", quantised (l.out));
            o->setProperty ("colour", l.colour);
            o->setProperty ("name", l.name);
            o->setProperty ("active", l.active);
            copyUnknown (*o, l.extra);
            return makeObject (o);
        }

        std::optional<Loop> loopFromVar (const juce::var& v)
        {
            if (! isFiniteNumber (v["in"]) || ! isFiniteNumber (v["out"]))
                return std::nullopt;
            Loop l;
            if (v.hasProperty ("slot"))
            {
                l.slot = intOr (v["slot"], -1);
                if (! validSlot (l.slot))
                    return std::nullopt;
            }
            l.in = numberOr (v["in"], 0.0);
            l.out = numberOr (v["out"], 0.0);
            l.colour = stringOr (v["colour"]);
            l.name = stringOr (v["name"]);
            l.active = boolOr (v["active"], false);
            l.extra = unknownKeys (v, { "slot", "in", "out", "colour", "name", "active" });
            return l;
        }

        juce::var phraseToVar (const Phrase& p)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("start", quantised (p.start));
            o->setProperty ("end", quantised (p.end));
            o->setProperty ("kind", phraseKinds[static_cast<int> (p.kind)]);
            o->setProperty ("mood", phraseMoods[static_cast<int> (p.mood)]);
            o->setProperty ("label", p.label);
            copyUnknown (*o, p.extra);
            return makeObject (o);
        }

        std::optional<Phrase> phraseFromVar (const juce::var& v)
        {
            const int kind = phraseKinds.indexOf (v["kind"].toString());
            const int mood = phraseMoods.indexOf (v["mood"].toString());
            if (kind < 0 || mood < 0 || ! isFiniteNumber (v["start"]) || ! isFiniteNumber (v["end"]))
                return std::nullopt;
            Phrase p;
            p.kind = static_cast<Phrase::Kind> (kind);
            p.mood = static_cast<Phrase::Mood> (mood);
            p.start = numberOr (v["start"], 0.0);
            p.end = numberOr (v["end"], 0.0);
            p.label = stringOr (v["label"]);
            p.extra = unknownKeys (v, { "start", "end", "kind", "mood", "label" });
            return p;
        }

        // ---- lists ----

        template <typename T, typename ToVar>
        juce::var listToVar (const std::vector<T>& items, ToVar toVar)
        {
            juce::Array<juce::var> arr;
            for (const auto& i : items)
                arr.add (toVar (i));
            return arr;
        }

        template <typename T, typename FromVar>
        std::vector<T> listFromVar (const juce::var& v, FromVar fromVar, size_t cap = SIZE_MAX)
        {
            std::vector<T> out;
            if (auto* arr = v.getArray())
                for (const auto& item : *arr)
                    if (auto parsedItem = fromVar (item))
                    {
                        if (out.size() >= cap)
                            break;
                        out.push_back (*parsedItem);
                    }
            return out;
        }

        // The structure of a JSON text, counted byte by byte outside strings (the characters that matter are ASCII,
        // so UTF-8 needs no decoding): the first limit it breaks, or empty. Every ':' directly inside an object counts
        // as a key, the last string before it as its name, whatever stands between them: JUCE skips any character
        // iswspace() accepts there (0x09 to 0x0D, and Unicode spaces in a UTF-8 locale), so no whitespace list is kept.
        struct ShapeLimits
        {
            int depth, separators, objectKeys, distinctKeys;
        };
        constexpr ShapeLimits a3tJsonShape { maxJsonDepth, maxJsonSeparators, maxJsonObjectKeys, maxJsonDistinctKeys };

        juce::String jsonShapeProblem (const juce::String& text, const ShapeLimits& limits)
        {
            const auto* bytes = text.toRawUTF8();
            const auto size = text.getNumBytesAsUTF8();
            std::vector<int> keysPerLevel;   // per open container: its key count, or -1 for an array
            std::unordered_set<std::string_view> distinctKeys;
            std::string_view lastString;
            bool stringPending = false;   // a string ended since the last structural character
            int separators = 0;
            for (size_t i = 0; i < size; ++i)
            {
                const auto c = bytes[i];
                if (c == '"' || c == '\'')   // JUCE's parser takes '...' strings as well as "..."
                {
                    const auto start = ++i;
                    while (i < size && bytes[i] != c)
                        i += bytes[i] == '\\' ? 2 : 1;
                    lastString = std::string_view (bytes + start, std::min (i, size) - start);
                    stringPending = true;
                    continue;
                }
                const auto keyBefore = stringPending;
                if (c == '[' || c == '{' || c == ']' || c == '}' || c == ',' || c == ':')
                    stringPending = false;
                if (c == '[' || c == '{')
                {
                    if ((int) keysPerLevel.size() >= limits.depth)
                        return "it nests deeper than " + juce::String (limits.depth);
                    keysPerLevel.push_back (c == '{' ? 0 : -1);
                }
                else if ((c == ']' || c == '}') && ! keysPerLevel.empty())
                    keysPerLevel.pop_back();
                else if (c == ',' || c == ':')
                {
                    if (++separators > limits.separators)
                        return "it has more than " + juce::String (limits.separators) + " values";
                    if (c != ':' || keysPerLevel.empty() || keysPerLevel.back() < 0)
                        continue;
                    // Each string is hashed at most once, so hashing stays within the length of the text.
                    if (! keyBefore)
                        return "a ':' in an object has no key before it";
                    if (++keysPerLevel.back() > limits.objectKeys)
                        return "an object has more than " + juce::String (limits.objectKeys) + " keys";
                    if (distinctKeys.insert (lastString).second && (int) distinctKeys.size() > limits.distinctKeys)
                        return "it has more than " + juce::String (limits.distinctKeys) + " distinct keys";
                }
            }
            return {};
        }

        bool nestsTooDeepImpl (const juce::String& text)
        {
            constexpr int maxDepth = maxJsonDepth;
            int depth = 0;
            juce::juce_wchar quote = 0;   // the character that opened the current string; 0 outside one
            bool escaped = false;
            for (auto c : text)
            {
                if (quote != 0)
                {
                    if (escaped) escaped = false;
                    else if (c == '\\') escaped = true;
                    else if (c == quote) quote = 0;
                    continue;
                }
                // JUCE's parser takes '...' strings as well as "...".
                if (c == '"' || c == '\'') quote = c;
                else if (c == '[' || c == '{') { if (++depth > maxDepth) return true; }
                else if (c == ']' || c == '}') --depth;
            }
            return false;
        }

        const juce::StringArray knownTopKeys {
            "version", "uuid", "revision", "track", "analysis", "stems", "cues", "loops", "phrases", "events" };

        // A list with more entries the reader would take than it keeps: how many, for verify and a rewrite to refuse.
        // Entries the reader skips anyway (a cue without a time, ...) do not count, so the report agrees with the cap.
        template <typename Takes>
        void noteOverflow (const juce::var& list, const char* where, int cap, Takes takes, juce::StringArray& overLimit)
        {
            const auto* arr = list.getArray();
            if (arr == nullptr || arr->size() <= cap)
                return;
            const auto taken = std::count_if (arr->begin(), arr->end(), takes);
            if (taken > cap)
                overLimit.add (juce::String (where) + " has " + juce::String ((juce::int64) taken) + " entries; the cap is "
                               + juce::String (cap));
        }

        // The path points of the events the reader takes, in all: a file may carry maxPathPointsPerFile.
        void notePathPointOverflow (const juce::var& events, juce::StringArray& overLimit)
        {
            const auto* arr = events.getArray();
            if (arr == nullptr)
                return;
            juce::int64 points = 0;
            int taken = 0;
            for (const auto& item : *arr)
            {
                const auto event = eventFromVar (item);
                if (! event || taken++ >= maxEvents)
                    continue;
                points += (juce::int64) (event->path.size() + event->widthPath.size());
            }
            if (points > maxPathPointsPerFile)
                overLimit.add ("events carry " + juce::String (points) + " path points; the cap is " + juce::String (maxPathPointsPerFile));
        }

        juce::StringArray overflowsOf (const juce::var& v)
        {
            const auto isTag = [] (const juce::var& e) {
                return e.getDynamicObject() != nullptr && e["name"].isString() && e["value"].isString();
            };
            juce::StringArray overLimit;
            noteOverflow (v["track"]["tags"], "track.tags", maxSourceTags, isTag, overLimit);
            noteOverflow (v["track"]["myTags"], "track.myTags", maxMyTags, [] (const juce::var& e) { return e.isString(); }, overLimit);
            noteOverflow (v["cues"], "cues", maxCues, [] (const juce::var& e) { return cueFromVar (e).has_value(); }, overLimit);
            noteOverflow (v["loops"], "loops", maxLoops, [] (const juce::var& e) { return loopFromVar (e).has_value(); }, overLimit);
            noteOverflow (v["phrases"], "phrases", maxPhrases, [] (const juce::var& e) { return phraseFromVar (e).has_value(); }, overLimit);
            noteOverflow (v["events"], "events", maxEvents, [] (const juce::var& e) { return eventFromVar (e).has_value(); }, overLimit);
            notePathPointOverflow (v["events"], overLimit);
            return overLimit;
        }

        A3tData dataFromObject (const juce::var& v)
        {
            A3tData d;
            d.uuid = stringOr (v["uuid"]);
            d.revision = intOr (v["revision"], 0);
            d.track = trackFromVar (v["track"]);
            d.analysis = analysisFromVar (v["analysis"]);
            if (v["stemSource"].getDynamicObject() != nullptr)
                d.stemSource = stemSourceFromVar (v["stemSource"]);
            d.stems = stemsFromVar (v["stems"]);
            d.cues = cuesFromVar (v["cues"]);
            d.loops = loopsFromVar (v["loops"]);
            d.phrases = phrasesFromVar (v["phrases"]);
            d.events = eventsFromVar (v["events"]);
            // A stemSource that is not an object stays an unknown key, for checkProvenance to name.
            auto known = knownTopKeys;
            if (d.stemSource)
                known.add ("stemSource");
            d.extra = unknownKeys (v, known);
            return d;
        }
    }

    int intOr (const juce::var& v, int fallback)
    {
        if (! isFiniteNumber (v))
            return fallback;
        return static_cast<int> (std::clamp (static_cast<double> (v), -2147483648.0, 2147483647.0));
    }

    juce::var unknownKeys (const juce::var& obj, const juce::StringArray& known)
    {
        auto* src = obj.getDynamicObject();
        if (src == nullptr)
            return {};
        auto* out = new juce::DynamicObject();
        juce::var result (out);
        for (const auto& p : src->getProperties())
            if (! known.contains (p.name.toString()))
                out->setProperty (p.name, p.value);
        return out->getProperties().size() > 0 ? result : juce::var();
    }

    void copyUnknown (juce::DynamicObject& target, const juce::var& extra)
    {
        auto* src = extra.getDynamicObject();
        if (src == nullptr)
            return;
        for (const auto& p : src->getProperties())
            if (! target.hasProperty (p.name))
                target.setProperty (p.name, p.value);
    }

    juce::var stemsToVar (const std::array<StemLabel, numStems>& stems)
    {
        juce::Array<juce::var> arr;
        for (const auto& s : stems)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("label", s.label);
            o->setProperty ("colour", s.colour);
            copyUnknown (*o, s.extra);
            arr.add (makeObject (o));
        }
        return arr;
    }

    std::array<StemLabel, numStems> stemsFromVar (const juce::var& v)
    {
        std::array<StemLabel, numStems> stems;
        auto* arr = v.getArray();
        if (arr == nullptr)
            return stems;
        for (int i = 0; i < numStems && i < arr->size(); ++i)
        {
            auto& s = stems[static_cast<size_t> (i)];
            s.label = stringOr ((*arr)[i]["label"]);
            s.colour = stringOr ((*arr)[i]["colour"]);
            s.extra = unknownKeys ((*arr)[i], { "label", "colour" });
        }
        return stems;
    }

    juce::var cuesToVar (const std::vector<Cue>& v) { return listToVar (v, cueToVar); }
    std::vector<Cue> cuesFromVar (const juce::var& v) { return listFromVar<Cue> (v, cueFromVar, maxCues); }
    juce::var loopsToVar (const std::vector<Loop>& v) { return listToVar (v, loopToVar); }
    std::vector<Loop> loopsFromVar (const juce::var& v) { return listFromVar<Loop> (v, loopFromVar, maxLoops); }
    juce::var phrasesToVar (const std::vector<Phrase>& v) { return listToVar (v, phraseToVar); }
    std::vector<Phrase> phrasesFromVar (const juce::var& v) { return listFromVar<Phrase> (v, phraseFromVar, maxPhrases); }
    juce::var eventsToVar (const std::vector<Event>& v) { return listToVar (v, [] (const Event& e) { return toVar (e); }); }
    std::vector<Event> eventsFromVar (const juce::var& v) { return listFromVar<Event> (v, eventFromVar, maxEvents); }
    juce::var analysisToVar (const Analysis& a) { return analysisToVarImpl (a); }
    Analysis analysisFromVar (const juce::var& v) { return analysisFromVarImpl (v); }
    bool nestsTooDeep (const juce::String& text) { return nestsTooDeepImpl (text); }

    juce::String jsonLimitProblem (const juce::String& json)
    {
        const auto bytes = (juce::int64) json.getNumBytesAsUTF8();
        if (bytes > maxJsonBytes)
            return "the JSON text is " + juce::String (bytes) + " bytes; the cap is " + juce::String (maxJsonBytes);
        return jsonShapeProblem (json, a3tJsonShape);
    }

    juce::String levelsShapeProblem (const juce::String& text)
    {
        // A levels document holds a few keys and long lists of numbers: six hours of windows are 1728000 values.
        constexpr ShapeLimits levelsLimits { 8, 1 << 21, 64, 64 };
        return jsonShapeProblem (text, levelsLimits);
    }

    juce::var trackToVar (const TrackInfo& t)
    {
        auto* o = new juce::DynamicObject();
        setTrackStrings (*o, t);
        setTrackNumbers (*o, t);
        o->setProperty ("myTags", tagsToVar (t.myTags));
        if (t.sourceService.isNotEmpty() || t.sourceId.isNotEmpty())
            o->setProperty ("source", sourceToVar (t));
        o->setProperty ("audio", audioToVar (t.audio));
        // Last, where an older reader that keeps it as an unknown key writes it back.
        if (! t.tags.empty())
            o->setProperty ("tags", sourceTagsToVar (t.tags));
        copyUnknown (*o, t.trackExtra);
        return makeObject (o);
    }

    TrackInfo trackFromVar (const juce::var& v)
    {
        TrackInfo t;
        readTrackStrings (t, v);
        readTrackNumbers (t, v);
        t.myTags = tagsFromVar (v["myTags"]);
        t.sourceService = stringOr (v["source"]["service"]);
        t.sourceId = stringOr (v["source"]["id"]);
        t.audio = audioFromVar (v["audio"]);
        auto known = knownTrackKeys;
        if (auto tags = sourceTagsFromVar (v["tags"]))
        {
            t.tags = std::move (*tags);
            known.add ("tags");
        }
        t.trackExtra = unknownKeys (v, known);
        return t;
    }

    Loaded parse (const juce::String& json)
    {
        Loaded out;
        out.status = Status::damaged;

        if (jsonLimitProblem (json).isNotEmpty())
            return out;

        juce::var v;
        if (juce::JSON::parse (json, v).failed() || v.getDynamicObject() == nullptr)
            return out;

        const auto version = v["version"];
        if (! (version.isInt() || version.isInt64()))
            return out;
        const auto major = static_cast<juce::int64> (version);
        if (major > formatVersion)
        {
            out.status = Status::newer;
            return out;
        }
        if (major < 1)
            return out;

        out.data = dataFromObject (v);
        out.overLimit = overflowsOf (v);
        out.status = Status::ok;
        return out;
    }

    juce::String serialise (const A3tData& d)
    {
        auto* o = new juce::DynamicObject();
        juce::var root (o);
        o->setProperty ("version", formatVersion);
        o->setProperty ("uuid", d.uuid);
        o->setProperty ("revision", d.revision);
        o->setProperty ("track", trackToVar (d.track));
        o->setProperty ("analysis", analysisToVar (d.analysis));
        if (d.stemSource)
            o->setProperty ("stemSource", stemSourceToVar (*d.stemSource));
        o->setProperty ("stems", stemsToVar (d.stems));
        o->setProperty ("cues", cuesToVar (d.cues));
        o->setProperty ("loops", loopsToVar (d.loops));
        o->setProperty ("phrases", phrasesToVar (d.phrases));
        o->setProperty ("events", eventsToVar (d.events));
        copyUnknown (*o, d.extra);
        return juce::JSON::toString (root, false);
    }
}
