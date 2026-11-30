#include "MpegTsAacFrames.h"
extern "C" {
#include <libavformat/avio.h>
#include <libavutil/error.h>
}

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace AveMediaBridge::Import {
namespace {

using Emit = std::function<bool(const std::uint8_t*, std::size_t)>;
constexpr std::size_t noHole = std::numeric_limits<std::size_t>::max();
constexpr std::size_t maxPes = 6 + 65535;

class AudioPes {
public:
    explicit AudioPes(const Emit& emit) : emit_(emit) {}
    bool partial = false;
    bool callbackFailed = false;
    bool sawFrame = false;

    bool append(const std::uint8_t* p, std::size_t n, bool gap) {
        if (gap) {
            if (hole_ != noHole) return false;
            hole_ = bytes_.size();
        }
        if (n > maxPes - bytes_.size()) return false;
        bytes_.insert(bytes_.end(), p, p + n);
        return true;
    }

    bool end(bool eof, bool gapAtBoundary) {
        if (bytes_.empty()) return hole_ == noHole;
        const auto* p = bytes_.data();
        const std::size_t actual = bytes_.size();
        if (actual < 9) {
            if (!eof || hole_ != noHole || !sawFrame) return false;
            if (actual < 3 || p[0] != 0 || p[1] != 0 || p[2] != 1 ||
                (actual >= 4 && (p[3] & 0xe0) != 0xc0 && p[3] != 0xbd)) return false;
            partial = true;
            return true;
        }
        if (p[0] != 0 || p[1] != 0 || p[2] != 1 ||
            ((p[3] & 0xe0) != 0xc0 && p[3] != 0xbd) || (p[6] & 0xf0) != 0x80)
            return false;
        const std::size_t declared = 6u + (std::size_t(p[4]) << 8) + p[5];
        const std::size_t payload = 9u + p[8];
        if (actual < payload && eof && sawFrame && declared >= payload && hole_ == noHole) {
            partial = true;
            return true;
        }
        if (declared < payload || actual < payload || actual > declared || hole_ < payload)
            return false;
        const auto missing = declared - actual;
        if (missing && hole_ == noHole && !eof && !gapAtBoundary) return false;
        if (hole_ != noHole && (missing != 184 || eof || gapAtBoundary)) return false;
        const bool partialSuffix = hole_ == noHole && missing && (eof || gapAtBoundary);
        partial |= missing != 0;
        std::size_t pos = payload;
        while (pos < actual) {
            const std::size_t intact = (hole_ != noHole && pos <= hole_) ? hole_ - pos : actual - pos;
            if (intact < 7) {
                if (partialSuffix && p[pos] == 0xff && (intact < 2 || (p[pos + 1] & 0xf6) == 0xf0)) break;
                return false;
            }
            const auto* h = p + pos;
            if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0 || (h[2] >> 6) != 1 ||
                ((h[2] >> 2) & 15) >= 13 || (h[6] & 3)) return false;
            const std::size_t n = ((h[3] & 3u) << 11) | (unsigned(h[4]) << 3) | (h[5] >> 5);
            if (n <= (h[1] & 1 ? 7u : 9u)) return false;
            if (n > intact) {
                if (hole_ == noHole) {
                    if (!partialSuffix || n > declared - pos) return false;
                    break;
                }
                // The intact header fixes the next AU start. If the missing
                // bytes extend beyond it we have lost a header and cannot
                // establish a new boundary by looking for sync in AAC data.
                if (missing > n - intact) return false;
                pos += n - missing;
                hole_ = noHole;
                continue;
            }
            if (!emit_(h, n)) { callbackFailed = true; return false; }
            sawFrame = true;
            pos += n;
        }
        bytes_.clear();
        hole_ = noHole;
        return true;
    }

private:
    const Emit& emit_;
    std::vector<std::uint8_t> bytes_;
    std::size_t hole_ = noHole;
};

int packetWidth(const std::uint8_t* p, std::size_t bytes) {
    int found = 0;
    for (int width : {188, 192}) {
        const auto offset = width - 188;
        if (bytes < std::size_t(offset + 2 * width + 1)) continue;
        bool sync = true;
        for (std::size_t at = offset; at < bytes; at += width) {
            if (p[at] != 0x47) { sync = false; break; }
        }
        if (sync) { if (found) return 0; found = width; }
    }
    return found;
}

} // namespace

TsAacRecovery recoverMpegTsAacFrames(AVIOContext* input, int selectedPid,
    const Emit& emit, const std::function<bool()>& isCanceled) {
    if (!input || !emit || selectedPid <= 0 || selectedPid >= 0x1fff) return TsAacRecovery::Unsupported;
    if (avio_seek(input, 0, SEEK_SET) != 0) return TsAacRecovery::Failed;

    // The common multiple keeps both physical layouts aligned on full reads.
    std::array<std::uint8_t, 188 * 192 * 2> buffer{};
    AudioPes pes(emit);
    int width = 0, previousCc = -1;
    std::array<std::uint8_t, 188> lastPayload{};
    bool havePes = false, reset = false, lastStart = false;
    int lastSize = 0;
    for (;;) {
        if (isCanceled && isCanceled()) return TsAacRecovery::Canceled;
        const int n = avio_read(input, buffer.data(), static_cast<int>(buffer.size()));
        if (n == AVERROR_EOF) break;
        if (n <= 0) return TsAacRecovery::Failed;
        if (!width) width = packetWidth(buffer.data(), (std::min)(std::size_t(n), std::size_t(4096)));
        if (!width) return TsAacRecovery::Unsupported;
        for (int at = 0; at < n; at += width) {
            int size = (std::min)(width, n - at) - (width - 188);
            if (size < 4) break;
            const auto* t = buffer.data() + at + width - 188;
            if (t[0] != 0x47) return TsAacRecovery::Unsupported;
            if ((((t[1] & 31) << 8) | t[2]) != selectedPid) continue;
            const int af = (t[3] >> 4) & 3, cc = t[3] & 15;
            if ((t[1] & 0x80) || (t[3] & 0xc0) || !af) return TsAacRecovery::Unsupported;
            int pos = 4;
            if (af & 2) {
                if (size < 5 || 5 + t[4] > size) return TsAacRecovery::Unsupported;
                pos = 5 + t[4];
                reset |= t[4] && (t[5] & 0x80);
            }
            if (!(af & 1) || pos == size) continue;
            const bool start = (t[1] & 0x40) != 0;
            if (!reset && cc == previousCc && start == lastStart && size - pos == lastSize &&
                std::memcmp(t + pos, lastPayload.data(), lastSize) == 0) continue;
            const bool gap = !reset && previousCc >= 0 && ((previousCc + 1) & 15) != cc;
            // Reconstruct a hole inside one declared PES only for one missing
            // full payload packet. At a new PES realignment is explicit.
            if (gap && !start && ((previousCc + 2) & 15) != cc) return TsAacRecovery::Unsupported;
            pes.partial |= gap;
            previousCc = cc;
            reset = false;
            lastStart = start;
            lastSize = size - pos;
            std::memcpy(lastPayload.data(), t + pos, lastSize);
            if (start) {
                if (!pes.end(false, gap)) return pes.callbackFailed ? TsAacRecovery::Failed : TsAacRecovery::Unsupported;
                havePes = true;
            }
            if (!havePes || !pes.append(t + pos, size - pos, gap && !start)) return TsAacRecovery::Unsupported;
        }
        if (std::size_t(n) != buffer.size()) {
            if (input->error < 0 && input->error != AVERROR_EOF) return TsAacRecovery::Failed;
            if (!avio_feof(input)) return TsAacRecovery::Failed;
            break;
        }
    }
    if (!pes.end(true, false)) return pes.callbackFailed ? TsAacRecovery::Failed : TsAacRecovery::Unsupported;
    if (!pes.sawFrame) return TsAacRecovery::Unsupported;
    return pes.partial ? TsAacRecovery::Partial : TsAacRecovery::Complete;
}

} // namespace AveMediaBridge::Import
