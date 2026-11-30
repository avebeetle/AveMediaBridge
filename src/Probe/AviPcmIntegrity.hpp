#pragma once

#include "../Ffmpeg/FfmpegHeaders.hpp"

namespace AveMediaBridge::Probe {

// If an incomplete trailing classic index would hide intact PCM, keep the
// already-open byte source and let the AVI demuxer read the movie sequentially.
int recoverTruncatedAviIndex(AVFormatContext*& format) noexcept;

class AviPcmIntegrity {
public:
    AviPcmIntegrity(AVFormatContext* format, AVStream* stream);
    // False only when the final, physically short packet contains no whole sample frame.
    bool preparePacket(AVPacket& packet);
    bool incomplete() const;

private:
    bool selectedChunkCrossesEof() const;
    AVFormatContext* format_ = nullptr;
    AVStream* stream_ = nullptr;
    int64_t fileBytes_ = 0;
    int stride_ = 0;
    bool partial_ = false;
};

} // namespace AveMediaBridge::Probe
