#include "AveMediaBridge/AveMediaBridgeApi.hpp"
#include "AveMediaBridge/AveMediaBridgeReaderApi.h"
#include "AveMediaBridge/AveMediaBridgeMediaFactsApi.h"
#include "ReaderImportHandle.hpp"
#include "../Input/DemuxSession.hpp"
#include "../Input/ObservedTransportInput.hpp"
#include "../Probe/MpegTsAacPartialShape.hpp"
#include "../Probe/MpegTsPrivateAac.hpp"
#include "../Import/MpegTsAacFrames.h"
#include "../Import/MpegTsAacPrefix.hpp"
#include "../Input/StableInputContract.hpp"
#include "../Probe/RiffPcmExtent.hpp"
#include "../Probe/PhysicalPcmExtent.hpp"
#include "../Probe/AviPcmIntegrity.hpp"

#include "AveMediaBridge/AveMediaBridge.hpp"
#include "../Diagnostics/FullScaleClipDiagnostics.hpp"
#include "../Core/MediaBridgeError.hpp"
#include "../Decode/AudioDecodeHelpers.hpp"
#include "../Decode/AudioPresentationSlice.hpp"
#include "../Decode/DvdAc3Integrity.hpp"
#include "../Decode/PcmFormat.hpp"
#include "../Ffmpeg/FfmpegDeleters.hpp"
#include "../Ffmpeg/FfmpegStreamSelection.hpp"
#include "../Probe/AdtsAacSequentialPresentation.hpp"
#include "../Probe/Ac3Eac3SequentialPresentation.hpp"
#include "../Probe/FrameCountPolicy.hpp"
#include "../Probe/FlvMp3Packets.hpp"
#include "../Probe/MediaProbeService.hpp"
#include "../Probe/Mp4Mp3SampleEditTablePresentation.hpp"
#include "../Probe/Mp4AudioSampleTable.hpp"
#include "../Decode/MovPcmEditReader.hpp"
#include "../Probe/Mp3HeaderPresentation.hpp"
#include "../Probe/OggOpusSequentialPresentation.hpp"
#include "../Probe/PacketScan.hpp"
#include "../Probe/PresentationBudgetPolicy.hpp"
#include "../Probe/VorbisLinkPolicy.hpp"
#include "../Utils/JsonUtils.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "ImportPcmWriter.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace PcmOutput = AveMediaBridge::PcmOutput;
namespace ClipDiag = AveMediaBridge::Diagnostics;
namespace Decode = AveMediaBridge::Decode;
namespace Ffmpeg = AveMediaBridge::Ffmpeg;
namespace Probe = AveMediaBridge::Probe;
namespace Vorbis = AveMediaBridge::Vorbis;
namespace Input = AveMediaBridge::Input;
namespace Import = AveMediaBridge::Import;
using AveMediaBridge::ffErrorString;
using AveMediaBridge::Utils::jsonString;

constexpr const wchar_t* kVersionString = L"AveMediaBridge 0.1.0 API v1";
constexpr std::int64_t kImportProgressFrameInterval = 16 * 1024;
constexpr std::uint32_t kDraftWaveformFramesPerBin = 128;
constexpr std::uint32_t kDraftWaveformMaxBinsPerChunk = 64;
constexpr std::int64_t kPresentationBudgetScanProbeSizeBytes = 4 * 1024 * 1024;
constexpr std::int64_t kPresentationBudgetScanAnalyzeDurationUs = 3 * AV_TIME_BASE;
constexpr const wchar_t* kFullScaleClipDiagEnvVar = L"AVEMEDIABRIDGE_FULL_SCALE_CLIP_DIAG";
constexpr const char* kFullScaleClipDiagLogPrefix = "[AVEMEDIABRIDGE_FULL_SCALE_CLIP_DIAG]";
constexpr const char* kFullScaleClipResultLogPrefix = "[AVEMEDIABRIDGE_FULL_SCALE_CLIP_RESULT]";
thread_local std::wstring g_lastError;

struct StreamingImportResult {
    bool ok = false;
    std::string error;
    AveMediaBridge::SourceMediaInfo source;
    AveMediaBridge::MediaProbeDetails probe;
    AveMediaBridge::SelectedAudioStreamInfo selectedAudio;
    AveMediaBridge::DecodeReport decode;
    bool decoderSkippedFrame = false;
    const char* incompleteAudioReason = nullptr;
    bool preserveWholePcmFrames = false;
    AveMediaBridge::AudioStats stats;
    int sampleRate = 0;
    int channels = 0;
    std::int64_t framesWritten = 0;
    std::int64_t interleavedFloatSamplesWritten = 0;
    std::int64_t bytesWritten = 0;
    std::int64_t expectedBytes = 0;
    std::int64_t preflightEstimatedFrames = 0;
    std::int64_t preflightEstimatedBytes = 0;
    std::string preflightEstimateKind = "unknown";
    bool diskPreflightChecked = false;
    bool diskPreflightEstimateKnown = false;
    std::uintmax_t diskPreflightAvailableBytes = 0;
    bool canceled = false;
    Probe::TotalPresentationEvidence totalPresentationEvidence;
    bool presentationBudgetKnown = false;
    std::uint64_t presentationBudgetFrames = 0;
    std::uint64_t indexedPhysicalFrames = 0;
    Probe::MovPcmEdit pcmEdit;
    Probe::PresentationTotalSource presentationBudgetSource =
        Probe::PresentationTotalSource::None;
    std::string presentationBudgetReason = "not_evaluated";
    bool presentationBudgetPacketScanExecuted = false;
    Probe::Mp4Mp3SampleTableHandoffResult mp4Mp3SampleTableHandoff;
    Probe::Mp4Mp3SampleEditTablePresentationResult mp4Mp3SampleTablePresentation;
    bool mp4Mp3SampleTableHandoffAttempted = false;
    bool mp4Mp3SampleTableAuthorityReused = false;
    bool mp4Mp3SampleTableDirectProbeAttempted = false;
    bool genericMp4Mp3FullScanEntered = false;
    bool mp4Mp3PossibleDoublePass = false;
    Probe::OggOpusSequentialHandoffResult oggOpusSequentialHandoff;
    bool oggOpusSequentialHandoffAttempted = false;
    bool oggOpusSequentialAuthorityReused = false;
    bool genericOggOpusFullScanEntered = false;
    bool duplicatePresentationScanEntered = false;
    Probe::AdtsAacSequentialHandoffResult adtsAacSequentialHandoff;
    bool adtsAacSequentialHandoffAttempted = false;
    bool adtsAacSequentialAuthorityReused = false;
    bool genericAdtsAacFullScanEntered = false;
    bool adtsAacPossibleDoublePass = false;
    Probe::DolbySequentialHandoffResult dolbySequentialHandoff;
    bool dolbySequentialHandoffAttempted = false;
    bool dolbySequentialAuthorityReused = false;
    bool genericDolbyFullPacketScanEntered = false;
    bool dolbyDuplicatePresentationScanEntered = false;
    bool dolbyPossibleDoublePass = false;
    std::uint64_t physicalInputFrames = 0;
    std::uint64_t acceptedInputFrames = 0;
    std::uint64_t rejectedInputFrames = 0;
    std::uint64_t producedOutputFrames = 0;
    std::uint64_t flushOutputFrames = 0;
};

struct StreamingStatsAccumulator {
    long double sumSquares = 0.0L;
    std::int64_t sampleCount = 0;
    float minSample = std::numeric_limits<float>::infinity();
    float maxSample = -std::numeric_limits<float>::infinity();
    float peakAbs = 0.0f;

    void addSamples(const float* samples, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            const float sample = samples[i];
            sumSquares += static_cast<long double>(sample) * static_cast<long double>(sample);
            if (sample < minSample) {
                minSample = sample;
            }
            if (sample > maxSample) {
                maxSample = sample;
            }

            const float absSample = std::fabs(sample);
            if (absSample > peakAbs) {
                peakAbs = absSample;
            }
            ++sampleCount;
        }
    }

    AveMediaBridge::AudioStats finish() const {
        AveMediaBridge::AudioStats result;
        if (sampleCount <= 0) {
            return result;
        }

        result.rms = static_cast<double>(std::sqrt(sumSquares / static_cast<long double>(sampleCount)));
        result.peakAbs = peakAbs;
        result.minSample = minSample;
        result.maxSample = maxSample;
        result.clippingRisk = peakAbs > 1.0f;
        return result;
    }
};

struct StreamingSwrState {
    SwrContext* ctx = nullptr;
    AVChannelLayout layout{};
    AVSampleFormat inputFormat = AV_SAMPLE_FMT_NONE;
    int sampleRate = 0;
    int channels = 0;
    bool initialized = false;
    std::vector<float> outputBuffer;
};

struct DraftWaveformState {
    std::uint64_t nextFrame = 0;
    std::uint64_t pendingChunkFirstFrame = 0;
    std::uint32_t currentBinFrames = 0;
    float currentMin = 0.0f;
    float currentMax = 0.0f;
    double currentSumSquares = 0.0;
    double currentSumAbs = 0.0;
    bool currentBinHasSamples = false;
    std::vector<float> pendingMinMaxPairs;
    std::vector<double> pendingSumSquaresPerBin;
    std::vector<double> pendingSumAbsPerBin;
    std::vector<std::uint64_t> pendingFrameCountPerBin;
};

struct StreamingImportCallbacks {
    AveMediaBridgeProgressCallback onProgress = nullptr;
    AveMediaBridgeCancelCallback shouldCancel = nullptr;
    AveMediaBridgeWaveformChunkCallback onWaveformChunk = nullptr;
    void* userData = nullptr;
    std::int64_t lastProgressFrames = -1;
    bool progressEmitted = false;
    DraftWaveformState waveform;
    std::uint64_t sourceFileBytes = 0;
    std::int64_t lastSourcePacketOffset = -1;

    void observeSelectedPacket(std::int64_t position) {
        // Parsed frames can share a block or lack a new packet position (VOB).
        if (!sourceFileBytes || position < 0) return;
        if (position < lastSourcePacketOffset || static_cast<std::uint64_t>(position) >= sourceFileBytes) {
            sourceFileBytes = 0;
            lastSourcePacketOffset = -1;
            return;
        }
        lastSourcePacketOffset = position;
    }
};

struct FullScaleClipDiagnostic {
    bool enabled = false;
    std::string path;
    std::string codecName;
    std::string decoderName;
    std::string inputSampleFormatName;
    std::string outputSampleFormatName = "flt";
    ClipDiag::FullScaleSampleStats preSwr;
    ClipDiag::FullScaleSampleStats postSwr;
};

bool fullScaleClipDiagEnabledFromEnvironment() {
    wchar_t value[32] = {};
    const DWORD copied = GetEnvironmentVariableW(
        kFullScaleClipDiagEnvVar,
        value,
        static_cast<DWORD>(sizeof(value) / sizeof(value[0])));
    if (copied == 0) {
        return false;
    }
    if (copied == 1 && value[0] == L'0') {
        return false;
    }
    if ((value[0] == L'f' || value[0] == L'F') &&
        (value[1] == L'a' || value[1] == L'A')) {
        return false;
    }
    return true;
}

std::string fullScaleBoolText(bool value) {
    return value ? "yes" : "no";
}

std::string fullScaleDoubleText(double value) {
    if (!std::isfinite(value)) {
        return "nan";
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(9) << value;
    return out.str();
}

std::string fullScalePercentText(std::uint64_t count, std::uint64_t sampleCount) {
    std::ostringstream out;
    const double percent = sampleCount > 0
        ? (static_cast<double>(count) * 100.0) / static_cast<double>(sampleCount)
        : 0.0;
    out << std::fixed << std::setprecision(9) << percent;
    return out.str();
}

std::string fullScalePlanarText(const ClipDiag::FullScaleSampleStats& stats) {
    if (stats.planarMixed) {
        return "mixed";
    }
    return stats.planar ? "yes" : "no";
}

std::uint64_t exactOneCount(const ClipDiag::FullScaleSampleStats& stats) {
    return stats.exactPositiveOneCount + stats.exactNegativeOneCount;
}

bool hasOversAboveOne(const ClipDiag::FullScaleSampleStats& stats) {
    return stats.abovePositiveOneCount > 0 || stats.belowNegativeOneCount > 0;
}

void logFullScaleStageStats(
    const FullScaleClipDiagnostic& diagnostic,
    const char* stage,
    const ClipDiag::FullScaleSampleStats& stats) {
    std::ostringstream out;
    out << kFullScaleClipDiagLogPrefix
        << " path=\"" << diagnostic.path << "\""
        << " codecName=" << diagnostic.codecName
        << " decoderName=" << diagnostic.decoderName
        << " inputSampleFormat=" << diagnostic.inputSampleFormatName
        << " outputSampleFormat=" << diagnostic.outputSampleFormatName
        << " stage=" << stage
        << " sampleFormatName=" << stats.sampleFormatName
        << " planar=" << fullScalePlanarText(stats)
        << " channels=" << stats.channels
        << " frames=" << stats.frames
        << " sampleCount=" << stats.sampleCount
        << " finiteCount=" << stats.finiteCount
        << " nonFiniteCount=" << stats.nonFiniteCount
        << " min=" << fullScaleDoubleText(stats.finiteCount > 0 ? stats.minValue : std::numeric_limits<double>::quiet_NaN())
        << " max=" << fullScaleDoubleText(stats.finiteCount > 0 ? stats.maxValue : std::numeric_limits<double>::quiet_NaN())
        << " maxAbs=" << fullScaleDoubleText(stats.maxAbs)
        << " exactPositiveOne=" << stats.exactPositiveOneCount
        << " exactNegativeOne=" << stats.exactNegativeOneCount
        << " abovePositiveOne=" << stats.abovePositiveOneCount
        << " belowNegativeOne=" << stats.belowNegativeOneCount
        << " nearPositiveOne=" << stats.nearPositiveOneCount
        << " nearNegativeOne=" << stats.nearNegativeOneCount
        << " percentExactPositiveOne=" << fullScalePercentText(stats.exactPositiveOneCount, stats.sampleCount)
        << " percentExactNegativeOne=" << fullScalePercentText(stats.exactNegativeOneCount, stats.sampleCount);
    if (!stats.supported) {
        out << " unsupported=yes unsupportedReason=\"" << stats.unsupportedReason << "\"";
    }
    std::cout << out.str() << "\n";
}

void logFullScaleClipResult(const FullScaleClipDiagnostic& diagnostic) {
    const std::uint64_t preExact = exactOneCount(diagnostic.preSwr);
    const std::uint64_t postExact = exactOneCount(diagnostic.postSwr);
    const bool swrIntroducedExactOne = diagnostic.preSwr.supported && preExact == 0 && postExact > 0;
    const char* exactOneFirstAppearsAt =
        preExact > 0 ? "pre_swr" :
        postExact > 0 ? "post_swr" :
        "not_found";
    const char* likelyCause =
        !diagnostic.preSwr.supported ? "unsupported" :
        preExact > 0 ? "source_or_decoder_full_scale" :
        postExact > 0 ? "swr_float_conversion" :
        "no_full_scale";

    std::cout << kFullScaleClipResultLogPrefix
              << " path=\"" << diagnostic.path << "\""
              << " exactOneFirstAppearsAt=" << exactOneFirstAppearsAt
              << " swrIntroducedExactOne=" << fullScaleBoolText(swrIntroducedExactOne)
              << " rawHadOversAboveOne=" << fullScaleBoolText(hasOversAboveOne(diagnostic.preSwr))
              << " outputHadOversAboveOne=" << fullScaleBoolText(hasOversAboveOne(diagnostic.postSwr))
              << " likelyCause=" << likelyCause
              << "\n";
}

void logFullScaleClipDiagnostic(const FullScaleClipDiagnostic& diagnostic) {
    if (!diagnostic.enabled) {
        return;
    }
    logFullScaleStageStats(diagnostic, "pre_swr", diagnostic.preSwr);
    logFullScaleStageStats(diagnostic, "post_swr", diagnostic.postSwr);
    logFullScaleClipResult(diagnostic);
}

void analyzePreSwrFrame(
    FullScaleClipDiagnostic* diagnostic,
    const AVFrame* frame,
    const AVCodecContext* decoder) {
    if (!diagnostic || !diagnostic->enabled) {
        return;
    }
    const int fallbackChannels = decoder ? decoder->ch_layout.nb_channels : 0;
    ClipDiag::FullScaleSampleStats frameStats;
    ClipDiag::analyzeFrameSamples(frame, fallbackChannels, frameStats);
    if (diagnostic->inputSampleFormatName.empty()) {
        diagnostic->inputSampleFormatName = frameStats.sampleFormatName;
    }
    ClipDiag::mergeSampleStats(diagnostic->preSwr, frameStats);
}

void analyzePostSwrSamples(
    FullScaleClipDiagnostic* diagnostic,
    const float* samples,
    int frames,
    int channels) {
    if (!diagnostic || !diagnostic->enabled) {
        return;
    }
    ClipDiag::FullScaleSampleStats chunkStats;
    ClipDiag::analyzeInterleavedFloatSamples(samples, frames, channels, chunkStats);
    ClipDiag::mergeSampleStats(diagnostic->postSwr, chunkStats);
}

std::string wideToUtf8(const wchar_t* value) {
    if (!value || value[0] == L'\0') {
        return {};
    }

    const int required = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) {
        return {};
    }

    std::string text(static_cast<std::size_t>(required - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1, text.data(), required, nullptr, nullptr);
    return text;
}

std::wstring utf8ToWide(const std::string& value) {
    if (value.empty()) {
        return {};
    }

    int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1, nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (required <= 0) {
        codePage = CP_ACP;
        flags = 0;
        required = MultiByteToWideChar(codePage, flags, value.c_str(), -1, nullptr, 0);
    }
    if (required <= 1) {
        return {};
    }

    std::wstring text(static_cast<std::size_t>(required - 1), L'\0');
    MultiByteToWideChar(codePage, flags, value.c_str(), -1, text.data(), required);
    return text;
}

void clearLastError() {
    g_lastError.clear();
}

void setLastErrorText(const wchar_t* text) {
    g_lastError = text ? text : L"";
}

void setLastErrorText(const std::wstring& text) {
    g_lastError = text;
}

void setLastErrorText(const std::string& text) {
    g_lastError = utf8ToWide(text);
    if (g_lastError.empty() && !text.empty()) {
        g_lastError = L"unrepresentable error text";
    }
}

int copyWideText(const std::wstring& text, wchar_t* outBuffer, int outBufferChars) {
    if (!outBuffer || outBufferChars <= 0) {
        return 1;
    }

    const std::size_t capacity = static_cast<std::size_t>(outBufferChars);
    const std::size_t charsToCopy = (std::min)(text.size(), capacity - 1);
    std::copy_n(text.c_str(), charsToCopy, outBuffer);
    outBuffer[charsToCopy] = L'\0';

    return text.size() + 1 <= capacity ? 0 : 2;
}

void addStreamingWarning(StreamingImportResult& result, const std::string& warning) {
    ++result.decode.warningsCount;
    if (result.decode.warnings.size() < 16) {
        result.decode.warnings.push_back(warning);
    }
}

void fillStreamingSourceInfo(StreamingImportResult& result, const AVFormatContext* formatContext, const std::string& path) {
    result.source.inputPath = path;
    if (!formatContext) {
        return;
    }

    result.source.streamCount = static_cast<int>(formatContext->nb_streams);
    if (formatContext->duration != AV_NOPTS_VALUE && formatContext->duration > 0) {
        result.source.durationSeconds = static_cast<double>(formatContext->duration) / static_cast<double>(AV_TIME_BASE);
    }

    if (formatContext->iformat) {
        result.source.formatName = formatContext->iformat->name ? formatContext->iformat->name : "";
        result.source.formatLongName = formatContext->iformat->long_name ? formatContext->iformat->long_name : "";
    }
}

void fillStreamingProbeDetails(StreamingImportResult& result, const AVFormatContext* formatContext) {
    if (!formatContext) {
        return;
    }

    result.probe.streamInfoFound = true;
    result.probe.streams.reserve(formatContext->nb_streams);
    for (unsigned int i = 0; i < formatContext->nb_streams; ++i) {
        const AVStream* stream = formatContext->streams[i];
        if (stream && stream->codecpar && stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            ++result.probe.audioStreamCount;
        }
        result.probe.streams.push_back(Probe::makeStreamSummary(static_cast<int>(i), stream));
    }
}

void fillStreamingSelectedAudioInfo(
    StreamingImportResult& result,
    const AVStream* stream,
    const AVCodec* decoder,
    const AVCodecContext* decoderContext) {
    if (!stream || !stream->codecpar) {
        return;
    }

    const AVCodecParameters* codecpar = stream->codecpar;
    result.selectedAudio.index = static_cast<int>(stream->index);
    result.selectedAudio.codecName = avcodec_get_name(codecpar->codec_id);
    result.selectedAudio.codecId = static_cast<int>(codecpar->codec_id);
    result.selectedAudio.decoderName = decoder && decoder->name ? decoder->name : "";
    result.selectedAudio.sampleRate = decoderContext ? decoderContext->sample_rate : codecpar->sample_rate;
    result.selectedAudio.channels = decoderContext ? decoderContext->ch_layout.nb_channels : codecpar->ch_layout.nb_channels;
    result.selectedAudio.bitRate = codecpar->bit_rate;
    result.selectedAudio.timeBase = Probe::rationalToString(stream->time_base);
}

bool estimateDecodedBytesForPreflight(
    const AVFormatContext* formatContext,
    const AVStream* audioStream,
    const Input::MediaInputSource& source,
    std::int64_t& estimatedFrames,
    std::int64_t& estimatedBytes,
    std::string& estimateKind) {
    return Probe::estimateDecodedBytesForPreflight(
        formatContext,
        audioStream,
        source,
        estimatedFrames,
        estimatedBytes,
        estimateKind);
}

void resolveStreamingPresentationBudget(
    StreamingImportResult& result,
    const Input::MediaInputSource& source,
    const std::filesystem::path& sessionDir,
    const AVFormatContext* formatContext,
    const AVStream* audioStream,
    const Input::SelectedAudioBinding* expected,
    const std::function<bool()>& canceled) {
    const auto& path = source.displayLabel();
    if ((!source.isStable() && path.empty()) || !audioStream || !audioStream->codecpar) {
        return;
    }

    const AVCodecParameters* codecpar = audioStream->codecpar;
    const int sampleRate = codecpar->sample_rate;
    result.totalPresentationEvidence =
        Probe::makeStreamTotalPresentationEvidence(formatContext, audioStream);
    if (Probe::matchesRiffPcmExtent(formatContext, audioStream, result.totalPresentationEvidence))
        result.totalPresentationEvidence.validation = Probe::PresentationTotalValidation::SelfContainedMetadata;
    auto index = Probe::probeMp4AudioSampleTable(source, formatContext, audioStream, canceled);
    if (index.frames > 0) {
        const Probe::TotalPresentationEvidence exact{
            index.frames, Probe::PresentationTotalTrust::SampleExact, index.source,
            Probe::PresentationSampleDomain::NativeStreamSamples, sampleRate, true, false,
            Probe::PresentationTotalValidation::SelfContainedMetadata};
        result.totalPresentationEvidence =
            Probe::reconcileTotalPresentationEvidence(exact, result.totalPresentationEvidence);
        if (!result.totalPresentationEvidence.conflict) {
            result.indexedPhysicalFrames = index.physicalFrames;
            result.pcmEdit = std::move(index.pcmEdit);
        }
    }
    const bool strongerExactAuthority =
        result.totalPresentationEvidence.trust ==
            Probe::PresentationTotalTrust::SampleExact;
    const bool standaloneMp3 = Probe::shouldProbeMp3HeaderPresentation(
        formatContext, audioStream, false);
    if (!source.isStable() && Probe::shouldProbeMp3HeaderPresentation(
            formatContext, audioStream, strongerExactAuthority)) {
        const Probe::Mp3HeaderPresentationResult header =
            Probe::probeMp3HeaderPresentation(path);
        if (Probe::mp3HeaderPresentationMatchesStream(header, audioStream)) {
            result.totalPresentationEvidence =
                Probe::reconcileTotalPresentationEvidence(
                    Probe::makeMp3HeaderTotalPresentationEvidence(header),
            result.totalPresentationEvidence);
        }
    }
    const bool standaloneOggOpus =
        formatContext && formatContext->iformat && formatContext->iformat->name &&
        std::string(formatContext->iformat->name) == "ogg" &&
        codecpar->codec_id == AV_CODEC_ID_OPUS;
    if (!source.isStable() && standaloneOggOpus &&
        result.totalPresentationEvidence.trust !=
            Probe::PresentationTotalTrust::SampleExact) {
        result.oggOpusSequentialHandoffAttempted = true;
        result.oggOpusSequentialHandoff =
            Probe::readOggOpusSequentialPresentationHandoff(
                sessionDir / L"probe.json",
                path,
                formatContext,
                audioStream,
                result.totalPresentationEvidence);
        if (result.oggOpusSequentialHandoff.accepted()) {
            result.totalPresentationEvidence =
                Probe::reconcileTotalPresentationEvidence(
                    result.oggOpusSequentialHandoff.evidence,
                    result.totalPresentationEvidence);
            result.oggOpusSequentialAuthorityReused =
                !result.totalPresentationEvidence.conflict;
        }
    }
    const bool standaloneAdtsAac =
        formatContext && formatContext->iformat && formatContext->iformat->name &&
        std::string(formatContext->iformat->name) == "aac" &&
        codecpar->codec_id == AV_CODEC_ID_AAC;
    if (!source.isStable() && standaloneAdtsAac &&
        result.totalPresentationEvidence.trust !=
            Probe::PresentationTotalTrust::SampleExact) {
        result.adtsAacSequentialHandoffAttempted = true;
        result.adtsAacSequentialHandoff =
            Probe::readAdtsAacSequentialPresentationHandoff(
                sessionDir / L"probe.json",
                path,
                formatContext,
                audioStream,
                result.totalPresentationEvidence);
        if (result.adtsAacSequentialHandoff.accepted()) {
            result.totalPresentationEvidence =
                Probe::reconcileTotalPresentationEvidence(
                    result.adtsAacSequentialHandoff.evidence,
                    result.totalPresentationEvidence);
            result.adtsAacSequentialAuthorityReused =
                !result.totalPresentationEvidence.conflict;
        }
    }
    const bool standaloneRawDolby =
        formatContext && formatContext->iformat && formatContext->iformat->name &&
        ((std::string(formatContext->iformat->name) == "ac3" &&
          codecpar->codec_id == AV_CODEC_ID_AC3) ||
         (std::string(formatContext->iformat->name) == "eac3" &&
          codecpar->codec_id == AV_CODEC_ID_EAC3));
    if (!source.isStable() && standaloneRawDolby &&
        result.totalPresentationEvidence.trust !=
            Probe::PresentationTotalTrust::SampleExact) {
        result.dolbySequentialHandoffAttempted = true;
        result.dolbySequentialHandoff =
            Probe::readDolbySequentialPresentationHandoff(
                sessionDir / L"probe.json",
                path,
                formatContext,
                audioStream,
                result.totalPresentationEvidence);
        if (result.dolbySequentialHandoff.accepted()) {
            result.totalPresentationEvidence =
                Probe::reconcileTotalPresentationEvidence(
                    result.dolbySequentialHandoff.evidence,
                    result.totalPresentationEvidence);
            result.dolbySequentialAuthorityReused =
                !result.totalPresentationEvidence.conflict;
        }
    }
    const bool mp4Mp3 =
        formatContext && formatContext->iformat && formatContext->iformat->name &&
        std::string(formatContext->iformat->name).find("mov") != std::string::npos &&
        codecpar->codec_id == AV_CODEC_ID_MP3;
    if (!source.isStable() && mp4Mp3 &&
        result.totalPresentationEvidence.trust !=
            Probe::PresentationTotalTrust::SampleExact) {
        const std::filesystem::path probeDocument = sessionDir / L"probe.json";
        std::error_code existsError;
        const bool probeDocumentExists =
            std::filesystem::is_regular_file(probeDocument, existsError) &&
            !existsError;
        if (probeDocumentExists) {
            result.mp4Mp3SampleTableHandoffAttempted = true;
            result.mp4Mp3SampleTableHandoff =
                Probe::readMp4Mp3SampleTablePresentationHandoff(
                    probeDocument,
                    path,
                    formatContext,
                    audioStream,
                    result.totalPresentationEvidence);
            result.mp4Mp3SampleTablePresentation =
                result.mp4Mp3SampleTableHandoff.presentation;
            if (result.mp4Mp3SampleTableHandoff.accepted()) {
                result.totalPresentationEvidence =
                    Probe::reconcileTotalPresentationEvidence(
                        result.mp4Mp3SampleTableHandoff.evidence,
                        result.totalPresentationEvidence);
                result.mp4Mp3SampleTableAuthorityReused =
                    !result.totalPresentationEvidence.conflict;
            }
        } else {
            const Probe::Mp4Mp3SampleTableEligibility eligibility =
                Probe::evaluateMp4Mp3SampleTableEligibility(
                    path, formatContext, audioStream, false);
            if (eligibility.eligible) {
                result.mp4Mp3SampleTableDirectProbeAttempted = true;
                result.mp4Mp3SampleTablePresentation =
                    Probe::probeMp4Mp3SampleEditTablePresentation(
                        path, eligibility);
                if (Probe::mp4Mp3SampleTableMatchesStream(
                        result.mp4Mp3SampleTablePresentation,
                        audioStream)) {
                    result.totalPresentationEvidence =
                        Probe::reconcileTotalPresentationEvidence(
                            Probe::makeMp4Mp3SampleTableTotalPresentationEvidence(
                                result.mp4Mp3SampleTablePresentation),
                            result.totalPresentationEvidence);
                    result.mp4Mp3SampleTableAuthorityReused =
                        !result.totalPresentationEvidence.conflict &&
                        result.totalPresentationEvidence.source ==
                            Probe::PresentationTotalSource::
                                Mp4Mp3SampleEditTablePresentation;
                }
            }
        }
    }
    if (result.totalPresentationEvidence.trust == Probe::PresentationTotalTrust::Unknown) {
        return;
    }

    Probe::StreamingPresentationBudgetInput budgetInput;
    budgetInput.streamTotal = result.totalPresentationEvidence;
    if (result.totalPresentationEvidence.validation ==
        Probe::PresentationTotalValidation::SelfContainedMetadata) {
        const Probe::StreamingPresentationBudgetDecision budget =
            Probe::resolveStreamingPresentationBudget(budgetInput);
        result.presentationBudgetReason = budget.rejectionReason;
        if (budget.accepted) {
            result.presentationBudgetKnown = true;
            result.presentationBudgetFrames = budget.frames;
            result.presentationBudgetSource = budget.source;
        }
        return;
    }

    const Probe::PacketScanOptions scanOptions{
        kPresentationBudgetScanProbeSizeBytes,
        kPresentationBudgetScanAnalyzeDurationUs
    };
    const int audioStreamIndex = static_cast<int>(audioStream->index);
    result.presentationBudgetPacketScanExecuted = true;
    result.genericMp4Mp3FullScanEntered = mp4Mp3;
    result.mp4Mp3PossibleDoublePass = mp4Mp3 &&
        (result.mp4Mp3SampleTableAuthorityReused ||
         result.mp4Mp3SampleTableDirectProbeAttempted);
    result.genericOggOpusFullScanEntered = standaloneOggOpus;
    result.genericAdtsAacFullScanEntered = standaloneAdtsAac;
    result.adtsAacPossibleDoublePass =
        standaloneAdtsAac &&
        result.adtsAacSequentialHandoff.presentation.bytesReturned > 0;
    result.duplicatePresentationScanEntered =
        (standaloneOggOpus && result.oggOpusSequentialAuthorityReused) ||
        (standaloneAdtsAac && result.adtsAacSequentialAuthorityReused);
    result.genericDolbyFullPacketScanEntered = standaloneRawDolby;
    result.dolbyPossibleDoublePass =
        standaloneRawDolby &&
        result.dolbySequentialHandoff.presentation.bytesReturned > 0;
    result.dolbyDuplicatePresentationScanEntered =
        standaloneRawDolby && result.dolbySequentialAuthorityReused;
    // Resolve both presentation evidence components in one pre-decode pass
    // without changing the existing budget acceptance rules.
    const Probe::AudioPresentationEvidenceScan evidence =
        source.isStable() ? Probe::scanAudioPresentationEvidence(source, *expected, scanOptions) :
        Probe::scanAudioPresentationEvidence(
            path,
            audioStreamIndex,
            sampleRate,
            codecpar->codec_id,
            scanOptions);
    const Probe::PacketFrameCountScan& packetScan = evidence.packetTiming;
    const Probe::GaplessSkipSampleScan& gaplessScan = evidence.gapless;

    const Probe::ExactPacketPresentationEvidence exactPacketEvidence =
        Probe::makeExactPacketPresentationEvidence(evidence, standaloneMp3);
    const Probe::ExactPacketPresentationBudget exactPacketBudget =
        Probe::resolveExactPacketPresentationBudget(exactPacketEvidence);

    if (exactPacketBudget.accepted) {
        budgetInput.exactPacketTotal.frames =
            static_cast<std::uint64_t>(exactPacketBudget.presentationFrames);
        budgetInput.exactPacketTotal.trust = Probe::PresentationTotalTrust::SampleExact;
        budgetInput.exactPacketTotal.source =
            Probe::PresentationTotalSource::ExactPacketPresentation;
        budgetInput.exactPacketTotal.domain =
            Probe::PresentationSampleDomain::NativeStreamSamples;
        budgetInput.exactPacketTotal.sampleRate = sampleRate;
        budgetInput.exactPacketTotal.exactRescale = true;
    }
    budgetInput.scanReachedEof =
        packetScan.reachedEof && gaplessScan.reachedEof;
    budgetInput.scanReadError =
        packetScan.readError || gaplessScan.readError ||
        !packetScan.warning.empty() || !gaplessScan.warning.empty();
    budgetInput.packetDurationsComplete =
        packetScan.audioPacketCount > 0 &&
        packetScan.packetsWithDuration == packetScan.audioPacketCount;
    budgetInput.packetDurationArithmeticValid =
        packetScan.packetDurationArithmeticValid;
    budgetInput.packetDurationSumFrames = packetScan.packetDurationSumFrames;
    budgetInput.initialSkipFrames = gaplessScan.skipSamplesStart;
    budgetInput.terminalDiscardFrames = gaplessScan.skipSamplesEnd;

    const Probe::StreamingPresentationBudgetDecision budget =
        Probe::resolveStreamingPresentationBudget(budgetInput);
    result.presentationBudgetReason = budget.rejectionReason;
    if (budget.accepted) {
        result.presentationBudgetKnown = true;
        result.presentationBudgetFrames = budget.frames;
        result.presentationBudgetSource = budget.source;
    }
}

std::uint64_t nonNegativeToUint64(std::int64_t value) {
    return value > 0 ? static_cast<std::uint64_t>(value) : 0;
}

double progressRatio01(const StreamingImportResult& result) {
    if (result.preflightEstimatedFrames > 0) {
        const double ratio =
            static_cast<double>(result.framesWritten) /
            static_cast<double>(result.preflightEstimatedFrames);
        return (std::min)(1.0, (std::max)(0.0, ratio));
    }
    if (result.preflightEstimatedBytes > 0) {
        const double ratio =
            static_cast<double>(result.bytesWritten) /
            static_cast<double>(result.preflightEstimatedBytes);
        return (std::min)(1.0, (std::max)(0.0, ratio));
    }
    return -1.0;
}

float sanitizeWaveformSample(float sample) {
    return std::isfinite(sample) ? sample : 0.0f;
}

float downmixFrameToMono(const float* frameSamples, int channels) {
    double sum = 0.0;
    for (int channel = 0; channel < channels; ++channel) {
        sum += static_cast<double>(sanitizeWaveformSample(frameSamples[channel]));
    }
    return static_cast<float>(sum / static_cast<double>(channels));
}

bool emitPendingDraftWaveformChunk(
    StreamingImportCallbacks* callbacks,
    int sampleRate,
    int channels,
    std::string& error) {
    if (!callbacks || !callbacks->onWaveformChunk || callbacks->waveform.pendingMinMaxPairs.empty()) {
        return true;
    }

    const std::size_t pairCount = callbacks->waveform.pendingMinMaxPairs.size() / 2;
    if (pairCount == 0 || pairCount > (std::numeric_limits<std::uint32_t>::max)()) {
        error = "draft waveform bin count overflow";
        return false;
    }
    if (callbacks->waveform.pendingSumSquaresPerBin.size() != pairCount ||
        callbacks->waveform.pendingSumAbsPerBin.size() != pairCount ||
        callbacks->waveform.pendingFrameCountPerBin.size() != pairCount) {
        error = "draft waveform energy bin count mismatch";
        return false;
    }

    AveMediaBridgeWaveformChunk chunk{};
    chunk.structSize = sizeof(chunk);
    chunk.firstFrame = callbacks->waveform.pendingChunkFirstFrame;
    chunk.framesPerBin = kDraftWaveformFramesPerBin;
    chunk.binCount = static_cast<std::uint32_t>(pairCount);
    chunk.valuesPerBin = 2;
    chunk.sampleRate = sampleRate;
    chunk.channels = channels;
    chunk.minMaxPairs = callbacks->waveform.pendingMinMaxPairs.data();
    chunk.flags = AVEMEDIABRIDGE_WAVEFORM_CHUNK_FLAG_LONG_FORM_ENERGY;
    chunk.sumSquaresPerBin = callbacks->waveform.pendingSumSquaresPerBin.data();
    chunk.sumAbsPerBin = callbacks->waveform.pendingSumAbsPerBin.data();
    chunk.frameCountPerBin = callbacks->waveform.pendingFrameCountPerBin.data();

    try {
        callbacks->onWaveformChunk(&chunk, callbacks->userData);
    } catch (...) {
        error = "waveform chunk callback threw an exception";
        return false;
    }

    callbacks->waveform.pendingMinMaxPairs.clear();
    callbacks->waveform.pendingSumSquaresPerBin.clear();
    callbacks->waveform.pendingSumAbsPerBin.clear();
    callbacks->waveform.pendingFrameCountPerBin.clear();
    return true;
}

void finishCurrentDraftWaveformBin(DraftWaveformState& waveform) {
    if (!waveform.currentBinHasSamples) {
        return;
    }

    if (waveform.pendingMinMaxPairs.empty()) {
        waveform.pendingChunkFirstFrame =
            waveform.nextFrame - static_cast<std::uint64_t>(waveform.currentBinFrames);
    }
    waveform.pendingMinMaxPairs.push_back(waveform.currentMin);
    waveform.pendingMinMaxPairs.push_back(waveform.currentMax);
    waveform.pendingSumSquaresPerBin.push_back(waveform.currentSumSquares);
    waveform.pendingSumAbsPerBin.push_back(waveform.currentSumAbs);
    waveform.pendingFrameCountPerBin.push_back(waveform.currentBinFrames);
    waveform.currentBinFrames = 0;
    waveform.currentMin = 0.0f;
    waveform.currentMax = 0.0f;
    waveform.currentSumSquares = 0.0;
    waveform.currentSumAbs = 0.0;
    waveform.currentBinHasSamples = false;
}

bool emitDraftWaveformSamples(
    StreamingImportCallbacks* callbacks,
    const float* interleavedSamples,
    int frameCount,
    int channels,
    int sampleRate,
    std::uint64_t firstFrame,
    std::string& error) {
    if (!callbacks || !callbacks->onWaveformChunk || frameCount <= 0) {
        return true;
    }
    if (!interleavedSamples || channels <= 0 || sampleRate <= 0) {
        error = "draft waveform callback received invalid audio shape";
        return false;
    }
    if (callbacks->waveform.nextFrame != firstFrame) {
        error = "draft waveform frame counter mismatch";
        return false;
    }

    DraftWaveformState& waveform = callbacks->waveform;
    for (int frame = 0; frame < frameCount; ++frame) {
        const float mono = downmixFrameToMono(
            interleavedSamples + static_cast<std::size_t>(frame) * static_cast<std::size_t>(channels),
            channels);

        if (!waveform.currentBinHasSamples) {
            waveform.currentMin = mono;
            waveform.currentMax = mono;
            waveform.currentBinHasSamples = true;
        } else {
            waveform.currentMin = (std::min)(waveform.currentMin, mono);
            waveform.currentMax = (std::max)(waveform.currentMax, mono);
        }

        const double monoDouble = static_cast<double>(mono);
        waveform.currentSumSquares += monoDouble * monoDouble;
        waveform.currentSumAbs += std::abs(monoDouble);
        ++waveform.currentBinFrames;
        ++waveform.nextFrame;
        if (waveform.currentBinFrames == kDraftWaveformFramesPerBin) {
            finishCurrentDraftWaveformBin(waveform);
            if (waveform.pendingMinMaxPairs.size() / 2 >= kDraftWaveformMaxBinsPerChunk &&
                !emitPendingDraftWaveformChunk(callbacks, sampleRate, channels, error)) {
                return false;
            }
        }
    }

    return true;
}

bool flushDraftWaveform(
    StreamingImportCallbacks* callbacks,
    const StreamingImportResult& result,
    std::string& error) {
    if (!callbacks || !callbacks->onWaveformChunk) {
        return true;
    }

    finishCurrentDraftWaveformBin(callbacks->waveform);
    return emitPendingDraftWaveformChunk(callbacks, result.sampleRate, result.channels, error);
}

bool emitImportProgress(
    StreamingImportCallbacks* callbacks,
    const StreamingImportResult& result,
    bool forceFinal,
    std::string& error) {
    if (!callbacks || !callbacks->onProgress) {
        return true;
    }
    if (!forceFinal &&
        callbacks->lastProgressFrames >= 0 &&
        result.framesWritten - callbacks->lastProgressFrames < kImportProgressFrameInterval) {
        return true;
    }
    if (callbacks->lastProgressFrames > result.framesWritten) {
        return true;
    }
    AveMediaBridgeImportProgress progress{};
    progress.structSize = sizeof(progress);
    progress.framesWritten = nonNegativeToUint64(result.framesWritten);
    progress.bytesWritten = nonNegativeToUint64(result.bytesWritten);
    progress.estimatedTotalFrames = nonNegativeToUint64(result.preflightEstimatedFrames);
    progress.estimatedTotalBytes = nonNegativeToUint64(result.preflightEstimatedBytes);
    progress.availableEndSec =
        result.sampleRate > 0
            ? static_cast<double>(result.framesWritten) / static_cast<double>(result.sampleRate)
            : 0.0;
    progress.progress01 =
        forceFinal && (result.preflightEstimatedFrames > 0 || result.preflightEstimatedBytes > 0)
            ? 1.0
            : progressRatio01(result);
    progress.sampleRate = result.sampleRate;
    progress.channels = result.channels;
    progress.flags = forceFinal ? 1u : 0u;
    if (callbacks->lastSourcePacketOffset >= 0) {
        progress.sourcePacketOffset = static_cast<std::uint64_t>(callbacks->lastSourcePacketOffset);
        progress.sourceFileBytes = callbacks->sourceFileBytes;
    }

    try {
        callbacks->onProgress(&progress, callbacks->userData);
    } catch (...) {
        error = "progress callback threw an exception";
        return false;
    }

    callbacks->lastProgressFrames = result.framesWritten;
    callbacks->progressEmitted = true;
    return true;
}

bool pollImportCancel(
    StreamingImportCallbacks* callbacks,
    StreamingImportResult& result) {
    if (!callbacks || !callbacks->shouldCancel) {
        return true;
    }

    int cancel = 0;
    try {
        cancel = callbacks->shouldCancel(callbacks->userData);
    } catch (...) {
        result.error = "cancel callback threw an exception";
        return false;
    }

    if (cancel != 0) {
        result.canceled = true;
        result.error = "streaming session import canceled";
        return false;
    }
    return true;
}

bool checkDiskPreflight(
    const std::filesystem::path& sessionDir,
    StreamingImportResult& result,
    std::string& error) {
    result.diskPreflightChecked = true;
    if (result.preflightEstimateKind == Probe::kSelectedTrackDurationTagEstimate ||
        result.preflightEstimateKind == Probe::kMatroskaAacMovieDurationEstimate) {
        // These durations can guide progress but cannot establish required disk space.
        return true;
    }
    if (result.preflightEstimatedBytes <= 0) {
        addStreamingWarning(result, "disk preflight decoded byte estimate unknown; continuing without size gate");
        return true;
    }

    std::error_code fsError;
    const std::filesystem::space_info space = std::filesystem::space(sessionDir, fsError);
    if (fsError) {
        addStreamingWarning(result, "disk preflight free-space check failed: " + fsError.message());
        return true;
    }

    result.diskPreflightAvailableBytes = space.available;
    constexpr std::uintmax_t kDiskPreflightHeadroomBytes = 1024 * 1024;
    const std::uintmax_t requiredBytes =
        static_cast<std::uintmax_t>(result.preflightEstimatedBytes) + kDiskPreflightHeadroomBytes;
    if (space.available < requiredBytes) {
        std::ostringstream out;
        out << "not enough free disk space for session import: estimated "
            << result.preflightEstimatedBytes
            << " decoded bytes, available "
            << space.available
            << " bytes";
        error = out.str();
        return false;
    }
    return true;
}

int ensureStreamingSwr(
    StreamingSwrState& swr,
    const AVFrame* frame,
    const AVCodecContext* decoder,
    StreamingImportResult& result) {
    if (swr.initialized) {
        return 0;
    }

    const auto inputFormat = static_cast<AVSampleFormat>(frame->format);
    if (inputFormat == AV_SAMPLE_FMT_NONE) {
        result.error = "decoded frame has unknown sample format";
        return AVERROR(EINVAL);
    }

    const int sampleRate = frame->sample_rate > 0 ? frame->sample_rate : decoder->sample_rate;
    if (sampleRate <= 0) {
        result.error = "decoded frame has invalid sample rate";
        return AVERROR(EINVAL);
    }

    AVChannelLayout inputLayout{};
    int ret = AveMediaBridge::Decode::copyDecodedFrameLayout(&inputLayout, frame, decoder);
    if (ret < 0) {
        result.error = "unable to determine decoded channel layout: " + ffErrorString(ret);
        return ret;
    }

    ret = av_channel_layout_copy(&swr.layout, &inputLayout);
    if (ret < 0) {
        av_channel_layout_uninit(&inputLayout);
        result.error = "unable to copy output channel layout: " + ffErrorString(ret);
        return ret;
    }

    swr.sampleRate = sampleRate;
    swr.channels = swr.layout.nb_channels;
    swr.inputFormat = inputFormat;

    ret = swr_alloc_set_opts2(
        &swr.ctx,
        &swr.layout,
        AV_SAMPLE_FMT_FLT,
        swr.sampleRate,
        &inputLayout,
        inputFormat,
        sampleRate,
        0,
        nullptr);
    av_channel_layout_uninit(&inputLayout);

    if (ret < 0) {
        result.error = "swr_alloc_set_opts2 failed: " + ffErrorString(ret);
        return ret;
    }

    ret = swr_init(swr.ctx);
    if (ret < 0) {
        result.error = "swr_init failed: " + ffErrorString(ret);
        return ret;
    }

    swr.initialized = true;
    result.decode.swrInitialized = true;
    result.decode.outputSampleRate = swr.sampleRate;
    result.decode.outputChannels = swr.channels;
    result.sampleRate = swr.sampleRate;
    result.channels = swr.channels;

    result.selectedAudio.decoderSampleFormat = AveMediaBridge::Decode::sampleFormatName(inputFormat);
    return 0;
}

bool addWrittenFrames(StreamingImportResult& result, int frameCount, std::string& error) {
    if (frameCount <= 0) {
        return true;
    }
    if (result.channels <= 0) {
        error = "streaming import output channel count is invalid";
        return false;
    }

    const auto frames = static_cast<std::int64_t>(frameCount);
    if (result.framesWritten > (std::numeric_limits<std::int64_t>::max)() - frames) {
        error = "streaming import frame count overflow";
        return false;
    }

    const auto samples = frames * static_cast<std::int64_t>(result.channels);
    if (result.interleavedFloatSamplesWritten > (std::numeric_limits<std::int64_t>::max)() - samples) {
        error = "streaming import sample count overflow";
        return false;
    }

    const auto bytes = samples * static_cast<std::int64_t>(sizeof(float));
    if (result.bytesWritten > (std::numeric_limits<std::int64_t>::max)() - bytes) {
        error = "streaming import byte count overflow";
        return false;
    }

    result.framesWritten += frames;
    result.interleavedFloatSamplesWritten += samples;
    result.bytesWritten += bytes;
    result.decode.outputSamplesPerChannel += frames;
    result.decode.outputInterleavedFloatSamples += samples;
    return true;
}

bool addUnsignedFrames(
    std::uint64_t& destination,
    std::uint64_t frames,
    const char* counterName,
    std::string& error) {
    if (destination > (std::numeric_limits<std::uint64_t>::max)() - frames) {
        error = std::string("streaming import ") + counterName + " overflow";
        return false;
    }
    destination += frames;
    return true;
}

int writeStreamingPcm(const float* pcm, int frames, PcmOutput::Writer& output,
                      StreamingStatsAccumulator& stats, StreamingImportResult& result,
                      StreamingImportCallbacks* callbacks, FullScaleClipDiagnostic* diagnostic) {
    const std::size_t writtenSamples =
        static_cast<std::size_t>(frames) * static_cast<std::size_t>(result.channels);
    analyzePostSwrSamples(diagnostic, pcm, frames, result.channels);
    const std::size_t writtenBytes = writtenSamples * sizeof(float);
    output.write(reinterpret_cast<const char*>(pcm), static_cast<std::streamsize>(writtenBytes));
    output.flush();
    if (!output) {
        result.error = "failed to write original_f32.bin";
        return AVERROR(EIO);
    }

    stats.addSamples(pcm, writtenSamples);
    const std::uint64_t firstOutputFrame = nonNegativeToUint64(result.framesWritten);
    if (!addWrittenFrames(result, frames, result.error)) {
        return AVERROR(EOVERFLOW);
    }
    if (!emitDraftWaveformSamples(
            callbacks,
            pcm,
            frames,
            result.channels,
            result.sampleRate,
            firstOutputFrame,
            result.error)) {
        return AVERROR_EXIT;
    }
    if (!emitImportProgress(callbacks, result, false, result.error)) {
        return AVERROR_EXIT;
    }
    if (!pollImportCancel(callbacks, result)) {
        return AVERROR_EXIT;
    }
    return 0;
}

int writeConvertedStreamingSamples(
    StreamingSwrState& swr,
    const AVFrame* frame,
    const AVCodecContext* decoder,
    PcmOutput::Writer& output,
    StreamingStatsAccumulator& stats,
    StreamingImportResult& result,
    StreamingImportCallbacks* callbacks,
    FullScaleClipDiagnostic* diagnostic) {
    if (result.presentationBudgetSource == Probe::PresentationTotalSource::Mp4AlacSampleTablePresentation ||
        result.presentationBudgetSource == Probe::PresentationTotalSource::MovPcmSampleTablePresentation) {
        // Both indexed inputs present consecutive native samples from PTS zero.
        // Checking each actual frame also catches two offsetting packet errors
        // whose final decoded sample count would appear correct.
        const auto decoded = result.physicalInputFrames;
        if (frame->pts < 0 || static_cast<std::uint64_t>(frame->pts) != decoded ||
            frame->nb_samples <= 0 || decoded > result.indexedPhysicalFrames ||
            static_cast<std::uint64_t>(frame->nb_samples) > result.indexedPhysicalFrames - decoded) {
            result.error = "Audio index and decoded audio disagree at sample " + std::to_string(decoded) + ".";
            return AVERROR_INVALIDDATA;
        }
    }
    int ret = ensureStreamingSwr(swr, frame, decoder, result);
    if (ret < 0) {
        return ret;
    }
    if (diagnostic && diagnostic->enabled && diagnostic->inputSampleFormatName.empty()) {
        diagnostic->inputSampleFormatName = ClipDiag::sampleFormatName(swr.inputFormat);
    }
    analyzePreSwrFrame(diagnostic, frame, decoder);

    Decode::DecodedAudioPresentationInput presentationInput;
    presentationInput.frameNbSamples = frame->nb_samples;
    presentationInput.inputSampleRate = swr.sampleRate;
    // The physical PCM count is an expectation. These containers have no codec
    // end trim; keep every complete decoded frame even on a length disagreement.
    if (result.presentationBudgetKnown && !result.preserveWholePcmFrames) {
        const std::uint64_t remainingFrames = Probe::remainingPresentationInputFrames(
            result.presentationBudgetFrames,
            result.acceptedInputFrames);
        presentationInput.remainingPresentationFramesKnown = true;
        presentationInput.remainingPresentationFrames = remainingFrames;
        const bool terminalBudgetFrame =
            remainingFrames < static_cast<std::uint64_t>((std::max)(0, frame->nb_samples));
        if (terminalBudgetFrame) {
            presentationInput.frameDurationKnown = frame->duration > 0;
            presentationInput.frameDuration = frame->duration;
            presentationInput.frameDurationTimeBase =
                Decode::resolveDecodedFrameDurationTimeBase(frame, decoder);
        }
    }
    const Decode::DecodedAudioPresentationPlan presentationPlan =
        Decode::resolvePresentedInputSamples(presentationInput);
    const int inputSamples = presentationPlan.acceptedInputSamples;
    std::string countError;
    if (!addUnsignedFrames(
            result.physicalInputFrames,
            static_cast<std::uint64_t>(presentationPlan.physicalInputSamples),
            "physical input frame count",
            countError) ||
        !addUnsignedFrames(
            result.rejectedInputFrames,
            static_cast<std::uint64_t>(presentationPlan.trimmedTailSamples),
            "rejected input frame count",
            countError)) {
        result.error = countError;
        return AVERROR(EOVERFLOW);
    }
    if (inputSamples <= 0) {
        return 0;
    }

    const int outCapacity = swr_get_out_samples(swr.ctx, inputSamples);
    if (outCapacity < 0) {
        result.error = "swr_get_out_samples failed: " + ffErrorString(outCapacity);
        return outCapacity;
    }
    if (outCapacity == 0) {
        return 0;
    }

    const std::size_t sampleCapacity =
        static_cast<std::size_t>(outCapacity) * static_cast<std::size_t>(swr.channels);
    if (swr.outputBuffer.size() < sampleCapacity) {
        swr.outputBuffer.resize(sampleCapacity);
    }

    uint8_t* outData[] = { reinterpret_cast<uint8_t*>(swr.outputBuffer.data()) };
    const uint8_t* const* inData = const_cast<const uint8_t* const*>(frame->extended_data);

    // Trim codec padding before swresample so it never enters filter state,
    // committed PCM, waveform chunks, or final frame authority.
    ret = swr_convert(swr.ctx, outData, outCapacity, inData, inputSamples);
    if (ret < 0) {
        result.error = "swr_convert failed: " + ffErrorString(ret);
        return ret;
    }
    if (!addUnsignedFrames(
            result.acceptedInputFrames,
            static_cast<std::uint64_t>(inputSamples),
            "accepted input frame count",
            countError) ||
        !addUnsignedFrames(
            result.producedOutputFrames,
            static_cast<std::uint64_t>(ret),
            "produced output frame count",
            countError)) {
        result.error = countError;
        return AVERROR(EOVERFLOW);
    }
    if (ret == 0) {
        return 0;
    }

    return writeStreamingPcm(swr.outputBuffer.data(), ret, output, stats, result, callbacks, diagnostic);
}

int flushStreamingSwr(
    StreamingSwrState& swr,
    PcmOutput::Writer& output,
    StreamingStatsAccumulator& stats,
    StreamingImportResult& result,
    StreamingImportCallbacks* callbacks,
    FullScaleClipDiagnostic* diagnostic) {
    if (!swr.initialized) {
        return 0;
    }

    while (true) {
        const std::int64_t delay = swr_get_delay(swr.ctx, swr.sampleRate);
        if (delay <= 0) {
            break;
        }

        const int outCapacity =
            delay > static_cast<std::int64_t>((std::numeric_limits<int>::max)())
                ? (std::numeric_limits<int>::max)()
                : static_cast<int>(delay);
        const std::size_t sampleCapacity =
            static_cast<std::size_t>(outCapacity) * static_cast<std::size_t>(swr.channels);
        if (swr.outputBuffer.size() < sampleCapacity) {
            swr.outputBuffer.resize(sampleCapacity);
        }

        uint8_t* outData[] = { reinterpret_cast<uint8_t*>(swr.outputBuffer.data()) };
        const int ret = swr_convert(swr.ctx, outData, outCapacity, nullptr, 0);
        if (ret < 0) {
            result.error = "swr_convert flush failed: " + ffErrorString(ret);
            return ret;
        }
        if (ret == 0) {
            break;
        }

        std::string countError;
        if (!addUnsignedFrames(
                result.producedOutputFrames,
                static_cast<std::uint64_t>(ret),
                "produced output frame count",
                countError) ||
            !addUnsignedFrames(
                result.flushOutputFrames,
                static_cast<std::uint64_t>(ret),
                "flush output frame count",
                countError)) {
            result.error = countError;
            return AVERROR(EOVERFLOW);
        }
        const std::size_t writtenSamples =
            static_cast<std::size_t>(ret) * static_cast<std::size_t>(swr.channels);
        analyzePostSwrSamples(diagnostic, swr.outputBuffer.data(), ret, swr.channels);
        const std::size_t writtenBytes = writtenSamples * sizeof(float);
        output.write(reinterpret_cast<const char*>(swr.outputBuffer.data()), static_cast<std::streamsize>(writtenBytes));
        output.flush();
        if (!output) {
            result.error = "failed to write original_f32.bin";
            return AVERROR(EIO);
        }

        stats.addSamples(swr.outputBuffer.data(), writtenSamples);
        const std::uint64_t firstOutputFrame = nonNegativeToUint64(result.framesWritten);
        if (!addWrittenFrames(result, ret, countError)) {
            result.error = countError;
            return AVERROR(EOVERFLOW);
        }
        if (!emitDraftWaveformSamples(
                callbacks,
                swr.outputBuffer.data(),
                ret,
                swr.channels,
                swr.sampleRate,
                firstOutputFrame,
                result.error)) {
            return AVERROR_EXIT;
        }
        if (!emitImportProgress(callbacks, result, false, result.error)) {
            return AVERROR_EXIT;
        }
        if (!pollImportCancel(callbacks, result)) {
            return AVERROR_EXIT;
        }
    }

    return 0;
}

int receiveStreamingFrames(
    AVCodecContext* decoder,
    AVFrame* frame,
    StreamingSwrState& swr,
    PcmOutput::Writer& output,
    StreamingStatsAccumulator& stats,
    StreamingImportResult& result,
    StreamingImportCallbacks* callbacks,
    FullScaleClipDiagnostic* diagnostic) {
    while (true) {
        const int ret = avcodec_receive_frame(decoder, frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            return 0;
        }
        if (ret < 0) {
            if (Decode::rejectDamagedPacket(*decoder, ret, result.error)) return ret;
            result.decoderSkippedFrame = true;
            addStreamingWarning(result, "avcodec_receive_frame skipped error: " + ffErrorString(ret));
            return 0;
        }

        ++result.decode.decodedFrames;
        const int convertRet =
            writeConvertedStreamingSamples(swr, frame, decoder, output, stats, result, callbacks, diagnostic);
        av_frame_unref(frame);
        if (convertRet < 0) {
            return convertRet;
        }
    }
}

int sendStreamingPacketAndReceive(
    AVCodecContext* decoder,
    AVPacket* packet,
    AVFrame* frame,
    StreamingSwrState& swr,
    PcmOutput::Writer& output,
    StreamingStatsAccumulator& stats,
    StreamingImportResult& result,
    StreamingImportCallbacks* callbacks,
    FullScaleClipDiagnostic* diagnostic) {
    int ret = avcodec_send_packet(decoder, packet);
    if (ret == AVERROR(EAGAIN)) {
        ret = receiveStreamingFrames(decoder, frame, swr, output, stats, result, callbacks, diagnostic);
        if (ret < 0) {
            return ret;
        }
        ret = avcodec_send_packet(decoder, packet);
    }

    if (ret < 0) {
        if (Decode::rejectDamagedPacket(*decoder, ret, result.error)) return ret;
        ++result.decode.invalidPacketsSkipped;
        addStreamingWarning(result, "avcodec_send_packet skipped packet: " + ffErrorString(ret));
        return 0;
    }

    return receiveStreamingFrames(decoder, frame, swr, output, stats, result, callbacks, diagnostic);
}

struct VorbisImportSink {
    PcmOutput::Writer& output;
    StreamingStatsAccumulator& stats;
    StreamingImportResult& result;
    StreamingImportCallbacks* callbacks;
    FullScaleClipDiagnostic* diagnostic;

    static bool canceled(void* context) {
        auto& sink = *static_cast<VorbisImportSink*>(context);
        return !pollImportCancel(sink.callbacks, sink.result);
    }
    static int __cdecl emit(void* context, const float* pcm, int frames, int channels,
                            int rate, int, std::uint64_t) {
        auto& sink = *static_cast<VorbisImportSink*>(context);
        auto& r = sink.result;
        if (!pcm || frames <= 0 || channels != r.channels || rate != r.sampleRate ||
            r.framesWritten > r.preflightEstimatedFrames ||
            frames > r.preflightEstimatedFrames - r.framesWritten) {
            r.error = "Vorbis PCM exceeds its verified presentation";
            return 1;
        }
        ++r.decode.decodedFrames;
        r.physicalInputFrames += frames;
        r.acceptedInputFrames += frames;
        r.producedOutputFrames += frames;
        return writeStreamingPcm(pcm, frames, sink.output, sink.stats, r, sink.callbacks, sink.diagnostic) < 0;
    }
};

bool importVorbisLinks(AVIOContext* io, const Vorbis::Plan& plan, VorbisImportSink& sink) {
    auto& r = sink.result;
    r.decode.outputSampleRate = r.sampleRate = plan.rate;
    r.decode.outputChannels = r.channels = plan.channels;
    r.decode.swrInitialized = std::any_of(plan.parts.begin(), plan.parts.end(),
        [&](const Vorbis::Link& link) { return link.rate != plan.rate; });
    Input::DemuxByteSource input(io);
    std::uint64_t bytesRead = 0;
    const auto status = input.valid()
        ? Vorbis::decode(input.source({}), plan, &sink, &VorbisImportSink::emit, &VorbisImportSink::canceled, bytesRead)
        : Vorbis::Status::IoError;
    if (status != Vorbis::Status::Ok) {
        if (r.error.empty()) r.error = Probe::vorbisFailureText(status);
        return false;
    }
    r.decode.decoderOpened = true;
    if (r.framesWritten != plan.frames) {
        r.error = "Vorbis decode did not cover the verified presentation";
        return false;
    }
    return true;
}

StreamingImportResult runStreamingSessionImportToLiveFile(
    const Input::MediaInputSource& source,
    const std::filesystem::path& sessionDir,
    const std::filesystem::path& audioDataPath,
    StreamingImportCallbacks* callbacks,
    const Input::SelectedAudioBinding* expected = nullptr, const Vorbis::Plan* preparedVorbis = nullptr) {
    const auto& path = source.displayLabel();
    StreamingImportResult result;
    result.source.inputPath = path;

    AVFormatContext* formatContext = nullptr;
    std::unique_ptr<Input::DemuxSession> demux;
    std::unique_ptr<Input::ObservedTransportInput> observedTransport;
    AVCodecContext* decoderContext = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    StreamingSwrState swr;
    StreamingStatsAccumulator stats;
    FullScaleClipDiagnostic fullScaleDiagnostic;
    fullScaleDiagnostic.enabled = fullScaleClipDiagEnabledFromEnvironment();
    fullScaleDiagnostic.path = path;
    PcmOutput::Writer output;

    auto cleanup = [&]() {
        if (output.is_open()) {
            output.close();
        }
        if (packet) {
            Ffmpeg::freePacket(packet);
        }
        if (frame) {
            Ffmpeg::freeFrame(frame);
        }
        if (swr.ctx) {
            Ffmpeg::freeSwr(swr.ctx);
        }
        av_channel_layout_uninit(&swr.layout);
        if (decoderContext) {
            Ffmpeg::freeCodecContext(decoderContext);
        }
        observedTransport.reset();
        demux.reset();
        formatContext = nullptr;
    };
    Input::ScopeExit resourceGuard(cleanup);
    auto checkInput = [&]() {
        if (!source.isStable()) return;
        int error = demux ? demux->inputError() : 0;
        AMBI_Status status = AMBI_OK;
        try { status = source.stableSource()->checkCancel(source.stableSource()->user); }
        catch (...) { status = AMBI_IO_ERROR; }
        if (error == AVERROR_EXIT || status == AMBI_CANCELED)
            throw Input::ReaderInputError(Input::ReaderInputFailure::Canceled, "reader import canceled");
        if (error < 0 || status != AMBI_OK)
            throw Input::ReaderInputError(Input::ReaderInputFailure::InputFailed, "reader import input callback failed");
    };

    checkInput();
    Input::DemuxOpenOptions demuxOptions;
    demuxOptions.stableVorbis = preparedVorbis != nullptr;
    int ret = Input::DemuxSession::open(source, demuxOptions, demux);
    if (source.isStable() && ret == AVERROR_EXIT)
        throw Input::ReaderInputError(Input::ReaderInputFailure::Canceled, "reader open canceled");
    checkInput();
    if (ret < 0) {
        result.error = "avformat_open_input failed: " + ffErrorString(ret);
        cleanup();
        return result;
    }

    formatContext = demux->get();
    if (Input::ObservedTransportInput::attach(formatContext, observedTransport) < 0) {
        result.error = "Could not allocate the MPEG-TS input buffer.";
        return result;
    }
    ret = avformat_find_stream_info(formatContext, nullptr);
    checkInput();
    if (ret < 0) {
        result.error = "avformat_find_stream_info failed: " + ffErrorString(ret);
        cleanup();
        return result;
    }

    fillStreamingSourceInfo(result, formatContext, path);

    auto selection = Ffmpeg::selectBestAudioStreamStrict(formatContext);
    Probe::TotalPresentationEvidence privateAac;
    if (selection.streamIndex < 0 && observedTransport) {
        if (Probe::recoverTinyTransportAacShape(formatContext)) {
            selection = Ffmpeg::selectBestAudioStreamStrict(formatContext);
        } else if (!source.isStable()) {
            privateAac = Probe::discoverShortPrivateAac(formatContext);
            if (privateAac.frames) selection = Ffmpeg::selectBestAudioStreamStrict(formatContext);
        }
    }
    fillStreamingProbeDetails(result, formatContext);
    if (selection.streamIndex < 0) {
        result.error = "no audio stream found: " + ffErrorString(selection.bestStreamResult);
        cleanup();
        return result;
    }

    const int audioStreamIndex = selection.streamIndex;
    if (expected && !Input::matchesSelectedAudio(*expected, source, formatContext, audioStreamIndex))
        throw Input::ReaderInputError(Input::ReaderInputFailure::BindingMismatch, "prepared audio stream binding changed");
    const AVCodec* decoder = selection.decoder;
    AVStream* audioStream = formatContext->streams[audioStreamIndex];
    AVCodecParameters* codecpar = audioStream->codecpar;
    if (observedTransport && codecpar->codec_id != AV_CODEC_ID_AAC) observedTransport->disable();
    const bool dvdAc3 = Decode::dvdAc3Track(formatContext, audioStream);
    if (!decoder) {
        decoder = avcodec_find_decoder(codecpar->codec_id);
    }
    fillStreamingSelectedAudioInfo(result, audioStream, decoder, nullptr);
    Vorbis::Plan localPlan;
    const auto& linkPlan = preparedVorbis ? *preparedVorbis : localPlan;
    bool decodeVorbisLinks = false;
    const auto physical = Probe::inspectPhysicalPcmExtent(formatContext, audioStream, [&] {
        checkInput();
        return pollImportCancel(callbacks, result);
    });
    if (!result.error.empty()) return result;
    result.preserveWholePcmFrames = physical.preserveWholeFrames;
    if (physical.inconsistent) result.incompleteAudioReason = "pcm_extent_mismatch";
    if (physical.pcmDataStart) {
        if (!physical.frames) {
            result.error = "No complete audio frames remain in the sound data.";
            return result;
        }
        // Use the same pinned input, codec and writer as a normal import. A WAV
        // or AU demuxer may otherwise read metadata beyond the verified sound.
        result.pcmEdit.bytesPerFrame = static_cast<unsigned>(codecpar->block_align);
        result.pcmEdit.ranges.push_back({physical.pcmDataStart, physical.frames});
    }
    if (physical.frames) {
        const auto bytesPerFrame = codecpar->ch_layout.nb_channels * sizeof(float);
        if (physical.frames > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()) / bytesPerFrame) {
            result.error = "PCM output size exceeds the supported range";
            return result;
        }
        result.totalPresentationEvidence = physical.evidence(codecpar->sample_rate);
        result.diskPreflightEstimateKnown = true;
        result.preflightEstimatedFrames = static_cast<std::int64_t>(physical.frames);
        result.preflightEstimatedBytes = static_cast<std::int64_t>(physical.frames * bytesPerFrame);
        result.preflightEstimateKind = "exact";
        result.source.durationSeconds = static_cast<double>(physical.frames) / codecpar->sample_rate;
        result.presentationBudgetKnown = true;
        result.presentationBudgetFrames = physical.frames;
        result.presentationBudgetSource = result.totalPresentationEvidence.source;
        result.presentationBudgetReason = "verified_pcm_data_extent";
    } else if (privateAac.frames) {
        result.totalPresentationEvidence = privateAac;
        result.diskPreflightEstimateKnown = true;
        result.preflightEstimatedFrames = privateAac.frames;
        result.preflightEstimatedBytes = privateAac.frames * codecpar->ch_layout.nb_channels * sizeof(float);
        result.preflightEstimateKind = "exact";
        result.source.durationSeconds = static_cast<double>(privateAac.frames) / privateAac.sampleRate;
        result.presentationBudgetKnown = true;
        result.presentationBudgetFrames = privateAac.frames;
        result.presentationBudgetSource = privateAac.source;
        result.presentationBudgetReason = "verified_complete_private_aac_units";
    } else if (Probe::isStandaloneVorbis(formatContext, audioStream)) {
        const auto status = preparedVorbis
            ? (linkPlan.unsupportedChannels ? Vorbis::Status::UnsupportedChannels : Vorbis::Status::Ok)
            : Probe::probeVorbisLinks(formatContext->pb, localPlan);
        const auto native = Probe::makeStreamTotalPresentationEvidence(formatContext, audioStream);
        const bool ordinary = (status == Vorbis::Status::Ok || status == Vorbis::Status::UnsupportedChannels) &&
            Probe::nativeVorbisPresentation(linkPlan, audioStream, native);
        const bool singlePageMultichannel = Probe::nativeVorbisSinglePage(status, linkPlan, audioStream);
        if (!ordinary && !singlePageMultichannel && status != Vorbis::Status::Ok) {
            result.error = Probe::vorbisFailureText(status);
            return result;
        }
        decodeVorbisLinks = !ordinary && !singlePageMultichannel;
        result.totalPresentationEvidence = ordinary ? native : Probe::vorbisLinkEvidence(linkPlan);
        result.diskPreflightEstimateKnown = true;
        result.preflightEstimatedFrames = linkPlan.frames;
        result.preflightEstimatedBytes = linkPlan.frames * linkPlan.channels * sizeof(float);
        result.preflightEstimateKind = "exact";
        result.source.durationSeconds = static_cast<double>(linkPlan.frames) / linkPlan.rate;
        result.presentationBudgetKnown = true;
        result.presentationBudgetFrames = linkPlan.frames;
        result.presentationBudgetSource = result.totalPresentationEvidence.source;
        result.presentationBudgetReason = "verified_complete_vorbis_links";
    } else {
        result.diskPreflightEstimateKnown = !physical.impossibleDeclaration &&
            estimateDecodedBytesForPreflight(
                formatContext,
                audioStream,
                source,
                result.preflightEstimatedFrames,
                result.preflightEstimatedBytes,
                result.preflightEstimateKind);
        if (physical.preserveWholeFrames) {
            // The native PCM declaration is a cross-check at EOF. A scan
            // solely to draw a ruler would read the file twice.
            if (physical.declaredFrames) {
                result.presentationBudgetKnown = true;
                result.presentationBudgetFrames = physical.declaredFrames;
                result.presentationBudgetSource = Probe::PresentationTotalSource::PcmContainerDeclaration;
                result.presentationBudgetReason = "native_pcm_declaration_cross_check";
            }
        } else {
            resolveStreamingPresentationBudget(
                result, source, sessionDir, formatContext, audioStream, expected, [&]() {
                    if (pollImportCancel(callbacks, result)) return false;
                    if (!result.canceled)
                        throw Input::ReaderInputError(Input::ReaderInputFailure::InputFailed, result.error);
                    return true;
                });
        }
    }
    checkInput();

    std::string preflightError;
    if (!checkDiskPreflight(sessionDir, result, preflightError)) {
        result.error = preflightError;
        cleanup();
        return result;
    }

    output.open(audioDataPath);
    if (!output) {
        result.error = "failed to open original_f32.bin";
        cleanup();
        return result;
    }

    if (!pollImportCancel(callbacks, result)) {
        cleanup();
        return result;
    }

    if (decodeVorbisLinks) {
        VorbisImportSink sink{output, stats, result, callbacks, &fullScaleDiagnostic};
        if (!importVorbisLinks(formatContext->pb, linkPlan, sink)) return result;
    } else {
        if (!decoder) {
            result.error = "decoder not found for codec " + result.selectedAudio.codecName;
            cleanup();
            return result;
        }

        decoderContext = avcodec_alloc_context3(decoder);
        if (!decoderContext) {
            result.error = "avcodec_alloc_context3 failed";
            cleanup();
            return result;
        }

        ret = avcodec_parameters_to_context(decoderContext, codecpar);
        if (ret < 0) {
            result.error = "avcodec_parameters_to_context failed: " + ffErrorString(ret);
            cleanup();
            return result;
        }
        decoderContext->pkt_timebase = audioStream->time_base;

        if (decoderContext->ch_layout.nb_channels <= 0 && codecpar->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&decoderContext->ch_layout, &codecpar->ch_layout);
        }

        Decode::configureElementaryDecode(*formatContext, *decoderContext);
        ret = avcodec_open2(decoderContext, decoder, nullptr);
        if (ret < 0) {
            result.error = "avcodec_open2 failed: " + ffErrorString(ret);
            cleanup();
            return result;
        }
        result.decode.decoderOpened = true;
        fillStreamingSelectedAudioInfo(result, audioStream, decoder, decoderContext);
        if (fullScaleDiagnostic.enabled) {
            fullScaleDiagnostic.codecName = result.selectedAudio.codecName;
            fullScaleDiagnostic.decoderName = result.selectedAudio.decoderName;
        }

        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if (!packet || !frame) {
            result.error = "unable to allocate AVPacket/AVFrame";
            cleanup();
            return result;
        }

        Decode::MovPcmEditReader editReader(result.pcmEdit, audioStreamIndex);
        auto readPacket = [&]() {
            // CAF can report EIO for the last 1..stride-1 bytes. After all
            // structurally proven whole frames have been decoded, only that
            // known fragment is left. Other read errors still fail normally.
            if (physical.frames && physical.incompleteFrameEnd && result.physicalInputFrames == physical.frames)
                return AVERROR_EOF;
            return result.pcmEdit.ranges.empty() ? av_read_frame(formatContext, packet)
                                                 : editReader.read(formatContext->pb, packet);
        };
        Probe::OggOpusPageLoss opusPageLoss(formatContext, audioStream);
        Probe::AviPcmIntegrity aviPcm(formatContext, audioStream);
        const auto& container = result.source.formatName;
        const bool positionedAudio = (container == "matroska,webm" && codecpar->codec_id == AV_CODEC_ID_AAC) ||
            (container == "caf" && codecpar->codec_id == AV_CODEC_ID_ALAC) || dvdAc3 ||
            physical.preserveWholeFrames || physical.deferLoadingExtent ||
            (container == "avi" && std::strncmp(avcodec_get_name(codecpar->codec_id), "pcm_", 4) == 0);
        if (callbacks && callbacks->onProgress && positionedAudio && formatContext->pb &&
            (formatContext->pb->seekable & AVIO_SEEKABLE_NORMAL)) {
            // Query the size of the already-open source, never the transient I/O cursor.
            callbacks->sourceFileBytes = source.isStable() ? source.stableSource()->byteSize :
                nonNegativeToUint64(avio_size(formatContext->pb));
        }
        const bool flvMp3 = Probe::isFlvMp3(formatContext, audioStream);
        Probe::FlvMp3Packets flvPackets;
        const bool transportAac = observedTransport && codecpar->codec_id == AV_CODEC_ID_AAC &&
            audioStream->id >= 0 && audioStream->id < 8192;
        Import::MpegTsAacPrefix transportPrefix;
        if (transportAac && !transportPrefix.start()) {
            result.error = "Could not allocate the AAC prefix check.";
            return result;
        }
        const char* transportDamage = nullptr;
        constexpr auto damagedFlvMp3 = "Incomplete or damaged Layer III frame in the selected FLV audio track.";
        while ((ret = readPacket()) >= 0) {
            checkInput();
            if (!pollImportCancel(callbacks, result)) {
                av_packet_unref(packet);
                cleanup();
                return result;
            }

            if (transportAac) {
                transportDamage = observedTransport->reason(audioStream->id);
                if (transportDamage) {
                    av_packet_unref(packet);
                    break;
                }
            }
            ++result.decode.packetsRead;
            if (flvMp3) {
                flvPackets.observePosition(*packet);
                if (flvPackets.invalid()) {
                    result.error = damagedFlvMp3;
                    return result;
                }
            }
            if (packet->stream_index == audioStreamIndex) {
                ++result.decode.audioPackets;
                if (!aviPcm.preparePacket(*packet)) {
                    av_packet_unref(packet);
                    continue;
                }
                if (!opusPageLoss.observe(*packet)) {
                    result.error = "Could not verify the selected Ogg Opus audio pages.";
                    return result;
                }
                if (flvMp3 && !flvPackets.acceptFrame(*packet,
                        Probe::parseMpegFrameHeader(packet->data, (std::max)(packet->size, 0)))) {
                    if (flvPackets.invalid()) {
                        result.error = damagedFlvMp3;
                        return result;
                    }
                    av_packet_unref(packet);
                    continue;
                }
                if (dvdAc3 && !Decode::completeDvdAc3Packet(packet)) {
                    result.error = "Incomplete or damaged AC-3 frame in the selected DVD audio track.";
                    return result;
                }
                if (transportAac && packet->size > 0 &&
                    !transportPrefix.record(packet->data, static_cast<size_t>(packet->size))) {
                    result.error = "Could not verify the compressed AAC prefix.";
                    return result;
                }
                if (physical.incompleteFrameEnd && packet->pos >= 0 && packet->size > 0) {
                    const auto pos = static_cast<std::uint64_t>(packet->pos);
                    if (pos <= physical.incompleteFrameEnd &&
                        physical.incompleteFrameEnd - pos == static_cast<std::uint64_t>(packet->size)) {
                        const int aligned = packet->size - packet->size % codecpar->block_align;
                        if (aligned == 0) {
                            av_packet_unref(packet);
                            continue;
                        }
                        av_shrink_packet(packet, aligned);
                    }
                }
                if (callbacks) callbacks->observeSelectedPacket(packet->pos);
                const int decodeRet =
                    sendStreamingPacketAndReceive(
                        decoderContext,
                        packet,
                        frame,
                        swr,
                        output,
                        stats,
                        result,
                        callbacks,
                        &fullScaleDiagnostic);
                av_packet_unref(packet);
                if (decodeRet < 0) {
                    cleanup();
                    return result;
                }
            } else {
                av_packet_unref(packet);
            }
        }

        checkInput();
        if (!transportDamage && ret != AVERROR_EOF) {
            result.error = "Reading the media packet failed: " + ffErrorString(ret);
            cleanup();
            return result;
        }

        if (!opusPageLoss.finish()) {
            result.error = "Could not verify the final Ogg Opus audio pages.";
            return result;
        }
        if (const auto* reason = opusPageLoss.incompleteReason()) result.incompleteAudioReason = reason;
        if (aviPcm.incomplete()) result.incompleteAudioReason = "pcm_extent_mismatch";
        if (transportAac) {
            observedTransport->finish();
            transportDamage = observedTransport->reason(audioStream->id);
        }
        if (transportDamage) {
            // Continue the same decoder only after the physical recovery stream
            // has matched all units already accepted by the ordinary demuxer.
            if (!transportPrefix.beginReplay()) {
                result.error = "Could not finalize the compressed AAC prefix check.";
                return result;
            }
            bool prefixMatched = true;
            auto recoverFrame = [&](const uint8_t* bytes, size_t count) {
                if (transportPrefix.hasPrefix()) {
                    prefixMatched = transportPrefix.match(bytes, count);
                    if (!prefixMatched) result.error = "Recovered AAC prefix differs from the decoded audio.";
                    return prefixMatched;
                }
                if (count > 8191 || count < 7 || av_new_packet(packet, static_cast<int>(count)) < 0) {
                    result.error = "Could not allocate a complete AAC packet.";
                    return false;
                }
                std::memcpy(packet->data, bytes, count);
                packet->stream_index = audioStreamIndex;
                ++result.decode.audioPackets;
                ++result.decode.packetsRead;
                const auto status = sendStreamingPacketAndReceive(decoderContext, packet, frame, swr,
                    output, stats, result, callbacks, &fullScaleDiagnostic);
                av_packet_unref(packet);
                return status >= 0 && !result.decode.invalidPacketsSkipped && !result.decoderSkippedFrame;
            };
            auto isCanceled = [&]() { return !pollImportCancel(callbacks, result); };
            const auto status = Import::recoverMpegTsAacFrames(observedTransport->original(),
                audioStream->id, recoverFrame, isCanceled);
            if (status != Import::TsAacRecovery::Partial || !prefixMatched || transportPrefix.hasPrefix()) {
                if (result.error.empty() && !result.canceled)
                    result.error = "Could not establish complete AAC frames on the damaged MPEG-TS audio track.";
                return result;
            }
            result.incompleteAudioReason = transportDamage;
        }
        if (flvMp3) {
            const auto end = flvPackets.finish(formatContext, audioStream);
            if (end == Probe::FlvMp3End::Invalid) {
                result.error = damagedFlvMp3;
                return result;
            }
            if (end == Probe::FlvMp3End::Truncated)
                result.incompleteAudioReason = "truncated_flv_mp3_frame";
        }
        if (dvdAc3 && Decode::selectedDvdPesTruncated(formatContext->pb, audioStream->id)) {
            result.error = "The file ends inside the selected DVD audio packet.";
            return result;
        }
        if (!source.isStable() && !result.presentationBudgetKnown &&
            Probe::endsInsideSelectedMatroskaAacBlock(formatContext, audioStream)) {
            result.error = "The file ends inside a block of the selected Matroska AAC track.";
            return result;
        }
        ret = avcodec_send_packet(decoderContext, nullptr);
        if (ret < 0 && ret != AVERROR_EOF) {
            result.error = "decoder flush send failed: " + ffErrorString(ret);
            cleanup();
            return result;
        }

        ret = receiveStreamingFrames(decoderContext, frame, swr, output, stats, result, callbacks, &fullScaleDiagnostic);
        if (ret < 0) {
            cleanup();
            return result;
        }

        ret = flushStreamingSwr(swr, output, stats, result, callbacks, &fullScaleDiagnostic);
        if (ret < 0) {
            cleanup();
            return result;
        }
    }
    if (privateAac.frames && (result.physicalInputFrames != privateAac.frames ||
        nonNegativeToUint64(result.framesWritten) != privateAac.frames || result.rejectedInputFrames ||
        result.incompleteAudioReason || result.decoderSkippedFrame || result.decode.invalidPacketsSkipped)) {
        result.error = "Decoded audio differs from the verified private AAC track.";
        return result;
    }
    if (linkPlan.frames > 0 && result.framesWritten != linkPlan.frames) {
        result.error = "Vorbis decode did not cover the verified presentation";
        return result;
    }
    const bool physicalPcm = result.preserveWholePcmFrames && result.presentationBudgetKnown;
    if (result.preserveWholePcmFrames && result.sampleRate > 0)
        result.source.durationSeconds = static_cast<double>(result.framesWritten) / result.sampleRate;
    if (physicalPcm && nonNegativeToUint64(result.framesWritten) != result.presentationBudgetFrames)
        result.incompleteAudioReason = "pcm_extent_mismatch";
    if (result.presentationBudgetKnown && !physicalPcm &&
        (result.acceptedInputFrames > result.presentationBudgetFrames ||
         nonNegativeToUint64(result.framesWritten) > result.presentationBudgetFrames)) {
        result.error = "streaming presentation budget was exceeded";
        cleanup();
        return result;
    }

    // A stream duration, including an Ogg end granule with a nonzero origin,
    // may cap the decode without specifying how many PCM frames it must yield.
    const bool exactShortfall = result.presentationBudgetKnown && !physicalPcm &&
        (result.totalPresentationEvidence.validation == Probe::PresentationTotalValidation::SelfContainedMetadata ||
         result.presentationBudgetSource == Probe::PresentationTotalSource::ExactPacketPresentation) &&
        nonNegativeToUint64(result.framesWritten) < result.presentationBudgetFrames;
    if (exactShortfall || result.decode.invalidPacketsSkipped > 0 || result.decoderSkippedFrame) {
        if (pollImportCancel(callbacks, result)) {
            std::ostringstream message;
            message << "Incomplete audio import: ";
            if (result.presentationBudgetKnown) {
                message << "expected " << result.presentationBudgetFrames << ", ";
            }
            message << "decoded " << result.framesWritten << " samples per channel.";
            if (result.decode.invalidPacketsSkipped > 0 || result.decoderSkippedFrame) {
                message << " Part of the audio stream could not be decoded.";
            }
            result.error = message.str();
        }
        cleanup();
        return result;
    }

    // The presentation cap could otherwise hide unexpected audio beyond the edit.
    if (result.indexedPhysicalFrames != 0 &&
        result.physicalInputFrames != result.indexedPhysicalFrames) {
        if (pollImportCancel(callbacks, result)) {
            std::ostringstream message;
            message << "MP4 audio index and decoded audio disagree before end trimming: expected "
                    << result.indexedPhysicalFrames << ", decoded " << result.physicalInputFrames
                    << " samples per channel.";
            result.error = message.str();
        }
        cleanup();
        return result;
    }
    if (!flushDraftWaveform(callbacks, result, result.error)) {
        cleanup();
        return result;
    }
    if (!pollImportCancel(callbacks, result)) {
        cleanup();
        return result;
    }

    output.close();
    if (!output) {
        result.error = "failed to finalize original_f32.bin";
        cleanup();
        return result;
    }

    if (result.decode.decodedFrames <= 0 || result.framesWritten <= 0 || result.bytesWritten <= 0) {
        result.error = "no decoded audio samples were produced";
        cleanup();
        return result;
    }
    if (result.sampleRate <= 0 || result.channels <= 0) {
        result.error = "streaming import produced invalid audio shape";
        cleanup();
        return result;
    }

    const std::int64_t maxFramesForExpectedBytes =
        (std::numeric_limits<std::int64_t>::max)() /
        (static_cast<std::int64_t>(result.channels) * static_cast<std::int64_t>(sizeof(float)));
    if (result.framesWritten > maxFramesForExpectedBytes) {
        result.error = "streaming import expected byte count overflow";
        cleanup();
        return result;
    }

    result.expectedBytes =
        result.framesWritten *
        static_cast<std::int64_t>(result.channels) *
        static_cast<std::int64_t>(sizeof(float));
    if (result.bytesWritten != result.expectedBytes) {
        std::ostringstream out;
        out << "streaming import byte count mismatch: expected "
            << result.expectedBytes
            << ", wrote "
            << result.bytesWritten;
        result.error = out.str();
        cleanup();
        return result;
    }

    result.stats = stats.finish();
    if (fullScaleDiagnostic.enabled) {
        if (fullScaleDiagnostic.codecName.empty()) {
            fullScaleDiagnostic.codecName = result.selectedAudio.codecName;
        }
        if (fullScaleDiagnostic.decoderName.empty()) {
            fullScaleDiagnostic.decoderName = result.selectedAudio.decoderName;
        }
        if (fullScaleDiagnostic.inputSampleFormatName.empty()) {
            fullScaleDiagnostic.inputSampleFormatName = result.selectedAudio.decoderSampleFormat;
        }
        logFullScaleClipDiagnostic(fullScaleDiagnostic);
    }
    if (!emitImportProgress(callbacks, result, true, result.error)) {
        cleanup();
        return result;
    }
    checkInput();
    if (!pollImportCancel(callbacks, result)) return result;
    result.ok = true;
    cleanup();
    return result;
}

void writeStringArray(std::ostream& out, const std::vector<std::string>& values) {
    out << "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i > 0) {
            out << ", ";
        }
        out << jsonString(values[i]);
    }
    out << "]";
}

void writeErrorArray(std::ostream& out, const std::string& error) {
    if (error.empty()) {
        out << "[]";
        return;
    }
    out << "[" << jsonString(error) << "]";
}

void writeSelectedAudioJson(std::ostream& out, const AveMediaBridge::SelectedAudioStreamInfo& stream, const char* indent) {
    out << indent << "{\n";
    out << indent << "  \"index\": " << stream.index << ",\n";
    out << indent << "  \"codecName\": " << jsonString(stream.codecName) << ",\n";
    out << indent << "  \"codecId\": " << stream.codecId << ",\n";
    out << indent << "  \"decoderName\": " << jsonString(stream.decoderName) << ",\n";
    out << indent << "  \"sampleRate\": " << stream.sampleRate << ",\n";
    out << indent << "  \"channels\": " << stream.channels << ",\n";
    out << indent << "  \"bitRate\": " << stream.bitRate << ",\n";
    out << indent << "  \"timeBase\": " << jsonString(stream.timeBase) << ",\n";
    out << indent << "  \"decoderSampleFormat\": " << jsonString(stream.decoderSampleFormat) << "\n";
    out << indent << "}";
}

void writeDecodeReportJson(std::ostream& out, const AveMediaBridge::DecodeReport& report, const char* indent) {
    out << indent << "{\n";
    out << indent << "  \"packetsRead\": " << report.packetsRead << ",\n";
    out << indent << "  \"audioPackets\": " << report.audioPackets << ",\n";
    out << indent << "  \"invalidPacketsSkipped\": " << report.invalidPacketsSkipped << ",\n";
    out << indent << "  \"decodedFrames\": " << report.decodedFrames << ",\n";
    out << indent << "  \"outputSamplesPerChannel\": " << report.outputSamplesPerChannel << ",\n";
    out << indent << "  \"outputInterleavedFloatSamples\": " << report.outputInterleavedFloatSamples << ",\n";
    out << indent << "  \"outputSampleRate\": " << report.outputSampleRate << ",\n";
    out << indent << "  \"outputChannels\": " << report.outputChannels << ",\n";
    out << indent << "  \"outputSampleFormat\": " << jsonString(report.outputSampleFormat) << ",\n";
    out << indent << "  \"decoderOpened\": " << (report.decoderOpened ? "true" : "false") << ",\n";
    out << indent << "  \"swrInitialized\": " << (report.swrInitialized ? "true" : "false") << ",\n";
    out << indent << "  \"warningsCount\": " << report.warningsCount << ",\n";
    out << indent << "  \"warnings\": ";
    writeStringArray(out, report.warnings);
    out << "\n";
    out << indent << "}";
}

void writeStreamSummariesJson(std::ostream& out, const std::vector<AveMediaBridge::StreamSummary>& streams, const char* indent) {
    out << indent << "[\n";
    for (std::size_t i = 0; i < streams.size(); ++i) {
        const auto& stream = streams[i];
        out << indent << "  {\n";
        out << indent << "    \"index\": " << stream.index << ",\n";
        out << indent << "    \"mediaType\": " << jsonString(stream.mediaType) << ",\n";
        out << indent << "    \"codecName\": " << jsonString(stream.codecName) << ",\n";
        out << indent << "    \"codecId\": " << stream.codecId << ",\n";
        out << indent << "    \"sampleRate\": " << stream.sampleRate << ",\n";
        out << indent << "    \"channels\": " << stream.channels << ",\n";
        out << indent << "    \"bitRate\": " << stream.bitRate << ",\n";
        out << indent << "    \"timeBase\": " << jsonString(stream.timeBase) << "\n";
        out << indent << "  }" << (i + 1 < streams.size() ? "," : "") << "\n";
    }
    out << indent << "]";
}

bool createParentDirectory(const std::filesystem::path& filePath, std::string& error) {
    const std::filesystem::path parent = filePath.parent_path();
    if (parent.empty()) {
        return true;
    }

    std::error_code fsError;
    std::filesystem::create_directories(parent, fsError);
    if (fsError) {
        error = "failed to create output directory: " + fsError.message();
        return false;
    }
    return true;
}

bool createDirectory(const std::filesystem::path& directory, std::string& error) {
    std::error_code fsError;
    std::filesystem::create_directories(directory, fsError);
    if (fsError) {
        error = "failed to create directory: " + fsError.message();
        return false;
    }
    if (!std::filesystem::is_directory(directory, fsError)) {
        error = "path is not a directory";
        return false;
    }
    if (fsError) {
        error = "failed to inspect directory: " + fsError.message();
        return false;
    }
    return true;
}

bool validateInputPath(const wchar_t* inputPath, std::filesystem::path& inputFsPath, std::string& inputUtf8, std::string& error) {
    if (!inputPath || inputPath[0] == L'\0') {
        error = "inputPath is empty";
        return false;
    }

    inputFsPath = std::filesystem::path(inputPath);
    inputUtf8 = wideToUtf8(inputPath);
    if (inputUtf8.empty()) {
        error = "inputPath could not be converted to UTF-8";
        return false;
    }

    std::error_code fsError;
    if (!std::filesystem::exists(inputFsPath, fsError)) {
        error = fsError ? "failed to inspect inputPath: " + fsError.message() : "inputPath does not exist";
        return false;
    }
    if (!std::filesystem::is_regular_file(inputFsPath, fsError)) {
        error = fsError ? "failed to inspect inputPath: " + fsError.message() : "inputPath is not a regular file";
        return false;
    }
    return true;
}

bool validateOutputPath(const wchar_t* outputPath, std::filesystem::path& outputFsPath, std::string& outputUtf8, std::string& error) {
    if (!outputPath || outputPath[0] == L'\0') {
        error = "output path is empty";
        return false;
    }

    outputFsPath = std::filesystem::path(outputPath);
    outputUtf8 = wideToUtf8(outputPath);
    if (outputUtf8.empty()) {
        error = "output path could not be converted to UTF-8";
        return false;
    }
    return createParentDirectory(outputFsPath, error);
}

double streamingDurationSeconds(const StreamingImportResult& result) {
    if (result.source.durationSeconds > 0.0) {
        return result.source.durationSeconds;
    }
    if (result.sampleRate > 0 && result.framesWritten > 0) {
        return static_cast<double>(result.framesWritten) / static_cast<double>(result.sampleRate);
    }
    return 0.0;
}

bool streamingHasAudio(const StreamingImportResult& result) {
    return result.ok ||
        result.selectedAudio.index >= 0 ||
        result.probe.audioStreamCount > 0;
}

bool writeStreamingAudioInfoJson(
    const std::filesystem::path& outputPath,
    const StreamingImportResult& result,
    std::string& error) {
    std::ofstream json(outputPath, std::ios::binary);
    if (!json) {
        error = "failed to open audio_info.json";
        return false;
    }

    json << "{\n";
    json << "  \"sampleRate\": " << result.sampleRate << ",\n";
    json << "  \"channels\": " << result.channels << ",\n";
    json << "  \"frames\": " << result.framesWritten << ",\n";
    if (result.incompleteAudioReason) json << "  \"incompleteAudioReason\": " << jsonString(result.incompleteAudioReason) << ",\n";
    json << "  \"sampleFormat\": \"float32\",\n";
    json << "  \"sampleLayout\": \"interleaved\",\n";
    json << "  \"dataFile\": \"original_f32.bin\"\n";
    json << "}\n";

    if (!json) {
        error = "failed to write audio_info.json";
        return false;
    }
    return true;
}

bool writeStreamingMetadataJson(
    const std::filesystem::path& outputPath,
    const std::string& sourcePathUtf8,
    const StreamingImportResult& result,
    std::string& error) {
    std::ofstream json(outputPath, std::ios::binary);
    if (!json) {
        error = "failed to open metadata.json";
        return false;
    }

    json << std::fixed << std::setprecision(9);
    json << "{\n";
    json << "  \"apiVersion\": 1,\n";
    if (result.incompleteAudioReason) json << "  \"incompleteAudioReason\": " << jsonString(result.incompleteAudioReason) << ",\n";
    json << "  \"sourcePath\": " << jsonString(sourcePathUtf8) << ",\n";
    json << "  \"hasAudio\": " << (streamingHasAudio(result) ? "true" : "false") << ",\n";
    json << "  \"formatName\": " << jsonString(result.source.formatName) << ",\n";
    json << "  \"formatLongName\": " << jsonString(result.source.formatLongName) << ",\n";
    json << "  \"durationSec\": " << streamingDurationSeconds(result) << ",\n";
    json << "  \"streamCount\": " << result.source.streamCount << ",\n";
    json << "  \"audioStreamCount\": " << result.probe.audioStreamCount << ",\n";
    json << "  \"selectedAudioStreamIndex\": " << result.selectedAudio.index << ",\n";
    json << "  \"codecName\": " << jsonString(result.selectedAudio.codecName) << ",\n";
    json << "  \"codecId\": " << result.selectedAudio.codecId << ",\n";
    json << "  \"selectedAudioStream\": ";
    writeSelectedAudioJson(json, result.selectedAudio, "  ");
    json << ",\n";
    json << "  \"decodeReport\": ";
    writeDecodeReportJson(json, result.decode, "  ");
    json << ",\n";
    json << "  \"presentationBudget\": {\n";
    json << "    \"known\": " << (result.presentationBudgetKnown ? "true" : "false") << ",\n";
    json << "    \"frames\": " << result.presentationBudgetFrames << ",\n";
    json << "    \"source\": "
         << jsonString(Probe::presentationTotalSourceName(result.presentationBudgetSource)) << ",\n";
    json << "    \"reason\": " << jsonString(result.presentationBudgetReason) << ",\n";
    json << "    \"evidenceTrust\": "
         << jsonString(Probe::presentationTotalTrustName(result.totalPresentationEvidence.trust)) << ",\n";
    json << "    \"evidenceSource\": "
         << jsonString(Probe::presentationTotalSourceName(result.totalPresentationEvidence.source)) << ",\n";
    json << "    \"sampleDomain\": "
         << jsonString(Probe::presentationSampleDomainName(result.totalPresentationEvidence.domain)) << ",\n";
    json << "    \"validation\": "
         << jsonString(Probe::presentationTotalValidationName(
                result.totalPresentationEvidence.validation)) << ",\n";
    json << "    \"packetScanExecuted\": "
         << (result.presentationBudgetPacketScanExecuted ? "true" : "false") << ",\n";
    json << "    \"mp4Mp3SampleTableHandoffAttempted\": "
         << (result.mp4Mp3SampleTableHandoffAttempted ? "true" : "false") << ",\n";
    json << "    \"mp4Mp3SampleTableHandoffStatus\": "
         << jsonString(Probe::mp4Mp3SampleTableHandoffStatusName(
                result.mp4Mp3SampleTableHandoff.status)) << ",\n";
    json << "    \"mp4Mp3SampleTableHandoffReason\": "
         << jsonString(Probe::mp4Mp3SampleTableReasonName(
                result.mp4Mp3SampleTableHandoff.reason)) << ",\n";
    json << "    \"mp4Mp3SampleTableAuthorityReused\": "
         << (result.mp4Mp3SampleTableAuthorityReused ? "true" : "false") << ",\n";
    json << "    \"mp4Mp3SampleTableDirectProbeAttempted\": "
         << (result.mp4Mp3SampleTableDirectProbeAttempted ? "true" : "false") << ",\n";
    json << "    \"mp4Mp3SampleTableStatus\": "
         << jsonString(Probe::mp4Mp3SampleTableStatusName(
                result.mp4Mp3SampleTablePresentation.status)) << ",\n";
    json << "    \"mp4Mp3SampleTableReason\": "
         << jsonString(Probe::mp4Mp3SampleTableReasonName(
                result.mp4Mp3SampleTablePresentation.reason)) << ",\n";
    json << "    \"mp4Mp3SampleTablePresentationFrames\": "
         << result.mp4Mp3SampleTablePresentation.presentationFrames << ",\n";
    json << "    \"mp4Mp3SampleTableBytesReturned\": "
         << result.mp4Mp3SampleTablePresentation.bytesReturned << ",\n";
    json << "    \"mp4Mp3SampleTableScanDurationUs\": "
         << result.mp4Mp3SampleTablePresentation.scanDurationUs << ",\n";
    json << "    \"genericMp4Mp3FullScanEntered\": "
         << (result.genericMp4Mp3FullScanEntered ? "true" : "false") << ",\n";
    json << "    \"mp4Mp3PossibleDoublePass\": "
         << (result.mp4Mp3PossibleDoublePass ? "true" : "false") << ",\n";
    json << "    \"oggOpusSequentialHandoffAttempted\": "
         << (result.oggOpusSequentialHandoffAttempted ? "true" : "false") << ",\n";
    json << "    \"oggOpusSequentialHandoffStatus\": "
         << jsonString(Probe::oggOpusSequentialHandoffStatusName(
                result.oggOpusSequentialHandoff.status)) << ",\n";
    json << "    \"oggOpusSequentialHandoffReason\": "
         << jsonString(Probe::oggOpusSequentialHandoffReasonName(
                result.oggOpusSequentialHandoff.reason)) << ",\n";
    json << "    \"oggOpusSequentialAuthorityReused\": "
         << (result.oggOpusSequentialAuthorityReused ? "true" : "false") << ",\n";
    json << "    \"genericOggOpusFullScanEntered\": "
         << (result.genericOggOpusFullScanEntered ? "true" : "false") << ",\n";
    json << "    \"duplicatePresentationScanEntered\": "
         << (result.duplicatePresentationScanEntered ? "true" : "false") << ",\n";
    json << "    \"oggOpusSequentialPresentationFrames\": "
         << result.oggOpusSequentialHandoff.presentation.presentationFrames << ",\n";
    json << "    \"oggOpusSequentialBytesReturned\": "
         << result.oggOpusSequentialHandoff.presentation.bytesReturned << ",\n";
    json << "    \"oggOpusSequentialReadCalls\": "
         << result.oggOpusSequentialHandoff.presentation.readCalls << ",\n";
    json << "    \"oggOpusSequentialScanDurationUs\": "
         << result.oggOpusSequentialHandoff.presentation.scanDurationUs << ",\n";
    json << "    \"adtsAacSequentialHandoffAttempted\": "
         << (result.adtsAacSequentialHandoffAttempted ? "true" : "false")
         << ",\n";
    json << "    \"adtsAacSequentialHandoffStatus\": "
         << jsonString(Probe::adtsAacSequentialHandoffStatusName(
                result.adtsAacSequentialHandoff.status)) << ",\n";
    json << "    \"adtsAacSequentialHandoffReason\": "
         << jsonString(Probe::adtsAacSequentialReasonName(
                result.adtsAacSequentialHandoff.reason)) << ",\n";
    json << "    \"adtsAacSequentialAuthorityReused\": "
         << (result.adtsAacSequentialAuthorityReused ? "true" : "false")
         << ",\n";
    json << "    \"genericAdtsAacFullScanEntered\": "
         << (result.genericAdtsAacFullScanEntered ? "true" : "false")
         << ",\n";
    json << "    \"adtsAacPossibleDoublePass\": "
         << (result.adtsAacPossibleDoublePass ? "true" : "false") << ",\n";
    json << "    \"adtsAacSequentialPresentationFrames\": "
         << result.adtsAacSequentialHandoff.presentation.presentationFrames << ",\n";
    json << "    \"adtsAacSequentialBytesReturned\": "
         << result.adtsAacSequentialHandoff.presentation.bytesReturned << ",\n";
    json << "    \"adtsAacSequentialReadCalls\": "
         << result.adtsAacSequentialHandoff.presentation.readCalls << ",\n";
    json << "    \"adtsAacSequentialScanDurationUs\": "
         << result.adtsAacSequentialHandoff.presentation.scanDurationUs << ",\n";
    json << "    \"dolbySequentialHandoffAttempted\": "
         << (result.dolbySequentialHandoffAttempted ? "true" : "false")
         << ",\n";
    json << "    \"dolbySequentialHandoffStatus\": "
         << jsonString(Probe::dolbySequentialHandoffStatusName(
                result.dolbySequentialHandoff.status)) << ",\n";
    json << "    \"dolbySequentialHandoffReason\": "
         << jsonString(Probe::dolbySequentialReasonName(
                result.dolbySequentialHandoff.reason)) << ",\n";
    json << "    \"dolbySequentialAuthorityReused\": "
         << (result.dolbySequentialAuthorityReused ? "true" : "false")
         << ",\n";
    json << "    \"genericDolbyFullPacketScanEntered\": "
         << (result.genericDolbyFullPacketScanEntered ? "true" : "false")
         << ",\n";
    json << "    \"dolbyDuplicatePresentationScanEntered\": "
         << (result.dolbyDuplicatePresentationScanEntered ? "true" : "false")
         << ",\n";
    json << "    \"dolbyPossibleDoublePass\": "
         << (result.dolbyPossibleDoublePass ? "true" : "false") << ",\n";
    json << "    \"dolbySequentialCodecFamily\": "
         << jsonString(Probe::dolbySequentialCodecFamilyName(
                result.dolbySequentialHandoff.presentation.family)) << ",\n";
    json << "    \"dolbySequentialPresentationFrames\": "
         << result.dolbySequentialHandoff.presentation.presentationFrames << ",\n";
    json << "    \"dolbySequentialBytesReturned\": "
         << result.dolbySequentialHandoff.presentation.bytesReturned << ",\n";
    json << "    \"dolbySequentialReadCalls\": "
         << result.dolbySequentialHandoff.presentation.readCalls << ",\n";
    json << "    \"dolbySequentialScanDurationUs\": "
         << result.dolbySequentialHandoff.presentation.scanDurationUs << ",\n";
    json << "    \"physicalInputFrames\": " << result.physicalInputFrames << ",\n";
    json << "    \"acceptedInputFrames\": " << result.acceptedInputFrames << ",\n";
    json << "    \"rejectedInputFrames\": " << result.rejectedInputFrames << ",\n";
    json << "    \"producedOutputFrames\": " << result.producedOutputFrames << ",\n";
    json << "    \"flushOutputFrames\": " << result.flushOutputFrames << ",\n";
    json << "    \"writtenOutputFrames\": " << result.framesWritten << "\n";
    json << "  },\n";
    json << "  \"audio\": {\n";
    json << "    \"sampleRate\": " << result.sampleRate << ",\n";
    json << "    \"channels\": " << result.channels << ",\n";
    json << "    \"frames\": " << result.framesWritten << ",\n";
    json << "    \"sampleFormat\": \"float32\",\n";
    json << "    \"sampleLayout\": \"interleaved\",\n";
    json << "    \"dataFile\": \"original_f32.bin\",\n";
    json << "    \"expectedDataBytes\": " << result.expectedBytes << "\n";
    json << "  },\n";
    json << "  \"audioStats\": {\n";
    json << "    \"rms\": " << result.stats.rms << ",\n";
    json << "    \"peakAbs\": " << result.stats.peakAbs << ",\n";
    json << "    \"minSample\": " << result.stats.minSample << ",\n";
    json << "    \"maxSample\": " << result.stats.maxSample << ",\n";
    json << "    \"clippingRisk\": " << (result.stats.clippingRisk ? "true" : "false") << "\n";
    json << "  },\n";
    json << "  \"streams\": ";
    writeStreamSummariesJson(json, result.probe.streams, "  ");
    json << ",\n";
    json << "  \"warnings\": ";
    writeStringArray(json, result.decode.warnings);
    json << ",\n";
    json << "  \"errors\": ";
    writeErrorArray(json, result.error);
    json << "\n";
    json << "}\n";

    if (!json) {
        error = "failed to write metadata.json";
        return false;
    }
    return true;
}

void removeFileIfExists(const std::filesystem::path& path) {
    if (path.filename() == L"original_f32.bin" && PcmOutput::ImportScope::current && PcmOutput::ImportScope::current->requested) {
        PcmOutput::removeOwnedFile(path);
        return;
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

bool removeFileIfExistsChecked(
    const std::filesystem::path& path,
    const char* label,
    std::string& error) {
    std::error_code fsError;
    std::filesystem::remove(path, fsError);
    if (fsError) {
        error = std::string("failed to remove old ") + label + ": " + fsError.message();
        return false;
    }
    return true;
}

void cleanupStreamingTempJsonFiles(
    const std::filesystem::path& audioInfoTmpPath,
    const std::filesystem::path& metadataTmpPath) {
    removeFileIfExists(audioInfoTmpPath);
    removeFileIfExists(metadataTmpPath);
}

void cleanupStreamingFailedImportArtifacts(
    const std::filesystem::path& audioDataPath,
    const std::filesystem::path& audioInfoTmpPath,
    const std::filesystem::path& metadataTmpPath) {
    removeFileIfExists(audioDataPath);
    cleanupStreamingTempJsonFiles(audioInfoTmpPath, metadataTmpPath);
}

bool prepareStreamingLiveImportArtifacts(
    const std::filesystem::path& audioDataPath,
    const std::filesystem::path& audioInfoPath,
    const std::filesystem::path& metadataPath,
    const std::filesystem::path& audioInfoTmpPath,
    const std::filesystem::path& metadataTmpPath,
    std::string& error) {
    if (!PcmOutput::ImportScope::current->requested) {
        return removeFileIfExistsChecked(audioInfoTmpPath, "audio_info.json.tmp", error) &&
            removeFileIfExistsChecked(metadataTmpPath, "metadata.json.tmp", error) &&
            removeFileIfExistsChecked(audioInfoPath, "audio_info.json", error) &&
            removeFileIfExistsChecked(metadataPath, "metadata.json", error) &&
            removeFileIfExistsChecked(audioDataPath, "original_f32.bin", error);
    }
    for (const auto& path : {audioDataPath, audioInfoTmpPath, metadataTmpPath, audioInfoPath, metadataPath}) {
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(path, ec);
        if ((ec && ec != std::errc::no_such_file_or_directory) || std::filesystem::exists(status)) {
            error = "protected import requires a fresh media directory";
            return false;
        }
    }
    return true;
}

bool writeStreamingImportPlaceholderJson(
    const std::filesystem::path& path,
    const char* label,
    std::string& error) {
    std::ofstream json(path, std::ios::binary | std::ios::trunc);
    if (!json.is_open()) {
        error = std::string("failed to open ") + label;
        return false;
    }
    json << "{\n"
         << "  \"status\": \"importing\"\n"
         << "}\n";
    if (!json) {
        error = std::string("failed to write ") + label;
        return false;
    }
    return true;
}

bool moveFileReplace(const std::filesystem::path& source, const std::filesystem::path& destination, std::string& error) {
    if (MoveFileExW(
            source.c_str(),
            destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
        return true;
    }

    std::ostringstream out;
    out << "failed to commit "
        << destination.filename().string()
        << ": Win32 error "
        << GetLastError();
    error = out.str();
    return false;
}

bool verifyStreamingDataFileSize(
    const std::filesystem::path& audioDataPath,
    const StreamingImportResult& result,
    std::string& error) {
    std::error_code fsError;
    const auto actualBytes = std::filesystem::file_size(audioDataPath, fsError);
    if (fsError) {
        error = "failed to inspect original_f32.bin: " + fsError.message();
        return false;
    }
    if (actualBytes != static_cast<std::uintmax_t>(result.expectedBytes)) {
        std::ostringstream out;
        out << "streaming import data file size mismatch: expected "
            << result.expectedBytes
            << ", actual "
            << actualBytes;
        error = out.str();
        return false;
    }
    return true;
}

bool commitStreamingSessionArtifacts(
    const std::filesystem::path& audioDataPath,
    const std::filesystem::path& audioInfoTmpPath,
    const std::filesystem::path& metadataTmpPath,
    const std::filesystem::path& audioInfoPath,
    const std::filesystem::path& metadataPath,
    std::string& error) {
    bool infoCommitted = false;
    bool metadataCommitted = false;

    auto rollback = [&]() {
        if (infoCommitted) {
            removeFileIfExists(audioInfoPath);
        }
        if (metadataCommitted) {
            removeFileIfExists(metadataPath);
        }
        removeFileIfExists(audioDataPath);
        cleanupStreamingTempJsonFiles(audioInfoTmpPath, metadataTmpPath);
    };

    std::error_code fsError;
    std::filesystem::remove(metadataPath, fsError);
    if (fsError) {
        error = "failed to remove old metadata.json before commit: " + fsError.message();
        rollback();
        return false;
    }

    if (!moveFileReplace(metadataTmpPath, metadataPath, error)) {
        rollback();
        return false;
    }
    metadataCommitted = true;

    if (!moveFileReplace(audioInfoTmpPath, audioInfoPath, error)) {
        rollback();
        return false;
    }
    infoCommitted = true;

    return true;
}

}  // namespace

int AveMediaBridge_TransformToWav(const wchar_t* inputPath, const wchar_t* outputWavPath, float gain) {
    try {
        std::filesystem::path inputFsPath;
        std::filesystem::path outputFsPath;
        std::string input;
        std::string output;
        std::string error;
        if (!validateInputPath(inputPath, inputFsPath, input, error) ||
            !validateOutputPath(outputWavPath, outputFsPath, output, error)) {
            setLastErrorText(error);
            return 1;
        }

        AveMediaBridge::AveMediaBridge bridge;
        if (!bridge.transformToWav(input, output, gain, error)) {
            setLastErrorText(error.empty() ? "transform failed" : error);
            return 2;
        }

        clearLastError();
        return 0;
    } catch (...) {
        setLastErrorText(L"unexpected exception in AveMediaBridge_TransformToWav");
        return 99;
    }
}

int AveMediaBridge_GetVersionString(wchar_t* outBuffer, int outBufferChars) {
    try {
        const int result = copyWideText(kVersionString, outBuffer, outBufferChars);
        if (result != 0) {
            setLastErrorText(result == 2 ? L"version output buffer is too small" : L"version output buffer is invalid");
        }
        return result;
    } catch (...) {
        setLastErrorText(L"unexpected exception in AveMediaBridge_GetVersionString");
        return 99;
    }
}

int AveMediaBridge_GetLastErrorText(wchar_t* outBuffer, int outBufferChars) {
    try {
        return copyWideText(g_lastError, outBuffer, outBufferChars);
    } catch (...) {
        return 99;
    }
}

int AveMediaBridge_ProbeToJson(const wchar_t* inputPath, const wchar_t* outputJsonPath) {
    try {
        std::filesystem::path inputFsPath;
        std::filesystem::path outputFsPath;
        std::string input;
        std::string outputUtf8;
        std::string error;
        if (!validateInputPath(inputPath, inputFsPath, input, error) ||
            !validateOutputPath(outputJsonPath, outputFsPath, outputUtf8, error)) {
            setLastErrorText(error);
            return 1;
        }

        Probe::FastProbeResult probe = Probe::runFastProbe(input);
        if (!Probe::writeFastProbeJson(outputFsPath, probe, error)) {
            setLastErrorText(error);
            return 3;
        }

        if (!probe.document.errors.empty() && !probe.mediaOpenAssessment.canImport) {
            setLastErrorText(probe.document.errors.front());
            return 2;
        }

        clearLastError();
        return 0;
    } catch (...) {
        setLastErrorText(L"unexpected exception in AveMediaBridge_ProbeToJson");
        return 99;
    }
}

int AveMediaBridge_ProbeFrameCountCandidatesToJson(
    const wchar_t* inputPath,
    const wchar_t* outputJsonPath) {
    try {
        std::filesystem::path inputFsPath;
        std::filesystem::path outputFsPath;
        std::string input;
        std::string outputUtf8;
        std::string error;
        if (!validateInputPath(inputPath, inputFsPath, input, error) ||
            !validateOutputPath(outputJsonPath, outputFsPath, outputUtf8, error)) {
            setLastErrorText(error);
            return 1;
        }

        Probe::FastProbeResult probe = Probe::runFastProbe(input);
        if (!Probe::writeFastProbeJson(outputFsPath, probe, error)) {
            setLastErrorText(error);
            return 3;
        }

        if (!probe.document.errors.empty() && !probe.mediaOpenAssessment.canImport) {
            setLastErrorText(probe.document.errors.front());
            return 2;
        }

        clearLastError();
        return 0;
    } catch (...) {
        setLastErrorText(L"unexpected exception in AveMediaBridge_ProbeFrameCountCandidatesToJson");
        return 99;
    }
}

static int importAudioToSession(const AveMediaBridgeImportOptions* options, bool requestGuard) {
    PcmOutput::ImportScope activeImport(requestGuard);
    try {
        constexpr std::size_t kImportOptionsBaseSize =
            offsetof(AveMediaBridgeImportOptions, onWaveformChunk);
        constexpr std::size_t kImportOptionsWaveformSize =
            offsetof(AveMediaBridgeImportOptions, onWaveformChunk) +
            sizeof(AveMediaBridgeWaveformChunkCallback);

        if (!options || options->structSize < kImportOptionsBaseSize) {
            setLastErrorText(L"import options are invalid or too small");
            return 1;
        }

        const wchar_t* inputPath = options->inputPath;
        const wchar_t* sessionMediaDir = options->sessionMediaDir;
        std::filesystem::path inputFsPath;
        std::string input;
        std::string error;
        if (!validateInputPath(inputPath, inputFsPath, input, error)) {
            setLastErrorText(error);
            return 1;
        }
        if (!sessionMediaDir || sessionMediaDir[0] == L'\0') {
            setLastErrorText(L"sessionMediaDir is empty");
            return 1;
        }

        const std::filesystem::path sessionDir(sessionMediaDir);
        if (!createDirectory(sessionDir, error)) {
            setLastErrorText(error);
            return 1;
        }

        const std::filesystem::path metadataPath = sessionDir / L"metadata.json";
        const std::filesystem::path audioInfoPath = sessionDir / L"audio_info.json";
        const std::filesystem::path audioDataPath = sessionDir / L"original_f32.bin";
        const std::filesystem::path metadataTmpPath = sessionDir / L"metadata.json.tmp";
        const std::filesystem::path audioInfoTmpPath = sessionDir / L"audio_info.json.tmp";

        if (!prepareStreamingLiveImportArtifacts(
                audioDataPath,
                audioInfoPath,
                metadataPath,
                audioInfoTmpPath,
                metadataTmpPath,
                error)) {
            setLastErrorText(error);
            return 3;
        }
        bool artifactsCommitted = false;
        Input::ScopeExit artifactsGuard([&]() noexcept {
            if (!artifactsCommitted)
                cleanupStreamingFailedImportArtifacts(audioDataPath, audioInfoTmpPath, metadataTmpPath);
        });
        if (!writeStreamingImportPlaceholderJson(audioInfoTmpPath, "audio_info.json.tmp", error) ||
            !writeStreamingImportPlaceholderJson(metadataTmpPath, "metadata.json.tmp", error)) {
            cleanupStreamingFailedImportArtifacts(audioDataPath, audioInfoTmpPath, metadataTmpPath);
            setLastErrorText(error);
            return 3;
        }

        StreamingImportCallbacks callbacks;
        callbacks.onProgress = options->onProgress;
        callbacks.shouldCancel = options->shouldCancel;
        callbacks.onWaveformChunk =
            options->structSize >= kImportOptionsWaveformSize ? options->onWaveformChunk : nullptr;
        callbacks.userData = options->userData;

        StreamingImportResult imported = runStreamingSessionImportToLiveFile(Input::MediaInputSource::fromPath(input), sessionDir, audioDataPath, &callbacks);
        if (!imported.ok) {
            cleanupStreamingFailedImportArtifacts(audioDataPath, audioInfoTmpPath, metadataTmpPath);
            if (imported.canceled) {
                setLastErrorText(imported.error.empty() ? "streaming session import canceled" : imported.error);
                return AVEMEDIABRIDGE_IMPORT_RESULT_CANCELED;
            }
            setLastErrorText(imported.error.empty() ? "streaming audio import failed" : imported.error);
            return 2;
        }

        if (!verifyStreamingDataFileSize(audioDataPath, imported, error) ||
            !writeStreamingAudioInfoJson(audioInfoTmpPath, imported, error) ||
            !writeStreamingMetadataJson(metadataTmpPath, input, imported, error) ||
            !commitStreamingSessionArtifacts(
                audioDataPath,
                audioInfoTmpPath,
                metadataTmpPath,
                audioInfoPath,
                metadataPath,
                error)) {
            cleanupStreamingFailedImportArtifacts(audioDataPath, audioInfoTmpPath, metadataTmpPath);
            setLastErrorText(error);
            return 3;
        }

        artifactsCommitted = true;
        clearLastError();
        return 0;
    } catch (const Input::ReaderInputError& error) {
        setLastErrorText(error.what());
        return error.failure() == Input::ReaderInputFailure::Canceled ? AVEMEDIABRIDGE_IMPORT_RESULT_CANCELED : 2;
    } catch (...) {
        setLastErrorText(L"unexpected exception in AveMediaBridge_ImportAudioToSessionEx");
        return 99;
    }
}

int AveMediaBridge_ImportAudioToSessionEx(const AveMediaBridgeImportOptions* options) {
    return importAudioToSession(options, false);
}

int __cdecl AveMediaBridge_ImportAudioToSessionGuardedV1(const AveMediaBridgeImportOptions* options) {
    return importAudioToSession(options, true);
}

int AveMediaBridge_ImportAudioToSession(const wchar_t* inputPath, const wchar_t* sessionMediaDir) {
    AveMediaBridgeImportOptions options{};
    options.structSize = sizeof(options);
    options.inputPath = inputPath;
    options.sessionMediaDir = sessionMediaDir;
    return AveMediaBridge_ImportAudioToSessionEx(&options);
}

const wchar_t* AveMediaBridge_GetVersion() {
    return kVersionString;
}

namespace {
int readerFailure(const Input::ReaderInputError& error) {
    setLastErrorText(error.what());
    switch (error.failure()) {
    case Input::ReaderInputFailure::Canceled: return AMBR_CANCELED;
    case Input::ReaderInputFailure::InputFailed: return AMBR_INPUT_FAILED;
    case Input::ReaderInputFailure::Unsupported: return AMBR_UNSUPPORTED;
    case Input::ReaderInputFailure::BindingMismatch: return AMBR_BINDING_MISMATCH;
    }
    return AMBR_INTERNAL_ERROR;
}
template<class T> bool validReaderOptions(const T* options) {
    return options && options->structSize == sizeof(T) &&
        options->abiVersion == AMBR_ABI_VERSION &&
        std::all_of(std::begin(options->reserved), std::end(options->reserved),
            [](uint32_t n) { return n == 0; });
}
int invalidReaderArgument(const char* message) {
    setLastErrorText(message); return AMBR_INVALID_ARGUMENT;
}
}

static int readerPrepare(const AMBR_PrepareOptionsV1* options, AMBR_PreparedInput** out, bool extendedVorbis) {
    if (!out) return invalidReaderArgument("prepared output pointer is null");
    *out = nullptr;
    try {
        if (!validReaderOptions(options) || Input::validateSource(options->source) != AMBI_OK)
            return invalidReaderArgument("reader prepare options or source are invalid");
        std::wstring label;
        if (options->displayLabel) {
            const auto count = wcsnlen_s(options->displayLabel, 32768);
            if (count > 32767) return invalidReaderArgument("reader label exceeds 32767 UTF-16 units");
            label.assign(options->displayLabel, count);
        }
        auto handle = std::make_unique<AMBR_PreparedInput>();
        handle->source = Input::MediaInputSource::fromStable(*options->source, wideToUtf8(label.c_str()));
        if (extendedVorbis) {
            handle->probe = Probe::prepareVorbisProbe(handle->source, handle->vorbis.emplace());
            const auto check = handle->source.stableSource()->checkCancel(handle->source.stableSource()->user);
            if (check != AMBI_OK) {
                setLastErrorText("Vorbis preparation interrupted");
                return check == AMBI_CANCELED ? AMBR_CANCELED : AMBR_INPUT_FAILED;
            }
            if (!handle->probe.mediaOpenAssessment.canImport) {
                if (handle->probe.mediaOpenAssessment.reason == Probe::MediaOpenReason::UnsupportedChannelLayout) {
                    setLastErrorText(handle->vorbis->unsupportedChannels == 6
                        ? "AveVoice cannot import the 5.1 channel layout in this Vorbis file."
                        : "AveVoice cannot import the multichannel layout in this Vorbis file.");
                    return AMBR_INPUT_FAILED;
                }
                const auto& errors = handle->probe.document.errors;
                setLastErrorText(errors.empty() ? "could not verify the Ogg Vorbis presentation" : errors.front());
                return AMBR_INPUT_FAILED;
            }
        } else {
            handle->probe = Probe::runFastProbe(handle->source);
        }
        if (!handle->probe.stableBinding)
            throw Input::ReaderInputError(Input::ReaderInputFailure::Unsupported, "reader supports selected MOV/AAC only");
        if (handle->probe.readerMediaFacts)
            handle->mediaFactsJson = Probe::encodeReaderMediaFacts(*handle->probe.readerMediaFacts);
        *out = handle.release();
        clearLastError(); return AMBR_OK;
    } catch (const Input::ReaderInputError& error) { return readerFailure(error); }
    catch (...) { setLastErrorText("unexpected exception preparing reader input"); return AMBR_INTERNAL_ERROR; }
}

int __cdecl AveMediaBridge_ReaderPrepareV1(const AMBR_PrepareOptionsV1* options, AMBR_PreparedInput** out) {
    return readerPrepare(options, out, false);
}
int __cdecl AveMediaBridge_ReaderPrepareVorbisV1(const AMBR_PrepareOptionsV1* options, AMBR_PreparedInput** out) {
    return readerPrepare(options, out, true);
}

int __cdecl AveMediaBridge_ReaderWriteProbeJsonV1(AMBR_PreparedInput* handle, const wchar_t* output) {
    try {
        if (!handle || !output || !*output) return invalidReaderArgument("reader probe arguments are invalid");
        std::string error;
        if (!Probe::writeProbeJson(output, handle->probe.document, handle->probe.mediaOpenAssessment,
            error, &*handle->probe.stableBinding)) {
            setLastErrorText(error); return AMBR_OUTPUT_FAILED;
        }
        clearLastError(); return AMBR_OK;
    } catch (const Input::ReaderInputError& error) { return readerFailure(error); }
    catch (...) { setLastErrorText("unexpected exception writing reader probe"); return AMBR_INTERNAL_ERROR; }
}

static int readerImport(AMBR_PreparedInput* handle, const AMBR_ImportOptionsV1* options, bool requestGuard) {
    PcmOutput::ImportScope activeImport(requestGuard);
    try {
        if (!handle || !validReaderOptions(options) || !options->sessionMediaDir || !*options->sessionMediaDir)
            return invalidReaderArgument("reader import options are invalid");
        if (handle->attempted) { setLastErrorText("reader import attempt already consumed"); return AMBR_WRONG_STATE; }
        const std::filesystem::path dir(options->sessionMediaDir);
        std::error_code fsError;
        if (!dir.is_absolute() || !std::filesystem::is_directory(dir, fsError) || fsError)
            return invalidReaderArgument("reader destination must be an existing caller-owned absolute directory");
        const auto data = dir / "original_f32.bin", info = dir / "audio_info.json", metadata = dir / "metadata.json";
        const auto infoTmp = dir / "audio_info.json.tmp", metadataTmp = dir / "metadata.json.tmp";
        const std::filesystem::path artifacts[] = {data, info, metadata, infoTmp, metadataTmp};
        for (const auto& path : artifacts) {
            const auto status = std::filesystem::symlink_status(path, fsError);
            if ((fsError && fsError != std::errc::no_such_file_or_directory) || std::filesystem::exists(status))
                return invalidReaderArgument("reader destination contains a media artifact or cannot be inspected");
            fsError.clear();
        }
        handle->attempted = true;
        bool committed = false;
        Input::ScopeExit artifactsGuard([&]() noexcept {
            if (!committed) for (const auto& path : artifacts) removeFileIfExists(path);
        });
        Input::ImportSourceCallbacks input{*handle->source.stableSource(), options->shouldCancel, options->userData};
        const auto source = input.source(handle->source.displayLabel());
        StreamingImportCallbacks callbacks;
        callbacks.onProgress = options->onProgress;
        // Source cancellation joins the import callback for opens and scans;
        // the existing decode loop also polls the import callback as before.
        callbacks.shouldCancel = options->shouldCancel;
        callbacks.onWaveformChunk = options->onWaveformChunk;
        callbacks.userData = options->userData;
        std::string error;
        if (!writeStreamingImportPlaceholderJson(infoTmp, "audio_info.json.tmp", error) ||
            !writeStreamingImportPlaceholderJson(metadataTmp, "metadata.json.tmp", error)) {
            setLastErrorText(error); return AMBR_OUTPUT_FAILED;
        }
        auto result = runStreamingSessionImportToLiveFile(source, dir, data, &callbacks, &*handle->probe.stableBinding,
            handle->vorbis ? &*handle->vorbis : nullptr);
        if (!result.ok) { setLastErrorText(result.error); return result.canceled ? AMBR_CANCELED : AMBR_INPUT_FAILED; }
        if (!verifyStreamingDataFileSize(data, result, error) ||
            !writeStreamingAudioInfoJson(infoTmp, result, error) ||
            !writeStreamingMetadataJson(metadataTmp, source.displayLabel(), result, error) ||
            !commitStreamingSessionArtifacts(data, infoTmp, metadataTmp, info, metadata, error)) {
            setLastErrorText(error); return AMBR_OUTPUT_FAILED;
        }
        committed = true;
        clearLastError(); return AMBR_OK;
    } catch (const Input::ReaderInputError& error) { return readerFailure(error); }
    catch (...) { setLastErrorText("unexpected exception importing reader input"); return AMBR_INTERNAL_ERROR; }
}
int __cdecl AveMediaBridge_ReaderImportV1(AMBR_PreparedInput* handle, const AMBR_ImportOptionsV1* options) {
    return readerImport(handle, options, false);
}
int __cdecl AveMediaBridge_ReaderImportGuardedV1(AMBR_PreparedInput* handle, const AMBR_ImportOptionsV1* options) {
    return readerImport(handle, options, true);
}
void __cdecl AveMediaBridge_ReaderDestroyV1(AMBR_PreparedInput* handle) { delete handle; }
int __cdecl AveMediaBridge_ReaderGetMediaFactsV1(AMBR_PreparedInput* handle, char* utf8,
    uint32_t capacity, uint32_t* requiredBytes) {
    try {
        if (!handle || !requiredBytes || (!utf8 && capacity != 0))
            return invalidReaderArgument("reader media facts arguments are invalid");
        *requiredBytes = 0;
        if (handle->mediaFactsJson.empty() ||
            handle->mediaFactsJson.size() >= AMBM_MAX_JSON_BYTES) {
            setLastErrorText("reader media facts unavailable or exceed 64 KiB");
            return AMBR_UNSUPPORTED;
        }
        const auto required = static_cast<uint32_t>(handle->mediaFactsJson.size() + 1);
        *requiredBytes = required;
        if (!utf8 || capacity < required) {
            setLastErrorText("reader media facts buffer too small");
            return AMBM_BUFFER_TOO_SMALL;
        }
        std::memcpy(utf8, handle->mediaFactsJson.c_str(), required);
        clearLastError();
        return AMBR_OK;
    } catch (...) {
        setLastErrorText("unexpected exception reading reader media facts");
        return AMBR_INTERNAL_ERROR;
    }
}
