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

PcmExtent inspectAiff(const PcmExtentInput& input, bool aifc, const std::function<bool()>& continueImport) {
    PcmExtent fallback;
    const std::uint64_t formEnd = 8ULL + AV_RB32(input.header + 4);
    // A truncated final SSND can still give an unambiguous count of whole frames.
    const auto scanEnd = (std::min)(formEnd, input.fileBytes);
    bool knownLayout = true;
    bool haveVersion = false, haveFormat = false, haveSound = false, incomplete = false;
    std::uint64_t declared = 0, frames = 0, incompleteFrameEnd = 0, pos = 12;
    for (unsigned chunks = 0; pos < scanEnd; ++chunks) {
        if (chunks && chunks % kMaxChunks == 0) {
            // The preview has a fixed read budget. Import may inspect further chunk
            // headers to distinguish real samples from legal trailing block padding.
            if (!continueImport) {
                fallback.deferLoadingExtent = true;
                return fallback;
            }
            if (!continueImport()) return {};
            knownLayout = false;
        }
        std::uint8_t chunk[8];
        if (scanEnd - pos < sizeof(chunk) || !input.read(pos, chunk, sizeof(chunk))) return fallback;
        pos += sizeof(chunk);
        const std::uint64_t size = AV_RB32(chunk + 4);
        const auto available = scanEnd - pos;
        const auto padded = size + (size & 1);
        if (aifc && tag(chunk, "FVER")) {
            std::uint8_t version[4];
            if (haveVersion || size != sizeof(version) || !input.read(pos, version, sizeof(version)) ||
                AV_RB32(version) != 0xA2805140U) return fallback;
            haveVersion = true;
        } else if (tag(chunk, "COMM")) {
            // AIFC adds the compression tag and a Pascal string after the AIFF fields.
            std::uint8_t comm[23];
            const std::size_t required = aifc ? sizeof(comm) : 18;
            if (haveFormat || size < required || (!aifc && size != required) || size > available ||
                !input.read(pos, comm, required) || AV_RB16(comm) != input.channels ||
                AV_RB16(comm + 6) != 16 || !exactAiffRate(comm + 8, input.rate)) return fallback;
            if (aifc) {
                const auto nameEnd = required + comm[22];
                if (AV_RL32(comm + 18) != input.codecTag ||
                    (size != nameEnd && size != nameEnd + (nameEnd & 1))) return fallback;
            }
            haveFormat = true;
            declared = AV_RB32(comm + 2);
        } else if (tag(chunk, "SSND")) {
            std::uint8_t ssnd[8];
            const auto bytesPresent = (std::min)(size, available);
            if (haveSound) return {};
            if (bytesPresent < sizeof(ssnd) || !input.read(pos, ssnd, sizeof(ssnd))) return fallback;
            // Block-aligned SSND may have whole frames of padding after the audio.
            // COMM is needed for end trim even with uncompressed 16-bit samples.
            if (AV_RB32(ssnd + 4) != 0) return {};
            const std::uint64_t offset = AV_RB32(ssnd);
            if (offset > bytesPresent - sizeof(ssnd)) return fallback;
            fallback.preserveWholeFrames = !aifc;
            const auto pcmBytes = bytesPresent - sizeof(ssnd) - offset;
            frames = pcmBytes / input.alignment;
            haveSound = true;
            if (pcmBytes % input.alignment) incompleteFrameEnd = pos + bytesPresent;
            incomplete = size > available || incompleteFrameEnd != 0;
            if (size > available) {
                pos = scanEnd;
                break;
            }
        } else if (!aiffMetadata(chunk)) {
            knownLayout = false;
        }
        if (padded > available) return fallback;
        pos += padded;
    }
    if (pos != scanEnd || formEnd < input.fileBytes || (aifc && !haveVersion) || !haveFormat || !haveSound ||
        (formEnd != input.fileBytes && !incomplete)) return fallback;
    // Defer the ruler for an unfamiliar layout. Both PCM profiles and the lack
    // of block padding have now been confirmed on the same input as the decoder.
    fallback.preserveWholeFrames = true;
    fallback.incompleteFrameEnd = incompleteFrameEnd;
    fallback.inconsistent = incomplete || (knownLayout && declared != frames);
    if (knownLayout) fallback.frames = frames;
    return fallback;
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

PcmExtent inspectBigEndianPcmExtent(const PcmExtentInput& input, const std::function<bool()>& continueImport) {
    if (!input.demuxer || !input.header || input.rate == 0 ||
        (input.channels != 1 && input.channels != 2) || input.alignment != input.channels * 2)
        return {};
    if (!std::strcmp(input.demuxer, "aiff")) {
        if (input.headerBytes < 12 || !tag(input.header, "FORM")) return {};
        const bool aifc = tag(input.header + 8, "AIFC");
        if (aifc) {
            const bool nativeCodec =
                (input.codec == AV_CODEC_ID_PCM_S16BE && input.codecTag == MKTAG('N', 'O', 'N', 'E')) ||
                (input.codec == AV_CODEC_ID_PCM_S16LE && input.codecTag == MKTAG('s', 'o', 'w', 't'));
            if (!nativeCodec) return {};
        } else if (!tag(input.header + 8, "AIFF") || input.codec != AV_CODEC_ID_PCM_S16BE) {
            return {};
        }
        return inspectAiff(input, aifc, continueImport);
    }
    if (!std::strcmp(input.demuxer, "caf")) return inspectCaf(input);
    return {};
}

}  // namespace AveMediaBridge::Probe
