#include "AviPcmIntegrity.hpp"
#include "../Input/DemuxByteSource.hpp"
#include "../Input/StableInputContract.hpp"

extern "C" {
#include <libavutil/intreadwrite.h>
}

#include <cstring>
#include <cerrno>
#include <new>
#include <stdexcept>

namespace AveMediaBridge::Probe {
namespace {

int sampleBytes(AVCodecID id) {
    switch (id) {
    case AV_CODEC_ID_PCM_U8: return 1;
    case AV_CODEC_ID_PCM_S16LE: return 2;
    case AV_CODEC_ID_PCM_S24LE: return 3;
    case AV_CODEC_ID_PCM_S32LE:
    case AV_CODEC_ID_PCM_F32LE: return 4;
    case AV_CODEC_ID_PCM_F64LE: return 8;
    default: return 0;
    }
}

bool id(const uint8_t* bytes, const char (&value)[5]) {
    return std::memcmp(bytes, value, 4) == 0;
}

class ClassicIndexCheck {
public:
    explicit ClassicIndexCheck(const AMBI_SourceV1& source) : source_(source) {}

    bool incompleteIndex() {
        uint8_t root[12];
        if (source_.byteSize < sizeof(root) || !read(0, root, sizeof(root)) ||
            !id(root, "RIFF") || !id(root + 8, "AVI ")) return false;
        const uint32_t riffSize = AV_RL32(root + 4);
        const uint64_t end = 8ULL + riffSize;
        if (!riffSize || riffSize == UINT32_MAX || end <= source_.byteSize) return false;
        uint64_t hdrlStart = 0, hdrlEnd = 0;
        bool movieComplete = false;
        for (uint64_t pos = 12; pos + 8 <= source_.byteSize && headers_ < 128;) {
            uint8_t header[8];
            if (!chunk(pos, header)) return false;
            const uint32_t size = AV_RL32(header + 4);
            const uint64_t data = pos + 8;
            const uint64_t next = data + size + (size & 1U);
            if (id(header, "idx1")) {
                // A complete movie and a proven cutoff inside its final classic index.
                return movieComplete && hdrlStart && size >= 16 && size % 16 == 0 &&
                    next == end && next > source_.byteSize && simpleHeader(hdrlStart, hdrlEnd, true);
            }
            if (next > source_.byteSize) return false;
            if (id(header, "LIST")) {
                uint8_t kind[4];
                if (size < 4 || !read(data, kind, sizeof(kind))) return false;
                if (id(kind, "hdrl")) {
                    if (hdrlStart || movieComplete) return false;
                    hdrlStart = data + 4;
                    hdrlEnd = data + size;
                } else if (id(kind, "movi")) {
                    if (!hdrlStart || movieComplete) return false;
                    movieComplete = true;
                } else if (!id(kind, "INFO")) return false;
            } else if (!id(header, "JUNK") && !id(header, "PAD ")) return false;
            pos = next;
        }
        return false;
    }

private:
    bool read(uint64_t pos, uint8_t* out, uint32_t count) const {
        uint32_t actual = 0;
        if (pos > source_.byteSize || count > source_.byteSize - pos) return false;
        if (Input::readSource(source_, pos, out, count, actual) != AMBI_OK || actual != count)
            throw std::runtime_error("Could not read AVI container structure");
        return true;
    }

    bool chunk(uint64_t pos, uint8_t (&out)[8]) {
        return ++headers_ <= 128 && read(pos, out, sizeof(out));
    }

    bool simpleHeader(uint64_t pos, uint64_t end, bool top) {
        bool haveMain = false;
        while (pos + 8 <= end) {
            uint8_t header[8];
            if (!chunk(pos, header)) return false;
            const uint32_t size = AV_RL32(header + 4);
            const uint64_t data = pos + 8;
            const uint64_t next = data + size + (size & 1U);
            if (next > end || id(header, "indx")) return false;
            if (id(header, "LIST")) {
                uint8_t kind[4];
                if (!top || size < 4 || !read(data, kind, sizeof(kind)) || !id(kind, "strl") ||
                    !simpleHeader(data + 4, data + size, false)) return false;
            } else if (id(header, "avih")) {
                uint8_t flags[4];
                if (!top || haveMain || size < 56 || !read(data + 12, flags, sizeof(flags)) ||
                    (AV_RL32(flags) & 0x20U)) return false; // AVIF_MUSTUSEINDEX
                haveMain = true;
            }
            pos = next;
        }
        return pos == end && (!top || haveMain);
    }

    const AMBI_SourceV1& source_;
    unsigned headers_ = 0;
};

} // namespace

int recoverTruncatedAviIndex(AVFormatContext*& format) noexcept {
    if (!format || !format->iformat || !format->iformat->name || std::strcmp(format->iformat->name, "avi") ||
        !format->pb || !(format->pb->seekable & AVIO_SEEKABLE_NORMAL)) return 0;
    bool havePcm = false;
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const auto* codec = format->streams[i]->codecpar;
        if (codec->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        if (!sampleBytes(codec->codec_id)) return 0;
        havePcm = true;
    }
    if (!havePcm) return 0;
    try {
        Input::DemuxByteSource reader(format->pb);
        if (!reader.valid()) return 0;
        const auto source = reader.source("AVI trailing index");
        const bool truncated = ClassicIndexCheck(*source.stableSource()).incompleteIndex();
        if (!reader.restore()) return AVERROR(EIO);
        if (!truncated) return 0;
    } catch (const std::bad_alloc&) { return AVERROR(ENOMEM); }
      catch (...) { return AVERROR(EIO); }

    auto* io = format->pb;
    if (avio_seek(io, 0, SEEK_SET) != 0) return AVERROR(EIO);
    auto* sequential = avformat_alloc_context();
    if (!sequential) return AVERROR(ENOMEM);
    sequential->pb = io;
    sequential->flags = format->flags | AVFMT_FLAG_CUSTOM_IO;
    sequential->probesize = format->probesize;
    sequential->max_analyze_duration = format->max_analyze_duration;
    sequential->interrupt_callback = format->interrupt_callback;
    sequential->io_open = format->io_open;
    sequential->io_close2 = format->io_close2;
    sequential->opaque = format->opaque;
    // avidec loads a classic idx1 even with AVFMT_FLAG_IGNIDX. Sequential
    // mode uses the movie in file order and skips damaged index metadata.
    const int originalSeekable = io->seekable;
    io->seekable = 0;
    const int ret = avformat_open_input(&sequential, format->url, format->iformat, nullptr);
    if (ret < 0) {
        io->seekable = originalSeekable;
        return ret; // The original context still owns its handle.
    }
    const bool custom = (format->flags & AVFMT_FLAG_CUSTOM_IO) != 0;
    format->flags |= AVFMT_FLAG_CUSTOM_IO;
    avformat_close_input(&format);
    format = sequential;
    if (!custom) format->flags &= ~AVFMT_FLAG_CUSTOM_IO;
    return 0;
}

AviPcmIntegrity::AviPcmIntegrity(AVFormatContext* format, AVStream* stream) {
    if (!format || !format->iformat || !format->iformat->name || std::strcmp(format->iformat->name, "avi") ||
        !stream || !stream->codecpar || stream->index < 0 || stream->index > 99 ||
        !format->pb || !(format->pb->seekable & AVIO_SEEKABLE_NORMAL)) return;
    const auto& codec = *stream->codecpar;
    const int width = sampleBytes(codec.codec_id);
    if (!width || codec.block_align <= 0 || codec.block_align % width != 0 ||
        codec.ch_layout.nb_channels != codec.block_align / width) return;
    fileBytes_ = avio_size(format->pb);
    if (fileBytes_ < 12) return;
    format_ = format;
    stream_ = stream;
    stride_ = codec.block_align;
}

bool AviPcmIntegrity::selectedChunkCrossesEof() const {
    if (!format_) return false;
    // avidec records the selected stream's chunk position and declared size during
    // ordinary demuxing, even in an AVI with no on-disk index. There may be no
    // AVPacket at all when the final chunk header is followed immediately by EOF.
    const int count = avformat_index_get_entries_count(stream_);
    if (!count) return false;
    const auto* entry = avformat_index_get_entry(stream_, count - 1);
    if (!entry || entry->pos < 0 || entry->pos > fileBytes_ - 8) return false;
    const auto available = fileBytes_ - entry->pos - 8;
    if (entry->size <= available) return false;

    Input::DemuxByteSource reader(format_->pb);
    if (!reader.valid()) return false;
    const auto source = reader.source("AVI selected PCM chunk");
    uint8_t header[8];
    uint32_t actual = 0;
    if (Input::readSource(*source.stableSource(), entry->pos, header, sizeof(header), actual) != AMBI_OK ||
        actual != sizeof(header) || !reader.restore()) throw std::runtime_error("Could not verify the final AVI audio chunk");
    return header[0] == '0' + stream_->index / 10 && header[1] == '0' + stream_->index % 10 &&
        header[2] == 'w' && header[3] == 'b' && AV_RL32(header + 4) == static_cast<unsigned>(entry->size);
}

bool AviPcmIntegrity::preparePacket(AVPacket& packet) {
    if (!format_ || packet.stream_index != stream_->index || packet.pos < 0 || packet.size <= 0 ||
        packet.pos != fileBytes_ - packet.size) return true;
    // av_get_packet marks a short read of this very audio packet as corrupt.
    // Comparing the physical endpoint rules out damage elsewhere in the AVI.
    if (!(packet.flags & AV_PKT_FLAG_CORRUPT) && !selectedChunkCrossesEof()) return true;
    partial_ = true;
    const int whole = packet.size - packet.size % stride_;
    if (!whole) return false;
    if (whole != packet.size) av_shrink_packet(&packet, whole);
    return true;
}

bool AviPcmIntegrity::incomplete() const {
    return partial_ || selectedChunkCrossesEof();
}

} // namespace AveMediaBridge::Probe
