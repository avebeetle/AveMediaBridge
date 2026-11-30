#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

namespace AveMediaBridge::Import {

// Observes bytes already read by the demuxer. A forward probe cannot create a
// continuity break: only the contiguous prefix from byte zero advances state.
class MpegTsAacIntegrity {
public:
    void observe(std::uint64_t offset, const std::uint8_t* data, std::size_t size) noexcept {
        if (!data || !size || offset > nextOffset_ || nextOffset_ - offset >= size) return;
        const auto overlap = static_cast<std::size_t>(nextOffset_ - offset);
        data += overlap;
        size -= overlap;
        nextOffset_ += size;
        if (finished_ || width_ < 0) return;
        if (!width_) {
            const auto take = (std::min)(size, prefix_.size() - prefixSize_);
            std::memcpy(prefix_.data() + prefixSize_, data, take);
            prefixSize_ += take;
            data += take;
            size -= take;
            if (prefixSize_ != prefix_.size()) return;
            detectGeometry();
        }
        if (width_ > 0) consume(data, size);
    }

    void finish(std::uint64_t sourceSize) noexcept {
        if (finished_ || nextOffset_ != sourceSize) return;
        finished_ = true;
        if (!width_) detectGeometry();
        if (width_ > 0 && buffered_ > static_cast<std::size_t>(width_ - 188))
            parse(buffer_.data() + width_ - 188, buffered_ - (width_ - 188));
    }

    const char* incompleteReason(int pid) const noexcept {
        if (pid < 0 || pid >= 8192) return nullptr;
        if (transportErrors_[static_cast<unsigned>(pid)]) return "missing_mpegts_aac_packets";
        const auto& page = pages_[static_cast<unsigned>(pid) / 32];
        if (!page) return nullptr;
        const auto& state = (*page)[static_cast<unsigned>(pid) % 32];
        if (state.missing) return "missing_mpegts_aac_packets";
        if (finished_ && synchronized_ && state.unfinished()) return "truncated_mpegts_aac_frame";
        return nullptr;
    }

    bool allocationFailed() const noexcept { return allocationFailed_; }
    bool incomplete(int pid) const noexcept { return incompleteReason(pid) != nullptr; }

private:
    struct PidState {
        int counter = -1;
        bool lastStart = false;
        bool missing = false;
        bool inPes = false;
        unsigned headerBytes = 0;
        unsigned remaining = 0;
        std::array<std::uint8_t, 6> header{};
        unsigned previousSize = 0;
        std::array<std::uint8_t, 184> previousPayload{};
        bool unfinished() const noexcept {
            return inPes && (headerBytes < header.size() || remaining != 0);
        }
    };

    static bool audioPesPrefix(const std::uint8_t* data, std::size_t size) noexcept {
        static constexpr std::uint8_t prefix[] = {0, 0, 1};
        if (!size || std::memcmp(data, prefix, (std::min)(size, sizeof(prefix))) != 0) return false;
        if (size < 4) return true;
        return (data[3] >= 0xc0 && data[3] <= 0xdf) || data[3] == 0xbd || data[3] == 0xfd;
    }

    bool matches(int width) const noexcept {
        unsigned count = 0;
        for (std::size_t pos = width - 188; pos + 4 <= prefixSize_; pos += width) {
            if (prefix_[pos] != 0x47 || (prefix_[pos + 3] & 0x30) == 0) return false;
            ++count;
        }
        return count >= 2;
    }

    void detectGeometry() noexcept {
        const bool ts = matches(188);
        const bool m2ts = matches(192);
        if (ts == m2ts) { width_ = -1; return; }
        width_ = ts ? 188 : 192;
        consume(prefix_.data(), prefixSize_);
    }

    void consume(const std::uint8_t* data, std::size_t size) noexcept {
        const auto width = static_cast<std::size_t>(width_);
        while (size) {
            if (buffered_ || size < width) {
                const auto take = (std::min)(size, width - buffered_);
                std::memcpy(buffer_.data() + buffered_, data, take);
                buffered_ += take;
                data += take;
                size -= take;
                if (buffered_ < width) return;
                parse(buffer_.data() + width - 188, 188);
                buffered_ = 0;
            } else {
                parse(data + width - 188, 188);
                data += width;
                size -= width;
            }
        }
    }

    static void addPayload(PidState& state, const std::uint8_t* data, std::size_t size) noexcept {
        if (!state.inPes) return;
        if (state.headerBytes < state.header.size()) {
            const auto take = (std::min)(size, state.header.size() - state.headerBytes);
            std::memcpy(state.header.data() + state.headerBytes, data, take);
            state.headerBytes += static_cast<unsigned>(take);
            size -= take;
            if (!audioPesPrefix(state.header.data(), state.headerBytes)) { state.inPes = false; return; }
            if (state.headerBytes < state.header.size()) return;
            state.remaining = (unsigned(state.header[4]) << 8) | state.header[5];
        }
        state.remaining -= static_cast<unsigned>((std::min<std::size_t>)(state.remaining, size));
    }

    void parse(const std::uint8_t* packet, std::size_t size) noexcept {
        if (size < 4 || !synchronized_) return;
        if (packet[0] != 0x47) {
            // After a byte slip, an arbitrary payload byte can look like a PID
            // header on the old grid. Keep only previously proved evidence.
            synchronized_ = false;
            return;
        }
        const auto pid = (unsigned(packet[1] & 31) << 8) | packet[2];
        if (packet[1] & 0x80) transportErrors_.set(pid);
        const bool start = (packet[1] & 0x40) != 0;
        const unsigned flags = (packet[3] >> 4) & 3;
        const bool hasAdaptation = (flags & 2) != 0;
        const bool hasPayload = (flags & 1) != 0;
        const auto offset = !hasAdaptation ? 4u : size >= 5 ? 5u + packet[4] : 188u;
        const bool reset = hasAdaptation && size >= 6 && packet[4] && (packet[5] & 0x80);
        const std::size_t bytes = hasPayload && offset < size ? size - offset : 0;
        const auto* data = bytes ? packet + offset : packet;
        auto& page = pages_[pid / 32];
        auto* state = page ? &(*page)[pid % 32] : nullptr;
        if (!state || state->counter < 0) {
            // Unrelated video, PSI and null packets normally exit here.
            const bool candidate = start && audioPesPrefix(data, bytes);
            if (!candidate && (!state || (!state->inPes && !state->missing))) return;
            if (!page) {
                page.reset(new (std::nothrow) Page{});
                if (!page) { allocationFailed_ = true; return; }
            }
            state = &(*page)[pid % 32];
        }
        if (reset) state->counter = -1;
        if (!bytes) return;
        const int counter = packet[3] & 15;
        if (state->counter >= 0) {
            const bool duplicate = counter == state->counter && state->lastStart == start &&
                bytes == state->previousSize && !std::memcmp(data, state->previousPayload.data(), bytes);
            if (duplicate) return;
            if (counter != ((state->counter + 1) & 15)) state->missing = true;
        }
        state->counter = counter;
        state->lastStart = start;
        state->previousSize = static_cast<unsigned>(bytes);
        std::memcpy(state->previousPayload.data(), data, bytes);
        if (start) {
            if (state->unfinished()) state->missing = true;
            state->inPes = true;
            state->headerBytes = 0;
            state->remaining = 0;
        }
        addPayload(*state, data, bytes);
    }

    using Page = std::array<PidState, 32>;
    std::array<std::unique_ptr<Page>, 256> pages_{};
    std::bitset<8192> transportErrors_;
    std::array<std::uint8_t, 576> prefix_{};
    std::array<std::uint8_t, 192> buffer_{};
    std::uint64_t nextOffset_ = 0;
    std::size_t prefixSize_ = 0;
    std::size_t buffered_ = 0;
    int width_ = 0;
    bool finished_ = false;
    bool allocationFailed_ = false;
    bool synchronized_ = true;
};

}
