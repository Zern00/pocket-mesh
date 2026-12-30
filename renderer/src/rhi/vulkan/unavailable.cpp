#include "../storage.hpp"

namespace pocketscene::rhi::detail {
Ref<Storage> OpenVulkanStorage(const DeviceDesc &) {
    throw std::runtime_error("Vulkan backend was not enabled in this build");
}
} // namespace pocketscene::rhi::detail
