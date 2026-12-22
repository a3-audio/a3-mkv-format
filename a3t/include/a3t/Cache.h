// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <juce_core/juce_core.h>

// The one place outside the music library where the a3 tools keep what is not music: write locks, loose sets' levels
// and the files a fold sets aside. The library holds the sets and nothing else. Every tool that locks a set or caches
// something about it (a3t, a3-analysis, A³ Tunes) goes through these functions, so they agree on every path.
namespace a3t
{
    // $A3_CACHE_DIR when set and not empty (the tests point it at a folder of their own), else $XDG_CACHE_HOME/a3,
    // else ~/.cache/a3. Not created here.
    juce::File cacheDir();

    // The key of a file in the cache: the SHA-256, in lower-case hex, of its canonical absolute path (symlinks and
    // "..", resolved), so the same file reached by two names has one key. A file that does not exist yet: the canonical
    // path of its folder and its name.
    juce::String pathKey (const juce::File&);

    // <cacheDir>/locks/<pathKey>.lock, the folder created: the file every writer of `set` flocks (a3t's addStems,
    // a3-analysis' FileLock in Tunes), so they exclude each other. The lock file stays when it is let go: removing it
    // while another process waits on it would give two holders. juce::File() when the folder cannot be made; a writer
    // then refuses rather than lock beside the set.
    juce::File lockPathFor (const juce::File& set);

    // <cacheDir>/levels/<pathKey of the first stem>.json, not created: a loose set's levels document.
    juce::File levelsCacheFor (const juce::File& firstStem);

    // <cacheDir>/folded/<pathKey>-<name>.folded-<date>-<time> for `file`, never a name that is taken (a "-2", "-3"
    // appended), the folder not created: where a fold puts the file it took into a set.
    juce::File foldedPathFor (const juce::File& file);

    // `from` renamed to `to` (its folder created; `to` is never replaced); across file systems copyThenRemove.
    // Empty when done; else why, and `from` is where it was.
    juce::String moveIntoCache (const juce::File& from, const juce::File& to);

    // `from` copied to `to` (never replacing it), and removed only once `to` reads back byte for byte as `from`.
    // Empty when done; else why, with `from` where it was (a copy that did not read back is removed again).
    juce::String copyThenRemove (const juce::File& from, const juce::File& to);
}
