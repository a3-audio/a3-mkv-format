// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "a3t/Limits.h"

#include "MkvScan.h"

namespace a3t
{
juce::int64 attachmentCap (const juce::String& filename)
{
    if (filename == "a3t.json")
        return maxJsonBytes;
    if (filename == waveformAttachment)
        return maxWaveformBytes;
    if (filename == sectionsAttachment)
        return maxSectionsBytes;
    return maxOtherAttachmentBytes;
}

juce::String checkContainerSizes (const ContainerSizes& sizes)
{
    if (sizes.structureProblem.isNotEmpty())
        return "the container's structure is damaged or not one a reader vouches for: " + sizes.structureProblem;
    for (const auto& [filename, bytes] : sizes.attachments)
        if (bytes > attachmentCap (filename))
            return (filename.isEmpty() ? juce::String ("an attachment without a name") : filename) + " is "
                   + juce::String (bytes) + " bytes; the cap is " + juce::String (attachmentCap (filename));
    if (sizes.metadataBytes > maxContainerMetadataBytes)
        return "the file's metadata (attachments, tags, chapters, track headers, cues) is "
               + juce::String (sizes.metadataBytes) + " bytes; the cap is " + juce::String (maxContainerMetadataBytes);
    return {};
}

juce::String checkAttachmentSizes (const juce::File& file)
{
    const auto sizes = scanContainer (file);
    return sizes ? checkContainerSizes (*sizes) : juce::String();
}
}
