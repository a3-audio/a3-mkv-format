// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
// Internal: the sizes libav would load from a Matroska file, read from its element headers alone.
#pragma once
#include "a3t/Limits.h"

#include <optional>

namespace a3t
{
// Walks the file as libav's demuxer reaches it: the top-level elements of each segment in order (a cluster of
// unknown size child by child), every element a SeekHead points to, and after damage the next top-level ID. Reads
// headers, file names and seek entries, never a payload. Sizes are as declared, even past the end of the file.
// Nothing for a file that does not begin with an EBML header (not Matroska) or cannot be opened. Never throws.
std::optional<ContainerSizes> scanContainer (const juce::File&);
}
