#pragma once

#include "debug.hpp"

#include <thread>
#ifdef TRACY_ENABLE
#define TRACY_VK_USE_SYMBOL_TABLE
#include <tracy/TracyVulkan.hpp>
#endif

namespace pocketscene::rhi::detail::vulkan {

void CheckVk(VkResult result, const char *operation);
VkFormat NativeFormat(rhi::Format format);
VkImageUsageFlags NativeUsage(rhi::ImageUsage usage);
inline constexpr auto TargetVersion = VK_API_VERSION_1_1;

class VulkanContext final {
  public:
    explicit VulkanContext(LogCallback callback) : debug(callback) {}
    ~VulkanContext();
    VulkanContext(const VulkanContext &) = delete;
    VulkanContext &operator=(const VulkanContext &) = delete;

    void Initialize(DebugMode mode, HardwareInfo &hw);
    [[nodiscard]] VkInstance Instance() const noexcept { return instance_; }
    [[nodiscard]] bool IsOwner() const noexcept { return owner_ == std::this_thread::get_id(); }

    bool wsi = false;
    PFN_vkReleaseSwapchainImagesEXT releaseImages = nullptr;
    bool SupportsImage(const rhi::ImageDesc &desc) const noexcept;
#ifdef TRACY_ENABLE
    TracyVkCtx profiler = nullptr;
#endif
    VulkanDebug debug;
    std::uint32_t Family() const noexcept { return family_; }
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkPipelineCache cache{};
    VkPipelineCacheHeaderVersionOne cacheHeader{};
    bool extendedState = false, fastLink = false;
    void CreateCache(std::span<const std::byte>);

    VkQueue queue{};
    VkPhysicalDeviceLimits limits{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDeviceSize maxBufferSize = 0;
    std::uint32_t apiVersion = VK_API_VERSION_1_0;

  private:
    void ReadHardware(HardwareInfo &, const VkPhysicalDeviceProperties &,
                      const VkPhysicalDeviceFeatures &) const;
    VkPhysicalDeviceFeatures enabled_{};
    const char *maintenance_ = nullptr;
    bool surfaceKhr_ = false, surfaceExt_ = false;
    void ChooseAdapter(HardwareInfo &hw);
    const std::thread::id owner_ = std::this_thread::get_id();
    VkInstance instance_{};
    std::uint32_t family_ = 0;
};

} // namespace pocketscene::rhi::detail::vulkan
