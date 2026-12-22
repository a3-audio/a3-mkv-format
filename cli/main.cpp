// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Attachments.h"
#include "a3t/Audio.h"
#include "a3t/Bench.h"
#include "a3t/Json.h"
#include "a3t/Merge.h"
#include "a3t/Reader.h"
#include "a3t/Sidecar.h"
#include "a3t/Writer.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <random>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace
{
    constexpr int exitOk = 0, exitUsage = 1, exitFailure = 2;

    const char* const usageText =
        "usage:\n"
        "  a3t build  (--original F | --no-original) [--stem1 F ... --stem16 F] --out F\n"
        "             [--meta meta.json] [--cover F] [--convert RATE/DEPTH]\n"
        "             stems are numbered without gaps; --stemN empty is a silent stem (a file\n"
        "             of that name: ./empty); --no-original needs at least --stem1\n"
        "             [--waveform waveform.bin] [--features sections.bin] [--levels levels.json]\n"
        "             [--stem-source METHOD [--model-set S] [--separator-version V] [--created-at ISO]]\n"
        "             [--grid-method METHOD] [--tag NAME=VALUE ...]\n"
        "  a3t add    FILE [--waveform waveform.bin] [--features sections.bin] [--levels levels.json]\n"
        "             [--stem-source METHOD [--model-set S] [--separator-version V] [--created-at ISO]]\n"
        "             [--grid-method METHOD] [--tag NAME=VALUE ...]   (at least one)\n"
        "             stem source: a3-stem-separator, loose-files, artist-stems, unknown\n"
        "             (--model-set only with a3-stem-separator); grid method: btrack, manual, unknown; ISO: 2026-10-29T19:24:10Z\n"
        "             --tag: one source tag, split at the first '=' (repeatable, kept in order); on add the given\n"
        "             tags replace all of the file's\n"
        "  a3t fill   FILE [--artist A] [--album A] [--year N] [--dry-run]   (at least one)\n"
        "             sets only the fields that are empty (year 0 is empty), never overwrites; --dry-run only says what\n"
        "  a3t info   FILE\n"
        "  a3t verify FILE\n"
        "  a3t merge  FILE --take all|none|KEY[,KEY...] [--list]\n"
        "  a3t seekbench FILE [--seeks N] [--compare DIR]\n";

    // Relative paths are the shell's, so they resolve against the working directory.
    juce::File fileArg (const juce::String& path)
    {
        return juce::File::getCurrentWorkingDirectory().getChildFile (path);
    }

    int usageError (const juce::String& why)
    {
        std::cerr << "a3t: " << why << "\n" << usageText;
        return exitUsage;
    }

    int failure (const juce::String& why)
    {
        std::cerr << "a3t: " << why << "\n";
        return exitFailure;
    }

    // Flags that take a value, flags that may be given more than once, flags that take no value, and the positional
    // arguments in between.
    struct Options
    {
        std::map<juce::String, juce::String> values;
        std::map<juce::String, juce::StringArray> lists;   // the values of a repeatable flag, in order
        std::set<juce::String> switches;
        juce::StringArray positional;
        juce::String error;

        bool has (const juce::String& name) const
        {
            return values.count (name) > 0 || lists.count (name) > 0 || switches.count (name) > 0;
        }
        juce::String value (const juce::String& name) const
        {
            const auto it = values.find (name);
            return it == values.end() ? juce::String() : it->second;
        }
        juce::StringArray all (const juce::String& name) const
        {
            const auto it = lists.find (name);
            return it == lists.end() ? juce::StringArray() : it->second;
        }
    };

    Options parseOptions (const juce::StringArray& args, const juce::StringArray& valueFlags,
                          const juce::StringArray& switchFlags, const juce::StringArray& repeatableFlags = {})
    {
        Options options;
        for (int i = 0; i < args.size() && options.error.isEmpty(); ++i)
        {
            const auto& arg = args[i];
            if (! arg.startsWith ("--"))
                options.positional.add (arg);
            else if (switchFlags.contains (arg))
                options.switches.insert (arg);
            else if (! valueFlags.contains (arg) && ! repeatableFlags.contains (arg))
                options.error = "unknown option " + arg;
            else if (i + 1 >= args.size() || args[i + 1].startsWith ("--"))
                options.error = "option " + arg + " needs a value";
            else if (repeatableFlags.contains (arg))
                options.lists[arg].add (args[++i]);
            else if (options.has (arg))
                options.error = "option " + arg + " given twice";
            else
                options.values[arg] = args[++i];
        }
        return options;
    }

    juce::String missingOf (const Options& options, const juce::StringArray& required)
    {
        for (const auto& name : required)
            if (! options.has (name))
                return "missing " + name;
        return {};
    }

    juce::String statusName (a3t::Status s)
    {
        switch (s)
        {
            case a3t::Status::ok: return "ok";
            case a3t::Status::damaged: return "damaged";
            case a3t::Status::newer: return "newer";
            case a3t::Status::none: break;
        }
        return "none";
    }

    juce::String whyNotOpened (const a3t::OpenResult& opened)
    {
        switch (opened.status)
        {
            case a3t::Status::damaged: return "a3t.json is missing or unreadable";
            case a3t::Status::newer: return "the file was written by a newer a3t";
            case a3t::Status::none:
                return opened.error.isEmpty() ? juce::String ("not a readable a3mkv file")
                                              : "not a readable a3mkv file: " + opened.error;
            case a3t::Status::ok: break;
        }
        return {};
    }

    // --- analysis blobs (build, add) -------------------------------------------------------------

    // --waveform and --features: blob files in the format's own layout (README), checked as they are read;
    // --levels: a levels document (a JSON object), stored as it is.
    juce::String loadAnalysis (const Options& options, a3t::AnalysisAttachments& analysis)
    {
        if (options.has ("--waveform"))
        {
            const auto file = fileArg (options.value ("--waveform"));
            juce::MemoryBlock bytes;
            if (! file.loadFileAsData (bytes) || ! (analysis.waveform = a3t::decodeWaveform (bytes)))
                return "--waveform: " + file.getFullPathName() + " is not a waveform.bin of version "
                       + juce::String (a3t::waveformVersion);
        }
        if (options.has ("--features"))
        {
            const auto file = fileArg (options.value ("--features"));
            juce::MemoryBlock bytes;
            if (! file.loadFileAsData (bytes) || ! (analysis.sections = a3t::decodeSectionFeatures (bytes)))
                return "--features: " + file.getFullPathName() + " is not a sections.bin of version "
                       + juce::String (a3t::sectionsVersion);
        }
        if (options.has ("--levels"))
        {
            const auto file = fileArg (options.value ("--levels"));
            juce::MemoryBlock bytes;
            if (! file.loadFileAsData (bytes) || ! (analysis.levels = a3t::decodeLevels (bytes)))
                return "--levels: " + file.getFullPathName() + " is not a JSON object within the levels limits";
        }
        return {};
    }

    // --- stem source and grid method (build, add) ------------------------------------------------

    const juce::StringArray provenanceFlags { "--stem-source", "--model-set", "--separator-version", "--created-at",
                                              "--grid-method" };
    const juce::StringArray stemSourceDetailFlags { "--model-set", "--separator-version", "--created-at" };

    struct Provenance
    {
        std::optional<a3t::StemSource> stemSource;
        std::optional<juce::String> gridMethod;
    };

    std::optional<juce::String> valueIfGiven (const Options& options, const juce::String& flag)
    {
        return options.has (flag) ? std::optional<juce::String> (options.value (flag)) : std::nullopt;
    }

    // The options as a stem source (only with --stem-source); a usage error text, or empty.
    juce::String parseStemSource (const Options& options, std::optional<a3t::StemSource>& stemSource)
    {
        for (const auto& flag : stemSourceDetailFlags)
        {
            if (options.has (flag) && ! options.has ("--stem-source"))
                return flag + " needs --stem-source";
            if (options.has (flag) && options.value (flag).isEmpty())
                return flag + " needs a value";
        }
        if (! options.has ("--stem-source"))
            return {};
        a3t::StemSource s { options.value ("--stem-source"), valueIfGiven (options, "--model-set"),
                            valueIfGiven (options, "--separator-version"), valueIfGiven (options, "--created-at"), {} };
        if (! a3t::isStemSourceMethod (s.method))
            return "--stem-source takes a3-stem-separator, loose-files, artist-stems or unknown";
        if (s.modelSet && s.method != a3t::separatorMethod)
            return "--model-set is only for --stem-source a3-stem-separator";
        if (s.createdAt && ! a3t::isUtcTimestamp (*s.createdAt))
            return "--created-at takes an ISO-8601 UTC time such as 2026-10-29T19:24:10Z";
        stemSource = s;
        return {};
    }

    juce::String parseProvenance (const Options& options, Provenance& provenance)
    {
        if (const auto error = parseStemSource (options, provenance.stemSource); error.isNotEmpty())
            return error;
        if (! options.has ("--grid-method"))
            return {};
        if (! a3t::isGridMethod (options.value ("--grid-method")))
            return "--grid-method takes btrack, manual or unknown";
        provenance.gridMethod = options.value ("--grid-method");
        return {};
    }

    // --- source tags (build, add) -------------------------------------------------------------------

    const juce::String tagFlag = "--tag";

    // Every --tag NAME=VALUE, split at the first '=', in the order given, checked against the format's limits;
    // a usage error text, or empty.
    juce::String parseTags (const Options& options, std::vector<a3t::SourceTag>& tags)
    {
        a3t::TrackInfo given;
        for (const auto& text : options.all (tagFlag))
        {
            const auto equals = text.indexOfChar ('=');
            if (equals < 0)
                return tagFlag + " takes NAME=VALUE: " + text;
            given.tags.push_back ({ text.substring (0, equals), text.substring (equals + 1), {} });
        }
        if (const auto error = a3t::checkTags (given); error.isNotEmpty())
            return tagFlag + ": " + error;
        tags = std::move (given.tags);
        return {};
    }

    bool hasAny (const Options& options, const juce::StringArray& flags)
    {
        return std::any_of (flags.begin(), flags.end(), [&options] (const juce::String& f) { return options.has (f); });
    }

    // --- build ----------------------------------------------------------------------------------

    bool isDigits (const juce::String& text, int maxLength)
    {
        return text.isNotEmpty() && text.length() <= maxLength && text.containsOnly ("0123456789");
    }

    // "RATE/DEPTH": exactly one slash, a rate in 1..768000 and a depth of 16 or 24.
    bool parseConvert (const juce::String& text, a3t::ConvertTarget& target)
    {
        constexpr int maxRate = 768000;
        const auto slash = text.indexOfChar ('/');
        if (slash < 0 || text.indexOfChar (slash + 1, '/') >= 0)
            return false;
        const auto rateText = text.substring (0, slash), depthText = text.substring (slash + 1);
        if (! isDigits (rateText, 7) || ! isDigits (depthText, 2))
            return false;
        const auto rate = rateText.getIntValue(), depth = depthText.getIntValue();
        if (rate <= 0 || rate > maxRate || (depth != 16 && depth != 24))
            return false;
        target = { false, rate, depth };
        return true;
    }

    // A meta file may be any subset of a3t.json, and may lack "version"; parse itself stays strict.
    bool parseMeta (const juce::File& metaFile, bool hasMeta, a3t::A3tData& data, juce::String& error)
    {
        auto text = hasMeta ? metaFile.loadFileAsString() : juce::String ("{}");
        if (hasMeta && ! metaFile.existsAsFile())
        {
            error = "cannot read " + metaFile.getFullPathName();
            return false;
        }
        if (a3t::nestsTooDeep (text))
        {
            error = "the meta file nests too deeply";
            return false;
        }
        const auto json = juce::JSON::parse (text);
        auto* object = json.getDynamicObject();
        if (object == nullptr)
        {
            error = "the meta file is not a JSON object";
            return false;
        }
        // parse would keep the first maxEvents and drop the rest without a word.
        if (const auto* events = object->getProperty ("events").getArray(); events != nullptr && events->size() > a3t::maxEvents)
        {
            error = "the meta file has " + juce::String (events->size()) + " events; the cap is " + juce::String (a3t::maxEvents);
            return false;
        }
        if (! object->hasProperty ("version"))
            object->setProperty ("version", a3t::formatVersion);
        const auto loaded = a3t::parse (juce::JSON::toString (json));
        if (loaded.status != a3t::Status::ok)
        {
            error = "the meta file is not valid a3t.json (" + statusName (loaded.status) + ")";
            return false;
        }
        data = loaded.data;
        return true;
    }

    const juce::String silentStemWord = "empty";

    juce::String stemFlag (int n) { return "--stem" + juce::String (n); }

    // --stem1 .. --stem16, then the flags of the rest of build.
    juce::StringArray buildValueFlags()
    {
        juce::StringArray flags { "--original", "--meta", "--out", "--cover", "--convert", "--waveform", "--features", "--levels" };
        flags.addArray (provenanceFlags);
        for (int s = 1; s <= a3t::maxStems; ++s)
            flags.add (stemFlag (s));
        return flags;
    }

    // The stems given, as --stem1..N; empty with `error` set when there is a gap (position is meaning).
    std::vector<juce::File> stemsGiven (const Options& options, juce::String& error)
    {
        int highest = 0;
        for (int s = 1; s <= a3t::maxStems; ++s)
            if (options.has (stemFlag (s)))
                highest = s;
        std::vector<juce::File> stems;
        for (int s = 1; s <= highest; ++s)
        {
            if (! options.has (stemFlag (s)))
            {
                error = "missing " + stemFlag (s) + " (stems are numbered without gaps, and " + stemFlag (highest) + " was given)";
                return {};
            }
            // The word "empty" is a silent stem; ./empty is a file of that name.
            stems.push_back (options.value (stemFlag (s)) == silentStemWord ? juce::File()
                                                                              : fileArg (options.value (stemFlag (s))));
        }
        return stems;
    }

    // Exactly one of --original F and --no-original; a file without an original needs a stem.
    juce::String checkOriginalChoice (const Options& options, size_t stemCount)
    {
        if (options.has ("--original") && options.has ("--no-original"))
            return "--original and --no-original exclude each other";
        if (! options.has ("--original") && ! options.has ("--no-original"))
            return "give --original F, or --no-original for a file without an original";
        if (options.has ("--no-original") && stemCount == 0)
            return "--no-original needs at least --stem1";
        return {};
    }

    int build (const juce::StringArray& args)
    {
        const auto options = parseOptions (args, buildValueFlags(), { "--no-original" }, { tagFlag });
        if (options.error.isNotEmpty() || options.positional.size() > 0)
            return usageError (options.error.isNotEmpty() ? options.error : "unexpected argument " + options.positional[0]);
        if (const auto missing = missingOf (options, { "--out" }); missing.isNotEmpty())
            return usageError (missing);
        juce::String stemError;
        auto stems = stemsGiven (options, stemError);
        if (stemError.isNotEmpty())
            return usageError (stemError);
        if (const auto choice = checkOriginalChoice (options, stems.size()); choice.isNotEmpty())
            return usageError (choice);

        a3t::WriteRequest request;
        if (options.has ("--convert") && ! parseConvert (options.value ("--convert"), request.convert))
            return usageError ("--convert takes RATE/DEPTH, for example 44100/24 (depth 16 or 24)");
        Provenance provenance;
        if (const auto error = parseProvenance (options, provenance); error.isNotEmpty())
            return usageError (error);
        std::vector<a3t::SourceTag> tags;
        if (const auto error = parseTags (options, tags); error.isNotEmpty())
            return usageError (error);

        juce::String error;
        if (! parseMeta (fileArg (options.value ("--meta")), options.has ("--meta"), request.data, error))
            return failure (error);
        if (request.data.revision == 0)
            request.data.revision = 1;
        if (provenance.stemSource)
            request.data.stemSource = provenance.stemSource;
        if (provenance.gridMethod)
        {
            if (! request.data.analysis.grid)
                return failure ("--grid-method needs an analysis.grid in the meta file");
            request.data.analysis.grid->method = provenance.gridMethod;
        }
        if (options.has (tagFlag))
            a3t::replaceTags (request.data.track, std::move (tags));

        request.noOriginal = options.has ("--no-original");
        if (! request.noOriginal)
            request.original = fileArg (options.value ("--original"));
        request.stems = std::move (stems);
        if (options.has ("--cover"))
            request.cover = fileArg (options.value ("--cover"));
        if (const auto analysisError = loadAnalysis (options, request.attachments); analysisError.isNotEmpty())
            return failure (analysisError);
        request.output = fileArg (options.value ("--out"));

        const auto result = a3t::writeTrack (request);
        if (! result.ok)
            return failure (result.error);
        std::cout << request.output.getFullPathName() << "\n";
        return exitOk;
    }

    // --- fill -----------------------------------------------------------------------------------

    constexpr int firstYear = 1900, lastYear = 2100;

    // A year in the range, or 0.
    int parseYear (const juce::String& text)
    {
        if (! text.containsOnly ("0123456789") || text.isEmpty() || text.length() > 4)
            return 0;
        const auto year = text.getIntValue();
        return year >= firstYear && year <= lastYear ? year : 0;
    }

    int fill (const juce::StringArray& args)
    {
        const auto options = parseOptions (args, { "--artist", "--album", "--year" }, { "--dry-run" });
        if (options.error.isNotEmpty() || options.positional.size() != 1)
            return usageError (options.error.isNotEmpty() ? options.error : "fill takes one FILE");
        if (! hasAny (options, { "--artist", "--album", "--year" }))
            return usageError ("fill needs --artist, --album or --year");
        const auto year = options.has ("--year") ? parseYear (options.value ("--year")) : 0;
        if (options.has ("--year") && year == 0)
            return usageError ("--year takes a year from " + juce::String (firstYear) + " to " + juce::String (lastYear));
        for (const auto* flag : { "--artist", "--album" })
            if (options.has (flag) && options.value (flag).trim().isEmpty())
                return usageError (juce::String (flag) + " must not be empty");

        const auto file = fileArg (options.positional[0]);
        const auto opened = a3t::openTrack (file);
        if (opened.status != a3t::Status::ok)
            return failure (whyNotOpened (opened));

        auto data = opened.data;
        std::vector<juce::String> set;
        const auto fillText = [&] (const char* flag, juce::String& field, const char* name) {
            if (! options.has (flag) || field.isNotEmpty())
                return;
            field = options.value (flag).trim();
            set.push_back (juce::String (name) + ": " + field);
        };
        fillText ("--artist", data.track.artist, "artist");
        fillText ("--album", data.track.album, "album");
        if (options.has ("--year") && data.track.year == 0)
        {
            data.track.year = year;
            set.push_back ("year: " + juce::String (year));
        }
        if (set.empty())
        {
            std::cout << "nothing to fill\n";
            return exitOk;
        }
        const bool dryRun = options.switches.count ("--dry-run") > 0;
        for (const auto& line : set)
            std::cout << (dryRun ? "would set " : "set ") << line << "\n";
        if (dryRun)
            return exitOk;

        data.revision = opened.data.revision + 1;   // the laptop's copy changed, as a merge does it
        const auto written = a3t::rewriteMetadata (file, data);
        return written.ok ? exitOk : failure (written.error);
    }

    // --- add ------------------------------------------------------------------------------------

    int add (const juce::StringArray& args)
    {
        juce::StringArray valueFlags { "--waveform", "--features", "--levels" };
        valueFlags.addArray (provenanceFlags);
        const auto options = parseOptions (args, valueFlags, {}, { tagFlag });
        if (options.error.isNotEmpty() || options.positional.size() != 1)
            return usageError (options.error.isNotEmpty() ? options.error : "add takes one FILE");
        if (! hasAny (options, { "--waveform", "--features", "--levels", "--stem-source", "--grid-method", tagFlag }))
            return usageError ("add needs --waveform, --features, --levels, --stem-source, --grid-method or --tag");
        Provenance provenance;
        if (const auto error = parseProvenance (options, provenance); error.isNotEmpty())
            return usageError (error);
        std::vector<a3t::SourceTag> tags;
        if (const auto error = parseTags (options, tags); error.isNotEmpty())
            return usageError (error);

        a3t::TrackAdditions additions { {}, provenance.stemSource, provenance.gridMethod, std::nullopt };
        if (options.has (tagFlag))
            additions.tags = std::move (tags);
        if (const auto error = loadAnalysis (options, additions.attachments); error.isNotEmpty())
            return failure (error);
        const auto file = fileArg (options.positional[0]);
        const auto result = a3t::addToTrack (file, additions);
        return result.ok ? exitOk : failure (result.error);
    }

    // --- info -----------------------------------------------------------------------------------

    juce::String pointerLine (const char* what, const std::optional<a3t::AttachmentRef>& pointer)
    {
        return juce::String (what) + ": "
               + (pointer ? pointer->attachment + ", version " + juce::String (pointer->version) : juce::String ("none"));
    }

    // Tells merged data from rig-overlaid data.
    juce::String sidecarLine (const a3t::OpenResult& opened)
    {
        if (opened.appliedSidecar != juce::File())
            return "sidecar: applied (" + opened.appliedSidecar.getFullPathName() + ")";
        if (opened.error.isNotEmpty())
            return "sidecar: ignored (" + opened.error + ")";
        return "sidecar: none";
    }

    int info (const juce::StringArray& args)
    {
        const auto options = parseOptions (args, {}, {});
        if (options.error.isNotEmpty() || options.positional.size() != 1)
            return usageError (options.error.isNotEmpty() ? options.error : "info takes one FILE");

        const auto file = fileArg (options.positional[0]);
        const auto opened = a3t::openTrackWithSidecar (file);
        if (opened.status == a3t::Status::none || opened.status == a3t::Status::newer)
            return failure (whyNotOpened (opened));

        if (opened.status == a3t::Status::ok)
            std::cout << a3t::serialise (opened.data) << "\n";
        std::cout << "status: " << statusName (opened.status) << "\n"
                  << "tracks: " << opened.layout.audioTracks << "\n"
                  << "stems: " << opened.layout.stemCount() << "\n";
        for (const auto& over : opened.overLimit)
            std::cout << "over limit: " << over << " (the first entries read)\n";
        if (opened.status == a3t::Status::ok)
            std::cout << "original: " << (opened.data.track.audio.source == a3t::noOriginalSource ? "none" : "yes") << "\n"
                      << pointerLine ("waveform", opened.data.analysis.waveform) << "\n"
                      << pointerLine ("sections", opened.data.analysis.sections) << "\n"
                      << pointerLine ("levels", opened.data.analysis.levels) << "\n"
                      << "tags: " << (juce::int64) opened.data.track.tags.size() << "\n";
        std::cout
                  << "rate: " << opened.layout.sampleRate << "\n"
                  << "frames: " << opened.layout.lengthFrames << "\n"
                  << sidecarLine (opened) << "\n";
        return exitOk;
    }

    // --- verify ---------------------------------------------------------------------------------

    int verify (const juce::StringArray& args)
    {
        const auto options = parseOptions (args, {}, {});
        if (options.error.isNotEmpty() || options.positional.size() != 1)
            return usageError (options.error.isNotEmpty() ? options.error : "verify takes one FILE");

        const auto file = fileArg (options.positional[0]);
        const auto opened = a3t::openTrack (file);
        if (opened.status != a3t::Status::ok)
            return failure (whyNotOpened (opened));
        const auto checked = a3t::verifyTrack (file);
        return checked.ok ? exitOk : failure (checked.error);
    }

    // --- merge ----------------------------------------------------------------------------------

    struct MergeInput
    {
        a3t::A3tData laptop;
        a3t::Sidecar rig;
        juce::File sidecarFile;
        juce::MemoryBlock sidecarBytes;   // as read, so a sidecar the rig rewrote meanwhile is never deleted
        juce::String error;
    };

    MergeInput loadMergeInput (const juce::File& file)
    {
        MergeInput in;
        const auto opened = a3t::openTrack (file);
        if (opened.status != a3t::Status::ok)
        {
            in.error = whyNotOpened (opened);
            return in;
        }
        in.laptop = opened.data;

        in.sidecarFile = a3t::sidecarFileFor (file);
        if (! in.sidecarFile.existsAsFile())
        {
            const auto byUuid = a3t::findSidecarByUuid (file.getParentDirectory(), in.laptop.uuid);
            if (! byUuid.has_value())
            {
                in.error = "no sidecar found for this track";
                return in;
            }
            in.sidecarFile = *byUuid;
        }
        // Read before parsing: a change in between then makes the bytes differ at delete time.
        in.sidecarFile.loadFileAsData (in.sidecarBytes);
        const auto loaded = a3t::loadSidecar (in.sidecarFile);
        if (loaded.status != a3t::Status::ok)
            in.error = "the sidecar is " + statusName (loaded.status) + ": " + in.sidecarFile.getFullPathName();
        else if (! a3t::belongsTo (loaded.sidecar, in.laptop))
            in.error = "the sidecar belongs to another track: " + in.sidecarFile.getFullPathName();
        in.rig = loaded.sidecar;
        return in;
    }

    void printChanges (const std::vector<a3t::Change>& changes)
    {
        const char* const kinds[] = { "added", "removed", "changed" };
        for (const auto& c : changes)
            std::cout << c.key << "\t" << kinds[(int) c.kind] << "\t" << c.laptop << "\t" << c.rig
                      << (c.automatic ? "\tautomatic" : "") << "\n";
    }

    // Splits on commas and keeps empty elements, so "a,,b" can be told from "a,b".
    juce::StringArray splitKeys (const juce::String& text)
    {
        juce::StringArray keys;
        int start = 0;
        for (int comma; (comma = text.indexOfChar (start, ',')) >= 0; start = comma + 1)
            keys.add (text.substring (start, comma));
        keys.add (text.substring (start));
        return keys;
    }

    // "all", "none" or a comma-separated list without empty elements; empty keys on error.
    bool validTake (const juce::String& take)
    {
        if (take == "all" || take == "none")
            return true;
        for (const auto& key : splitKeys (take))
            if (key.trim().isEmpty())
                return false;
        return true;
    }

    // Empty set for "none"; every chosen key must exist in the diff, otherwise `error` says which.
    std::set<juce::String> keysToTake (const juce::String& take, const std::vector<a3t::Change>& changes,
                                       juce::String& error)
    {
        std::set<juce::String> known, chosen;
        for (const auto& c : changes)
        {
            known.insert (c.key);
            if (take == "all" && ! c.automatic)
                chosen.insert (c.key);
        }
        if (take == "all" || take == "none")
            return chosen;
        for (const auto& key : splitKeys (take))
        {
            if (known.count (key) == 0)
                error = "no such change: " + key;
            chosen.insert (key);
        }
        return chosen;
    }

    // After a merge (or an empty one) the sidecar has nothing left to say, unless it holds keys this
    // a3t cannot carry into the file, or the rig rewrote it meanwhile: then it stays.
    int retireSidecar (const MergeInput& in, const juce::String& what, const juce::String& removedNote)
    {
        const auto unknown = in.rig.unknownKeyNames();
        if (! unknown.isEmpty())
        {
            std::cerr << "a3t: " << what << "; sidecar kept: it holds keys this a3t does not know: "
                      << unknown.joinIntoString (", ") << "\n";
            return exitOk;
        }
        if (! a3t::deleteSidecarIfUnchanged (in.sidecarFile, in.sidecarBytes))
            return failure (what + ", but the sidecar changed meanwhile (or cannot be removed) and was kept: "
                            + in.sidecarFile.getFullPathName());
        if (removedNote.isNotEmpty())
            std::cerr << "a3t: " << what << "; " << removedNote << "\n";
        return exitOk;
    }

    int merge (const juce::StringArray& args)
    {
        const auto options = parseOptions (args, { "--take" }, { "--list" });
        if (options.error.isNotEmpty() || options.positional.size() != 1)
            return usageError (options.error.isNotEmpty() ? options.error : "merge takes one FILE");
        if (! options.has ("--list") && ! options.has ("--take"))
            return usageError ("merge needs --take or --list");
        if (options.has ("--list") && options.has ("--take"))
            return usageError ("--take and --list cannot be combined");
        if (options.has ("--take") && ! validTake (options.value ("--take")))
            return usageError ("--take needs all, none or KEY[,KEY...] without empty keys");

        const auto file = fileArg (options.positional[0]);
        const auto in = loadMergeInput (file);
        if (in.error.isNotEmpty())
            return failure (in.error);

        if (a3t::laptopChangedSince (in.laptop, in.rig))
            std::cerr << "a3t: note: the laptop's copy changed after the rig's sidecar was made\n";

        const auto changes = a3t::diff (in.laptop, in.rig);
        if (options.has ("--list"))
        {
            printChanges (changes);
            return exitOk;
        }

        juce::String error;
        const auto take = options.value ("--take");
        const auto chosen = keysToTake (take, changes, error);
        if (error.isNotEmpty())
            return failure (error);
        if (changes.empty())
            return retireSidecar (in, "nothing to merge", "the sidecar matched the file and was removed");
        if (take == "none")
            return exitOk;

        const auto merged = a3t::applyChanges (in.laptop, in.rig, chosen);
        const auto written = a3t::rewriteMetadata (file, merged);
        if (! written.ok)
            return failure (written.error);
        // Only after the file is safely rewritten.
        return retireSidecar (in, "merged", {});
    }

    // --- seekbench ------------------------------------------------------------------------------

    constexpr int defaultSeeks = 100, maxSeeks = 100000;
    constexpr unsigned randomSeed = 1;   // fixed, so two runs (or two sticks) draw the same positions

    using Decoders = std::vector<std::unique_ptr<a3t::TrackDecoder>>;

    struct SeekRun
    {
        std::vector<double> milliseconds;
        double bytesPerAudioSecond = -1.0;   // negative: the byte count is not available
    };

    // Bytes the process has read so far (Linux); nullopt where /proc/self/io is not there.
    std::optional<juce::int64> bytesReadByProcess()
    {
        std::FILE* f = std::fopen ("/proc/self/io", "r");
        if (f == nullptr)
            return std::nullopt;
        char key[64];
        long long value;
        std::optional<juce::int64> rchar;
        while (std::fscanf (f, "%63s %lld", key, &value) == 2)
            if (juce::String (key) == "rchar:")
                rchar = (juce::int64) value;
        std::fclose (f);
        return rchar;
    }

    constexpr int blockFrames = 4096;

    // One decoder's read buffer, made before the clock starts so allocation is not timed.
    struct Planes
    {
        explicit Planes (int channels) : block ((size_t) channels, std::vector<float> (blockFrames))
        {
            for (auto& plane : block)
                pointers.push_back (plane.data());
        }
        std::vector<std::vector<float>> block;
        std::vector<float*> pointers;
    };

    // Reads up to one second; false when the decoder failed.
    bool readOneSecond (a3t::TrackDecoder& decoder, Planes& planes, juce::int64& framesRead)
    {
        framesRead = 0;
        for (int n; framesRead < decoder.sampleRate() && (n = decoder.read (planes.pointers.data(), blockFrames)) > 0;)
            framesRead += n;
        return ! decoder.failed();
    }

    // What StemDeck does on a hot cue: all stems seek to one frame, then read one second.
    // The bytes figure is the process's rchar (cache hits count) over the seconds stem 1 read:
    // bytes per second of music, the stems being read together.
    bool measureSeeks (Decoders& decoders, juce::int64 lengthFrames, int seeks, SeekRun& run, juce::String& error)
    {
        std::mt19937_64 random (randomSeed);
        const auto rate = decoders.front()->sampleRate();
        std::uniform_int_distribution<juce::int64> pick (0, std::max<juce::int64> (0, lengthFrames - rate));
        std::vector<Planes> buffers;
        for (const auto& decoder : decoders)
            buffers.emplace_back (decoder->channels());
        const auto bytesBefore = bytesReadByProcess();
        double audioSeconds = 0.0;
        for (int i = 0; i < seeks; ++i)
        {
            const auto frame = pick (random);
            const auto start = std::chrono::steady_clock::now();
            juce::int64 firstStemFrames = 0;
            for (size_t d = 0; d < decoders.size(); ++d)
            {
                juce::int64 framesRead = 0;
                if (! decoders[d]->seek (frame) || ! readOneSecond (*decoders[d], buffers[d], framesRead))
                {
                    error = "seeking to frame " + juce::String (frame) + " failed";
                    return false;
                }
                if (d == 0)
                    firstStemFrames = framesRead;
            }
            const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
            run.milliseconds.push_back (took.count());
            audioSeconds += (double) firstStemFrames / rate;
        }
        const auto bytesAfter = bytesReadByProcess();
        if (bytesBefore.has_value() && bytesAfter.has_value() && audioSeconds > 0.0)
            run.bytesPerAudioSecond = (double) (*bytesAfter - *bytesBefore) / audioSeconds;
        return true;
    }

    void printSeekRun (const SeekRun& run)
    {
        const auto stats = a3t::summarise (run.milliseconds);
        std::cout << "seeks: " << run.milliseconds.size() << "\n"
                  << "median ms: " << juce::String (stats.median, 2) << "\n"
                  << "p95 ms: " << juce::String (stats.p95, 2) << "\n"
                  << "max ms: " << juce::String (stats.max, 2) << "\n"
                  << "bytes read per second of audio: "
                  << (run.bytesPerAudioSecond < 0.0 ? juce::String ("n/a") : juce::String (run.bytesPerAudioSecond, 2))
                  << "\n";
    }

    // The stems a deck plays that the file has: audio tracks 1..4 as far as they exist (0 is the original).
    int playableStems (const a3t::TrackLayout& layout) { return std::min (layout.stemCount(), a3t::numStems); }

    int seekbenchStems (const juce::File& file, int seeks, SeekRun& run, juce::String& error)
    {
        const auto opened = a3t::openTrack (file);
        if (opened.status != a3t::Status::ok)
        {
            error = whyNotOpened (opened);
            return exitFailure;
        }
        if (playableStems (opened.layout) == 0)
        {
            error = "no stems to read";
            return exitFailure;
        }
        Decoders decoders;
        for (int stem = 1; stem <= playableStems (opened.layout); ++stem)
            decoders.push_back (a3t::TrackDecoder::open (file, stem));
        for (const auto& d : decoders)
            if (d == nullptr)
            {
                error = "a stem track cannot be opened";
                return exitFailure;
            }
        return measureSeeks (decoders, opened.layout.lengthFrames, seeks, run, error) ? exitOk : exitFailure;
    }

    // `stems` loose files stem1.flac.., as many as the file under test has.
    int seekbenchLoose (const juce::File& dir, int stems, int seeks, SeekRun& run, juce::String& error)
    {
        Decoders decoders;
        juce::int64 length = std::numeric_limits<juce::int64>::max();
        for (int stem = 1; stem <= stems; ++stem)
        {
            const auto stemFile = dir.getChildFile ("stem" + juce::String (stem) + ".flac");
            decoders.push_back (a3t::TrackDecoder::open (stemFile, 0));
            if (decoders.back() == nullptr)
            {
                error = "cannot read " + stemFile.getFullPathName();
                return exitFailure;
            }
            length = std::min (length, decoders.back()->lengthFrames());
            const auto& first = *decoders.front();
            const auto& last = *decoders.back();
            if (last.sampleRate() != first.sampleRate() || last.channels() != first.channels())
            {
                // One seek frame is used for all stems, which only means the same moment at one format.
                error = stemFile.getFullPathName() + " is " + juce::String (last.sampleRate()) + " Hz, "
                        + juce::String (last.channels()) + " channels; stem1.flac is "
                        + juce::String (first.sampleRate()) + " Hz, " + juce::String (first.channels()) + " channels";
                return exitFailure;
            }
        }
        return measureSeeks (decoders, length, seeks, run, error) ? exitOk : exitFailure;
    }

    int seekbench (const juce::StringArray& args)
    {
        const auto options = parseOptions (args, { "--seeks", "--compare" }, {});
        if (options.error.isNotEmpty() || options.positional.size() != 1)
            return usageError (options.error.isNotEmpty() ? options.error : "seekbench takes one FILE");

        int seeks = defaultSeeks;
        if (options.has ("--seeks"))
        {
            const auto text = options.value ("--seeks");
            seeks = isDigits (text, 6) ? text.getIntValue() : 0;
            if (seeks < 1 || seeks > maxSeeks)
                return usageError ("--seeks takes a number from 1 to " + juce::String (maxSeeks));
        }

        SeekRun stems, loose;
        juce::String error;
        const auto file = fileArg (options.positional[0]);
        if (seekbenchStems (file, seeks, stems, error) != exitOk)
            return failure (error);
        const auto stemCount = playableStems (a3t::openTrack (file).layout);
        if (options.has ("--compare")
            && seekbenchLoose (fileArg (options.value ("--compare")), stemCount, seeks, loose, error) != exitOk)
            return failure (error);

        std::cout << "stems: " << stemCount << "\n";
        printSeekRun (stems);
        if (options.has ("--compare"))
        {
            std::cout << "separate files:\n";
            printSeekRun (loose);
        }
        return exitOk;
    }
}

int main (int argc, char** argv)
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));
    if (args.isEmpty())
        return usageError ("no command given");

    const auto command = args[0];
    args.remove (0);
    if (command == "build")  return build (args);
    if (command == "add")    return add (args);
    if (command == "fill")   return fill (args);
    if (command == "info")   return info (args);
    if (command == "verify") return verify (args);
    if (command == "merge")  return merge (args);
    if (command == "seekbench") return seekbench (args);
    return usageError ("unknown command " + command);
}
