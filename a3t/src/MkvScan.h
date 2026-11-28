// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Internal: the sizes libav would load from a Matroska file, read from its element headers alone.
#pragma once
#include "a3t/Limits.h"

#include <optional>

namespace a3t
{
// Walks the segment's top-level elements in order (a cluster of unknown size child by child) and every element a
// SeekHead points to; reads headers, attachment names and seek entries, never a payload. Sizes are as declared, even
// past the end of the file. A structure it does not vouch for (an element overrunning its parent, an unreadable or
// unknown-size header, data after the segment, more than maxScanLevel1 loaded top-level elements, more than
// maxScanElements elements or maxScanAttachments attachments) is reported in `structureProblem`: the scan fails
// closed, it never guesses where libav would resynchronise. A file cut short (the last element runs past the end)
// is fine. Nothing for a file that does not begin with an EBML header (not Matroska). Reads with pread on `fd` and
// never moves its offset. Never throws.
std::optional<ContainerSizes> scanContainer (int fd, juce::int64 fileSize);
std::optional<ContainerSizes> scanContainer (const juce::File&);
}
