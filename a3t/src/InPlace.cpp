// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// A save in place: the head of an .a3mkv (index of the file, attachments, chapters, tags) is rewritten over the space
// the writer left before the first cluster, and the audio is not read or written. The file keeps its length and its
// clusters keep their positions, so the index (cues) stays valid as it is.
//
// Layout it knows (what the writer produces): SeekHead, Void, Info, Tracks, then any of Attachments, Chapters, Tags, Cues
// and Void up to the first Cluster. Anything else, or a head that does not fit, is none: the caller rewrites the whole file.
#include "WriteSteps.h"

#include "TrackSource.h"
#include "a3t/Json.h"
#include "a3t/Reader.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace a3t::writing
{
namespace
{
    using Bytes = std::vector<juce::uint8>;

    constexpr juce::uint32 idSegment = 0x18538067, idSeekHead = 0x114D9B74, idSeek = 0x4DBB, idSeekId = 0x53AB,
                           idSeekPosition = 0x53AC, idInfo = 0x1549A966, idTracks = 0x1654AE6B, idCluster = 0x1F43B675,
                           idCues = 0x1C53BB6B, idAttachments = 0x1941A469, idChapters = 0x1043A770, idTags = 0x1254C367,
                           idVoid = 0xEC, idCrc = 0xBF, idTitle = 0x7BA9, idTag = 0x7373, idTargets = 0x63C0, idTagTrackUid = 0x63C5;

    // The most of a file's start looked at: a head longer than this is not one the writer made.
    constexpr juce::int64 maxHead = 64 * 1024 * 1024;

    struct Element
    {
        juce::uint32 id = 0;
        size_t offset = 0, headerLength = 0, payloadLength = 0;
        size_t end() const { return offset + headerLength + payloadLength; }
        size_t payload() const { return offset + headerLength; }
    };

    // One element header at `at`; false when it runs past `size`, has an unknown size or is not well formed.
    bool readElement (const Bytes& b, size_t at, size_t size, Element& e, bool mayRunPast = false)
    {
        if (at >= size)
            return false;
        auto length = [] (juce::uint8 first) { int n = 1; while (n <= 8 && (first & (0x80 >> (n - 1))) == 0) ++n; return n; };
        const auto idLength = length (b[at]);
        if (idLength > 4 || at + (size_t) idLength >= size)
            return false;
        juce::uint32 id = 0;
        for (int i = 0; i < idLength; ++i)
            id = (id << 8) | b[at + (size_t) i];
        const auto sizeAt = at + (size_t) idLength;
        const auto sizeLength = length (b[sizeAt]);
        if (sizeLength > 8 || sizeAt + (size_t) sizeLength > size)
            return false;
        juce::uint64 value = b[sizeAt] & ((0x80 >> (sizeLength - 1)) - 1);
        bool allOnes = value == (juce::uint64) ((0x80 >> (sizeLength - 1)) - 1);
        for (int i = 1; i < sizeLength; ++i)
        {
            value = (value << 8) | b[sizeAt + (size_t) i];
            allOnes = allOnes && b[sizeAt + (size_t) i] == 0xFF;
        }
        if (allOnes || (! mayRunPast && value > (juce::uint64) size))
            return false;
        e = { id, at, (size_t) idLength + (size_t) sizeLength, (size_t) value };
        return mayRunPast || e.end() <= size;
    }

    std::vector<Element> childrenOf (const Bytes& b, size_t from, size_t to, bool& ok)
    {
        std::vector<Element> found;
        ok = true;
        for (size_t at = from; at < to;)
        {
            Element e;
            if (! readElement (b, at, to, e))
            {
                ok = false;
                break;
            }
            found.push_back (e);
            at = e.end();
        }
        return found;
    }

    void putId (Bytes& out, juce::uint32 id)
    {
        for (int shift = 24; shift >= 0; shift -= 8)
            if ((id >> shift) != 0 || shift == 0)
                out.push_back ((juce::uint8) (id >> shift));
    }

    // A size in `length` bytes (1 to 8).
    void putSize (Bytes& out, juce::uint64 value, int length)
    {
        out.push_back ((juce::uint8) ((0x80 >> (length - 1)) | (int) (value >> (8 * (length - 1)))));
        for (int i = length - 2; i >= 0; --i)
            out.push_back ((juce::uint8) (value >> (8 * i)));
    }

    int sizeLengthFor (juce::uint64 value)
    {
        int n = 1;
        while (n < 8 && value >= ((juce::uint64) 1 << (7 * n)) - 1)
            ++n;
        return n;
    }

    Bytes elementOf (juce::uint32 id, const Bytes& payload)
    {
        Bytes out;
        putId (out, id);
        putSize (out, payload.size(), sizeLengthFor (payload.size()));
        out.insert (out.end(), payload.begin(), payload.end());
        return out;
    }

    // Exactly `total` bytes of Void; total is at least 2.
    Bytes voidOf (size_t total)
    {
        Bytes out;
        out.push_back ((juce::uint8) idVoid);
        if (total - 2 <= 126)
        {
            putSize (out, total - 2, 1);
        }
        else
        {
            putSize (out, total - 9, 8);
        }
        out.resize (total, 0);
        return out;
    }

    void append (Bytes& to, const Bytes& from, size_t start, size_t end)
    {
        to.insert (to.end(), from.begin() + (std::ptrdiff_t) start, from.begin() + (std::ptrdiff_t) end);
    }

    // The head of the file: read in growing pieces until the first cluster is in it.
    bool readHead (int fd, Bytes& head, size_t& segmentPayload, std::vector<Element>& top, size_t& clusterAt)
    {
        const auto fileSize = (juce::int64) ::lseek (fd, 0, SEEK_END);
        for (juce::int64 want = 4 * 1024 * 1024;; want *= 4)
        {
            const auto size = (size_t) std::min (std::min (fileSize, want), maxHead);
            head.resize (size);
            for (size_t done = 0; done < size;)
            {
                const auto n = ::pread (fd, head.data() + done, size - done, (off_t) done);
                if (n <= 0)
                    return false;
                done += (size_t) n;
            }
            Element ebml, segment;
            if (! readElement (head, 0, size, ebml) || ! readElement (head, ebml.end(), size, segment, true) || segment.id != idSegment)
                return false;
            segmentPayload = segment.payload();
            top.clear();
            bool cut = false;
            for (size_t at = segmentPayload; at < size;)
            {
                Element e;
                if (! readElement (head, at, size, e))
                {
                    cut = true;   // the head runs past what was read
                    break;
                }
                if (e.id == idCluster)
                {
                    clusterAt = e.offset;
                    return true;
                }
                top.push_back (e);
                at = e.end();
            }
            if (! cut && (juce::int64) size >= fileSize)
                return false;
            if ((juce::int64) size >= maxHead || (juce::int64) size >= fileSize)
                return false;
        }
    }

    // The Tag of the file as a whole (its Targets name no track) and the Tags of single tracks, raw.
    bool splitTags (const Bytes& tagsFile, const Element& tags, Bytes& global, Bytes& perTrack)
    {
        bool ok = false;
        const auto tagList = childrenOf (tagsFile, tags.payload(), tags.end(), ok);
        if (! ok)
            return false;
        for (const auto& tag : tagList)
        {
            if (tag.id == idCrc || tag.id == idVoid)
                continue;   // the checksum of the old Tags, which is written anew without one
            if (tag.id != idTag)
                return false;
            bool inner = false;
            const auto parts = childrenOf (tagsFile, tag.payload(), tag.end(), inner);
            if (! inner)
                return false;
            bool forTrack = false;
            for (const auto& part : parts)
            {
                if (part.id != idTargets)
                    continue;
                bool targets = false;
                for (const auto& t : childrenOf (tagsFile, part.payload(), part.end(), targets))
                    forTrack = forTrack || t.id == idTagTrackUid;
                if (! targets)
                    return false;
            }
            auto& into = forTrack ? perTrack : global;
            append (into, tagsFile, tag.offset, tag.end());
        }
        return true;
    }

    const Element* find (const std::vector<Element>& elements, juce::uint32 id)
    {
        const auto it = std::find_if (elements.begin(), elements.end(), [id] (const Element& e) { return e.id == id; });
        return it == elements.end() ? nullptr : &*it;
    }

    int countOf (const std::vector<Element>& elements, juce::uint32 id)
    {
        return (int) std::count_if (elements.begin(), elements.end(), [id] (const Element& e) { return e.id == id; });
    }

    struct SeekEntry
    {
        juce::uint32 id = 0;
        juce::uint64 position = 0;
    };

    bool readSeekHead (const Bytes& b, const Element& seekHead, std::vector<SeekEntry>& entries)
    {
        bool ok = false;
        for (const auto& seek : childrenOf (b, seekHead.payload(), seekHead.end(), ok))
        {
            if (seek.id != idSeek)
                continue;
            SeekEntry entry;
            bool inner = false;
            for (const auto& part : childrenOf (b, seek.payload(), seek.end(), inner))
            {
                if (part.id == idSeekId)
                    for (size_t i = 0; i < part.payloadLength; ++i)
                        entry.id = (entry.id << 8) | b[part.payload() + i];
                else if (part.id == idSeekPosition)
                    for (size_t i = 0; i < part.payloadLength; ++i)
                        entry.position = (entry.position << 8) | b[part.payload() + i];
            }
            if (! inner || entry.id == 0)
                return false;
            entries.push_back (entry);
        }
        return ok;
    }

    Bytes seekHeadOf (const std::vector<SeekEntry>& entries)
    {
        Bytes payload;
        for (const auto& e : entries)
        {
            Bytes idBytes, position;
            putId (idBytes, e.id);
            Bytes seekPayload = elementOf (idSeekId, idBytes);
            // Eight bytes, big endian, so a position never outgrows its field.
            for (int i = 7; i >= 0; --i)
                position.push_back ((juce::uint8) (e.position >> (8 * i)));
            const auto positionElement = elementOf (idSeekPosition, position);
            seekPayload.insert (seekPayload.end(), positionElement.begin(), positionElement.end());
            const auto seek = elementOf (idSeek, seekPayload);
            payload.insert (payload.end(), seek.begin(), seek.end());
        }
        return elementOf (idSeekHead, payload);
    }

    bool writeAll (int fd, const Bytes& bytes, size_t at)
    {
        for (size_t done = 0; done < bytes.size();)
        {
            const auto n = ::pwrite (fd, bytes.data() + done, bytes.size() - done, (off_t) (at + done));
            if (n <= 0)
                return false;
            done += (size_t) n;
        }
        return true;
    }

    Bytes bytesOfFile (const juce::File& file)
    {
        juce::MemoryBlock block;
        if (! file.loadFileAsData (block))
            return {};
        const auto* p = static_cast<const juce::uint8*> (block.getData());
        return Bytes (p, p + block.getSize());
    }

    // What `layout` says of the new head: from SeekHead to the first cluster, same length as the old one; empty if it does
    // not fit or the old head is of a shape not known.
    Bytes newHead (const Bytes& old, size_t segmentPayload, const std::vector<Element>& top, size_t clusterAt,
                   const Bytes& fresh)
    {
        const auto* seekHead = find (top, idSeekHead);
        const auto* info = find (top, idInfo);
        const auto* tracks = find (top, idTracks);
        if (seekHead == nullptr || info == nullptr || tracks == nullptr || top.front().id != idSeekHead)
            return {};
        for (const auto id : { idSeekHead, idInfo, idTracks, idAttachments, idChapters, idTags, idCues })
            if (countOf (top, id) > 1)
                return {};

        // What is replaced starts at Info (its Title comes from the tags) and runs to the first cluster: Info, Tracks, Attachments,
        // Chapters, Tags, Cues and Void are rebuilt in that order; before it only the SeekHead and Void may stand.
        const auto replacedAt = info->offset;
        for (const auto& e : top)
        {
            const auto replaced = e.offset >= replacedAt;
            const auto mine = e.id == idInfo || e.id == idTracks || e.id == idAttachments || e.id == idChapters || e.id == idTags
                              || e.id == idCues || e.id == idVoid;
            if ((replaced && ! mine) || (! replaced && e.id != idSeekHead && e.id != idVoid))
                return {};
        }

        // The new pieces, cut from the head-only file.
        const Bytes& freshBytes = fresh;
        std::vector<Element> freshTop;
        {
            Element ebml, segment;
            if (! readElement (freshBytes, 0, freshBytes.size(), ebml) || ! readElement (freshBytes, ebml.end(), freshBytes.size(), segment))
                return {};
            bool ok = false;
            freshTop = childrenOf (freshBytes, segment.payload(), freshBytes.size(), ok);
            if (! ok)
                return {};
        }
        const auto* freshInfo = find (freshTop, idInfo);
        const auto* freshAttachments = find (freshTop, idAttachments);
        const auto* freshChapters = find (freshTop, idChapters);
        const auto* freshTags = find (freshTop, idTags);
        if (freshInfo == nullptr || freshAttachments == nullptr || freshTags == nullptr)
            return {};

        Bytes globalTag, ignored, perTrack, ignoredGlobal;
        if (! splitTags (freshBytes, *freshTags, globalTag, ignored))
            return {};
        if (const auto* oldTags = find (top, idTags))
        {
            if (! splitTags (old, *oldTags, ignoredGlobal, perTrack))
                return {};
        }
        else if (! ignored.empty())
        {
            return {};
        }

        Bytes region;   // what follows Tracks, in the writer's order: Attachments, Chapters, Tags, Cues, Void
        std::vector<SeekEntry> placed;
        const auto place = [&] (juce::uint32 id, const Bytes& bytes)
        {
            placed.push_back ({ id, (juce::uint64) (replacedAt + region.size() - segmentPayload) });
            region.insert (region.end(), bytes.begin(), bytes.end());
        };
        // Info as it was, but for the Title, which the tags' title decides.
        {
            Bytes infoPayload;
            bool ok = false;
            for (const auto& child : childrenOf (old, info->payload(), info->end(), ok))
                if (child.id != idCrc && child.id != idVoid && child.id != idTitle)
                    append (infoPayload, old, child.offset, child.end());
            if (! ok)
                return {};
            bool freshOk = false;
            for (const auto& child : childrenOf (freshBytes, freshInfo->payload(), freshInfo->end(), freshOk))
                if (child.id == idTitle)
                    append (infoPayload, freshBytes, child.offset, child.end());
            if (! freshOk)
                return {};
            place (idInfo, elementOf (idInfo, infoPayload));
        }
        place (idTracks, Bytes (old.begin() + (std::ptrdiff_t) tracks->offset, old.begin() + (std::ptrdiff_t) tracks->end()));
        Bytes attachmentsBytes (freshBytes.begin() + (std::ptrdiff_t) freshAttachments->offset,
                                freshBytes.begin() + (std::ptrdiff_t) freshAttachments->end());
        place (idAttachments, attachmentsBytes);
        if (freshChapters != nullptr)
            place (idChapters, Bytes (freshBytes.begin() + (std::ptrdiff_t) freshChapters->offset,
                                      freshBytes.begin() + (std::ptrdiff_t) freshChapters->end()));
        Bytes tagsPayload = globalTag;
        tagsPayload.insert (tagsPayload.end(), perTrack.begin(), perTrack.end());
        place (idTags, elementOf (idTags, tagsPayload));
        if (const auto* cues = find (top, idCues))
            place (idCues, Bytes (old.begin() + (std::ptrdiff_t) cues->offset, old.begin() + (std::ptrdiff_t) cues->end()));

        const auto room = clusterAt - replacedAt;
        if (region.size() > room || room - region.size() == 1)
            return {};
        if (room > region.size())
        {
            const auto pad = voidOf (room - region.size());
            region.insert (region.end(), pad.begin(), pad.end());
        }

        // The SeekHead: every entry the old one had at its new place; the Void after it takes what it leaves.
        std::vector<SeekEntry> entries;
        if (! readSeekHead (old, *seekHead, entries))
            return {};
        std::vector<SeekEntry> kept;
        for (auto entry : entries)
        {
            const auto moved = std::find_if (placed.begin(), placed.end(), [&] (const SeekEntry& p) { return p.id == entry.id; });
            if (moved != placed.end())
                entry.position = moved->position;
            else if (entry.id == idAttachments || entry.id == idChapters || entry.id == idTags)
                continue;   // the element is gone
            kept.push_back (entry);
        }
        for (const auto& p : placed)
            if (std::none_of (kept.begin(), kept.end(), [&] (const SeekEntry& k) { return k.id == p.id; }))
                kept.push_back (p);
        const auto seekBytes = seekHeadOf (kept);
        const auto seekRoom = info->offset - seekHead->offset;
        if (seekBytes.size() > seekRoom || seekRoom - seekBytes.size() == 1)
            return {};

        Bytes head = seekBytes;
        if (seekRoom > seekBytes.size())
        {
            const auto pad = voidOf (seekRoom - seekBytes.size());
            head.insert (head.end(), pad.begin(), pad.end());
        }
        head.insert (head.end(), region.begin(), region.end());
        return head.size() == clusterAt - seekHead->offset ? head : Bytes {};
    }

    WriteResult failed (const juce::String& why)
    {
        return { false, why };
    }
}

std::optional<WriteResult> rewriteHeadInPlace (const juce::File& target, const A3tData& data,
                                               const std::vector<Attachment>& attachments)
{
    const auto source = copyPackets (target, 0);
    if (source == nullptr)
        return std::nullopt;
    juce::TemporaryFile headOnly (".mkv");
    if (const auto error = writeHeadOnly (headOnly.getFile(), source->parameters(), source->timeBase(), data, attachments,
                                          data.track.audio.lengthSeconds);
        error.isNotEmpty())
        return std::nullopt;
    const auto fresh = bytesOfFile (headOnly.getFile());

    const auto fd = ::open (target.getFullPathName().toRawUTF8(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;
    Bytes old;
    size_t segmentPayload = 0, clusterAt = 0;
    std::vector<Element> top;
    Bytes head;
    if (readHead (fd, old, segmentPayload, top, clusterAt) && ! top.empty())
        head = newHead (old, segmentPayload, top, clusterAt, fresh);
    if (head.empty())
    {
        ::close (fd);
        return std::nullopt;
    }

    const auto start = top.front().offset;
    const Bytes before (old.begin() + (std::ptrdiff_t) start, old.begin() + (std::ptrdiff_t) clusterAt);
    // The old head is kept beside the file until the new one reads back; a crash in between leaves it there.
    const auto backup = target.getSiblingFile (target.getFileName() + ".a3head");
    if (! backup.replaceWithData (before.data(), before.size()))
    {
        ::close (fd);
        return failed ("cannot keep the old head of " + target.getFullPathName() + " beside it (the file is unchanged)");
    }
    const auto restore = [&]
    {
        writeAll (fd, before, start);
        ::fdatasync (fd);
    };
    if (! writeAll (fd, head, start) || ::fdatasync (fd) != 0)
    {
        restore();
        ::close (fd);
        backup.deleteFile();
        return failed ("cannot write the head of " + target.getFullPathName() + " (the old head was put back)");
    }
    ::close (fd);

    const auto readBack = openTrack (target);
    const auto problem = readBack.status != Status::ok ? juce::String ("it does not open")
                         : serialise (readBack.data) != serialise (data) ? juce::String ("its a3t.json is not what was written")
                                                                            : checkAudioStreams (target);
    if (problem.isNotEmpty())
    {
        const auto again = ::open (target.getFullPathName().toRawUTF8(), O_RDWR | O_CLOEXEC);
        if (again >= 0)
        {
            writeAll (again, before, start);
            ::fdatasync (again);
            ::close (again);
        }
        backup.deleteFile();
        return failed ("verification failed after writing the head of " + target.getFullPathName() + ": " + problem
                       + " (the old head was put back)");
    }
    backup.deleteFile();
    return WriteResult { true, {} };
}
}
