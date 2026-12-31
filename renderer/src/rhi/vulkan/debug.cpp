#include "debug.hpp"

namespace pocketscene::rhi::detail::vulkan {

VkDebugUtilsMessengerCreateInfoEXT VulkanDebug::MessengerInfo() noexcept {
    VkDebugUtilsMessengerCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
    info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    info.pfnUserCallback = &Report;
    info.pUserData = this;
    return info;
}

void VulkanDebug::Attach(VkInstance instance, bool validationLayer) {
    const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    destroy_ = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    const auto info = MessengerInfo();
    VkDebugUtilsMessengerEXT messenger{};
    if (create && destroy_ && create(instance, &info, nullptr, &messenger) == VK_SUCCESS) {
        messenger_ = messenger;
        Log(callback_, LogLevel::Info, LogSource::Vulkan,
            validationLayer ? "VK_LAYER_KHRONOS_validation enabled"
                            : "VK_LAYER_KHRONOS_validation inactive");
    }
}

bool VulkanDebug::Configure(VkInstance instance, VkDevice device, VkQueue queue) {
    device_ = device;
    setName_ = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
        vkGetInstanceProcAddr(instance, "vkSetDebugUtilsObjectNameEXT"));
    begin_ = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
        vkGetInstanceProcAddr(instance, "vkCmdBeginDebugUtilsLabelEXT"));
    end_ = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
        vkGetInstanceProcAddr(instance, "vkCmdEndDebugUtilsLabelEXT"));
    Label(VK_OBJECT_TYPE_QUEUE, queue, "PocketScene graphics queue");
    return messenger_ || setName_ || (begin_ && end_);
}

void VulkanDebug::Detach(VkInstance instance) noexcept {
    if (messenger_) {
        destroy_(instance, messenger_, nullptr);
        messenger_ = VK_NULL_HANDLE;
    }
}

void VulkanDebug::Begin(VkCommandBuffer cmd, const char *label) const noexcept {
    if (begin_ && end_) {
        VkDebugUtilsLabelEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        info.pLabelName = label;
        begin_(cmd, &info);
    }
}
void VulkanDebug::End(VkCommandBuffer cmd) const noexcept {
    if (begin_ && end_) {
        end_(cmd);
    }
}

VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebug::Report(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                   VkDebugUtilsMessageTypeFlagsEXT,
                                                   const VkDebugUtilsMessengerCallbackDataEXT *data,
                                                   void *user) noexcept {
    if (!data || !data->pMessage || !user) {
        return VK_FALSE;
    }
    auto level = severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT     ? LogLevel::Error
                 : severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? LogLevel::Warning
                                                                               : LogLevel::Info;
    Log(static_cast<VulkanDebug *>(user)->callback_, level, LogSource::Vulkan, data->pMessage);
    return VK_FALSE;
}
} // namespace pocketscene::rhi::detail::vulkan
