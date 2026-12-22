// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Before the first test: A3_CACHE_DIR names a fresh folder of this run (removed at its end), so no test takes a lock
// or leaves a file in the real ~/.cache/a3, whatever the environment it was started from says.
#include <juce_core/juce_core.h>

#include <cstdlib>

namespace
{
    struct TestCacheDir
    {
        TestCacheDir()
        {
            folder.createDirectory();
            ::setenv ("A3_CACHE_DIR", folder.getFullPathName().toRawUTF8(), 1);
        }
        ~TestCacheDir() { folder.deleteRecursively(); }

        juce::File folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                .getChildFile ("a3t-test-cache-" + juce::Uuid().toString());
    };

    const TestCacheDir testCacheDir;
}
