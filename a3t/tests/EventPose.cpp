// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Events.h"

#include <gtest/gtest.h>

#include <cmath>

using namespace a3t;

namespace
{
    const StemPose home { 7.0, 3.0, 60.0 };

    Event setpos (int stem, double beat, double az, double el = 0.0, std::vector<PathPoint> path = {})
    {
        Event e;
        e.type = EventType::setpos;
        e.stem = stem;
        e.beat = beat;
        e.azimuth = az;
        e.elevation = el;
        e.path = std::move (path);
        return e;
    }

    Event resetpos (int stem, double beat)
    {
        Event e;
        e.type = EventType::resetpos;
        e.stem = stem;
        e.beat = beat;
        return e;
    }

    Event setwidth (int stem, double beat, double width, std::vector<WidthPoint> path = {})
    {
        Event e;
        e.type = EventType::setwidth;
        e.stem = stem;
        e.beat = beat;
        e.width = width;
        e.widthPath = std::move (path);
        return e;
    }

    Event resetwidth (int stem, double beat)
    {
        Event e;
        e.type = EventType::resetwidth;
        e.stem = stem;
        e.beat = beat;
        return e;
    }

    std::vector<Event> sorted (std::vector<Event> events)
    {
        sortEvents (events);
        return events;
    }
}

TEST (EventPose, NoEventsGivesTheDefault)
{
    const auto pose = poseAt ({}, 0, 10.0, home);
    EXPECT_EQ (pose.azimuth, 7.0);
    EXPECT_EQ (pose.elevation, 3.0);
    EXPECT_EQ (pose.width, 60.0);
}

TEST (EventPose, SetposWithoutPathHoldsItsValue)
{
    const auto events = sorted ({ setpos (0, 4.0, 30.0, 10.0) });
    EXPECT_EQ (poseAt (events, 0, 3.9, home).azimuth, 7.0);
    EXPECT_EQ (poseAt (events, 0, 4.0, home).azimuth, 30.0);
    EXPECT_EQ (poseAt (events, 0, 100.0, home).elevation, 10.0);
}

TEST (EventPose, PathInterpolatesLinearlyInBeats)
{
    const auto events = sorted ({ setpos (0, 8.0, 0.0, 0.0, { { 4.0, 40.0, 20.0 } }) });
    const auto pose = poseAt (events, 0, 10.0, home);
    EXPECT_NEAR (pose.azimuth, 20.0, 1e-9);
    EXPECT_NEAR (pose.elevation, 10.0, 1e-9);
}

TEST (EventPose, PathHoldsAfterItsLastPoint)
{
    const auto events = sorted ({ setpos (0, 8.0, 0.0, 0.0, { { 4.0, 40.0, 20.0 } }) });
    EXPECT_EQ (poseAt (events, 0, 200.0, home).azimuth, 40.0);
}

TEST (EventPose, AzimuthTakesTheShortArc)
{
    const auto events = sorted ({ setpos (0, 0.0, 170.0, 0.0, { { 2.0, -170.0, 0.0 } }) });
    EXPECT_NEAR (std::abs (poseAt (events, 0, 1.0, home).azimuth), 180.0, 1e-9);
    const auto quarter = poseAt (events, 0, 0.5, home).azimuth;
    EXPECT_NEAR (quarter, 175.0, 1e-9);
    const auto late = poseAt (events, 0, 1.5, home).azimuth;
    EXPECT_NEAR (late, -175.0, 1e-9);
}

TEST (EventPose, ResetposCutsThePath)
{
    const auto events = sorted ({ setpos (0, 0.0, 0.0, 0.0, { { 8.0, 80.0, 0.0 } }), resetpos (0, 4.0) });
    EXPECT_NEAR (poseAt (events, 0, 3.0, home).azimuth, 30.0, 1e-9);
    EXPECT_EQ (poseAt (events, 0, 5.0, home).azimuth, 7.0);
}

TEST (EventPose, NextSetposEndsThePath)
{
    const auto events = sorted ({ setpos (0, 0.0, 0.0, 0.0, { { 8.0, 80.0, 0.0 } }), setpos (0, 4.0, -50.0) });
    EXPECT_NEAR (poseAt (events, 0, 3.0, home).azimuth, 30.0, 1e-9);
    EXPECT_EQ (poseAt (events, 0, 4.0, home).azimuth, -50.0);
    EXPECT_EQ (poseAt (events, 0, 6.0, home).azimuth, -50.0);
}

TEST (EventPose, InactiveEventsAreSkipped)
{
    auto off = setpos (0, 4.0, -50.0);
    off.active = false;
    const auto events = sorted ({ setpos (0, 0.0, 0.0, 0.0, { { 8.0, 80.0, 0.0 } }), off });
    EXPECT_NEAR (poseAt (events, 0, 6.0, home).azimuth, 60.0, 1e-9);
}

TEST (EventPose, WidthIsIndependentOfPosition)
{
    const auto events = sorted ({ setwidth (0, 2.0, 100.0), setpos (0, 4.0, 90.0) });
    const auto pose = poseAt (events, 0, 5.0, home);
    EXPECT_EQ (pose.width, 100.0);
    EXPECT_EQ (pose.azimuth, 90.0);
    EXPECT_EQ (poseAt (events, 0, 1.0, home).width, 60.0);
}

TEST (EventPose, WidthPathInterpolatesAndResetwidthGivesTheDefault)
{
    StemPose wide = home;
    wide.width = 300.0;
    const auto events = sorted ({ setwidth (0, 0.0, 0.0, { { 4.0, 200.0 } }), resetwidth (0, 6.0) });
    EXPECT_NEAR (poseAt (events, 0, 2.0, wide).width, 100.0, 1e-9);
    EXPECT_EQ (poseAt (events, 0, 5.0, wide).width, 200.0);
    EXPECT_EQ (poseAt (events, 0, 6.0, wide).width, 300.0);
}

TEST (EventPose, OtherStemsAreIgnored)
{
    const auto events = sorted ({ setpos (1, 0.0, 90.0), setwidth (2, 0.0, 30.0) });
    const auto pose = poseAt (events, 0, 5.0, home);
    EXPECT_EQ (pose.azimuth, 7.0);
    EXPECT_EQ (pose.width, 60.0);
}
