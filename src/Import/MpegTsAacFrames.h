#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

struct AVIOContext;

namespace AveMediaBridge::Import {

enum class TsAacRecovery { Complete, Partial, Unsupported, Canceled, Failed };

// Replays the bound input only after damage is suspected. A frame callback can
// run before the final verdict; the caller must discard a failed session.
TsAacRecovery recoverMpegTsAacFrames(
    AVIOContext* input, int selectedPid,
    const std::function<bool(const std::uint8_t*, std::size_t)>& onFrame,
    const std::function<bool()>& isCanceled);

} // namespace AveMediaBridge::Import
