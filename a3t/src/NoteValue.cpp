// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/NoteValue.h"

#include <algorithm>
#include <cmath>

namespace a3t
{
    namespace
    {
        constexpr int beatsPerBar = 4;

        struct Entry
        {
            NoteValue value;
            Beats beats;
            const char* token;
            const char* text;
            Feel feel;
            NoteValue straight;   // the straight value it is the triplet or dotted form of
        };

        using N = NoteValue;
        constexpr std::array<Entry, 19> table { {
            { N::thirtySecondTriplet, { 1, 12 }, "1/32t", "1/32T", Feel::triplet, N::thirtySecond },
            { N::thirtySecond, { 1, 8 }, "1/32", "1/32", Feel::straight, N::thirtySecond },
            { N::sixteenthTriplet, { 1, 6 }, "1/16t", "1/16T", Feel::triplet, N::sixteenth },
            { N::thirtySecondDotted, { 3, 16 }, "1/32d", "1/32.", Feel::dotted, N::thirtySecond },
            { N::sixteenth, { 1, 4 }, "1/16", "1/16", Feel::straight, N::sixteenth },
            { N::eighthTriplet, { 1, 3 }, "1/8t", "1/8T", Feel::triplet, N::eighth },
            { N::sixteenthDotted, { 3, 8 }, "1/16d", "1/16.", Feel::dotted, N::sixteenth },
            { N::eighth, { 1, 2 }, "1/8", "1/8", Feel::straight, N::eighth },
            { N::quarterTriplet, { 2, 3 }, "1/4t", "1/4T", Feel::triplet, N::quarter },
            { N::eighthDotted, { 3, 4 }, "1/8d", "1/8.", Feel::dotted, N::eighth },
            { N::quarter, { 1, 1 }, "1/4", "1/4", Feel::straight, N::quarter },
            { N::halfTriplet, { 4, 3 }, "1/2t", "1/2T", Feel::triplet, N::half },
            { N::quarterDotted, { 3, 2 }, "1/4d", "1/4.", Feel::dotted, N::quarter },
            { N::half, { 2, 1 }, "1/2", "1/2", Feel::straight, N::half },
            { N::halfDotted, { 3, 1 }, "1/2d", "1/2.", Feel::dotted, N::half },
            { N::oneBar, { 4, 1 }, "1/1", "1 bar", Feel::straight, N::oneBar },
            { N::twoBars, { 8, 1 }, "2/1", "2 bars", Feel::straight, N::twoBars },
            { N::fourBars, { 16, 1 }, "4/1", "4 bars", Feel::straight, N::fourBars },
            { N::eightBars, { 32, 1 }, "8/1", "8 bars", Feel::straight, N::eightBars },
        } };

        const Entry& entryOf (NoteValue value) { return table[(size_t) value]; }

        // The value of this feel whose length is `beats` exactly, if the set has one.
        std::optional<NoteValue> ofFeel (Feel feel, Beats beats)
        {
            for (const auto& e : table)
                if (e.feel == feel && (long long) e.beats.num * beats.den == (long long) beats.num * e.beats.den)
                    return e.value;
            return std::nullopt;
        }
    }

    const std::array<NoteValue, 19>& allNoteValues()
    {
        static const auto all = [] {
            std::array<NoteValue, 19> values {};
            for (size_t i = 0; i < table.size(); ++i)
                values[i] = table[i].value;
            return values;
        }();
        return all;
    }

    int indexOf (NoteValue value) { return (int) value; }

    Beats beatsOf (NoteValue value) { return entryOf (value).beats; }

    double lengthInBeats (NoteValue value)
    {
        const auto b = beatsOf (value);
        return (double) b.num / (double) b.den;
    }

    double cycleSeconds (NoteValue value, double barSeconds)
    {
        const auto b = beatsOf (value);
        return barSeconds * (double) b.num / (double) (b.den * beatsPerBar);
    }

    const char* noteValueToken (NoteValue value) { return entryOf (value).token; }
    const char* noteValueText (NoteValue value) { return entryOf (value).text; }

    std::optional<NoteValue> noteValueFromToken (std::string_view token)
    {
        for (const auto& e : table)
            if (token == e.token)
                return e.value;
        return std::nullopt;
    }

    Feel feelOf (NoteValue value) { return entryOf (value).feel; }

    NoteValue fasterNoteValue (NoteValue value)
    {
        const auto b = beatsOf (value);
        return ofFeel (feelOf (value), { b.num, b.den * 2 }).value_or (value);
    }

    NoteValue slowerNoteValue (NoteValue value)
    {
        const auto b = beatsOf (value);
        if (const auto doubled = ofFeel (feelOf (value), { b.num * 2, b.den }))
            return *doubled;
        return value == NoteValue::eightBars ? value : NoteValue::oneBar;
    }

    NoteValue nextFeel (NoteValue value)
    {
        const auto straight = entryOf (value).straight;
        const auto s = beatsOf (straight);
        switch (feelOf (value))
        {
            case Feel::straight: return ofFeel (Feel::triplet, { s.num * 2, s.den * 3 }).value_or (value);
            case Feel::triplet:  return ofFeel (Feel::dotted, { s.num * 3, s.den * 2 }).value_or (straight);
            case Feel::dotted:   return straight;
        }
        return value;
    }

    NoteValue noteValueForSubdivision (double beatsPerHit)
    {
        if (! std::isfinite (beatsPerHit) || beatsPerHit <= 0.0)
            return NoteValue::quarter;
        auto best = table.front().value;
        double bestDistance = std::abs (std::log (beatsPerHit / lengthInBeats (best)));
        for (const auto& e : table)
        {
            const double distance = std::abs (std::log (beatsPerHit / lengthInBeats (e.value)));
            if (distance < bestDistance - 1e-12)
            {
                best = e.value;
                bestDistance = distance;
            }
        }
        return best;
    }

    NoteValue noteValueForCycles (double lengthBeats, double cycles)
    {
        return cycles > 0.0 ? noteValueForSubdivision (lengthBeats / cycles) : NoteValue::quarter;
    }

    std::optional<NoteValue> noteValueOfBeats (double beats)
    {
        for (const auto& e : table)
            if (std::abs (lengthInBeats (e.value) - beats) < 1e-9)
                return e.value;
        return std::nullopt;
    }
}
