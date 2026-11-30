#pragma once

#include "PresentationBudgetPolicy.hpp"
#include "AveMediaBridge/AveMediaBridgeInputApi.h"
#include <cstddef>
#include <cstdint>
#include <functional>

namespace AveMediaBridge::Probe {

struct PcmExtent {
    std::uint64_t frames = 0;
    bool inconsistent = false;
    std::uint64_t incompleteFrameEnd = 0; // Exclusive byte offset, only for a proven partial PCM frame.
    std::uint64_t declaredFrames = 0; // Explicit native count for an unproven layout, never a bitrate estimate.
    bool preserveWholeFrames = false;
    bool impossibleDeclaration = false;
    bool deferLoadingExtent = false; // The bounded probe did not reach the selected PCM layout.
    std::uint64_t pcmDataStart = 0; // Read exactly 'frames' from this verified audio payload when nonzero.
    TotalPresentationEvidence evidence(int rate) const noexcept;
};

struct PcmExtentInput {
    const std::uint8_t* header;
    std::size_t headerBytes;
    std::uint64_t fileBytes;
    AVCodecID codec;
    std::uint32_t codecTag;
    unsigned channels;
    unsigned rate;
    unsigned alignment;
    const char* demuxer;
    const AMBI_SourceV1& source;

    bool read(std::uint64_t offset, std::uint8_t* data, std::size_t size) const;
};

PcmExtent inspectBigEndianPcmExtent(const PcmExtentInput& input, const std::function<bool()>& continueImport);
PcmExtent inspectWideWavePcmExtent(const PcmExtentInput& input);
PcmExtent inspectPhysicalPcmExtent(const AVFormatContext* format, const AVStream* stream,
                                  const std::function<bool()>& continueImport = {});

} // namespace AveMediaBridge::Probe
