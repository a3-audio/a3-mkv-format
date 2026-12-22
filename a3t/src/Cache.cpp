// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Cache.h"

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}

#include <cstdlib>
#include <filesystem>

namespace a3t
{
namespace
{
    juce::String environment (const char* name)
    {
        const char* value = std::getenv (name);
        return value == nullptr ? juce::String() : juce::String::fromUTF8 (value);
    }

    std::filesystem::path pathOf (const juce::File& file)
    {
        return file.getFullPathName().toStdString();
    }

    // realpath of the file; of its folder and its name when the file is not there (yet).
    juce::String canonicalPath (const juce::File& file)
    {
        std::error_code error;
        const auto resolved = std::filesystem::weakly_canonical (pathOf (file), error);
        return error ? file.getFullPathName() : juce::String::fromUTF8 (resolved.string().c_str());
    }

    juce::String sha256Hex (const juce::String& text)
    {
        constexpr int bits = 256;
        uint8_t digest[bits / 8] = {};
        auto* context = av_sha_alloc();
        if (context == nullptr || av_sha_init (context, bits) != 0)
        {
            av_free (context);
            return {};
        }
        const auto* bytes = reinterpret_cast<const uint8_t*> (text.toRawUTF8());
        av_sha_update (context, bytes, text.getNumBytesAsUTF8());
        av_sha_final (context, digest);
        av_free (context);
        return juce::String::toHexString (digest, (int) sizeof digest, 0);
    }

    // `folder` created; false when it cannot be (a file in its place, no rights).
    bool made (const juce::File& folder)
    {
        return folder.isDirectory() || folder.createDirectory().wasOk();
    }

    bool sameBytes (const juce::File& a, const juce::File& b)
    {
        juce::MemoryBlock left, right;
        return a.loadFileAsData (left) && b.loadFileAsData (right) && left == right;
    }
}

juce::File cacheDir()
{
    if (const auto own = environment ("A3_CACHE_DIR"); own.isNotEmpty())
        return juce::File (own);
    if (const auto xdg = environment ("XDG_CACHE_HOME"); xdg.isNotEmpty())
        return juce::File (xdg).getChildFile ("a3");
    const auto home = environment ("HOME");
    const auto base = home.isNotEmpty() ? juce::File (home) : juce::File::getSpecialLocation (juce::File::userHomeDirectory);
    return base.getChildFile (".cache").getChildFile ("a3");
}

juce::String pathKey (const juce::File& file)
{
    return sha256Hex (canonicalPath (file));
}

juce::File lockPathFor (const juce::File& set)
{
    const auto locks = cacheDir().getChildFile ("locks");
    if (! made (locks))
        return {};
    return locks.getChildFile (pathKey (set) + ".lock");
}

juce::File levelsCacheFor (const juce::File& firstStem)
{
    return cacheDir().getChildFile ("levels").getChildFile (pathKey (firstStem) + ".json");
}

juce::File foldedPathFor (const juce::File& file)
{
    const auto base = pathKey (file) + "-" + file.getFileName() + ".folded-"
                      + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    const auto folded = cacheDir().getChildFile ("folded");
    auto candidate = folded.getChildFile (base);
    for (int n = 2; candidate.exists(); ++n)
        candidate = folded.getChildFile (base + "-" + juce::String (n));
    return candidate;
}

juce::String copyThenRemove (const juce::File& from, const juce::File& to)
{
    if (to.exists())
        return to.getFullPathName() + " is taken";
    if (! made (to.getParentDirectory()))
        return "cannot make " + to.getParentDirectory().getFullPathName();
    if (! from.copyFileTo (to))
        return "cannot copy " + from.getFullPathName() + " to " + to.getFullPathName();
    if (! sameBytes (from, to))
    {
        to.deleteFile();   // our own copy, not what it was meant to be
        return "the copy at " + to.getFullPathName() + " did not read back as " + from.getFullPathName();
    }
    if (! from.deleteFile())
        return "copied to " + to.getFullPathName() + ", but " + from.getFullPathName() + " could not be removed";
    return {};
}

juce::String moveIntoCache (const juce::File& from, const juce::File& to)
{
    if (! from.existsAsFile())
        return from.getFullPathName() + " is not there";
    if (to.exists())
        return to.getFullPathName() + " is taken";
    if (! made (to.getParentDirectory()))
        return "cannot make " + to.getParentDirectory().getFullPathName();
    std::error_code error;
    std::filesystem::rename (pathOf (from), pathOf (to), error);
    if (! error)
        return {};
    if (error != std::errc::cross_device_link)
        return "cannot move " + from.getFullPathName() + " to " + to.getFullPathName() + ": "
               + juce::String (error.message());
    return copyThenRemove (from, to);
}
}
