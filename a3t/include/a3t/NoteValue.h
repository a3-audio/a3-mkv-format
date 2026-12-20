// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <optional>
#include <string_view>

// How fast a shot moves, as a DAW's synced LFO or arpeggiator rate (decided 2026-12-20): one cycle -- an ORBIT
// lap, a CROSS or SCAT hop, a wave of the height -- per note value, so the same value moves at the same pace on a
// 2-bar and on a 16-bar shot. 4/4 is assumed, as everywhere in the project: a beat is a quarter, a bar four beats.
// Free of JUCE, so the players' audio code can use it.
namespace a3t
{
    // In order of length. T: a triplet, two thirds of the straight value; Dotted: three halves of it. Triplets and
    // dotted values exist from 1/32 to 1/2; from a bar up the values are straight.
    enum class NoteValue
    {
        thirtySecondTriplet, thirtySecond, sixteenthTriplet, thirtySecondDotted, sixteenth, eighthTriplet,
        sixteenthDotted, eighth, quarterTriplet, eighthDotted, quarter, halfTriplet, quarterDotted, half, halfDotted,
        oneBar, twoBars, fourBars, eightBars
    };

    enum class Feel { straight, triplet, dotted };

    // The defaults where nothing names a speed: a lap (ORBIT) once a bar, a hop (CROSS, SCAT) every beat.
    constexpr NoteValue defaultLapRate = NoteValue::oneBar, defaultHopRate = NoteValue::quarter;

    // An exact length in beats, num/den in lowest terms.
    struct Beats
    {
        int num = 1, den = 1;
        bool operator== (const Beats& o) const { return num == o.num && den == o.den; }
    };

    const std::array<NoteValue, 19>& allNoteValues();
    int indexOf (NoteValue);

    Beats beatsOf (NoteValue);
    double lengthInBeats (NoteValue);
    // The time one cycle takes on a grid whose bar lasts barSeconds (4/4).
    double cycleSeconds (NoteValue, double barSeconds);

    // The file's stable name: "1/32t" .. "1/2d", "1/1", "2/1", "4/1", "8/1" (whole notes; t triplet, d dotted).
    const char* noteValueToken (NoteValue);
    std::optional<NoteValue> noteValueFromToken (std::string_view);
    // What the screen shows: "1/4", "1/8T", "1/2.", "1 bar", "2 bars".
    const char* noteValueText (NoteValue);

    Feel feelOf (NoteValue);
    // Half the length, the feel kept; clamped at the shortest of that feel.
    NoteValue fasterNoteValue (NoteValue);
    // Twice the length, the feel kept; a triplet or dotted half becomes one bar; clamped at eight bars.
    NoteValue slowerNoteValue (NoteValue);
    // straight -> triplet -> dotted -> straight, of the same straight value; bars stay as they are.
    NoteValue nextFeel (NoteValue);

    // The note value nearest (as a ratio) to beatsPerHit, e.g. 0.25 for hits on every 16th; clamped to the set; a tie
    // goes to the shorter. Not a positive number: the quarter.
    NoteValue noteValueForSubdivision (double beatsPerHit);
    // `cycles` cycles across lengthBeats: the nearest note value -- what "N laps in this shot" is now.
    NoteValue noteValueForCycles (double lengthBeats, double cycles);
    // The value that is exactly this many beats, if one is.
    std::optional<NoteValue> noteValueOfBeats (double beats);
}
