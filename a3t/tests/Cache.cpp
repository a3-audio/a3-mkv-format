// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Cache.h"
#include "TestAudio.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>

using namespace a3t;

namespace
{
    // Sets an environment variable for one test and puts the old value back after it.
    class ScopedEnv
    {
    public:
        ScopedEnv (const char* name, const std::optional<juce::String>& value) : key (name)
        {
            if (const char* old = std::getenv (name))
                before = std::string (old);
            if (value)
                ::setenv (name, value->toRawUTF8(), 1);
            else
                ::unsetenv (name);
        }
        ~ScopedEnv()
        {
            if (before)
                ::setenv (key.c_str(), before->c_str(), 1);
            else
                ::unsetenv (key.c_str());
        }

    private:
        std::string key;
        std::optional<std::string> before;
    };

    juce::StringArray namesIn (const juce::File& folder)
    {
        juce::StringArray names;
        for (const auto& f : folder.findChildFiles (juce::File::findFilesAndDirectories, false, "*"))
            names.add (f.getFileName());
        names.sort (false);
        return names;
    }
}

TEST (Cache, TheDirectoryIsA3CacheDirWhenSet)
{
    TempDir t;
    const ScopedEnv cache ("A3_CACHE_DIR", t.dir.getChildFile ("mine").getFullPathName());
    const ScopedEnv xdg ("XDG_CACHE_HOME", t.dir.getChildFile ("xdg").getFullPathName());
    EXPECT_EQ (cacheDir(), t.dir.getChildFile ("mine"));
}

TEST (Cache, WithoutA3CacheDirItIsA3InXdgCacheHome)
{
    TempDir t;
    const ScopedEnv cache ("A3_CACHE_DIR", std::nullopt);
    const ScopedEnv xdg ("XDG_CACHE_HOME", t.dir.getChildFile ("xdg").getFullPathName());
    EXPECT_EQ (cacheDir(), t.dir.getChildFile ("xdg").getChildFile ("a3"));
}

TEST (Cache, WithNeitherItIsDotCacheA3InTheHome)
{
    TempDir t;
    const ScopedEnv cache ("A3_CACHE_DIR", std::nullopt);
    const ScopedEnv xdg ("XDG_CACHE_HOME", std::nullopt);
    const ScopedEnv home ("HOME", t.dir.getFullPathName());
    EXPECT_EQ (cacheDir(), t.dir.getChildFile (".cache/a3"));
}

TEST (Cache, AnEmptyVariableCountsAsUnset)
{
    TempDir t;
    const ScopedEnv cache ("A3_CACHE_DIR", juce::String());
    const ScopedEnv xdg ("XDG_CACHE_HOME", t.dir.getChildFile ("xdg").getFullPathName());
    EXPECT_EQ (cacheDir(), t.dir.getChildFile ("xdg").getChildFile ("a3"));
}

TEST (Cache, TheTestRunnerNeverUsesTheRealHome)
{
    // Every runner of this repo sets A3_CACHE_DIR before the first test (TestCacheDir.cpp).
    const char* set = std::getenv ("A3_CACHE_DIR");
    ASSERT_NE (set, nullptr);
    const auto home = juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile (".cache");
    EXPECT_FALSE (juce::File (juce::String::fromUTF8 (set)).isAChildOf (home));
}

TEST (Cache, TheLockOfASetLiesInLocksOutsideItsFolder)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto set = library.dir.getChildFile ("song.a3mkv");
    set.replaceWithText ("x");
    const auto lock = lockPathFor (set);
    EXPECT_EQ (lock.getParentDirectory(), cache.dir.getChildFile ("locks"));
    EXPECT_TRUE (lock.getParentDirectory().isDirectory());   // ready to be opened
    EXPECT_TRUE (lock.getFileName().endsWith (".lock"));
    EXPECT_EQ (lock.getFileNameWithoutExtension().length(), 64);   // SHA-256 in hex
    EXPECT_EQ (namesIn (library.dir), juce::StringArray ("song.a3mkv"));
}

TEST (Cache, TheSameFileByTwoNamesHasOneLockAndOthersTheirOwn)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto set = library.dir.getChildFile ("song.a3mkv");
    set.replaceWithText ("x");
    const auto link = library.dir.getChildFile ("link.a3mkv");
    ASSERT_TRUE (set.createSymbolicLink (link, true));
    const auto viaDots = library.dir.getChildFile ("sub").getFullPathName() + "/../song.a3mkv";
    library.dir.getChildFile ("sub").createDirectory();
    const auto other = library.dir.getChildFile ("other.a3mkv");
    other.replaceWithText ("y");

    EXPECT_EQ (lockPathFor (link), lockPathFor (set));
    EXPECT_EQ (lockPathFor (juce::File (viaDots)), lockPathFor (set));
    EXPECT_NE (lockPathFor (other), lockPathFor (set));
}

TEST (Cache, ALockIsNoneWhenTheCacheCannotBeMade)
{
    TempDir library, cache;
    const auto blocker = cache.dir.getChildFile ("file");
    blocker.replaceWithText ("not a folder");
    const ScopedEnv env ("A3_CACHE_DIR", blocker.getChildFile ("a3").getFullPathName());
    const auto set = library.dir.getChildFile ("song.a3mkv");
    set.replaceWithText ("x");
    EXPECT_EQ (lockPathFor (set), juce::File());
    EXPECT_EQ (namesIn (library.dir), juce::StringArray ("song.a3mkv"));
}

TEST (Cache, ALooseSetsLevelsLieInLevelsUnderItsFirstStem)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto stem = library.dir.getChildFile ("Song - 1 - Drums.flac");
    stem.replaceWithText ("x");
    const auto levels = levelsCacheFor (stem);
    EXPECT_EQ (levels.getParentDirectory(), cache.dir.getChildFile ("levels"));
    EXPECT_EQ (levels.getFileName(), pathKey (stem) + ".json");
    EXPECT_NE (levels.getFileName(), lockPathFor (stem).getFileName());
}

TEST (Cache, AFoldedFileGetsANameOfItsOwnInFolded)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto sidecar = library.dir.getChildFile ("song.a3events.json");
    sidecar.replaceWithText ("{}");
    const auto first = foldedPathFor (sidecar);
    EXPECT_EQ (first.getParentDirectory(), cache.dir.getChildFile ("folded"));
    EXPECT_TRUE (first.getFileName().startsWith (pathKey (sidecar) + "-song.a3events.json.folded-"));
    ASSERT_TRUE (first.getParentDirectory().createDirectory());
    first.replaceWithText ("taken");
    const auto second = foldedPathFor (sidecar);
    EXPECT_NE (second, first);
    EXPECT_FALSE (second.exists());
}

TEST (Cache, AMoveRenamesTheFileOutOfTheLibrary)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto sidecar = library.dir.getChildFile ("song.a3events.json");
    sidecar.replaceWithText ("{\"v\":2}");
    const auto to = foldedPathFor (sidecar);
    EXPECT_EQ (moveIntoCache (sidecar, to), juce::String());
    EXPECT_FALSE (sidecar.exists());
    EXPECT_EQ (to.loadFileAsString(), "{\"v\":2}");
}

TEST (Cache, ACopyIsRemovedFromOnlyOnceItReadsBackTheSame)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto sidecar = library.dir.getChildFile ("song.a3events.json");
    sidecar.replaceWithText ("{\"v\":2}");
    const auto to = foldedPathFor (sidecar);
    EXPECT_EQ (copyThenRemove (sidecar, to), juce::String());
    EXPECT_FALSE (sidecar.exists());
    EXPECT_EQ (to.loadFileAsString(), "{\"v\":2}");
}

TEST (Cache, AMoveThatCannotLandLeavesTheFileWhereItIs)
{
    TempDir library, cache;
    const auto sidecar = library.dir.getChildFile ("song.a3events.json");
    sidecar.replaceWithText ("{\"v\":2}");
    const auto blocker = cache.dir.getChildFile ("file");
    blocker.replaceWithText ("not a folder");
    const auto to = blocker.getChildFile ("folded/x.folded");
    EXPECT_NE (moveIntoCache (sidecar, to), juce::String());
    EXPECT_NE (copyThenRemove (sidecar, to), juce::String());
    EXPECT_EQ (sidecar.loadFileAsString(), "{\"v\":2}");
}

TEST (Cache, AMoveNeverReplacesAFileInTheCache)
{
    TempDir library, cache;
    const ScopedEnv env ("A3_CACHE_DIR", cache.dir.getFullPathName());
    const auto sidecar = library.dir.getChildFile ("song.a3events.json");
    sidecar.replaceWithText ("new");
    const auto to = foldedPathFor (sidecar);
    ASSERT_TRUE (to.getParentDirectory().createDirectory());
    to.replaceWithText ("old");
    EXPECT_NE (moveIntoCache (sidecar, to), juce::String());
    EXPECT_EQ (to.loadFileAsString(), "old");
    EXPECT_EQ (sidecar.loadFileAsString(), "new");
}
