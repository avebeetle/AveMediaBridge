#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

namespace AveMediaBridge::Import {

// Both passes hash the same ordered, length-delimited AAC packets. Staging
// avoids a cryptographic provider call for each small ADTS access unit.
class MpegTsAacPrefix {
public:
    MpegTsAacPrefix() = default;
    MpegTsAacPrefix(const MpegTsAacPrefix&) = delete;
    MpegTsAacPrefix& operator=(const MpegTsAacPrefix&) = delete;
    ~MpegTsAacPrefix() {
        if (hash_) BCryptDestroyHash(hash_);
        if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0);
    }

    bool start() noexcept {
        batch_.reset(new (std::nothrow) Batch);
        return batch_ &&
            BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
            createHash();
    }

    bool record(const uint8_t* data, size_t size) noexcept {
        if (!addUnit(data, size)) return false;
        ++units_;
        return true;
    }

    bool beginReplay() noexcept {
        if (!units_) return true;
        if (!finishHash(expected_)) return false;
        BCryptDestroyHash(hash_);
        hash_ = nullptr;
        return createHash();
    }

    bool hasPrefix() const noexcept { return handled_ < units_; }
    bool match(const uint8_t* data, size_t size) noexcept {
        if (!addUnit(data, size)) return false;
        if (++handled_ < units_) return true;
        Digest actual{};
        return finishHash(actual) && actual == expected_;
    }

private:
    using Batch = std::array<uint8_t, 32768>;
    using Digest = std::array<uint8_t, 32>;
    bool createHash() noexcept {
        return BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) >= 0;
    }
    bool flush() noexcept {
        if (!filled_) return true;
        if (BCryptHashData(hash_, batch_->data(), static_cast<ULONG>(filled_), 0) < 0) return false;
        filled_ = 0;
        return true;
    }
    bool finishHash(Digest& out) noexcept {
        return flush() &&
            BCryptFinishHash(hash_, out.data(), static_cast<ULONG>(out.size()), 0) >= 0;
    }
    bool addUnit(const uint8_t* data, size_t size) noexcept {
        const auto capacity = batch_->size();
        if (capacity - filled_ < sizeof(size) && !flush()) return false;
        std::memcpy(batch_->data() + filled_, &size, sizeof(size));
        filled_ += sizeof(size);
        while (size) {
            if (filled_ == capacity && !flush()) return false;
            const auto space = capacity - filled_;
            const auto take = size < space ? size : space;
            std::memcpy(batch_->data() + filled_, data, take);
            filled_ += take;
            data += take;
            size -= take;
        }
        return true;
    }

    std::unique_ptr<Batch> batch_;
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    Digest expected_{};
    size_t filled_ = 0;
    uint64_t units_ = 0;
    uint64_t handled_ = 0;
};

} // namespace AveMediaBridge::Import
