// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "MkvScan.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <limits>

namespace a3t
{
namespace
{
    // Matroska element IDs, marker bits included (as the specification writes them).
    constexpr juce::uint32 idEbml = 0x1A45DFA3, idSegment = 0x18538067;
    constexpr juce::uint32 idSeekHead = 0x114D9B74, idInfo = 0x1549A966, idTracks = 0x1654AE6B, idCluster = 0x1F43B675,
                           idCues = 0x1C53BB6B, idAttachments = 0x1941A469, idChapters = 0x1043A770, idTags = 0x1254C367;
    constexpr juce::uint32 idSeek = 0x4DBB, idSeekPosition = 0x53AC;
    constexpr juce::uint32 idAttachedFile = 0x61A7, idFileName = 0x466E, idFileData = 0x465C;
    constexpr juce::uint32 idVoid = 0xEC, idCrc = 0xBF;
    constexpr juce::uint32 idCuePoint = 0xBB, idCueTrackPositions = 0xB7, idCueClusterPosition = 0xF1;
    constexpr std::array<juce::uint32, 7> clusterChildren { 0xE7, 0xA3, 0xA0, 0xA7, 0xAB, 0x5854, 0xAF };

    // The top-level elements libav reads into memory.
    constexpr std::array<juce::uint32, 7> loadedLevel1 { idSeekHead, idInfo, idTracks, idCues, idAttachments, idChapters, idTags };

    constexpr size_t maxHeaderBytes = 12;
    constexpr int maxSeekEntries = 256;

    template <size_t N>
    bool isOneOf (juce::uint32 id, const std::array<juce::uint32, N>& ids)
    {
        return std::find (ids.begin(), ids.end(), id) != ids.end();
    }

    juce::int64 saturatingAdd (juce::int64 a, juce::int64 b)
    {
        return a > std::numeric_limits<juce::int64>::max() - b ? std::numeric_limits<juce::int64>::max() : a + b;
    }

    juce::String at (juce::int64 pos) { return "0x" + juce::String::toHexString (pos); }

    struct Header
    {
        juce::uint32 id = 0;
        juce::int64 start = 0, dataStart = 0, size = 0;
        bool unknownSize = false;

        juce::int64 end() const { return saturatingAdd (dataStart, size); }
    };

    // pread through one window, so a run of small elements costs one read per window, not one per header.
    class Window
    {
    public:
        Window (int fdToUse, juce::int64 sizeOfFile) : fd (fdToUse), fileSize (sizeOfFile) {}

        // Up to `count` bytes at `pos` (fewer at the end of the file).
        size_t read (juce::int64 pos, void* out, size_t count)
        {
            if (pos < 0 || pos >= fileSize || count > buffer.size())
                return 0;
            if (pos < start || pos + (juce::int64) count > start + (juce::int64) filled)
                fill (pos);
            const auto available = (size_t) std::max<juce::int64> (0, start + (juce::int64) filled - pos);
            const auto n = std::min (count, available);
            std::memcpy (out, buffer.data() + (pos - start), n);
            return n;
        }

    private:
        void fill (juce::int64 pos)
        {
            start = pos;
            filled = 0;
            while (filled < buffer.size())
            {
                const auto got = ::pread (fd, buffer.data() + filled, buffer.size() - filled, pos + (juce::int64) filled);
                if (got <= 0)
                    break;
                filled += (size_t) got;
            }
        }

        int fd;
        juce::int64 fileSize;
        std::array<unsigned char, 16384> buffer {};
        juce::int64 start = 0;
        size_t filled = 0;
    };

    class Scanner
    {
    public:
        Scanner (int fd, juce::int64 size) : window (fd, size), length (size) {}

        std::optional<ContainerSizes> run()
        {
            const auto first = header (0);
            if (! first || first->id != idEbml || first->unknownSize)
                return std::nullopt;
            // The one place before the segment (a cue position can wrap to it): the real header is about 40 bytes.
            if (first->size > maxEbmlHeaderBytes)
                return damage ("an EBML header of " + juce::String (first->size) + " bytes; the cap is "
                               + juce::String (maxEbmlHeaderBytes));
            auto pos = first->end();
            const auto segment = header (pos);
            if (! segment || segment->id != idSegment)
                return damage ("no segment after the EBML header");
            walkSegment (segment->dataStart, segment->unknownSize ? length : segment->end());
            checkCues();
            if (sizes.structureProblem.isEmpty() && ! segment->unknownSize && segment->end() < length)
                damage ("data after the segment, at " + at (segment->end()));
            return sizes;
        }

    private:
        std::optional<ContainerSizes> fail (const juce::String& problem)
        {
            if (sizes.structureProblem.isEmpty())
                sizes.structureProblem = problem;
            return sizes;
        }

        bool failed() const { return sizes.structureProblem.isNotEmpty(); }

        std::optional<ContainerSizes> damage (const juce::String& what)
        {
            return fail ("the container is damaged or not one a reader vouches for: " + what);
        }

        // A cluster (or, in a cluster of unknown size, a block) larger than a reader takes: libav reads a block
        // into memory whole.
        bool clusterTooLarge (const Header& h, const char* what)
        {
            if (h.size <= maxClusterBytes)
                return false;
            fail (juce::String (what) + " at " + at (h.start) + " is " + juce::String (h.size) + " bytes; the cap is "
                  + juce::String (maxClusterBytes) + " (remux the file with smaller clusters)");
            return true;
        }

        // One element header at `pos`: an ID of 1 to 4 bytes, a size of 1 to 8; nothing if it is not one.
        std::optional<Header> header (juce::int64 pos)
        {
            unsigned char b[maxHeaderBytes] {};
            const auto got = (int) window.read (pos, b, sizeof (b));
            const auto idLength = vintLength (b[0], 4);
            if (got < 2 || idLength == 0 || idLength >= got)
                return std::nullopt;
            const auto sizeLength = vintLength (b[idLength], 8);
            if (sizeLength == 0 || idLength + sizeLength > got)
                return std::nullopt;
            Header h;
            h.start = pos;
            for (int i = 0; i < idLength; ++i)
                h.id = (h.id << 8) | b[i];
            juce::uint64 size = b[idLength] & (0xffu >> sizeLength);
            bool allOnes = size == (0xffu >> sizeLength);
            for (int i = 1; i < sizeLength; ++i)
            {
                size = (size << 8) | b[idLength + i];
                allOnes = allOnes && b[idLength + i] == 0xff;
            }
            h.unknownSize = allOnes;
            h.size = allOnes ? 0 : (juce::int64) size;   // at most 2^56 - 2
            h.dataStart = pos + idLength + sizeLength;
            return h;
        }

        static int vintLength (unsigned char first, int max)
        {
            for (int n = 1; n <= max; ++n)
                if ((first & (0x80u >> (n - 1))) != 0)
                    return n;
            return 0;
        }

        // The header at `pos` inside [.., end): a cut-off file ends the walk quietly, anything else unreadable fails.
        std::optional<Header> headerWithin (juce::int64 pos, juce::int64 end)
        {
            if (++elements > maxScanElements)
            {
                fail ("the file has more than " + juce::String (maxScanElements) + " clusters and other elements; the cap is "
                      + juce::String (maxScanElements) + " (remux it with larger clusters, as the a3t writer makes them)");
                return std::nullopt;
            }
            const auto h = header (pos);
            if (! h && pos + (juce::int64) maxHeaderBytes <= std::min (end, length))
                damage ("an unreadable element header at " + at (pos));
            return h;
        }

        void walkSegment (juce::int64 start, juce::int64 end)
        {
            segmentStart = start;
            for (auto pos = start; ! failed() && pos < std::min (end, length);)
            {
                const auto h = headerWithin (pos, end);
                if (! h)
                    return;
                if (h->unknownSize && h->id != idCluster)
                    return (void) damage ("an element of unknown size at " + at (pos));
                if (! h->unknownSize && h->end() > end && end < length)
                    return (void) damage ("the element at " + at (pos) + " overruns the segment");
                if (h->id == idCluster)
                {
                    if (clusterTooLarge (*h, "a cluster"))
                        return;
                    clusterStarts.push_back (pos);
                    pos = h->unknownSize ? walkUnknownCluster (h->dataStart, end) : h->end();
                    continue;
                }
                if (isOneOf (h->id, loadedLevel1))
                    visit (*h);
                pos = h->end();
            }
            followSeeks();
        }

        // Children of a cluster whose size was not written, until an element that is no cluster child begins.
        juce::int64 walkUnknownCluster (juce::int64 pos, juce::int64 end)
        {
            while (! failed() && pos < std::min (end, length))
            {
                const auto h = headerWithin (pos, end);
                if (! h)
                    return length;
                const auto child = isOneOf (h->id, clusterChildren) || h->id == idVoid || h->id == idCrc;
                if (! child)
                    return pos;
                if (h->unknownSize)
                    return (damage ("a cluster child of unknown size at " + at (pos)), length);
                if (clusterTooLarge (*h, "a block"))
                    return length;
                pos = h->end();
            }
            return pos;
        }

        // A top-level element libav loads: counted once, wherever it was reached from; its children may not overrun it.
        void visit (const Header& h)
        {
            if (std::find (visited.begin(), visited.end(), h.start) != visited.end())
                return;
            if ((int) visited.size() >= maxScanLevel1)
                return (void) fail ("the file has more than " + juce::String (maxScanLevel1) + " top-level elements besides clusters; the cap is "
                                    + juce::String (maxScanLevel1) + ", as in libav");
            visited.push_back (h.start);
            sizes.metadataBytes = saturatingAdd (sizes.metadataBytes, h.size);
            forEachChild (h, [this, &h] (const Header& child) {
                if (h.id == idAttachments && child.id == idAttachedFile)
                    readAttachedFile (child);
                if (h.id == idSeekHead && child.id == idSeek)
                    readSeek (child);
                if (h.id == idCues && child.id == idCuePoint)
                    readCuePoint (child);
            });
        }

        template <typename Visit>
        void forEachChild (const Header& parent, Visit visitChild)
        {
            for (auto pos = parent.dataStart; ! failed() && pos < std::min (parent.end(), length);)
            {
                const auto h = headerWithin (pos, parent.end());
                if (! h)
                    return;
                if (h->unknownSize)
                    return (void) damage ("an element of unknown size at " + at (pos));
                if (h->end() > parent.end())
                    return (void) damage ("the element at " + at (pos) + " overruns its parent at " + at (parent.start));
                visitChild (*h);
                pos = h->end();
            }
        }

        void readAttachedFile (const Header& file)
        {
            if ((int) sizes.attachments.size() >= maxScanAttachments)
                return (void) fail ("the file has more than " + juce::String (maxScanAttachments) + " attachments; the cap is "
                                    + juce::String (maxScanAttachments));
            juce::String name;
            std::optional<juce::int64> dataSize;
            forEachChild (file, [&] (const Header& field) {
                if (field.id == idFileName)
                    name = nameAt (field);
                if (field.id == idFileData)   // more than one: libav may keep either, so the largest counts
                    dataSize = std::max (dataSize.value_or (0), field.size);
            });
            if (dataSize)
                sizes.attachments.emplace_back (name, *dataSize);
        }

        // As libav stores it: up to the first NUL. A name longer than maxScanNameBytes is none a3t knows; it is
        // given a name no known attachment has, so it is held to the cap for any other attachment.
        juce::String nameAt (const Header& field)
        {
            if (field.size > maxScanNameBytes)
                return "(a name of " + juce::String (field.size) + " bytes)";
            char text[maxScanNameBytes] {};
            const auto got = window.read (field.dataStart, text, (size_t) field.size);
            return juce::String::fromUTF8 (text, (int) strnlen (text, got));
        }

        // libav seeks to the cluster a Cue names, wherever that is: each one has to be a cluster the walk checked.
        void readCuePoint (const Header& point)
        {
            forEachChild (point, [this] (const Header& positions) {
                if (positions.id != idCueTrackPositions)
                    return;
                forEachChild (positions, [this] (const Header& field) {
                    if (field.id != idCueClusterPosition)
                        return;
                    // As libav computes it: added to the segment start as uint64, so a large value wraps to a
                    // position before the segment. Only a position outside the file is one libav cannot seek to.
                    if (const auto value = unsignedAt (field))
                        if (const auto pos = (juce::int64) ((juce::uint64) segmentStart + *value); pos >= 0 && pos < length)
                            cuePositions.push_back (pos);
                });
            });
        }

        std::optional<juce::uint64> unsignedAt (const Header& field)
        {
            unsigned char b[8] {};
            if (field.size == 0)
                return 0;   // libav reads an empty unsigned integer as 0
            if (field.size > 8 || window.read (field.dataStart, b, (size_t) field.size) != (size_t) field.size)
                return std::nullopt;
            juce::uint64 value = 0;
            for (int i = 0; i < (int) field.size; ++i)
                value = (value << 8) | b[i];
            return value;
        }

        void checkCues()
        {
            if (failed() || cuePositions.empty())
                return;
            std::sort (clusterStarts.begin(), clusterStarts.end());
            for (const auto pos : cuePositions)
                if (pos < length && ! std::binary_search (clusterStarts.begin(), clusterStarts.end(), pos))
                    return (void) damage ("a cue points to " + at (pos) + ", where no cluster the scan walked starts");
        }

        void readSeek (const Header& seek)
        {
            if (++seekEntries > maxSeekEntries)
                return (void) fail ("the file has more than " + juce::String (maxSeekEntries) + " seek entries; the cap is "
                                    + juce::String (maxSeekEntries));
            forEachChild (seek, [this] (const Header& field) {
                if (field.id != idSeekPosition || field.size < 1 || field.size > 8)
                    return;
                unsigned char b[8] {};
                if (window.read (field.dataStart, b, (size_t) field.size) != (size_t) field.size)
                    return;
                juce::uint64 value = 0;
                for (int i = 0; i < (int) field.size; ++i)
                    value = (value << 8) | b[i];
                if (value < (juce::uint64) length)
                    seeks.push_back (segmentStart + (juce::int64) value);
            });
        }

        // libav parses whatever top-level element a seek entry points to, so the scan visits it too.
        void followSeeks()
        {
            while (! failed() && ! seeks.empty())
            {
                const auto pos = seeks.front();
                seeks.pop_front();
                if (pos >= length)
                    continue;
                const auto h = headerWithin (pos, length);
                if (! h)
                    continue;
                if (h->unknownSize)
                    return (void) damage ("a seek entry points to an element of unknown size at " + at (pos));
                if (isOneOf (h->id, loadedLevel1))
                    visit (*h);
            }
        }

        Window window;
        juce::int64 length = 0, segmentStart = 0;
        int elements = 0, seekEntries = 0;
        ContainerSizes sizes;
        std::vector<juce::int64> visited;   // at most maxScanLevel1
        std::vector<juce::int64> clusterStarts, cuePositions;   // each at most maxScanElements
        std::deque<juce::int64> seeks;      // at most maxSeekEntries
    };
}

std::optional<ContainerSizes> scanContainer (int fd, juce::int64 fileSize)
{
    try
    {
        return Scanner (fd, fileSize).run();
    }
    catch (...)
    {
        ContainerSizes failed;
        failed.structureProblem = "the container could not be scanned";
        return failed;
    }
}

std::optional<ContainerSizes> scanContainer (const juce::File& file)
{
    const auto fd = ::open (file.getFullPathName().toRawUTF8(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;
    struct stat info {};
    auto result = ::fstat (fd, &info) == 0 ? scanContainer (fd, (juce::int64) info.st_size) : std::nullopt;
    ::close (fd);
    return result;
}
}
