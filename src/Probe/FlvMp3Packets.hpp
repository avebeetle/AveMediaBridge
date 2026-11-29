#pragma once

#include "../Ffmpeg/FfmpegHeaders.hpp"
#include "MpegLayer3FrameHeader.hpp"
#include <algorithm>
#include <cstring>

namespace AveMediaBridge::Probe {

enum class FlvMp3End { Complete, Truncated, Invalid };

inline bool isFlvMp3(const AVFormatContext* format, const AVStream* audio) {
    return format->iformat && format->iformat->name && std::strcmp(format->iformat->name, "flv") == 0 &&
        audio->codecpar->codec_id == AV_CODEC_ID_MP3;
}

// The FLV demuxer reports a tag position on its first parsed Layer III frame.
// Later frames of the same tag can have no position. A damaged last packet may
// also lose the demuxer's corruption flag during parser flush.
class FlvMp3Packets {
public:
    void observePosition(const AVPacket& packet) {
        if (partialBytes_ || (corruptTag_ && (packet.stream_index != lastStream_ ||
            (packet.pos >= 0 && packet.pos != lastTag_)))) invalid_ = true;
        if (packet.pos < 0 || (packet.pos == lastTag_ && packet.stream_index == lastStream_)) return;
        lastTag_ = packet.pos;
        lastStream_ = packet.stream_index;
        completeTagBytes_ = 0;
    }

    bool acceptFrame(const AVPacket& packet, const MpegFrameHeader& header) {
        if (invalid_ || packet.size <= 0 || !packet.data) {
            invalid_ = true;
            return false;
        }
        corruptTag_ |= (packet.flags & AV_PKT_FLAG_CORRUPT) != 0;
        if (header.valid && header.frameSizeBytes == static_cast<unsigned>(packet.size)) {
            completeTagBytes_ += packet.size;
            return true;
        }
        if (packet.size >= 4 && (!header.valid || header.frameSizeBytes <= static_cast<unsigned>(packet.size)))
            invalid_ = true;
        partialBytes_ = packet.size;
        std::memcpy(partialHeader_, packet.data, (std::min)(packet.size, 4));
        return false;
    }

    bool invalid() const { return invalid_; }

    FlvMp3End finish(AVFormatContext* format, AVStream* audio) const {
        if (invalid_) return FlvMp3End::Invalid;
        const auto ordinary = partialBytes_ || corruptTag_ ? FlvMp3End::Invalid : FlvMp3End::Complete;
        auto* io = format->pb;
        if (!io || !(io->seekable & AVIO_SEEKABLE_NORMAL) || lastTag_ < 0) return ordinary;
        if (io->error < 0) return FlvMp3End::Invalid;
        const auto size = avio_size(io);
        if (size < 0) return FlvMp3End::Invalid;
        const auto available = size - lastTag_ - 12;
        const bool reported = lastStream_ == audio->index && available == completeTagBytes_ + partialBytes_;
        if (!reported && (partialBytes_ || corruptTag_)) return FlvMp3End::Invalid;
        // A complete final audio frame and its footer leave no room for an unreported tag.
        if (!reported && lastStream_ == audio->index && available <= completeTagBytes_ + 4) return ordinary;

        // With no MP3 bytes, FFmpeg can index the selected tag but emit no packet.
        // Its 12-byte header must end exactly at EOF, regardless of earlier metadata.
        const auto pos = reported ? lastTag_ : size - 12;
        if (pos < 0 || (!reported && pos <= lastTag_)) return ordinary;
        uint8_t h[12];
        if (avio_seek(io, pos, SEEK_SET) != pos || avio_read(io, h, sizeof h) != sizeof h)
            return FlvMp3End::Invalid;
        const int payload = (h[1] << 16) | (h[2] << 8) | h[3];
        if (h[0] != 8 || h[8] || h[9] || h[10] || (h[11] >> 4) != 2 || payload <= size - pos - 11)
            return ordinary;
        if (!reported && !indexedAudioTag(audio, pos, payload - 1, h)) return ordinary;
        const auto remaining = payload - 1 - (reported ? completeTagBytes_ : 0);
        return compatibleFrameFits(audio->codecpar, remaining) ? FlvMp3End::Truncated : FlvMp3End::Invalid;
    }

private:
    static bool indexedAudioTag(AVStream* audio, int64_t pos, int bytes, const uint8_t* tag) {
        // The FLV demuxer indexes audio by timestamp, tag position and declared
        // MP3 bytes before attempting to read the payload. It also indexes a
        // zero-available-byte tag. Check position to disambiguate embedded data.
        const auto count = avformat_index_get_entries_count(audio);
        if (!count) return false;
        const auto matches = [&](const AVIndexEntry* e) { return e && e->pos == pos && e->size == bytes; };
        if (matches(avformat_index_get_entry(audio, count - 1))) return true;
        const auto timestamp = (uint32_t{tag[7]} << 24) | (tag[4] << 16) | (tag[5] << 8) | tag[6];
        return matches(avformat_index_get_entry_from_timestamp(audio, timestamp, AVSEEK_FLAG_ANY));
    }

    bool compatibleFrameFits(const AVCodecParameters* audio, int64_t remaining) const {
        // Fill missing fields with the smallest legal bitrate for the selected
        // rate. Retained bytes always win, including bitrate and padding in byte 3.
        for (const unsigned version : {3u, 2u, 0u}) {
            for (unsigned rate = 0; rate < 3; ++rate) {
                uint8_t h[] = {0xff, static_cast<uint8_t>(0xe3 | (version << 3)),
                    static_cast<uint8_t>(0x10 | (rate << 2)),
                    static_cast<uint8_t>(audio->ch_layout.nb_channels == 1 ? 0xc0 : 0)};
                std::memcpy(h, partialHeader_, (std::min)(partialBytes_, 4));
                const auto header = parseMpegFrameHeader(h, sizeof h);
                if (header.valid && header.sampleRate == audio->sample_rate &&
                    header.channels == audio->ch_layout.nb_channels &&
                    header.frameSizeBytes <= static_cast<uint64_t>(remaining)) return true;
            }
        }
        return false;
    }

    int64_t lastTag_ = -1;
    int lastStream_ = -1;
    int64_t completeTagBytes_ = 0;
    int partialBytes_ = 0;
    uint8_t partialHeader_[4]{};
    bool corruptTag_ = false;
    bool invalid_ = false;
};

}
