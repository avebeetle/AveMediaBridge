#include "PhysicalPcmExtent.hpp"
#include "G711PcmExtent.hpp"
#include "../Input/DemuxByteSource.hpp"
#include "../Input/StableInputContract.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace AveMediaBridge::Probe {

TotalPresentationEvidence PcmExtent::evidence(int rate) const noexcept {
    return {frames, PresentationTotalTrust::SampleExact, PresentationTotalSource::PhysicalPcmExtent,
            PresentationSampleDomain::NativeStreamSamples, rate, true, false,
            PresentationTotalValidation::SelfContainedMetadata};
}

bool PcmExtentInput::read(std::uint64_t offset, std::uint8_t* data, std::size_t size) const {
    if (offset > fileBytes || size > fileBytes - offset || size > UINT32_MAX) return false;
    if (offset <= headerBytes && size <= headerBytes - offset) {
        std::memcpy(data, header + static_cast<std::size_t>(offset), size);
        return true;
    }
    std::uint32_t actual = 0;
    if (Input::readSource(source, offset, data, static_cast<std::uint32_t>(size), actual) != AMBI_OK ||
        actual != size) throw std::runtime_error("could not read PCM container structure");
    return true;
}

PcmExtent inspectPhysicalPcmExtent(const AVFormatContext* format, const AVStream* stream,
                                  const std::function<bool()>& continueImport) {
    if (!format || !format->iformat || !format->iformat->name || !stream || !stream->codecpar ||
        stream->index < 0 || static_cast<unsigned>(stream->index) >= format->nb_streams ||
        format->streams[stream->index] != stream) return {};
    const std::string_view name(format->iformat->name);
    const auto& codec = *stream->codecpar;
    const int channels = codec.ch_layout.nb_channels;
    const bool g711 = (name == "wav" || name == "au") &&
        (codec.codec_id == AV_CODEC_ID_PCM_ALAW || codec.codec_id == AV_CODEC_ID_PCM_MULAW) &&
        channels > 0 && codec.block_align == channels;
    const bool native16 = (name == "wav" || name == "w64" || name == "aiff" || name == "caf") &&
        (codec.codec_id == AV_CODEC_ID_PCM_S16LE || codec.codec_id == AV_CODEC_ID_PCM_S16BE) &&
        (channels == 1 || channels == 2) && codec.block_align == 2 * channels;
    if (codec.sample_rate <= 0 || (!g711 && !native16)) return {};
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const auto* other = format->streams[i];
        if (other == stream) continue;
        if (!other || !other->codecpar || other->codecpar->codec_type != AVMEDIA_TYPE_VIDEO ||
            !(other->disposition & AV_DISPOSITION_ATTACHED_PIC)) return {};
    }
    Input::DemuxByteSource reader(format->pb);
    if (!reader.valid()) return {};
    const auto source = reader.source("PCM container extent");
    const auto& pinned = *source.stableSource();
    std::array<std::uint8_t, 256> header{};
    const auto size = static_cast<std::uint32_t>((std::min<std::uint64_t>)(header.size(), pinned.byteSize));
    std::uint32_t actual = 0;
    if (Input::readSource(pinned, 0, header.data(), size, actual) != AMBI_OK || actual != size)
        throw std::runtime_error("could not read PCM container header");
    const PcmExtentInput input{header.data(), size, pinned.byteSize, codec.codec_id,
        codec.codec_tag,
        static_cast<unsigned>(codec.ch_layout.nb_channels), static_cast<unsigned>(codec.sample_rate),
        static_cast<unsigned>(codec.block_align), format->iformat->name, pinned};
    PcmExtent extent;
    if (g711)
        extent = inspectG711PcmExtent(input, continueImport);
    else if (name == "aiff" || name == "caf")
        extent = inspectBigEndianPcmExtent(input, continueImport);
    else
        extent = inspectWideWavePcmExtent(input);
    // For PCM profiles without end padding, compare the declared length at EOF.
    // COMM/fact alone cannot discard complete decoded frames in those profiles.
    const bool nativeAiff = name == "aiff" && (extent.preserveWholeFrames || extent.deferLoadingExtent);
    const bool nativeRf64 = name == "wav" && size >= 12 && !std::memcmp(header.data(), "RF64", 4) &&
        !std::memcmp(header.data() + 8, "WAVE", 4);
    const bool nativeWave = codec.codec_id == AV_CODEC_ID_PCM_S16LE && (nativeRf64 || name == "w64");
    extent.preserveWholeFrames = extent.preserveWholeFrames || extent.frames != 0 || nativeWave;
    // AIFF's demuxer takes nb_frames directly from COMM. Its duration may
    // instead come from a generic estimate when the declaration is absent.
    if (nativeAiff && stream->nb_frames > 0)
        extent.declaredFrames = static_cast<std::uint64_t>(stream->nb_frames);
    extent.impossibleDeclaration = !extent.frames && extent.declaredFrames > pinned.byteSize / input.alignment;
    if (!reader.restore()) throw std::runtime_error("could not restore input after PCM container inspection");
    return extent;
}

} // namespace AveMediaBridge::Probe
