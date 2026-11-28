// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "MkvScan.h"

#include <algorithm>
#include <array>
#include <deque>
#include <limits>
#include <set>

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
    constexpr std::array<juce::uint32, 7> clusterChildren { 0xE7, 0xA3, 0xA0, 0xA7, 0xAB, 0x5854, 0xAF };

    // The top-level elements libav reads into memory, and the ones its resynchronisation looks for.
    constexpr std::array<juce::uint32, 7> loadedLevel1 { idSeekHead, idInfo, idTracks, idCues, idAttachments, idChapters, idTags };
    constexpr std::array<juce::uint32, 8> level1 { idSeekHead, idInfo, idTracks, idCluster, idCues, idAttachments, idChapters, idTags };

    constexpr size_t maxFileNameBytes = 1024;   // longer is not a name a3t knows, so the cap for others applies anyway
    constexpr int maxSeekEntries = 4096;        // libav keeps at most 1000 top-level elements

    template <size_t N>
    bool isOneOf (juce::uint32 id, const std::array<juce::uint32, N>& ids)
    {
        return std::find (ids.begin(), ids.end(), id) != ids.end();
    }

    juce::int64 saturatingAdd (juce::int64 a, juce::int64 b)
    {
        return a > std::numeric_limits<juce::int64>::max() - b ? std::numeric_limits<juce::int64>::max() : a + b;
    }

    struct Header
    {
        juce::uint32 id = 0;
        juce::int64 dataStart = 0, size = 0;
        bool unknownSize = false;

        juce::int64 end() const { return saturatingAdd (dataStart, size); }
    };

    class Scanner
    {
    public:
        explicit Scanner (const juce::File& file) : in (file), length (in.openedOk() ? in.getTotalLength() : 0) {}

        std::optional<ContainerSizes> run()
        {
            const auto first = header (0);
            if (! in.openedOk() || ! first || first->id != idEbml || first->unknownSize)
                return std::nullopt;
            for (auto pos = first->end(); pos < length;)
            {
                const auto h = header (pos);
                if (! h)
                    break;
                if (h->id == idSegment)
                    walkSegment (h->dataStart, h->unknownSize ? length : h->end());
                if (h->unknownSize)
                    break;
                pos = h->end();
            }
            return sizes;
        }

    private:
        // One element header at `pos`: an ID of 1 to 4 bytes, a size of 1 to 8; nothing if it is not one.
        std::optional<Header> header (juce::int64 pos)
        {
            unsigned char b[12] {};
            if (pos < 0 || pos >= length || ! in.setPosition (pos))
                return std::nullopt;
            const auto got = in.read (b, (int) sizeof (b));
            const auto idLength = vintLength (b[0], 4);
            if (got < 2 || idLength == 0 || idLength >= got)
                return std::nullopt;
            const auto sizeLength = vintLength (b[idLength], 8);
            if (sizeLength == 0 || idLength + sizeLength > got)
                return std::nullopt;
            Header h;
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

        // The length of a variable-length integer from its first byte (leading zeros + 1); 0 if above `max`.
        static int vintLength (unsigned char first, int max)
        {
            for (int length = 1; length <= max; ++length)
                if ((first & (0x80u >> (length - 1))) != 0)
                    return length;
            return 0;
        }

        void walkSegment (juce::int64 start, juce::int64 end)
        {
            segmentStart = start;
            for (auto pos = start; pos >= 0 && pos < end && pos < length;)
            {
                const auto h = header (pos);
                if (! h || (h->unknownSize && h->id != idCluster))
                {
                    pos = resync (pos + 1, end);   // libav allows an unknown size for a cluster only
                    continue;
                }
                if (h->id == idCluster)
                {
                    pos = h->unknownSize ? walkUnknownCluster (h->dataStart, end) : h->end();
                    continue;
                }
                visit (pos, *h);
                pos = h->end();
            }
            followSeeks();
        }

        // Children of a cluster whose size was not written, until an element that is no cluster child begins.
        juce::int64 walkUnknownCluster (juce::int64 pos, juce::int64 end)
        {
            while (pos < end && pos < length)
            {
                const auto h = header (pos);
                if (! h)
                    return resync (pos + 1, end);
                const auto child = isOneOf (h->id, clusterChildren) || h->id == idVoid || h->id == idCrc;
                if (! child || h->unknownSize)
                    return pos;
                pos = h->end();
            }
            return pos;
        }

        // The next top-level ID at or after `from`, as libav's resynchronisation finds it; -1 if there is none.
        juce::int64 resync (juce::int64 from, juce::int64 end)
        {
            constexpr int chunk = 1 << 16;
            std::vector<unsigned char> buffer ((size_t) chunk + 3);
            end = std::min (end, length);
            for (auto pos = from; pos + 4 <= end; pos += chunk)
            {
                if (! in.setPosition (pos))
                    return -1;
                const auto got = in.read (buffer.data(), (int) buffer.size());
                for (int i = 0; i + 4 <= got && pos + i + 4 <= end; ++i)
                {
                    const auto id = (juce::uint32) buffer[(size_t) i] << 24 | (juce::uint32) buffer[(size_t) i + 1] << 16
                                    | (juce::uint32) buffer[(size_t) i + 2] << 8 | buffer[(size_t) i + 3];
                    if (isOneOf (id, level1))
                        return pos + i;
                }
            }
            return -1;
        }

        // A top-level element libav loads: counted once, wherever it was reached from.
        void visit (juce::int64 pos, const Header& h)
        {
            if (! isOneOf (h.id, loadedLevel1) || ! visited.insert (pos).second)
                return;
            sizes.metadataBytes = saturatingAdd (sizes.metadataBytes, h.size);
            if (h.id == idAttachments)
                walkAttachments (h.dataStart, h.end());
            if (h.id == idSeekHead)
                collectSeeks (h.dataStart, h.end());
        }

        template <typename Visit>
        void forEachChild (juce::int64 start, juce::int64 end, Visit visitChild)
        {
            for (auto pos = start; pos < end && pos < length;)
            {
                const auto h = header (pos);
                if (! h || h->unknownSize)
                    return;   // libav stops reading the element there
                visitChild (*h);
                pos = h->end();
            }
        }

        void walkAttachments (juce::int64 start, juce::int64 end)
        {
            forEachChild (start, end, [this] (const Header& file) {
                if (file.id != idAttachedFile)
                    return;
                juce::String name;
                std::optional<juce::int64> dataSize;
                forEachChild (file.dataStart, file.end(), [&] (const Header& field) {
                    if (field.id == idFileName)
                        name = readText (field.dataStart, (size_t) std::min<juce::int64> (field.size, (juce::int64) maxFileNameBytes));
                    if (field.id == idFileData)
                        dataSize = field.size;
                });
                if (dataSize)
                    sizes.attachments.emplace_back (name, *dataSize);
            });
        }

        juce::String readText (juce::int64 pos, size_t bytes)
        {
            std::vector<char> text (bytes);
            if (! in.setPosition (pos) || in.read (text.data(), (int) bytes) != (int) bytes)
                return {};
            return juce::String::fromUTF8 (text.data(), (int) bytes);
        }

        juce::uint64 readUnsigned (juce::int64 pos, juce::int64 bytes)
        {
            unsigned char b[8] {};
            if (bytes < 1 || bytes > 8 || ! in.setPosition (pos) || in.read (b, (int) bytes) != (int) bytes)
                return std::numeric_limits<juce::uint64>::max();
            juce::uint64 value = 0;
            for (int i = 0; i < (int) bytes; ++i)
                value = (value << 8) | b[i];
            return value;
        }

        void collectSeeks (juce::int64 start, juce::int64 end)
        {
            forEachChild (start, end, [this] (const Header& seek) {
                if (seek.id != idSeek || seekEntries >= maxSeekEntries)
                    return;
                ++seekEntries;
                std::optional<juce::uint64> position;
                forEachChild (seek.dataStart, seek.end(), [&] (const Header& field) {
                    if (field.id == idSeekPosition)
                        position = readUnsigned (field.dataStart, field.size);
                });
                if (position && *position < (juce::uint64) std::numeric_limits<juce::int64>::max() / 2)
                    seeks.push_back (segmentStart + (juce::int64) *position);
            });
        }

        // libav parses whatever top-level element a seek entry points to (the entry's own ID is not checked); a
        // SeekHead reached that way adds its entries.
        void followSeeks()
        {
            while (! seeks.empty())
            {
                const auto pos = seeks.front();
                seeks.pop_front();
                if (const auto h = header (pos); h && ! h->unknownSize)
                    visit (pos, *h);
            }
        }

        juce::FileInputStream in;
        juce::int64 length = 0, segmentStart = 0;
        int seekEntries = 0;
        ContainerSizes sizes;
        std::set<juce::int64> visited;
        std::deque<juce::int64> seeks;
    };
}

std::optional<ContainerSizes> scanContainer (const juce::File& file)
{
    try
    {
        return Scanner (file).run();
    }
    catch (...)
    {
        return std::nullopt;
    }
}
}
