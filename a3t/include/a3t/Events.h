// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/NoteValue.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <optional>
#include <vector>

// A deck's planned events: one-shot movements and home-pose changes.
// Mirrors the a3events file of StemDeck, plus setpos/resetpos.
namespace a3t
{
    // Width is in degrees, as in StemDeck (0 to 360); the default is StemDeck's.
    constexpr double minElevationDegrees = 0.0, maxElevationDegrees = 90.0;
    constexpr double minWidthDegrees = 0.0;
    constexpr double maxWidthDegrees = 360.0;
    constexpr double defaultWidthDegrees = 60.0;

    enum class Shape { orbit, ping, rise, scat };
    enum class Origin { hand, prepared };
    enum class EventType { shot, setpos, resetpos, setwidth, resetwidth, unknown };

    // A shot's speed when none is given (a new shot, a missing or unknown one in a file): an ORBIT laps once a bar,
    // CROSS and SCAT hop every beat; RISE does not use it.
    constexpr NoteValue defaultRate (Shape shape) { return shape == Shape::orbit ? defaultLapRate : defaultHopRate; }

    // A path point; beatOffset counts from the event's own beat, in beats.
    struct PathPoint
    {
        double beatOffset = 0.0, azimuth = 0.0, elevation = 0.0;
    };

    struct WidthPoint
    {
        double beatOffset = 0.0, width = defaultWidthDegrees;
    };

    inline bool operator== (const PathPoint& a, const PathPoint& b)
    {
        return a.beatOffset == b.beatOffset && a.azimuth == b.azimuth && a.elevation == b.elevation;
    }

    inline bool operator== (const WidthPoint& a, const WidthPoint& b)
    {
        return a.beatOffset == b.beatOffset && a.width == b.width;
    }

    struct Event
    {
        EventType type = EventType::shot;
        int stem = 0;
        double beat = 0.0;
        bool active = true;
        Origin origin = Origin::hand;
        // Thumbs-up: the maintainer's mark "this one is good", set by hand in A3 Tunes' 3D edit view and kept with the
        // event. Written only when true. False means "not rated", never "not good": there is no thumbs-down. The
        // rules' own events are measured by the share that carries it, and a rules re-run keeps one that does.
        bool good = false;
        // shot
        Shape shape = Shape::orbit;
        double bars = 4.0;
        bool reversed = false;
        // One cycle per note value (an ORBIT lap, a CROSS or SCAT hop), whatever the shot's length.
        NoteValue speed = defaultRate (Shape::orbit);
        std::uint64_t seed = 0;
        // height modulation (2026-12-15), all about the stem's elevation while the shot runs: the base height, the
        // depth of the wave, one wave per note value (unset: one across the shot, as RISE rises once), and whether it
        // runs upside down. Unset base/depth: the shape's own (the home height; RISE its top, the others 0).
        std::optional<double> elevBase, elevDepth;
        std::optional<NoteValue> elevRate;
        bool elevInvert = false;
        // setpos
        double azimuth = 0.0, elevation = 0.0;
        std::vector<PathPoint> path;        // optional; setpos only
        // setwidth: the start value in degrees, 0..360, and an optional path
        double width = defaultWidthDegrees;
        std::vector<WidthPoint> widthPath;
        // unknown: the object as read
        juce::var raw;
    };

    bool operator== (const Event&, const Event&);

    constexpr int maxEvents = 512;
    // A path: offsets finite, strictly increasing, the first above 0 and the last at most maxPathBeats.
    constexpr int maxPathPoints = 256;
    constexpr double maxPathBeats = 4096.0;
    constexpr int maxPathPointsPerFile = 16384;

    // Unknown: returns raw unchanged.
    juce::var toVar (const Event&);
    // nullopt = skip (bad stem, non-finite beat, bad shape/origin/seed).
    std::optional<Event> eventFromVar (const juce::var&);

    double validBars (double);

    // Sorted by beat, then stem, then position-before-shot.
    class EventList
    {
    public:
        enum class Add { added, occupied, full };

        Add add (const Event&);
        const std::vector<Event>& events() const { return list; }
        bool remove (int index);
        // 0 = position (setpos, resetpos), 1 = shot, 2 = width (setwidth, resetwidth), 3 = unknown (never occupied).
        // A slot is (stem, beat, slotKind): one event each.
        static int slotKind (const Event&);

    private:
        std::vector<Event> list;
    };

    // The EventList order, for a vector built outside it; stable, never drops an event.
    void sortEvents (std::vector<Event>&);

    struct HomePose
    {
        double azimuth = 0.0, elevation = 0.0;
    };

    // `events` must be sorted as EventList sorts it: the scan runs backwards.
    // The last active position event of the stem at or before the beat;
    // a resetpos (or none) gives the stem's default.
    HomePose homePoseAt (const std::vector<Event>&, int stem, double beat, HomePose stemDefault);

    struct StemPose
    {
        double azimuth = 0.0, elevation = 0.0, width = defaultWidthDegrees;
    };

    // `events` sorted as above. Position and width are resolved on their own: the last active setpos/resetpos of the
    // stem at or before the beat decides azimuth and elevation, the last active setwidth/resetwidth the width. A
    // reset (or none) gives the default; a set gives its start value moved along its path, linear in beats, azimuth
    // by the shortest arc, held after the last point. The next event of its kind is later than the beat, so it has
    // already cut the path short.
    StemPose poseAt (const std::vector<Event>&, int stem, double beat, StemPose stemDefault);
}
