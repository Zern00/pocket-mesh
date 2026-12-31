#pragma once

#include "../backend.hpp"

#include <type_traits>
#include <vulkan/vulkan.h>

namespace pocketscene::rhi::detail::vulkan {

class VulkanDebug final {
  public:
    explicit VulkanDebug(LogCallback callback) : callback_(callback) {}
    VkDebugUtilsMessengerCreateInfoEXT MessengerInfo() noexcept;
    void Attach(VkInstance instance, bool validationLayer);
    bool Configure(VkInstance instance, VkDevice device, VkQueue queue);
    void Detach(VkInstance instance) noexcept;

    template <typename Handle>
    void Label(VkObjectType type, Handle handle, const std::string &name) const noexcept {
        if (!setName_ || name.empty() || !handle) {
            return;
        }
        VkDebugUtilsObjectNameInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        info.objectType = type;
        if constexpr (std::is_pointer_v<Handle>) {
            info.objectHandle = reinterpret_cast<std::uintptr_t>(handle);
        } else {
            info.objectHandle = handle;
        }
        info.pObjectName = name.c_str();
        setName_(device_, &info);
    }
    void Begin(VkCommandBuffer cmd, const char *label) const noexcept;
    void End(VkCommandBuffer cmd) const noexcept;

  private:
    static VKAPI_ATTR VkBool32 VKAPI_CALL Report(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                 VkDebugUtilsMessageTypeFlagsEXT types,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *data,
                                                 void *user) noexcept;

    LogCallback callback_;
    VkDebugUtilsMessengerEXT messenger_{};
    PFN_vkDestroyDebugUtilsMessengerEXT destroy_{};
    PFN_vkSetDebugUtilsObjectNameEXT setName_{};
    PFN_vkCmdBeginDebugUtilsLabelEXT begin_{};
    PFN_vkCmdEndDebugUtilsLabelEXT end_{};
    VkDevice device_{};
};

} // namespace pocketscene::rhi::detail::vulkan
