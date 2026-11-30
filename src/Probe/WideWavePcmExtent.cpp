#include "PhysicalPcmExtent.hpp"

extern "C" {
#include <libavutil/intreadwrite.h>
}
#include <array>
#include <cstring>

namespace AveMediaBridge::Probe {
namespace {
using Bytes = std::uint64_t;
constexpr unsigned maxChunks = 64;

bool matchesFormat(const PcmExtentInput& input, Bytes offset, Bytes size) {
    std::array<std::uint8_t, 18> fmt{};
    if ((size != 16 && size != 18) || !input.read(offset, fmt.data(), static_cast<std::size_t>(size))) return false;
    return AV_RL16(fmt.data()) == 1 && AV_RL16(fmt.data() + 2) == input.channels &&
        AV_RL32(fmt.data() + 4) == input.rate &&
        AV_RL32(fmt.data() + 8) == static_cast<Bytes>(input.rate) * input.alignment &&
        AV_RL16(fmt.data() + 12) == input.alignment && AV_RL16(fmt.data() + 14) == 16 &&
        (size == 16 || AV_RL16(fmt.data() + 16) == 0);
}

PcmExtent audioExtent(Bytes payload, Bytes declared, Bytes available, unsigned alignment) {
    const Bytes bytes = declared > available ? available : declared;
    const bool fragmented = bytes % alignment != 0;
    return {bytes / alignment, declared > available || fragmented, fragmented ? payload + bytes : 0};
}

PcmExtent declarationOnly(Bytes frames) {
    PcmExtent result{};
    result.declaredFrames = frames;
    return result;
}

PcmExtent rf64Extent(const PcmExtentInput& input) {
    const auto* header = input.header;
    if (input.headerBytes < 48 || std::memcmp(header, "RF64", 4) || AV_RL32(header + 4) != UINT32_MAX ||
        std::memcmp(header + 8, "WAVEds64", 8) || AV_RL32(header + 16) != 28 ||
        AV_RL32(header + 44) != 0) return {};
    const Bytes dataBytes = AV_RL64(header + 28);
    const Bytes sampleCount = AV_RL64(header + 36);
    // Unknown sizes or a ds64 replacement table need a different structural proof.
    if (!dataBytes || dataBytes > INT64_MAX || sampleCount > INT64_MAX) return {};
    const auto declaration = declarationOnly(sampleCount);
    const bool outerMismatch = AV_RL64(header + 20) != input.fileBytes - 8;
    bool haveFormat = false;
    bool haveData = false;
    Bytes pos = 48;
    PcmExtent sound{};
    for (unsigned i = 0; pos < input.fileBytes && i < maxChunks; ++i) {
        std::array<std::uint8_t, 8> chunk{};
        if (chunk.size() > input.fileBytes - pos || !input.read(pos, chunk.data(), chunk.size())) return declaration;
        const Bytes payload = pos + chunk.size();
        const Bytes remaining = input.fileBytes - payload;
        Bytes size = AV_RL32(chunk.data() + 4);
        if (std::memcmp(chunk.data(), "data", 4) == 0) {
            if (!haveFormat || haveData || size != UINT32_MAX) return declaration;
            haveData = true;
            size = dataBytes;
            sound = audioExtent(payload, size, remaining, input.alignment);
            sound.inconsistent |= outerMismatch || (sampleCount != 0 && sampleCount != sound.frames);
            if (size > remaining) return sound;
        } else if (std::memcmp(chunk.data(), "fmt ", 4) == 0) {
            if (haveFormat || size > remaining || !matchesFormat(input, payload, size)) return declaration;
            haveFormat = true;
        } else if (std::memcmp(chunk.data(), "LIST", 4) == 0) {
            std::array<std::uint8_t, 4> kind{};
            if (size < kind.size() || !input.read(payload, kind.data(), kind.size()) ||
                std::memcmp(kind.data(), "INFO", 4)) return declaration;
        } else if (std::memcmp(chunk.data(), "JUNK", 4) != 0) {
            return declaration;
        }
        const Bytes padding = size & 1;
        if (size > remaining || padding > remaining - size) return declaration;
        pos = payload + size + padding;
    }
    return pos == input.fileBytes && haveData ? sound : declaration;
}

constexpr std::uint8_t riffGuid[] = {'r','i','f','f',0x2e,0x91,0xcf,0x11,0xa5,0xd6,0x28,0xdb,0x04,0xc1,0,0};
constexpr std::uint8_t waveTail[] = {0xf3,0xac,0xd3,0x11,0x8c,0xd1,0,0xc0,0x4f,0x8e,0xdb,0x8a};
constexpr std::uint8_t summaryGuid[] = {0xbc,0x94,0x5f,0x92,0x5a,0x52,0xd2,0x11,0x86,0xdc,0,0xc0,0x4f,0x8e,0xdb,0x8a};

bool waveTag(const std::uint8_t* id, const char* type) {
    return std::memcmp(id, type, 4) == 0 && std::memcmp(id + 4, waveTail, sizeof(waveTail)) == 0;
}

PcmExtent wave64Extent(const PcmExtentInput& input) {
    if (input.headerBytes < 40 || std::memcmp(input.header, riffGuid, sizeof(riffGuid)) ||
        !waveTag(input.header + 24, "wave")) return {};
    const bool outerMismatch = AV_RL64(input.header + 16) != input.fileBytes;
    bool haveFormat = false;
    bool haveData = false;
    bool haveFact = false;
    bool knownLayout = true;
    Bytes fact = 0;
    PcmExtent sound{};
    Bytes pos = 40;
    for (unsigned i = 0; pos < input.fileBytes && i < maxChunks; ++i) {
        std::array<std::uint8_t, 24> chunk{};
        if (chunk.size() > input.fileBytes - pos || !input.read(pos, chunk.data(), chunk.size())) return {};
        const Bytes total = AV_RL64(chunk.data() + 16);
        if (total < chunk.size() || total > INT64_MAX) return {};
        const Bytes size = total - chunk.size();
        const Bytes payload = pos + chunk.size();
        const Bytes remaining = input.fileBytes - payload;
        if (waveTag(chunk.data(), "data")) {
            if (!haveFormat || haveData) return {};
            haveData = true;
            sound = audioExtent(payload, size, remaining, input.alignment);
            if (size > remaining) return knownLayout ? sound : declarationOnly(fact);
        } else if (waveTag(chunk.data(), "fmt ")) {
            if (haveFormat || size > remaining || !matchesFormat(input, payload, size)) return {};
            haveFormat = true;
        } else if (waveTag(chunk.data(), "fact")) {
            std::array<std::uint8_t, 8> count{};
            if (haveFact || size != count.size() || !input.read(payload, count.data(), count.size())) return {};
            haveFact = true;
            fact = AV_RL64(count.data());
            if (fact > INT64_MAX) return {};
        } else if (std::memcmp(chunk.data(), summaryGuid, sizeof(summaryGuid)) != 0) {
            // Keep looking for a real fact. FFmpeg may estimate stream duration
            // from the entire file including trailing metadata when fact is absent.
            knownLayout = false;
        } else if (size < 4) {
            return {};
        }
        // Only bytes in the declared data payload are sound. Wave64 places
        // subsequent chunks on an eight-byte boundary outside that payload.
        const Bytes padding = (8 - (total & 7)) & 7;
        if (size > remaining || padding > remaining - size) return {};
        pos = payload + size + padding;
    }
    if (pos != input.fileBytes || !sound.frames) return {};
    if (!knownLayout) return declarationOnly(fact);
    sound.inconsistent |= outerMismatch || (haveFact && fact != 0 && fact != sound.frames);
    return sound;
}
}

PcmExtent inspectWideWavePcmExtent(const PcmExtentInput& input) {
    if (input.codec != AV_CODEC_ID_PCM_S16LE || (input.channels != 1 && input.channels != 2) ||
        !input.rate || input.alignment != 2 * input.channels || !input.demuxer || !input.header) return {};
    if (std::strcmp(input.demuxer, "wav") == 0) return rf64Extent(input);
    if (std::strcmp(input.demuxer, "w64") == 0) return wave64Extent(input);
    return {};
}
}
