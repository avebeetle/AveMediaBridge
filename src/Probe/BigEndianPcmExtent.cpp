#include "PhysicalPcmExtent.hpp"

extern "C" {
#include <libavutil/intfloat.h>
#include <libavutil/intreadwrite.h>
}

#include <algorithm>
#include <cstring>

namespace AveMediaBridge::Probe {
namespace {

// Skip PCM and metadata bodies by size. Even when metadata follows the sound,
// inspect only a bounded number of chunk headers on the same open input.
constexpr unsigned kMaxChunks = 32;

bool tag(const std::uint8_t* bytes, const char (&name)[5]) {
    return std::memcmp(bytes, name, 4) == 0;
}

bool aiffMetadata(const std::uint8_t* id) {
    return tag(id, "NAME") || tag(id, "AUTH") || tag(id, "ANNO") || tag(id, "(c) ") ||
           tag(id, "MARK") || tag(id, "COMT") || tag(id, "INST") || tag(id, "ID3 ");
}

bool cafMetadata(const std::uint8_t* id) {
    return tag(id, "free") || tag(id, "info") || tag(id, "chan") || tag(id, "mark") ||
           tag(id, "regn") || tag(id, "inst") || tag(id, "peak");
}

bool exactAiffRate(const std::uint8_t* rate80, unsigned rate) {
    const unsigned biased = AV_RB16(rate80);
    if (biased < 16383 || biased > 16383 + 31) return false;
    const unsigned shift = 63 - (biased - 16383);
    const auto significand = AV_RB64(rate80 + 2);
    const auto fractionMask = (std::uint64_t{1} << shift) - 1;
    return (significand >> 63) && (significand >> shift) == rate &&
           !(significand & fractionMask);
}

PcmExtent inspectAiff(const PcmExtentInput& input) {
    if (input.codec != AV_CODEC_ID_PCM_S16BE || input.headerBytes < 12 ||
        !tag(input.header, "FORM") || !tag(input.header + 8, "AIFF")) return {};
    const std::uint64_t formEnd = 8ULL + AV_RB32(input.header + 4);
    // A truncated final SSND can still give an unambiguous count of whole frames.
    if (formEnd < input.fileBytes) return {};
    bool haveFormat = false, haveSound = false, incomplete = false;
    std::uint64_t declared = 0, frames = 0, incompleteFrameEnd = 0, pos = 12;
    for (unsigned chunks = 0; pos < input.fileBytes && chunks < kMaxChunks; ++chunks) {
        std::uint8_t chunk[8];
        if (input.fileBytes - pos < sizeof(chunk) || !input.read(pos, chunk, sizeof(chunk))) return {};
        pos += sizeof(chunk);
        const std::uint64_t size = AV_RB32(chunk + 4);
        const auto available = input.fileBytes - pos;
        const auto padded = size + (size & 1);
        if (tag(chunk, "COMM")) {
            std::uint8_t comm[18];
            if (haveFormat || size != sizeof(comm) || size > available ||
                !input.read(pos, comm, sizeof(comm)) || AV_RB16(comm) != input.channels ||
                AV_RB16(comm + 6) != 16 || !exactAiffRate(comm + 8, input.rate)) return {};
            haveFormat = true;
            declared = AV_RB32(comm + 2);
        } else if (tag(chunk, "SSND")) {
            std::uint8_t ssnd[8];
            const auto bytesPresent = (std::min)(size, available);
            if (haveSound || bytesPresent < sizeof(ssnd) ||
                !input.read(pos, ssnd, sizeof(ssnd)) || AV_RB32(ssnd + 4) != 0) return {};
            const std::uint64_t offset = AV_RB32(ssnd);
            if (offset > bytesPresent - sizeof(ssnd)) return {};
            const auto pcmBytes = bytesPresent - sizeof(ssnd) - offset;
            frames = pcmBytes / input.alignment;
            haveSound = true;
            if (pcmBytes % input.alignment) incompleteFrameEnd = pos + bytesPresent;
            incomplete = size > available || incompleteFrameEnd != 0;
            if (size > available) {
                pos = input.fileBytes;
                break;
            }
        } else if (!aiffMetadata(chunk)) {
            return {};
        }
        if (padded > available) return {};
        pos += padded;
    }
    if (pos != input.fileBytes || !haveFormat || !haveSound ||
        (formEnd != input.fileBytes && !incomplete)) return {};
    return {frames, incomplete || declared != frames, incompleteFrameEnd};
}

PcmExtent inspectCaf(const PcmExtentInput& input) {
    if (input.codec != AV_CODEC_ID_PCM_S16LE || input.headerBytes < 52) return {};
    const auto* h = input.header;
    if (!tag(h, "caff") || AV_RB16(h + 4) != 1 || AV_RB16(h + 6) != 0 ||
        !tag(h + 8, "desc") || AV_RB64(h + 12) != 32 ||
        av_int2double(AV_RB64(h + 20)) != input.rate || !tag(h + 28, "lpcm") ||
        AV_RB32(h + 32) != 2 || AV_RB32(h + 36) != input.alignment ||
        AV_RB32(h + 40) != 1 || AV_RB32(h + 44) != input.channels ||
        AV_RB32(h + 48) != 16) return {};
    bool haveSound = false, incomplete = false;
    std::uint64_t frames = 0, incompleteFrameEnd = 0, pos = 52;
    for (unsigned chunks = 0; pos < input.fileBytes && chunks < kMaxChunks; ++chunks) {
        std::uint8_t chunk[12];
        if (input.fileBytes - pos < sizeof(chunk) || !input.read(pos, chunk, sizeof(chunk))) return {};
        pos += sizeof(chunk);
        const std::uint64_t size = AV_RB64(chunk + 4);
        if (size >> 63) return {};  // Open-ended data uses the existing import path.
        const auto available = input.fileBytes - pos;
        if (tag(chunk, "data")) {
            std::uint8_t editCount[4];
            const auto bytesPresent = (std::min)(size, available);
            if (haveSound || bytesPresent < sizeof(editCount) ||
                !input.read(pos, editCount, sizeof(editCount)) || AV_RB32(editCount) != 0) return {};
            const auto pcmBytes = bytesPresent - sizeof(editCount);
            frames = pcmBytes / input.alignment;
            if (pcmBytes % input.alignment) incompleteFrameEnd = pos + bytesPresent;
            incomplete = size > available || incompleteFrameEnd != 0;
            haveSound = true;
            pos += bytesPresent;
        } else {
            if (size > available || !cafMetadata(chunk)) return {};
            pos += size;
        }
    }
    if (pos != input.fileBytes || !haveSound) return {};
    return {frames, incomplete, incompleteFrameEnd};
}

}  // namespace

PcmExtent inspectBigEndianPcmExtent(const PcmExtentInput& input) {
    if (!input.demuxer || !input.header || input.rate == 0 ||
        (input.channels != 1 && input.channels != 2) || input.alignment != input.channels * 2)
        return {};
    if (!std::strcmp(input.demuxer, "aiff")) return inspectAiff(input);
    if (!std::strcmp(input.demuxer, "caf")) return inspectCaf(input);
    return {};
}

}  // namespace AveMediaBridge::Probe
