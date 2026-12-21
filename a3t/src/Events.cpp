// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Events.h"
#include "a3t/Quantise.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>

namespace a3t
{
    namespace
    {
        constexpr int stemCount = 4;
        constexpr double defaultBars = 4.0;
        constexpr double barSet[] = { 0.25, 0.5, 1.0, 2.0, 4.0, 8.0 };
        // "ping" is the pad CROSS; the file keeps the word.
        const char* const shapeNames[] = { "orbit", "ping", "rise", "scat" };

        template <size_t N>
        double fromSet (const double (&set)[N], double value, double fallback)
        {
            return std::find (std::begin (set), std::end (set), value) != std::end (set) ? value : fallback;
        }

        std::optional<double> finiteNumber (const juce::var& v)
        {
            if (! v.isDouble() && ! v.isInt() && ! v.isInt64())
                return std::nullopt;
            const double value = v;
            if (! std::isfinite (value))
                return std::nullopt;
            return value;
        }

        std::optional<int> stemFrom (const juce::var& v)
        {
            const auto value = finiteNumber (v);
            if (! value || *value != std::floor (*value) || *value < 0.0 || *value >= (double) stemCount)
                return std::nullopt;
            return (int) *value;
        }

        std::optional<Shape> shapeFromName (const juce::String& name)
        {
            for (int i = 0; i < 4; ++i)
                if (name == shapeNames[i])
                    return (Shape) i;
            return std::nullopt;
        }

        std::optional<std::uint64_t> seedFromText (const juce::String& text)
        {
            if (text.isEmpty() || ! text.containsOnly ("0123456789") || text.length() > 20)
                return std::nullopt;
            try
            {
                return (std::uint64_t) std::stoull (text.toStdString());
            }
            catch (const std::exception&)
            {
                return std::nullopt;   // above 2^64 - 1
            }
        }

        bool hasAll (const juce::var& v, std::initializer_list<const char*> names)
        {
            return std::all_of (names.begin(), names.end(), [&] (const char* n) { return v.hasProperty (n); });
        }

        // Missing means hand/active, as the position events are written by the app only.
        std::optional<Origin> originFrom (const juce::var& v)
        {
            if (! v.hasProperty ("origin"))
                return Origin::hand;
            const auto name = v["origin"].toString();
            if (name == "hand")     return Origin::hand;
            if (name == "prepared") return Origin::prepared;
            return std::nullopt;
        }

        EventType typeFrom (const juce::var& v)
        {
            if (! v.hasProperty ("type"))
                return EventType::shot;
            const auto name = v["type"].toString();
            if (name == "shot")     return EventType::shot;
            if (name == "setpos")   return EventType::setpos;
            if (name == "resetpos") return EventType::resetpos;
            if (name == "setwidth") return EventType::setwidth;
            if (name == "resetwidth") return EventType::resetwidth;
            return EventType::unknown;
        }

        // A height in degrees, clamped to 0..90; absent or not a number: unset.
        std::optional<double> elevationFrom (const juce::var& v, const char* key)
        {
            const auto value = v.hasProperty (key) ? finiteNumber (v[key]) : std::nullopt;
            if (! value)
                return std::nullopt;
            return std::clamp (*value, minElevationDegrees, maxElevationDegrees);
        }

        // A note value's token; absent, not a string (a number of the retired x1/4..x4 set) or unknown: unset.
        std::optional<NoteValue> noteValueFrom (const juce::var& v, const char* key)
        {
            if (! v.hasProperty (key) || ! v[key].isString())
                return std::nullopt;
            return noteValueFromToken (v[key].toString().toStdString());
        }

        bool readShot (const juce::var& v, Event& e)
        {
            if (! hasAll (v, { "shape", "bars", "reversed", "seed" }))
                return false;
            const auto shape = shapeFromName (v["shape"].toString());
            const auto seed = seedFromText (v["seed"].toString());
            if (! shape || ! seed)
                return false;
            const auto bars = finiteNumber (v["bars"]);
            e.shape = *shape;
            e.bars = bars ? validBars (*bars) : defaultBars;
            e.reversed = (bool) v["reversed"];
            e.speed = noteValueFrom (v, "speed").value_or (defaultRate (*shape));
            e.seed = *seed;
            e.elevBase = elevationFrom (v, "elevBase");
            e.elevDepth = elevationFrom (v, "elevDepth");
            e.elevRate = noteValueFrom (v, "elevRate");
            e.elevInvert = v.hasProperty ("elevInvert") && (bool) v["elevInvert"];
            return true;
        }

        double clampedWidth (double width) { return std::clamp (width, minWidthDegrees, maxWidthDegrees); }

        // The valid prefix of a path: it ends at the first point that is malformed, not after the one before it, or
        // beyond maxPathBeats, and at maxPathPoints. Nothing is reordered.
        template <typename Point, typename ReadPoint>
        std::vector<Point> readPath (const juce::var& v, ReadPoint readPoint)
        {
            std::vector<Point> points;
            const auto* array = v["path"].getArray();
            if (array == nullptr)
                return points;
            double previous = 0.0;
            for (const auto& item : *array)
            {
                if ((int) points.size() >= maxPathPoints)
                    break;
                const auto offset = finiteNumber (item["beat"]);
                if (! item.isObject() || ! offset)
                    break;
                const auto beat = quantised (*offset);
                if (beat <= previous || beat > maxPathBeats)
                    break;
                const auto point = readPoint (item, beat);
                if (! point)
                    break;
                points.push_back (*point);
                previous = beat;
            }
            return points;
        }

        bool readSetpos (const juce::var& v, Event& e)
        {
            const auto azimuth = finiteNumber (v["azimuth"]);
            const auto elevation = finiteNumber (v["elevation"]);
            if (! azimuth || ! elevation)
                return false;
            e.azimuth = quantised (*azimuth);
            e.elevation = quantised (*elevation);
            e.path = readPath<PathPoint> (v, [] (const juce::var& item, double beat) -> std::optional<PathPoint> {
                const auto az = finiteNumber (item["azimuth"]);
                const auto el = finiteNumber (item["elevation"]);
                if (! az || ! el)
                    return std::nullopt;
                return PathPoint { beat, quantised (*az), quantised (*el) };
            });
            return true;
        }

        bool readSetwidth (const juce::var& v, Event& e)
        {
            const auto width = finiteNumber (v["width"]);
            if (! width)
                return false;
            e.width = clampedWidth (quantised (*width));
            e.widthPath = readPath<WidthPoint> (v, [] (const juce::var& item, double beat) -> std::optional<WidthPoint> {
                const auto w = finiteNumber (item["width"]);
                if (! w)
                    return std::nullopt;
                return WidthPoint { beat, clampedWidth (quantised (*w)) };
            });
            return true;
        }

        bool readTypeFields (const juce::var& v, Event& e)
        {
            switch (e.type)
            {
                case EventType::shot:    return readShot (v, e);
                case EventType::setpos:  return readSetpos (v, e);
                case EventType::setwidth: return readSetwidth (v, e);
                default:                 return true;
            }
        }

        bool sortsBefore (const Event& a, const Event& b)
        {
            if (a.beat != b.beat) return a.beat < b.beat;
            if (a.stem != b.stem) return a.stem < b.stem;
            return EventList::slotKind (a) < EventList::slotKind (b);
        }

        bool sameSlot (const Event& a, const Event& b)
        {
            const auto kind = EventList::slotKind (a);
            return kind != 3 && a.stem == b.stem && a.beat == b.beat && kind == EventList::slotKind (b);
        }
    }

    double validBars (double bars)   { return fromSet (barSet, bars, defaultBars); }

    bool operator== (const Event& a, const Event& b)
    {
        return a.type == b.type && a.stem == b.stem && a.beat == b.beat && a.active == b.active
            && a.origin == b.origin && a.good == b.good && a.shape == b.shape && a.bars == b.bars && a.reversed == b.reversed
            && a.speed == b.speed && a.seed == b.seed && a.elevBase == b.elevBase && a.elevDepth == b.elevDepth
            && a.elevRate == b.elevRate && a.elevInvert == b.elevInvert && a.azimuth == b.azimuth && a.elevation == b.elevation
            && a.width == b.width && a.path == b.path && a.widthPath == b.widthPath
            && juce::JSON::toString (a.raw, true) == juce::JSON::toString (b.raw, true);
    }

    namespace
    {
        // An event of a type this version does not know is kept whole, so a
        // newer file loses nothing on a round trip; stem and beat only place it.
        Event unknownEventFrom (const juce::var& v)
        {
            Event e;
            e.type = EventType::unknown;
            e.stem = stemFrom (v["stem"]).value_or (0);
            e.beat = finiteNumber (v["beat"]).value_or (0.0);
            e.active = v.hasProperty ("active") ? (bool) v["active"] : true;
            e.raw = v;
            return e;
        }
    }

    std::optional<Event> eventFromVar (const juce::var& v)
    {
        if (! v.isObject())
            return std::nullopt;
        if (typeFrom (v) == EventType::unknown)
            return unknownEventFrom (v);

        const auto stem = stemFrom (v["stem"]);
        const auto beat = finiteNumber (v["beat"]);
        const auto origin = originFrom (v);
        if (! stem || ! beat || ! origin)
            return std::nullopt;

        Event e;
        e.type = typeFrom (v);
        e.stem = *stem;
        e.beat = quantised (*beat);
        e.origin = *origin;
        e.active = v.hasProperty ("active") ? (bool) v["active"] : true;
        e.good = v["good"].isBool() && (bool) v["good"];
        if (e.type == EventType::unknown)
            e.raw = v;
        if (! readTypeFields (v, e))
            return std::nullopt;
        return e;
    }

    namespace
    {
        template <typename Point, typename WriteValues>
        juce::var pathVar (const std::vector<Point>& points, WriteValues writeValues)
        {
            juce::Array<juce::var> items;
            for (const auto& point : points)
            {
                auto* p = new juce::DynamicObject();
                p->setProperty ("beat", quantised (point.beatOffset));
                writeValues (*p, point);
                items.add (juce::var (p));
            }
            return juce::var (items);
        }
    }

    juce::var toVar (const Event& e)
    {
        if (e.type == EventType::unknown)
            return e.raw;

        auto* o = new juce::DynamicObject();
        static const char* const typeNames[] = { "shot", "setpos", "resetpos", "setwidth", "resetwidth" };
        o->setProperty ("type", typeNames[(int) e.type]);
        o->setProperty ("stem", e.stem);
        o->setProperty ("beat", quantised (e.beat));
        if (e.type == EventType::shot)
        {
            o->setProperty ("shape", shapeNames[(int) e.shape]);
            o->setProperty ("bars", validBars (e.bars));
            o->setProperty ("reversed", e.reversed);
            o->setProperty ("speed", noteValueToken (e.speed));
            o->setProperty ("seed", juce::String (std::to_string (e.seed)));
            if (e.elevBase)
                o->setProperty ("elevBase", quantised (*e.elevBase));
            if (e.elevDepth)
                o->setProperty ("elevDepth", quantised (*e.elevDepth));
            if (e.elevRate)
                o->setProperty ("elevRate", noteValueToken (*e.elevRate));
            if (e.elevInvert)
                o->setProperty ("elevInvert", true);
        }
        if (e.type == EventType::setpos)
        {
            o->setProperty ("azimuth", quantised (e.azimuth));
            o->setProperty ("elevation", quantised (e.elevation));
            if (! e.path.empty())
                o->setProperty ("path", pathVar (e.path, [] (juce::DynamicObject& p, const PathPoint& pt) {
                    p.setProperty ("azimuth", quantised (pt.azimuth));
                    p.setProperty ("elevation", quantised (pt.elevation));
                }));
        }
        if (e.type == EventType::setwidth)
        {
            o->setProperty ("width", quantised (e.width));
            if (! e.widthPath.empty())
                o->setProperty ("path", pathVar (e.widthPath, [] (juce::DynamicObject& p, const WidthPoint& pt) {
                    p.setProperty ("width", quantised (pt.width));
                }));
        }
        o->setProperty ("active", e.active);
        if (e.good)
            o->setProperty ("good", true);
        o->setProperty ("origin", e.origin == Origin::prepared ? "prepared" : "hand");
        return juce::var (o);
    }

    int EventList::slotKind (const Event& e)
    {
        switch (e.type)
        {
            case EventType::setpos:
            case EventType::resetpos: return 0;
            case EventType::shot:     return 1;
            case EventType::setwidth:
            case EventType::resetwidth: return 2;
            default:                  return 3;
        }
    }

    EventList::Add EventList::add (const Event& e)
    {
        if (std::any_of (list.begin(), list.end(), [&] (const Event& other) { return sameSlot (e, other); }))
            return Add::occupied;
        if ((int) list.size() >= maxEvents)
            return Add::full;
        const auto where = std::upper_bound (list.begin(), list.end(), e, sortsBefore);
        list.insert (where, e);
        return Add::added;
    }

    void sortEvents (std::vector<Event>& events)
    {
        std::stable_sort (events.begin(), events.end(), sortsBefore);
    }

    bool EventList::remove (int index)
    {
        if (index < 0 || index >= (int) list.size())
            return false;
        list.erase (list.begin() + index);
        return true;
    }

    HomePose homePoseAt (const std::vector<Event>& events, int stem, double beat, HomePose stemDefault)
    {
        for (auto it = events.rbegin(); it != events.rend(); ++it)
        {
            if (it->stem != stem || it->beat > beat || ! it->active || EventList::slotKind (*it) != 0)
                continue;
            if (it->type == EventType::resetpos)
                return stemDefault;
            return { it->azimuth, it->elevation };
        }
        return stemDefault;
    }

    namespace
    {
        double lerp (double a, double b, double t) { return a + (b - a) * t; }

        // The shortest way round: 170 to -170 goes through 180.
        double lerpAngle (double a, double b, double t)
        {
            double delta = std::fmod (b - a, 360.0);
            if (delta > 180.0)  delta -= 360.0;
            if (delta < -180.0) delta += 360.0;
            double result = std::fmod (a + delta * t, 360.0);
            if (result > 180.0)  result -= 360.0;
            if (result < -180.0) result += 360.0;
            return result;
        }

        // The point before the offset and the one after it; `from` is the start value at offset 0.
        template <typename Point, typename Blend>
        auto samplePath (const std::vector<Point>& path, Point from, double offset, Blend blend)
        {
            Point previous = from;
            for (const auto& point : path)
            {
                if (offset < point.beatOffset)
                    return blend (previous, point, (offset - previous.beatOffset) / (point.beatOffset - previous.beatOffset));
                previous = point;
            }
            return blend (previous, previous, 0.0);
        }

        void applyPosition (const Event& e, double beat, StemPose& pose)
        {
            const PathPoint start { 0.0, e.azimuth, e.elevation };
            const auto at = samplePath (e.path, start, beat - e.beat, [] (const PathPoint& a, const PathPoint& b, double t) {
                return PathPoint { 0.0, lerpAngle (a.azimuth, b.azimuth, t), lerp (a.elevation, b.elevation, t) };
            });
            pose.azimuth = at.azimuth;
            pose.elevation = at.elevation;
        }

        void applyWidth (const Event& e, double beat, StemPose& pose)
        {
            const WidthPoint start { 0.0, e.width };
            pose.width = samplePath (e.widthPath, start, beat - e.beat, [] (const WidthPoint& a, const WidthPoint& b, double t) {
                return WidthPoint { 0.0, lerp (a.width, b.width, t) };
            }).width;
        }
    }

    StemPose poseAt (const std::vector<Event>& events, int stem, double beat, StemPose stemDefault)
    {
        StemPose pose = stemDefault;
        bool positionDone = false, widthDone = false;
        for (auto it = events.rbegin(); it != events.rend() && ! (positionDone && widthDone); ++it)
        {
            if (it->stem != stem || it->beat > beat || ! it->active)
                continue;
            const auto kind = EventList::slotKind (*it);
            if (kind == 0 && ! positionDone)
            {
                positionDone = true;
                if (it->type == EventType::setpos)
                    applyPosition (*it, beat, pose);
            }
            else if (kind == 2 && ! widthDone)
            {
                widthDone = true;
                if (it->type == EventType::setwidth)
                    applyWidth (*it, beat, pose);
            }
        }
        return pose;
    }
}
