// SPDX-FileCopyrightText: 2026 Raphael Eismann
// SPDX-License-Identifier: GPL-3.0-or-later
#include "AvPtr.h"
#include "MkvScan.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

namespace a3t::av
{
namespace
{
    constexpr int ioBufferBytes = 64 * 1024;

    // The file as libav sees it: one descriptor, a position of its own, a count of the bytes read and a budget
    // (negative: none).
    struct BudgetedFile
    {
        ~BudgetedFile()
        {
            if (fd >= 0)
                ::close (fd);
        }

        int fd = -1;
        juce::int64 size = 0, position = 0, bytesRead = 0, budget = -1;
        bool exceeded = false;
    };

    int readPacket (void* opaque, uint8_t* buffer, int wanted)
    {
        auto& f = *static_cast<BudgetedFile*> (opaque);
        auto n = std::min<juce::int64> (wanted, f.size - f.position);
        if (f.budget >= 0)
        {
            if (f.bytesRead >= f.budget)
            {
                f.exceeded = true;
                return AVERROR (EFBIG);
            }
            n = std::min (n, f.budget - f.bytesRead);
        }
        if (n <= 0)
            return AVERROR_EOF;
        const auto got = ::pread (f.fd, buffer, (size_t) n, f.position);
        if (got < 0)
            return AVERROR (errno);
        if (got == 0)
            return AVERROR_EOF;
        f.position += got;
        f.bytesRead += got;
        return (int) got;
    }

    // Never past the end the file had when it was opened.
    int64_t seekPacket (void* opaque, int64_t offset, int whence)
    {
        auto& f = *static_cast<BudgetedFile*> (opaque);
        whence &= ~AVSEEK_FORCE;
        if (whence == AVSEEK_SIZE)
            return f.size;
        const auto target = whence == SEEK_SET ? offset : whence == SEEK_CUR ? f.position + offset
                          : whence == SEEK_END ? f.size + offset : -1;
        if (target < 0 || target > f.size)
            return AVERROR (EINVAL);
        f.position = target;
        return target;
    }

    void freeIo (AVIOContext* io)
    {
        if (io == nullptr)
            return;
        delete static_cast<BudgetedFile*> (io->opaque);
        av_freep (&io->buffer);
        avio_context_free (&io);
    }

    struct IoFree { void operator() (AVIOContext* io) const { freeIo (io); } };
    using Io = std::unique_ptr<AVIOContext, IoFree>;

    // The demuxers the writer's source audio may use (libav's names; "mov" is MP4/M4A/ALAC).
    constexpr const char* sourceFormats = "wav,w64,flac,mp3,mov,matroska,ogg,aiff,aac";

    int refuseNestedOpen (AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**)
    {
        return AVERROR (EPERM);
    }

    bool namedA3mkv (const juce::File& file) { return file.getFileExtension().equalsIgnoreCase (".a3mkv"); }

    // The budgeted reader over an opened descriptor (taken over), or nothing.
    Io budgetedIo (std::unique_ptr<BudgetedFile> file)
    {
        auto* buffer = (unsigned char*) av_malloc (ioBufferBytes);
        if (buffer == nullptr)
            return {};
        auto* io = avio_alloc_context (buffer, ioBufferBytes, 0, file.get(), readPacket, nullptr, seekPacket);
        if (io == nullptr)
        {
            av_free (buffer);
            return {};
        }
        file.release();
        return Io (io);
    }

    std::unique_ptr<BudgetedFile> openReadOnly (const juce::File& path)
    {
        auto file = std::make_unique<BudgetedFile>();
        file->fd = ::open (path.getFullPathName().toRawUTF8(), O_RDONLY | O_CLOEXEC);
        struct stat info {};
        if (file->fd < 0 || ::fstat (file->fd, &info) != 0 || ! S_ISREG (info.st_mode))
            return {};
        file->size = (juce::int64) info.st_size;
        return file;
    }

    juce::String budgetRefusal (juce::int64 bytesRead)
    {
        return "libav read " + juce::String (bytesRead) + " bytes before the first audio; the cap is "
               + juce::String (openBudgetBytes) + " (the file's metadata is larger than a reader takes)";
    }

    Format refused (juce::String* refusal, const juce::String& why)
    {
        if (refusal != nullptr)
            *refusal = why;
        return {};
    }
}

void FormatCloser::operator() (AVFormatContext* c) const
{
    AVIOContext* io = (c->flags & AVFMT_FLAG_CUSTOM_IO) != 0 ? c->pb : nullptr;
    avformat_close_input (&c);
    freeIo (io);
}

Format openFormat (const juce::File& path, juce::String* refusal, Input input)
{
    quietLogs();
    auto file = openReadOnly (path);
    if (file == nullptr)
        return {};
    const auto matroskaOnly = input == Input::a3mkv || namedA3mkv (path);
    const auto sizes = scanContainer (file->fd, file->size);
    if (! sizes && matroskaOnly)
        return refused (refusal, "not a Matroska file");
    if (sizes)
        if (const auto error = checkContainerSizes (*sizes); error.isNotEmpty())
            return refused (refusal, error);

    file->budget = openBudgetBytes;
    auto* budget = file.get();
    auto io = budgetedIo (std::move (file));
    AVFormatContext* context = avformat_alloc_context();
    if (io == nullptr || context == nullptr)
    {
        avformat_free_context (context);
        return {};
    }
    context->pb = io.get();
    context->flags |= AVFMT_FLAG_CUSTOM_IO;
    context->probesize = openProbeBytes;
    context->max_streams = maxOpenStreams;
    // No demuxer may open another file or URL (concat, HLS, a reference in an MP4): it would bypass both gates.
    context->io_open = refuseNestedOpen;
    context->format_whitelist = av_strdup (matroskaOnly ? "matroska" : sourceFormats);
    const auto* format = matroskaOnly ? av_find_input_format ("matroska") : nullptr;
    if (avformat_open_input (&context, path.getFullPathName().toRawUTF8(), format, nullptr) < 0)
    {
        if (budget->exceeded)
            return refused (refusal, budgetRefusal (budget->bytesRead));
        return refused (refusal, matroskaOnly ? juce::String ("libav cannot read it as Matroska")
                                              : "libav cannot read it as one of the audio formats a3t takes ("
                                                    + juce::String (sourceFormats) + ")");
    }
    io.release();   // the context owns it now; FormatCloser frees it
    Format opened (context);
    if (avformat_find_stream_info (context, nullptr) < 0 && ! budget->exceeded)
        return {};
    if (budget->exceeded)
        return refused (refusal, budgetRefusal (budget->bytesRead));
    budget->budget = -1;
    return opened;
}

juce::String whyNotOpened (const juce::File& file, Input input)
{
    juce::String refusal;
    openFormat (file, &refusal, input);
    return refusal;
}
}
