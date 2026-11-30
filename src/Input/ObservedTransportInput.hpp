#pragma once

#include "../Import/MpegTsAacIntegrity.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}
#include <memory>
#include <cstring>
#include <new>

namespace AveMediaBridge::Input {

// Observe the same bytes read by the MPEG-TS demuxer. Its header scan returns
// to the starting position; the underlying AVIO retains its probe buffer.
class ObservedTransportInput final {
public:
    static int attach(AVFormatContext* format, std::unique_ptr<ObservedTransportInput>& out) {
        if (!format->iformat || !format->iformat->name ||
            std::strcmp(format->iformat->name, "mpegts") != 0 || !format->pb ||
            !(format->pb->seekable & AVIO_SEEKABLE_NORMAL) || avio_tell(format->pb) != 0)
            return 0;
        std::unique_ptr<ObservedTransportInput> self(new (std::nothrow) ObservedTransportInput(format));
        if (!self) return AVERROR(ENOMEM);
        if (self->size_ < 0) return 0;
        const int capacity = 32768;
        auto* buffer = static_cast<uint8_t*>(av_malloc(capacity));
        if (!buffer) return AVERROR(ENOMEM);
        self->filter_ = avio_alloc_context(buffer, capacity, 0, self.get(),
            read, nullptr, seek);
        if (!self->filter_) {
            av_free(buffer);
            return AVERROR(ENOMEM);
        }
        self->filter_->seekable = self->source_->seekable;
        format->pb = self->filter_;
        out = std::move(self);
        return 0;
    }

    ~ObservedTransportInput() {
        if (filter_) {
            format_->pb = source_;
            av_freep(&filter_->buffer);
            avio_context_free(&filter_);
        }
    }

    void disable() noexcept { enabled_ = false; }
    const char* reason(int pid) const noexcept { return integrity_.incompleteReason(pid); }
    void finish() noexcept { integrity_.finish(static_cast<uint64_t>(size_)); }
    AVIOContext* original() const noexcept { return source_; }

private:
    explicit ObservedTransportInput(AVFormatContext* format)
        : format_(format), source_(format->pb), size_(avio_size(source_)) {}
    static int read(void* opaque, uint8_t* data, int length) {
        auto& self = *static_cast<ObservedTransportInput*>(opaque);
        const auto start = avio_tell(self.source_);
        const int got = avio_read(self.source_, data, length);
        if (self.enabled_ && got > 0 && start >= 0) {
            self.integrity_.observe(static_cast<uint64_t>(start), data, static_cast<size_t>(got));
            if (start == self.size_ - got) self.finish();
            if (self.integrity_.allocationFailed()) return AVERROR(ENOMEM);
        }
        return got;
    }
    static int64_t seek(void* opaque, int64_t offset, int whence) {
        auto& self = *static_cast<ObservedTransportInput*>(opaque);
        return (whence & AVSEEK_SIZE) ? self.size_ : avio_seek(self.source_,offset,whence);
    }

    AVFormatContext* format_;
    AVIOContext* source_;
    int64_t size_;
    bool enabled_ = true;
    AVIOContext* filter_ = nullptr;
    Import::MpegTsAacIntegrity integrity_;
};
}
