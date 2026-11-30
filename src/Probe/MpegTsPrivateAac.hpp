#pragma once

#include "PresentationBudgetPolicy.hpp"

namespace AveMediaBridge::Probe {

// Called only after ordinary audio discovery found no track. On success the
// selected PMT stream has verified AAC parameters and an exact decoded length.
TotalPresentationEvidence discoverShortPrivateAac(AVFormatContext* format);

} // namespace AveMediaBridge::Probe
