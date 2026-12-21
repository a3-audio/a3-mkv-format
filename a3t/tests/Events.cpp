// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Events.h"
#include "a3t/Model.h"
#include "a3t/Quantise.h"

#include <gtest/gtest.h>

#include <limits>

using namespace a3t;

namespace
{
    juce::var parse (const char* json) { return juce::JSON::parse (juce::String (json)); }

    const char* v1Shot = R"({"stem":1,"beat":8.5,"shape":"ping","bars":2,"reversed":true,
        "seed":"123","active":false,"origin":"prepared"})";

    Event shotAt (int stem, double beat)
    {
        Event e;
        e.stem = stem;
        e.beat = beat;
        return e;
    }

    Event setposAt (int stem, double beat, double az = 0.0, double el = 0.0)
    {
        Event e;
        e.type = EventType::setpos;
        e.stem = stem;
        e.beat = beat;
        e.azimuth = az;
        e.elevation = el;
        return e;
    }

    Event resetposAt (int stem, double beat)
    {
        Event e;
        e.type = EventType::resetpos;
        e.stem = stem;
        e.beat = beat;
        return e;
    }
}

TEST (Events, ShotRoundTripsAsToday)
{
    const auto e = eventFromVar (parse (v1Shot));
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (e->type, EventType::shot);
    EXPECT_EQ (e->stem, 1);
    EXPECT_EQ (e->beat, 8.5);
    EXPECT_EQ (e->shape, Shape::ping);
    EXPECT_EQ (e->bars, 2.0);
    EXPECT_TRUE (e->reversed);
    EXPECT_EQ (e->seed, 123u);
    EXPECT_FALSE (e->active);
    EXPECT_EQ (e->origin, Origin::prepared);

    const auto written = toVar (*e);
    EXPECT_EQ (written["type"].toString(), "shot");
    EXPECT_EQ (written["speed"].toString(), "1/4");
    EXPECT_EQ (written["shape"].toString(), "ping");
    EXPECT_EQ (written["seed"].toString(), "123");
    const auto again = eventFromVar (written);
    ASSERT_TRUE (again.has_value());
    EXPECT_TRUE (*again == *e);
}

// Speeds are note values (2026-12-20): one cycle (an ORBIT lap, a CROSS or SCAT hop) per note value, whatever the
// shot's length. A missing or unknown speed, a number of the retired x1/4..x4 set too, reads as the shape's default.
TEST (Events, MissingSpeedIsTheShapesDefault)
{
    const auto e = eventFromVar (parse (v1Shot));
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (e->speed, NoteValue::quarter) << "a CROSS hops every beat";
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("shape", "orbit");
    EXPECT_EQ (eventFromVar (v)->speed, NoteValue::oneBar) << "an ORBIT laps once a bar";
    EXPECT_EQ (defaultRate (Shape::scat), NoteValue::quarter);
}

TEST (Events, ARetiredNumericSpeedReadsAsTheDefault)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("speed", 2.0);
    EXPECT_EQ (eventFromVar (v)->speed, NoteValue::quarter);
    v.getDynamicObject()->setProperty ("speed", "1/7");
    EXPECT_EQ (eventFromVar (v)->speed, NoteValue::quarter);
}

TEST (Events, SpeedRoundTripsAsItsToken)
{
    auto e = *eventFromVar (parse (v1Shot));
    e.speed = NoteValue::sixteenthDotted;
    const auto written = toVar (e);
    EXPECT_EQ (written["speed"].toString(), "1/16d");
    EXPECT_EQ (eventFromVar (written)->speed, NoteValue::sixteenthDotted);
}

TEST (Events, TheFormatVersionIsTwo)
{
    EXPECT_EQ (formatVersion, 2) << "speeds became note values";
}

// Height modulation (2026-12-15): four optional settings of a shot, written only when set, so every older file reads
// and plays as it did.
TEST (Events, AnOlderShotHasNoElevationModulation)
{
    const auto e = eventFromVar (parse (v1Shot));
    ASSERT_TRUE (e.has_value());
    EXPECT_FALSE (e->elevBase.has_value());
    EXPECT_FALSE (e->elevDepth.has_value());
    EXPECT_FALSE (e->elevRate.has_value()) << "unset: one cycle across the shot";
    EXPECT_FALSE (e->elevInvert);
    const auto written = toVar (*e);
    for (const auto* key : { "elevBase", "elevDepth", "elevRate", "elevInvert" })
        EXPECT_FALSE (written.hasProperty (key)) << key << " is written only when set";
}

TEST (Events, ElevationModulationRoundTrips)
{
    auto e = *eventFromVar (parse (v1Shot));
    e.elevBase = 20.0;
    e.elevDepth = 35.0;
    e.elevRate = NoteValue::eighthTriplet;
    e.elevInvert = true;
    const auto written = toVar (e);
    EXPECT_EQ ((double) written["elevBase"], 20.0);
    EXPECT_EQ ((double) written["elevDepth"], 35.0);
    EXPECT_EQ (written["elevRate"].toString(), "1/8t");
    EXPECT_TRUE ((bool) written["elevInvert"]);
    const auto again = eventFromVar (written);
    ASSERT_TRUE (again.has_value());
    EXPECT_TRUE (*again == e);
}

TEST (Events, ElevationModulationReadsInsideItsRanges)
{
    auto v = parse (v1Shot);
    auto* o = v.getDynamicObject();
    o->setProperty ("elevBase", 120.0);
    o->setProperty ("elevDepth", -5.0);
    o->setProperty ("elevRate", 3.0);
    auto e = eventFromVar (v);
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (*e->elevBase, maxElevationDegrees) << "base clamped to 0..90";
    EXPECT_EQ (*e->elevDepth, 0.0) << "depth clamped to 0..90";
    EXPECT_FALSE (e->elevRate.has_value()) << "a number of the retired set reads as unset";
    o->setProperty ("elevBase", "high");
    o->setProperty ("elevDepth", std::nan (""));
    e = eventFromVar (v);
    ASSERT_TRUE (e.has_value()) << "a bad value never drops the event";
    EXPECT_FALSE (e->elevBase.has_value());
    EXPECT_FALSE (e->elevDepth.has_value());
}

TEST (Events, BarsOutsideTheSetReadAsFour)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("bars", 3);
    EXPECT_EQ (eventFromVar (v)->bars, 4.0);
    v.getDynamicObject()->setProperty ("bars", 0.5);
    EXPECT_EQ (eventFromVar (v)->bars, 0.5);
    EXPECT_EQ (validBars (8.0), 8.0);
}

TEST (Events, SeedIsADecimalString)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("seed", "18446744073709551615");
    const auto e = eventFromVar (v);
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (e->seed, 18446744073709551615ull);
    EXPECT_EQ (toVar (*e)["seed"].toString(), "18446744073709551615");

    v.getDynamicObject()->setProperty ("seed", "abc");
    EXPECT_FALSE (eventFromVar (v).has_value());
    v.getDynamicObject()->setProperty ("seed", "123456789012345678901");
    EXPECT_FALSE (eventFromVar (v).has_value());
}

TEST (Events, StemOutsideZeroToThreeIsSkipped)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("stem", 4);
    EXPECT_FALSE (eventFromVar (v).has_value());
    v.getDynamicObject()->setProperty ("stem", -1);
    EXPECT_FALSE (eventFromVar (v).has_value());
    v.getDynamicObject()->setProperty ("stem", 3);
    EXPECT_TRUE (eventFromVar (v).has_value());
}

TEST (Events, SetposRoundTrips)
{
    const auto e = eventFromVar (parse (R"({"type":"setpos","stem":2,"beat":16,"azimuth":-45,"elevation":20})"));
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (e->type, EventType::setpos);
    EXPECT_EQ (e->azimuth, -45.0);
    EXPECT_EQ (e->elevation, 20.0);
    const auto again = eventFromVar (toVar (*e));
    ASSERT_TRUE (again.has_value());
    EXPECT_TRUE (*again == *e);
}

TEST (Events, UnknownTypeIsKeptVerbatim)
{
    const auto v = parse (R"({"type":"glide","beat":1,"stem":0,"x":7})");
    const auto e = eventFromVar (v);
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (e->type, EventType::unknown);
    const auto written = toVar (*e);
    EXPECT_EQ (juce::JSON::toString (written), juce::JSON::toString (v));
    EXPECT_EQ ((int) written["x"], 7);
}

TEST (Events, ShotAndSetposShareASlot)
{
    EventList list;
    EXPECT_EQ (list.add (shotAt (2, 32)), EventList::Add::added);
    EXPECT_EQ (list.add (setposAt (2, 32)), EventList::Add::added);
}

TEST (Events, SetposAndResetposShareOneSlot)
{
    EventList list;
    EXPECT_EQ (list.add (setposAt (1, 4)), EventList::Add::added);
    EXPECT_EQ (list.add (resetposAt (1, 4)), EventList::Add::occupied);
}

TEST (Events, TwoShotsShareNoSlot)
{
    EventList list;
    EXPECT_EQ (list.add (shotAt (0, 4)), EventList::Add::added);
    EXPECT_EQ (list.add (shotAt (0, 4)), EventList::Add::occupied);
}

TEST (Events, CapIsFiveHundredTwelve)
{
    EventList list;
    for (int i = 0; i < maxEvents; ++i)
        ASSERT_EQ (list.add (shotAt (i % 4, (double) i)), EventList::Add::added);
    EXPECT_EQ (list.add (shotAt (0, 1000)), EventList::Add::full);
    EXPECT_EQ ((int) list.events().size(), maxEvents);
}

TEST (Events, OrderIsBeatStemPositionFirst)
{
    EventList list;
    list.add (shotAt (1, 8));
    list.add (shotAt (0, 8));
    list.add (setposAt (1, 8));
    list.add (shotAt (3, 2));
    const auto& e = list.events();
    ASSERT_EQ (e.size(), 4u);
    EXPECT_EQ (e[0].beat, 2.0);
    EXPECT_EQ (e[1].stem, 0);
    EXPECT_EQ (e[2].type, EventType::setpos);
    EXPECT_EQ (e[3].type, EventType::shot);
    EXPECT_EQ (e[3].stem, 1);
}

TEST (Events, HomePoseIsTheLastPositionEventAtOrBeforeTheBeat)
{
    EventList list;
    list.add (setposAt (0, 10, 90, 5));
    list.add (resetposAt (0, 20));
    list.add (setposAt (0, 15, 45, 0));
    auto inactive = setposAt (0, 5, 10, 10);
    inactive.active = false;
    list.add (inactive);
    Event unknown;
    unknown.type = EventType::unknown;
    unknown.stem = 0;
    unknown.beat = 12;
    unknown.raw = parse (R"({"type":"glide","beat":12,"stem":0})");
    list.add (unknown);

    const HomePose def { 1.0, 2.0 };
    const auto& ev = list.events();
    EXPECT_EQ (homePoseAt (ev, 0, 9.99, def).azimuth, 1.0);
    EXPECT_EQ (homePoseAt (ev, 0, 5.0, def).azimuth, 1.0);   // inactive ignored
    EXPECT_EQ (homePoseAt (ev, 0, 10, def).azimuth, 90.0);
    EXPECT_EQ (homePoseAt (ev, 0, 10, def).elevation, 5.0);
    EXPECT_EQ (homePoseAt (ev, 0, 12, def).azimuth, 90.0);   // unknown ignored
    EXPECT_EQ (homePoseAt (ev, 0, 16, def).azimuth, 45.0);
    EXPECT_EQ (homePoseAt (ev, 0, 20, def).azimuth, 1.0);
    EXPECT_EQ (homePoseAt (ev, 0, 20, def).elevation, 2.0);
    EXPECT_EQ (homePoseAt (ev, 1, 16, def).azimuth, 1.0);
    EXPECT_EQ (homePoseAt ({}, 0, 16, HomePose {}).azimuth, 0.0);
}

TEST (Events, UnknownTypeWithoutStemOrBeatIsKept)
{
    for (const char* json : { R"({"type":"glide","x":1})",
                              R"({"type":"glide","stem":9,"beat":"x","origin":"nobody"})" })
    {
        const auto v = parse (json);
        const auto e = eventFromVar (v);
        ASSERT_TRUE (e.has_value()) << json;
        EXPECT_EQ (e->type, EventType::unknown);
        EXPECT_EQ (e->stem, 0);
        EXPECT_EQ (e->beat, 0.0);
        EXPECT_EQ (juce::JSON::toString (toVar (*e), true), juce::JSON::toString (v, true));
    }
}

TEST (Events, UnknownTypeWithoutStemStillAddsToTheList)
{
    EventList list;
    EXPECT_EQ (list.add (*eventFromVar (parse (R"({"type":"glide"})"))), EventList::Add::added);
    EXPECT_EQ (list.add (*eventFromVar (parse (R"({"type":"glide"})"))), EventList::Add::added);
}

TEST (Events, BadShapeIsSkipped)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("shape", "spiral");
    EXPECT_FALSE (eventFromVar (v).has_value());
}

TEST (Events, BadOriginOnAKnownTypeIsSkipped)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("origin", "nobody");
    EXPECT_FALSE (eventFromVar (v).has_value());
}

TEST (Events, MissingOriginDefaultsToHand)
{
    const auto e = eventFromVar (parse (R"({"type":"resetpos","stem":0,"beat":1})"));
    ASSERT_TRUE (e.has_value());
    EXPECT_EQ (e->origin, Origin::hand);
}

TEST (Events, NonFiniteBeatOnAKnownTypeIsSkipped)
{
    auto v = parse (v1Shot);
    v.getDynamicObject()->setProperty ("beat", std::numeric_limits<double>::infinity());
    EXPECT_FALSE (eventFromVar (v).has_value());
    v.getDynamicObject()->setProperty ("beat", std::numeric_limits<double>::quiet_NaN());
    EXPECT_FALSE (eventFromVar (v).has_value());
}

TEST (Events, DoublesRoundTripExactlyThroughTheText)
{
    Event shot; shot.beat = 0.1 + 0.2;
    Event pos; pos.type = EventType::setpos; pos.beat = 1.0 / 3.0;
    pos.azimuth = 1.0 / 3.0; pos.elevation = 2.0 / 3.0;
    for (const auto& e : { shot, pos })
    {
        const auto once = eventFromVar (juce::JSON::parse (juce::JSON::toString (toVar (e), true)));
        ASSERT_TRUE (once.has_value());
        const auto twice = eventFromVar (juce::JSON::parse (juce::JSON::toString (toVar (*once), true)));
        ASSERT_TRUE (twice.has_value());
        EXPECT_TRUE (*once == *twice);
        EXPECT_EQ (once->beat, quantised (e.beat));
        EXPECT_EQ (once->azimuth, quantised (e.azimuth));
        EXPECT_EQ (once->elevation, quantised (e.elevation));
    }
}

TEST (Events, QuantisedKeepsHugeFiniteValues)
{
    EXPECT_EQ (quantised (1e308), 1e308);
    EXPECT_EQ (quantised (-1e308), -1e308);
    EXPECT_EQ (quantised (1e300), 1e300);
    EXPECT_EQ (quantised (0.1 + 0.2), 0.3);
}

TEST (Events, ToVarWritesOnlyValidBars)
{
    auto e = shotAt (0, 1.0);
    e.bars = 3.0;
    EXPECT_EQ (static_cast<double> (toVar (e)["bars"]), 4.0);
    e.bars = 0.25;
    EXPECT_EQ (static_cast<double> (toVar (e)["bars"]), 0.25);
}

namespace
{
    Event setwidthAt (int stem, double beat, double width = 60.0)
    {
        Event e;
        e.type = EventType::setwidth;
        e.stem = stem;
        e.beat = beat;
        e.width = width;
        return e;
    }

    juce::String pathJson (std::initializer_list<double> offsets)
    {
        juce::String text = "[";
        for (const auto offset : offsets)
            text << (text == "[" ? "" : ",") << "{\"beat\":" << offset << ",\"azimuth\":10,\"elevation\":5}";
        return text + "]";
    }

    std::optional<Event> setposWithPath (const juce::String& path)
    {
        return eventFromVar (juce::JSON::parse ("{\"type\":\"setpos\",\"stem\":0,\"beat\":1,\"azimuth\":0,\"elevation\":0,\"path\":" + path + "}"));
    }
}

TEST (Events, SetposPathRoundTrips)
{
    auto e = setposAt (2, 4.0, 10.0, 20.0);
    e.path = { { 1.0, 11.0, 21.0 }, { 2.5, -30.0, 0.0 }, { 4.0, 90.0, -45.0 } };
    const auto again = eventFromVar (toVar (e));
    ASSERT_TRUE (again.has_value());
    EXPECT_TRUE (*again == e);
    EXPECT_EQ (again->path.size(), 3u);
}

TEST (Events, SetposWithoutPathWritesNoPathKey)
{
    EXPECT_FALSE (toVar (setposAt (0, 1.0)).hasProperty ("path"));
}

TEST (Events, SetwidthRoundTrips)
{
    auto e = setwidthAt (1, 8.0, 90.0);
    e.widthPath = { { 2.0, 180.0 }, { 6.0, 30.0 } };
    const auto written = toVar (e);
    EXPECT_EQ (written["type"].toString(), "setwidth");
    const auto again = eventFromVar (written);
    ASSERT_TRUE (again.has_value());
    EXPECT_TRUE (*again == e);
    EXPECT_EQ (again->width, 90.0);
    EXPECT_EQ (again->widthPath.size(), 2u);
}

TEST (Events, ResetwidthRoundTrips)
{
    Event e;
    e.type = EventType::resetwidth;
    e.stem = 3;
    e.beat = 16.0;
    const auto written = toVar (e);
    EXPECT_EQ (written["type"].toString(), "resetwidth");
    const auto again = eventFromVar (written);
    ASSERT_TRUE (again.has_value());
    EXPECT_TRUE (*again == e);
}

TEST (Events, WidthIsClampedToZeroTo360Degrees)
{
    const auto high = eventFromVar (parse (R"({"type":"setwidth","stem":0,"beat":0,"width":400})"));
    const auto low = eventFromVar (parse (R"({"type":"setwidth","stem":0,"beat":0,"width":-20})"));
    ASSERT_TRUE (high.has_value() && low.has_value());
    EXPECT_EQ (high->width, 360.0);
    EXPECT_EQ (low->width, 0.0);
}

TEST (Events, PathKeepsTheValidPrefix)
{
    EXPECT_EQ (setposWithPath (pathJson ({ 1, 2, 2, 3 }))->path.size(), 2u);
    EXPECT_EQ (setposWithPath (pathJson ({ 1, 2, 1.5, 3 }))->path.size(), 2u);
    EXPECT_EQ (setposWithPath (pathJson ({ 0, 1 }))->path.size(), 0u);
    EXPECT_EQ (setposWithPath (pathJson ({ 1, 5000 }))->path.size(), 1u);
    EXPECT_EQ (setposWithPath (pathJson ({ 1, 2, 4096 }))->path.size(), 3u);

    const auto nan = setposWithPath ("[{\"beat\":1,\"azimuth\":1,\"elevation\":1},{\"beat\":\"x\",\"azimuth\":1,\"elevation\":1},"
                                     "{\"beat\":3,\"azimuth\":1,\"elevation\":1}]");
    EXPECT_EQ (nan->path.size(), 1u);

    juce::String many = "[";
    for (int i = 1; i <= 300; ++i)
        many << (i > 1 ? "," : "") << "{\"beat\":" << i << ",\"azimuth\":0,\"elevation\":0}";
    EXPECT_EQ (setposWithPath (many + "]")->path.size(), 256u);
}

TEST (Events, SlotKindsAreFour)
{
    EXPECT_EQ (EventList::slotKind (setposAt (0, 1.0)), 0);
    EXPECT_EQ (EventList::slotKind (resetposAt (0, 1.0)), 0);
    EXPECT_EQ (EventList::slotKind (shotAt (0, 1.0)), 1);
    EXPECT_EQ (EventList::slotKind (setwidthAt (0, 1.0)), 2);
    Event unknown;
    unknown.type = EventType::unknown;
    EXPECT_EQ (EventList::slotKind (unknown), 3);
    EventList list;
    EXPECT_EQ (list.add (unknown), EventList::Add::added);
    EXPECT_EQ (list.add (unknown), EventList::Add::added);
}

TEST (Events, SetwidthAndSetposShareNoSlot)
{
    EventList list;
    EXPECT_EQ (list.add (setposAt (1, 4.0)), EventList::Add::added);
    EXPECT_EQ (list.add (setwidthAt (1, 4.0)), EventList::Add::added);
    EXPECT_EQ (list.add (setwidthAt (1, 4.0)), EventList::Add::occupied);
}

TEST (Events, WidthDefaultsToSixtyDegrees)
{
    EXPECT_EQ (Event{}.width, 60.0);
    EXPECT_EQ (WidthPoint{}.width, 60.0);
    EXPECT_EQ (StemPose{}.width, 60.0);
}

// Thumbs-up (2026-12-21): "this event is good", an optional mark the maintainer sets by hand. Written only when true;
// a missing mark means "not rated", never "not good".
TEST (Events, AnEventWithoutAThumbsUpIsNotRated)
{
    const auto e = eventFromVar (parse (v1Shot));
    ASSERT_TRUE (e.has_value());
    EXPECT_FALSE (e->good);
    EXPECT_FALSE (toVar (*e).hasProperty ("good")) << "written only when set";
}

TEST (Events, AThumbsUpRoundTripsOnEveryKnownType)
{
    for (const auto make : { shotAt (1, 4.0), setposAt (1, 4.0, 10.0, 20.0) })
    {
        auto e = make;
        e.good = true;
        const auto written = toVar (e);
        EXPECT_TRUE ((bool) written["good"]);
        const auto again = eventFromVar (written);
        ASSERT_TRUE (again.has_value());
        EXPECT_TRUE (again->good);
        EXPECT_TRUE (*again == e);
    }
}

TEST (Events, TheThumbsUpDistinguishesEvents)
{
    auto a = shotAt (1, 4.0);
    auto b = a;
    b.good = true;
    EXPECT_FALSE (a == b);
}

TEST (Events, ANonBooleanGoodReadsAsFalseNotAsAFailure)
{
    auto e = eventFromVar (parse (R"({"stem":1,"beat":8,"shape":"ping","bars":2,"reversed":false,"seed":"1","good":"yes"})"));
    ASSERT_TRUE (e.has_value());
    EXPECT_FALSE (e->good);
}
