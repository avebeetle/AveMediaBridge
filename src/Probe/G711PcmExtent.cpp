#include "G711PcmExtent.hpp"

extern "C" {
#include <libavutil/intreadwrite.h>
}

#include <algorithm>
#include <cstring>
#include <optional>

namespace AveMediaBridge::Probe {
namespace {

using Bytes = std::uint64_t;

PcmExtent audioBoundary(Bytes start, Bytes present, unsigned stride, bool truncated, bool hasTrailer) {
    const Bytes remainder = present % stride;
    if (!truncated && !remainder && !hasTrailer) return {};
    PcmExtent extent;
    extent.frames = present / stride;
    extent.inconsistent = truncated || remainder != 0;
    extent.pcmDataStart = start;
    return extent;
}

PcmExtent inspectAu(const PcmExtentInput& input) {
    const auto* h = input.header;
    if (input.headerBytes < 24 || std::memcmp(h, ".snd", 4) ||
        AV_RB32(h + 12) != (input.codec == AV_CODEC_ID_PCM_ALAW ? 27U : 1U) ||
        AV_RB32(h + 16) != input.rate || AV_RB32(h + 20) != input.channels) return {};
    const Bytes start = AV_RB32(h + 4);
    if (start < 24 || start > input.fileBytes) return {};
    const Bytes present = input.fileBytes - start;
    const Bytes size = AV_RB32(h + 8);
    if (size == UINT32_MAX) return audioBoundary(start, present, input.alignment, false, false);
    // The raw AU demuxer may continue through bytes after the explicitly sized payload.
    return audioBoundary(start, (std::min)(size, present), input.alignment, present < size, present > size);
}

bool matchesWaveFormat(const PcmExtentInput& input, Bytes pos, Bytes size, bool rifx) {
    std::uint8_t fmt[40];
    const auto count = static_cast<std::size_t>((std::min<Bytes>)(size, sizeof(fmt)));
    if ((size != 14 && count < 16) || !input.read(pos, fmt, count)) return false;
    auto word = [rifx](const std::uint8_t* p) { return rifx ? AV_RB16(p) : AV_RL16(p); };
    if (word(fmt + 2) != input.channels || (rifx ? AV_RB32(fmt + 4) : AV_RL32(fmt + 4)) != input.rate ||
        word(fmt + 12) != input.alignment || (size != 14 && word(fmt + 14) != 8))
        return false;
    const unsigned code = input.codec == AV_CODEC_ID_PCM_ALAW ? 6U : 7U;
    if (word(fmt) == code) return true;
    // WAVEFORMATEXTENSIBLE carries the same code in the standard audio subtype GUID.
    constexpr std::uint8_t guidTail[] = {0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
    return !rifx && AV_RL16(fmt) == 0xfffe && count == sizeof(fmt) && AV_RL16(fmt + 16) >= 22 &&
        (AV_RL16(fmt + 18) == 0 || AV_RL16(fmt + 18) == 8) && AV_RL32(fmt + 24) == code &&
        !std::memcmp(fmt + 28, guidTail, sizeof(guidTail));
}

bool waveMetadata(const std::uint8_t* tag) {
    for (const char* name : {"JUNK", "PAD ", "LIST", "fact", "bext", "cue ", "smpl", "iXML", "ID3 ", "id3 "})
        if (!std::memcmp(tag, name, 4)) return true;
    return false;
}

bool includesRf64Pad(const PcmExtentInput& input, Bytes start, Bytes size, Bytes formEnd,
                     Bytes frames, std::optional<std::uint32_t> fact) {
    // FFmpeg can include the RIFF pad in ds64.dataSize. Accept that layout only
    // when the final chunk, channel-aligned ds64 sample count and fact agree.
    if (!size || (size & 1) || formEnd < start || formEnd - start != size ||
        !frames || (size - 1) % input.alignment || (size - 1) / input.alignment != frames ||
        !fact || (*fact != UINT32_MAX && *fact != frames)) return false;
    if (size > input.fileBytes - start) return true; // The physical prefix cannot contain the pad yet.
    std::uint8_t pad;
    return input.read(start + size - 1, &pad, 1) && pad == 0;
}

PcmExtent inspectWave(const PcmExtentInput& input, const std::function<bool()>& continueImport) {
    if (input.headerBytes < 12 || std::memcmp(input.header + 8, "WAVE", 4)) return {};
    const bool rf64 = !std::memcmp(input.header, "RF64", 4) || !std::memcmp(input.header, "BW64", 4);
    const bool rifx = !std::memcmp(input.header, "RIFX", 4);
    if (!rf64 && !rifx && std::memcmp(input.header, "RIFF", 4)) return {};
    std::optional<Bytes> largeDataSize;
    Bytes largeFrames = 0;
    std::optional<std::uint32_t> rf64Fact;
    const Bytes outerSize = rifx ? AV_RB32(input.header + 4) : AV_RL32(input.header + 4);
    Bytes formEnd = outerSize && outerSize != UINT32_MAX ? outerSize + 8 : UINT64_MAX;
    bool haveFormat = false;
    bool sawZero = false;
    PcmExtent selected;
    Bytes soundStart = 0, soundBytes = 0;
    Bytes pos = 12;
    for (std::uint64_t chunks = 0;; ++chunks) {
        // A RIFF that ends exactly between chunks excludes an arbitrary
        // trailer. FFmpeg can otherwise select a data-like tag in that trailer.
        if (pos == formEnd && haveFormat && (pos < input.fileBytes || sawZero))
            return audioBoundary(soundStart ? soundStart : pos, soundBytes, input.alignment, selected.inconsistent, true);
        if (pos > formEnd || input.fileBytes - pos < 8) return selected;
        if (chunks && chunks % 32 == 0) {
            if (!continueImport) {
                PcmExtent unknown;
                unknown.deferLoadingExtent = true;
                return unknown;
            }
            if (!continueImport()) return {};
        }
        std::uint8_t header[8];
        if (!input.read(pos, header, sizeof(header))) return {};
        pos += sizeof(header);
        const Bytes available = input.fileBytes - pos;
        Bytes size = rifx ? AV_RB32(header + 4) : AV_RL32(header + 4);
        if (!std::memcmp(header, "ds64", 4) && rf64) {
            std::uint8_t desc[28];
            if (largeDataSize || size < sizeof(desc) || size > available ||
                !input.read(pos, desc, sizeof(desc)) || AV_RL32(desc + 24) != 0) return {};
            largeDataSize = AV_RL64(desc + 8);
            largeFrames = AV_RL64(desc + 16);
            const Bytes declaredForm = AV_RL64(desc);
            if (declaredForm && declaredForm <= INT64_MAX) formEnd = declaredForm + 8;
        } else if (rf64 && !std::memcmp(header, "fact", 4)) {
            std::uint8_t count[4];
            if (!rf64Fact && size == sizeof(count) && available >= size && input.read(pos, count, sizeof(count)))
                rf64Fact = AV_RL32(count);
            else
                rf64Fact = 0; // Contradictory or unreadable metadata cannot justify dropping a sample.
        } else if (!std::memcmp(header, "fmt ", 4)) {
            if (haveFormat || size > available || !matchesWaveFormat(input, pos, size, rifx)) return {};
            haveFormat = true;
        } else if (!std::memcmp(header, "data", 4)) {
            if (!haveFormat) return {};
            if (rf64) {
                if (!largeDataSize) return {};
                size = *largeDataSize;
            } else if (size == 0 || size == UINT32_MAX) {
                // Stream writers leave both sizes open. EOF determines how many
                // whole sample frames can be read, not how long the recording was.
                if (formEnd == UINT64_MAX)
                    return audioBoundary(pos, available, input.alignment, false, false);
                if (size != 0 || formEnd > input.fileBytes) return {};
                sawZero = true;
            }
            soundStart = pos;
            const bool hasCountedPad = rf64 && includesRf64Pad(input, pos, size, formEnd, largeFrames, rf64Fact);
            const Bytes audioSize = size - (hasCountedPad ? 1 : 0);
            soundBytes = (std::min)(audioSize, available);
            // When multiple top-level data chunks are present the seekable WAV
            // demuxer selects the last one. A later chunk supersedes this result.
            selected = audioBoundary(pos, soundBytes, input.alignment, available < audioSize, hasCountedPad);
        } else if (sawZero && !waveMetadata(header)) {
            // A finite RIFF with an unpatched data size is ambiguous unless
            // the remaining bytes form actual chunks up to its recorded end.
            return {};
        }
        if (size > available) return selected;
        pos += size;
        if (pos < input.fileBytes) pos += size & 1;
    }
}

} // namespace

PcmExtent inspectG711PcmExtent(const PcmExtentInput& input, const std::function<bool()>& continueImport) {
    if (!input.header || !input.demuxer || !input.rate || !input.channels ||
        input.alignment != input.channels ||
        (input.codec != AV_CODEC_ID_PCM_ALAW && input.codec != AV_CODEC_ID_PCM_MULAW)) return {};
    if (!std::strcmp(input.demuxer, "au")) return inspectAu(input);
    if (!std::strcmp(input.demuxer, "wav")) return inspectWave(input, continueImport);
    return {};
}

} // namespace AveMediaBridge::Probe
