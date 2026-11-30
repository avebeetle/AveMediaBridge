#pragma once

#include "../Ffmpeg/FfmpegDeleters.hpp"
#include "../Ffmpeg/FfmpegStreamSelection.hpp"
#include "../Import/MpegTsAacFrames.h"
#include <cstring>

namespace AveMediaBridge::Probe {

// A very short, truncated recording can contain one complete AAC access unit
// and no discoverable sample rate. Keep the normal stream ranking authoritative.
inline bool recoverTinyTransportAacShape(AVFormatContext* format) {
    if (!format || !format->pb || !format->iformat || !format->iformat->name ||
        std::strcmp(format->iformat->name, "mpegts") != 0 ||
        !(format->pb->seekable & AVIO_SEEKABLE_NORMAL)) return false;
    AVStream* onlyAudio = nullptr;
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        auto* st = format->streams[i];
        if (!Ffmpeg::isAudioStream(st)) continue;
        if (onlyAudio) return false;
        onlyAudio = st;
    }
    if (!onlyAudio || onlyAudio->id <= 0 || onlyAudio->id >= 0x1fff) return false;
    auto* par = onlyAudio->codecpar;
    if (par->codec_tag != 0x0f || par->codec_id != AV_CODEC_ID_AAC ||
        par->sample_rate > 0) return false;
    // A bounded exception to failed stream discovery. Healthy and larger
    // sources never enter the recovery scan through this metadata path.
    const auto saved = avio_tell(format->pb);
    const auto extent = avio_size(format->pb);
    if (saved < 0 || extent <= 0 || extent > 65536) return false;

    const auto* codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    if (!codec) return false;
    std::unique_ptr<AVCodecContext,Ffmpeg::CodecContextDeleter> decoder(avcodec_alloc_context3(codec));
    Ffmpeg::UniqueAVPacket packet(av_packet_alloc());
    std::unique_ptr<AVFrame,Ffmpeg::FrameDeleter> frame(av_frame_alloc());
    if (!decoder || !packet || !frame || avcodec_open2(decoder.get(), codec, nullptr) < 0) return false;
    decoder->err_recognition |= AV_EF_EXPLODE;
    int rate = 0, channels = 0;
    const auto shape = [&](const uint8_t* data, size_t n) {
        if (rate || n > 8191 || av_new_packet(packet.get(), static_cast<int>(n)) < 0) return false;
        std::memcpy(packet->data,data,n);
        if (avcodec_send_packet(decoder.get(), packet.get()) < 0 ||
            avcodec_receive_frame(decoder.get(), frame.get()) < 0 || frame->nb_samples != 1024 ||
            decoder->profile != AV_PROFILE_AAC_LOW) return false;
        rate = frame->sample_rate;
        channels = frame->ch_layout.nb_channels;
        return rate > 0 && (channels == 1 || channels == 2);
    };
    const auto status = Import::recoverMpegTsAacFrames(format->pb, onlyAudio->id, shape, {});
    if (avio_seek(format->pb,saved,SEEK_SET) != saved ||
        status != Import::TsAacRecovery::Partial || rate <= 0 ||
        (par->ch_layout.nb_channels && channels != par->ch_layout.nb_channels)) return false;
    par->sample_rate = rate;
    if (!par->ch_layout.nb_channels) {
        av_channel_layout_uninit(&par->ch_layout);
        av_channel_layout_default(&par->ch_layout, channels);
    }
    par->profile = decoder->profile;
    return true;
}
}
