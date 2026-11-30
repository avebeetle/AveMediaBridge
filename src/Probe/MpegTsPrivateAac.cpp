#include "MpegTsPrivateAac.hpp"

#include "../Ffmpeg/FfmpegDeleters.hpp"
#include "../Import/MpegTsAacFrames.h"
extern "C" {
#include <libavutil/crc.h>
}

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace AveMediaBridge::Probe {
namespace {

constexpr int packetSize = 192;
constexpr std::int64_t maxInputBytes = 64 * 1024;
// Limit speculative codec work even when compressed silence is very small.
constexpr int maxAccessUnits = 64;

unsigned field16(const std::uint8_t* p) {
    return (static_cast<unsigned>(p[0]) << 8) | p[1];
}

AVStream* privateCandidate(AVFormatContext* format) {
    if (!format || !format->pb || !(format->pb->seekable & AVIO_SEEKABLE_NORMAL) ||
        !format->iformat || !format->iformat->name || std::strcmp(format->iformat->name, "mpegts") ||
        format->nb_programs != 1 || !format->programs[0] ||
        format->programs[0]->nb_stream_indexes != format->nb_streams) return nullptr;

    AVStream* candidate = nullptr;
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const auto index = format->programs[0]->stream_index[i];
        if (index >= format->nb_streams) return nullptr;
        auto* stream = format->streams[index];
        if (!stream || !stream->codecpar) return nullptr;
        const auto* codec = stream->codecpar;
        if (codec->codec_type == AVMEDIA_TYPE_VIDEO) continue;
        if (candidate || codec->codec_type != AVMEDIA_TYPE_DATA ||
            codec->codec_id != AV_CODEC_ID_BIN_DATA || codec->codec_tag != 6 ||
            stream->id <= 0 || stream->id >= 0x1fff) return nullptr;
        candidate = stream;
    }
    return candidate;
}

// For this narrow HDMV profile each current table fits in a single packet.
// Unknown or changing tables decline discovery, including extra sections.
bool readTable(const std::uint8_t* ts, int type, const std::uint8_t*& section, int& size) {
    if ((ts[1] & 0xc0) != 0x40 || (ts[3] & 0xc0) || !(ts[3] & 0x10)) return false;
    const int start = ts[3] & 0x20 ? 5 + ts[4] : 4;
    if (start + 13 > 188 || ts[start] != 0) return false;
    section = ts + start + 1;
    size = 3 + (field16(section + 1) & 0xfff);
    return section[0] == type && (section[1] & 0xf0) == 0xb0 && size >= 12 &&
        start + 1 + size <= 188 && (section[5] & 1) && section[6] == 0 && section[7] == 0 &&
        std::all_of(section + size, ts + 188, [](std::uint8_t b) { return b == 0xff; }) &&
        av_crc(av_crc_get_table(AV_CRC_32_IEEE), UINT32_MAX, section, size) == 0;
}

bool hdmvDescriptors(const std::uint8_t* p, const std::uint8_t* end) {
    bool registered = false;
    while (p < end) {
        if (end - p < 2 || end - p - 2 < p[1]) return false;
        if (p[0] == 0x05) {
            if (registered || p[1] != 4 || std::memcmp(p + 2, "HDMV", 4)) return false;
            registered = true;
        } else if (p[0] != 0x88) {
            return false;
        }
        p += 2 + p[1];
    }
    return registered;
}

bool matchesPmt(const std::uint8_t* section, int size, const AVProgram& program, int privatePid) {
    if (size < 16 || field16(section + 3) != static_cast<unsigned>(program.program_num)) return false;
    const int info = field16(section + 10) & 0xfff;
    const int end = size - 4;
    if (12 + info > end || !hdmvDescriptors(section + 12, section + 12 + info)) return false;
    bool found = false;
    for (int pos = 12 + info; pos < end;) {
        if (end - pos < 5) return false;
        const int pid = field16(section + pos + 1) & 0x1fff;
        const int descriptors = field16(section + pos + 3) & 0xfff;
        if (descriptors > end - pos - 5) return false;
        if (pid == privatePid || section[pos] == 6) {
            if (found || pid != privatePid || section[pos] != 6 || descriptors) return false;
            found = true;
        }
        pos += 5 + descriptors;
    }
    return found;
}

bool confirmsSingleProgram(AVIOContext* io, std::int64_t size, const AVProgram& program, int privatePid) {
    if (avio_seek(io, 0, SEEK_SET) != 0) return false;
    std::array<std::uint8_t, packetSize> packet{};
    bool pat = false, pmt = false;
    std::array<std::uint8_t, 4> patCrc{}, pmtCrc{};
    for (std::int64_t off = 0; off < size; off += packetSize) {
        if (avio_read(io, packet.data(), packetSize) != packetSize) return false;
        const auto* ts = packet.data() + 4;
        if (ts[0] != 0x47) return false;
        const int pid = field16(ts + 1) & 0x1fff;
        if (pid != 0 && pid != program.pmt_pid) continue;
        const std::uint8_t* section = nullptr;
        int length = 0;
        if (!readTable(ts, pid == 0 ? 0 : 2, section, length)) return false;
        auto& found = pid == 0 ? pat : pmt;
        auto& crc = pid == 0 ? patCrc : pmtCrc;
        if (found && std::memcmp(crc.data(), section + length - 4, crc.size())) return false;
        if (pid == 0) {
            if (length != 16 || field16(section + 8) != static_cast<unsigned>(program.program_num) ||
                static_cast<int>(field16(section + 10) & 0x1fff) != program.pmt_pid) return false;
        } else if (!matchesPmt(section, length, program, privatePid)) return false;
        std::memcpy(crc.data(), section + length - 4, crc.size());
        found = true;
    }
    return pat && pmt;
}

} // namespace

TotalPresentationEvidence discoverShortPrivateAac(AVFormatContext* format) {
    AVStream* stream = privateCandidate(format);
    if (!stream) return {};
    auto* io = format->pb;
    const auto saved = avio_tell(io);
    const auto bytes = avio_size(io);
    if (saved < 0 || bytes <= 0 || bytes > maxInputBytes || bytes % packetSize) return {};

    const auto* codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    if (!codec) return {};
    std::unique_ptr<AVCodecContext, Ffmpeg::CodecContextDeleter> decoder(avcodec_alloc_context3(codec));
    Ffmpeg::UniqueAVPacket packet(av_packet_alloc());
    std::unique_ptr<AVFrame, Ffmpeg::FrameDeleter> frame(av_frame_alloc());
    if (!decoder || !packet || !frame) return {};
    decoder->err_recognition |= AV_EF_EXPLODE;
    if (avcodec_open2(decoder.get(), codec, nullptr) < 0) return {};

    int rate = 0, channels = 0, units = 0;
    const auto decodeUnit = [&](const std::uint8_t* data, std::size_t size) {
        if (units >= maxAccessUnits || size > 8191 ||
            av_new_packet(packet.get(), static_cast<int>(size)) < 0) return false;
        std::memcpy(packet->data, data, size);
        const int sent = avcodec_send_packet(decoder.get(), packet.get());
        av_packet_unref(packet.get());
        if (sent < 0 || avcodec_receive_frame(decoder.get(), frame.get()) < 0 ||
            decoder->profile != AV_PROFILE_AAC_LOW || frame->nb_samples != 1024 ||
            frame->decode_error_flags || (frame->flags & AV_FRAME_FLAG_CORRUPT)) return false;
        const int nextRate = frame->sample_rate;
        const int nextChannels = frame->ch_layout.nb_channels;
        if (nextRate <= 0 || nextChannels < 1 || nextChannels > 2 ||
            (units && (rate != nextRate || channels != nextChannels))) return false;
        rate = nextRate;
        channels = nextChannels;
        ++units;
        av_frame_unref(frame.get());
        return avcodec_receive_frame(decoder.get(), frame.get()) == AVERROR(EAGAIN);
    };
    const bool complete = confirmsSingleProgram(io, bytes, *format->programs[0], stream->id) &&
        Import::recoverMpegTsAacFrames(io, stream->id, decodeUnit, {}) == Import::TsAacRecovery::Complete;
    // Preserve the demuxer's buffered packets and its original read position.
    if (avio_seek(io, saved, SEEK_SET) != saved || !complete || units < 2 ||
        avcodec_send_packet(decoder.get(), nullptr) < 0 ||
        avcodec_receive_frame(decoder.get(), frame.get()) != AVERROR_EOF) return {};

    auto* parameters = stream->codecpar;
    parameters->codec_type = AVMEDIA_TYPE_AUDIO;
    parameters->codec_id = AV_CODEC_ID_AAC;
    parameters->profile = AV_PROFILE_AAC_LOW;
    parameters->sample_rate = rate;
    av_channel_layout_uninit(&parameters->ch_layout);
    av_channel_layout_default(&parameters->ch_layout, channels);

    return {static_cast<std::uint64_t>(units) * 1024, PresentationTotalTrust::SampleExact,
        PresentationTotalSource::MpegTsPrivateAac, PresentationSampleDomain::NativeStreamSamples,
        rate, true, false, PresentationTotalValidation::PacketCrossCheckRequired};
}

} // namespace AveMediaBridge::Probe
