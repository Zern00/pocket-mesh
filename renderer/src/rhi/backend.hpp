#pragma once
#include "pocketscene/rhi/types.hpp"
#include <stdexcept>

namespace pocketscene::rhi::detail {
// Backends populate this once during device initialization.
struct HardwareInfo {
    DeviceInfo device;
    DeviceLimits limits;
    ExtensionSet extensions;
    std::uint32_t glStorageBindings = 0, glImageUnits = 0;
    std::array<FormatProperties, static_cast<std::size_t>(Format::Count)> formats{};
    void Enable(Extension ext, bool available = true) noexcept {
        extensions[static_cast<std::size_t>(ext)] = available;
    }
    bool Supports(Extension ext) const noexcept {
        const auto i = static_cast<std::size_t>(ext);
        return i < extensions.size() && extensions[i];
    }
};
struct DeviceLostError final : std::runtime_error {
    using std::runtime_error::runtime_error;
};
void Log(LogCallback sink, LogLevel level, LogSource source, std::string_view text) noexcept;
} // namespace pocketscene::rhi::detail
