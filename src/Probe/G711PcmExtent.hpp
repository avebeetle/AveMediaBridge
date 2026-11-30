#pragma once

#include "PhysicalPcmExtent.hpp"

namespace AveMediaBridge::Probe {

PcmExtent inspectG711PcmExtent(const PcmExtentInput& input, const std::function<bool()>& continueImport);

} // namespace AveMediaBridge::Probe
