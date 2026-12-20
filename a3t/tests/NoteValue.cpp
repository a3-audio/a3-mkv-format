// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/NoteValue.h"

#include <gtest/gtest.h>

#include <set>
#include <string>

using namespace a3t;

TEST (NoteValue, LengthsAreExactRationalsInBeats)
{
    EXPECT_EQ (beatsOf (NoteValue::quarter), (Beats { 1, 1 }));
    EXPECT_EQ (beatsOf (NoteValue::eighth), (Beats { 1, 2 }));
    EXPECT_EQ (beatsOf (NoteValue::thirtySecond), (Beats { 1, 8 }));
    EXPECT_EQ (beatsOf (NoteValue::quarterTriplet), (Beats { 2, 3 }));
    EXPECT_EQ (beatsOf (NoteValue::quarterDotted), (Beats { 3, 2 }));
    EXPECT_EQ (beatsOf (NoteValue::oneBar), (Beats { 4, 1 }));
    EXPECT_EQ (beatsOf (NoteValue::eightBars), (Beats { 32, 1 }));
}

TEST (NoteValue, TripletIsTwoThirdsAndDottedThreeHalvesOfItsStraightValue)
{
    const std::pair<NoteValue, NoteValue> triplets[] = { { NoteValue::thirtySecondTriplet, NoteValue::thirtySecond },
                                                         { NoteValue::sixteenthTriplet, NoteValue::sixteenth },
                                                         { NoteValue::eighthTriplet, NoteValue::eighth },
                                                         { NoteValue::quarterTriplet, NoteValue::quarter },
                                                         { NoteValue::halfTriplet, NoteValue::half } };
    for (const auto& [triplet, straight] : triplets)
    {
        const auto t = beatsOf (triplet), s = beatsOf (straight);
        EXPECT_EQ ((long long) t.num * s.den * 3, (long long) s.num * t.den * 2) << noteValueText (triplet);
    }
    const std::pair<NoteValue, NoteValue> dotted[] = { { NoteValue::thirtySecondDotted, NoteValue::thirtySecond },
                                                       { NoteValue::sixteenthDotted, NoteValue::sixteenth },
                                                       { NoteValue::eighthDotted, NoteValue::eighth },
                                                       { NoteValue::quarterDotted, NoteValue::quarter },
                                                       { NoteValue::halfDotted, NoteValue::half } };
    for (const auto& [dot, straight] : dotted)
    {
        const auto d = beatsOf (dot), s = beatsOf (straight);
        EXPECT_EQ ((long long) d.num * s.den * 2, (long long) s.num * d.den * 3) << noteValueText (dot);
    }
}

TEST (NoteValue, CycleTimeFollowsTheBar)
{
    // 120 bpm in 4/4: a bar is 2 s.
    EXPECT_DOUBLE_EQ (cycleSeconds (NoteValue::quarter, 2.0), 0.5);
    EXPECT_DOUBLE_EQ (cycleSeconds (NoteValue::eighth, 2.0), 0.25);
    EXPECT_DOUBLE_EQ (cycleSeconds (NoteValue::oneBar, 2.0), 2.0);
    EXPECT_DOUBLE_EQ (cycleSeconds (NoteValue::fourBars, 2.0), 8.0);
    EXPECT_DOUBLE_EQ (cycleSeconds (NoteValue::quarterDotted, 2.0), 0.75);
    EXPECT_DOUBLE_EQ (cycleSeconds (NoteValue::quarterTriplet, 2.0) * 3.0, 1.0);
    EXPECT_DOUBLE_EQ (lengthInBeats (NoteValue::eighthTriplet) * 3.0, 1.0);
}

TEST (NoteValue, TheSetIsOrderedByLengthAndEveryTokenReadsBack)
{
    const auto& all = allNoteValues();
    EXPECT_EQ (all.size(), 19u);
    EXPECT_EQ (all.front(), NoteValue::thirtySecondTriplet);
    EXPECT_EQ (all.back(), NoteValue::eightBars);
    std::set<std::string> tokens, texts;
    for (size_t i = 0; i < all.size(); ++i)
    {
        if (i > 0)
            EXPECT_LT (lengthInBeats (all[i - 1]), lengthInBeats (all[i]));
        EXPECT_EQ (noteValueFromToken (noteValueToken (all[i])), all[i]);
        tokens.insert (noteValueToken (all[i]));
        texts.insert (noteValueText (all[i]));
        EXPECT_EQ (indexOf (all[i]), (int) i);
    }
    EXPECT_EQ (tokens.size(), all.size());
    EXPECT_EQ (texts.size(), all.size());
}

TEST (NoteValue, TokensAndTextsAreTheMusicalNames)
{
    EXPECT_STREQ (noteValueToken (NoteValue::quarter), "1/4");
    EXPECT_STREQ (noteValueToken (NoteValue::eighthTriplet), "1/8t");
    EXPECT_STREQ (noteValueToken (NoteValue::halfDotted), "1/2d");
    EXPECT_STREQ (noteValueToken (NoteValue::twoBars), "2/1");
    EXPECT_STREQ (noteValueText (NoteValue::quarter), "1/4");
    EXPECT_STREQ (noteValueText (NoteValue::eighthTriplet), "1/8T");
    EXPECT_STREQ (noteValueText (NoteValue::halfDotted), "1/2.");
    EXPECT_STREQ (noteValueText (NoteValue::oneBar), "1 bar");
    EXPECT_STREQ (noteValueText (NoteValue::twoBars), "2 bars");
    EXPECT_FALSE (noteValueFromToken ("1").has_value());
    EXPECT_FALSE (noteValueFromToken ("x2").has_value());
    EXPECT_FALSE (noteValueFromToken ("").has_value());
}

TEST (NoteValue, FasterHalvesAndSlowerDoublesKeepingTheFeel)
{
    EXPECT_EQ (fasterNoteValue (NoteValue::quarter), NoteValue::eighth);
    EXPECT_EQ (slowerNoteValue (NoteValue::quarter), NoteValue::half);
    EXPECT_EQ (fasterNoteValue (NoteValue::quarterTriplet), NoteValue::eighthTriplet);
    EXPECT_EQ (slowerNoteValue (NoteValue::eighthDotted), NoteValue::quarterDotted);
    EXPECT_EQ (slowerNoteValue (NoteValue::half), NoteValue::oneBar);
    EXPECT_EQ (slowerNoteValue (NoteValue::halfTriplet), NoteValue::oneBar) << "no triplet bar: the straight bar";
    EXPECT_EQ (slowerNoteValue (NoteValue::halfDotted), NoteValue::oneBar);
    EXPECT_EQ (fasterNoteValue (NoteValue::oneBar), NoteValue::half);
    EXPECT_EQ (slowerNoteValue (NoteValue::eightBars), NoteValue::eightBars) << "clamped";
    EXPECT_EQ (fasterNoteValue (NoteValue::thirtySecond), NoteValue::thirtySecond) << "clamped";
    EXPECT_EQ (fasterNoteValue (NoteValue::thirtySecondTriplet), NoteValue::thirtySecondTriplet);
}

TEST (NoteValue, TheFeelCyclesStraightTripletDotted)
{
    EXPECT_EQ (feelOf (NoteValue::eighth), Feel::straight);
    EXPECT_EQ (feelOf (NoteValue::eighthTriplet), Feel::triplet);
    EXPECT_EQ (feelOf (NoteValue::eighthDotted), Feel::dotted);
    EXPECT_EQ (nextFeel (NoteValue::eighth), NoteValue::eighthTriplet);
    EXPECT_EQ (nextFeel (NoteValue::eighthTriplet), NoteValue::eighthDotted);
    EXPECT_EQ (nextFeel (NoteValue::eighthDotted), NoteValue::eighth);
    EXPECT_EQ (nextFeel (NoteValue::twoBars), NoteValue::twoBars) << "bars are straight only";
}

TEST (NoteValue, SubdivisionPicksTheNearestValue)
{
    EXPECT_EQ (noteValueForSubdivision (1.0), NoteValue::quarter);
    EXPECT_EQ (noteValueForSubdivision (0.5), NoteValue::eighth);
    EXPECT_EQ (noteValueForSubdivision (0.25), NoteValue::sixteenth);
    EXPECT_EQ (noteValueForSubdivision (0.125), NoteValue::thirtySecond);
    EXPECT_EQ (noteValueForSubdivision (1.0 / 3.0), NoteValue::eighthTriplet);
    EXPECT_EQ (noteValueForSubdivision (0.27), NoteValue::sixteenth);
    EXPECT_EQ (noteValueForSubdivision (0.01), NoteValue::thirtySecondTriplet) << "clamped to the shortest";
    EXPECT_EQ (noteValueForSubdivision (1000.0), NoteValue::eightBars) << "clamped to the longest";
    EXPECT_EQ (noteValueForSubdivision (12.0), NoteValue::fourBars) << "nearest as a ratio: 16/12 < 12/8";
    EXPECT_EQ (noteValueForSubdivision (1.4), NoteValue::halfTriplet) << "4/3 is the nearest ratio to 1.4";
    EXPECT_EQ (noteValueForSubdivision (0.0), NoteValue::quarter) << "no subdivision: the quarter";
    EXPECT_EQ (noteValueForCycles (16.0, 2.0), NoteValue::twoBars) << "two cycles in four bars";
    EXPECT_EQ (noteValueForCycles (2.0, 4.0), NoteValue::eighth);
}

TEST (NoteValue, ExactBeatsFindTheirValueOnly)
{
    EXPECT_EQ (noteValueOfBeats (8.0), NoteValue::twoBars);
    EXPECT_EQ (noteValueOfBeats (2.0 / 3.0), NoteValue::quarterTriplet);
    EXPECT_FALSE (noteValueOfBeats (5.0).has_value());
}
