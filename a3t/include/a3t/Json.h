// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "a3t/Model.h"
#include "a3t/Quantise.h"

namespace a3t
{
    enum class Status { none, ok, damaged, newer };
    struct Loaded
    {
        A3tData data;
        Status status = Status::none;
        // ok: each list that held more entries than the reader keeps ("track.tags has 300 entries; the cap is 256").
        // The data holds the first entries up to the cap; verify and a rewrite refuse such a file.
        juce::StringArray overLimit;
    };

    // damaged without parsing for a text jsonLimitProblem (Limits.h) refuses. Never throws.
    Loaded parse (const juce::String& json);
    juce::String serialise (const A3tData&);          // pretty-printed, stable key order

    // The "track" object alone; the sidecar overlay reuses these.
    juce::var trackToVar (const TrackInfo&);
    TrackInfo trackFromVar (const juce::var&);

    // Sections of a3t.json, shared with the sidecar. *FromVar skips bad items and keeps at most the list's cap
    // (maxCues, maxLoops, maxPhrases, maxEvents); a void or non-array input gives an empty list.
    juce::var cuesToVar (const std::vector<Cue>&);
    std::vector<Cue> cuesFromVar (const juce::var&);
    juce::var loopsToVar (const std::vector<Loop>&);
    std::vector<Loop> loopsFromVar (const juce::var&);
    juce::var phrasesToVar (const std::vector<Phrase>&);
    std::vector<Phrase> phrasesFromVar (const juce::var&);
    juce::var eventsToVar (const std::vector<Event>&);
    std::vector<Event> eventsFromVar (const juce::var&);   // capped at maxEvents
    juce::var analysisToVar (const Analysis&);             // only the members that are set
    Analysis analysisFromVar (const juce::var&);
    juce::var stemsToVar (const std::array<StemLabel, numStems>&);
    std::array<StemLabel, numStems> stemsFromVar (const juce::var&);   // missing entries stay empty

    // A finite number clamped into int (a cast of 1e300 is undefined); `fallback` for anything else.
    int intOr (const juce::var&, int fallback);

    // The keys of an object that are not in `known` (void when none), and the way back:
    // each one is set on `target` unless it already has that key.
    juce::var unknownKeys (const juce::var& object, const juce::StringArray& known);
    void copyUnknown (juce::DynamicObject& target, const juce::var& extra);

    // JUCE's parser recurses without a limit; check before handing it text.
    bool nestsTooDeep (const juce::String& text);
}
