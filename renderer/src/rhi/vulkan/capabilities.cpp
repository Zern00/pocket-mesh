#include "context.hpp"
#include <algorithm>
namespace pocketscene::rhi::detail::vulkan {
namespace {
using F = rhi::Format;
using U = rhi::ImageUsage;
struct Mapping {
    F format;
    VkFormat native;
};
constexpr Mapping mappings[] = {{F::R8Unorm, VK_FORMAT_R8_UNORM},
                                {F::RG8Unorm, VK_FORMAT_R8G8_UNORM},
                                {F::RGBA8Unorm, VK_FORMAT_R8G8B8A8_UNORM},
                                {F::RGBA8Srgb, VK_FORMAT_R8G8B8A8_SRGB},
                                {F::BGRA8Unorm, VK_FORMAT_B8G8R8A8_UNORM},
                                {F::BGRA8Srgb, VK_FORMAT_B8G8R8A8_SRGB},
                                {F::R16Float, VK_FORMAT_R16_SFLOAT},
                                {F::RG16Float, VK_FORMAT_R16G16_SFLOAT},
                                {F::RGBA16Float, VK_FORMAT_R16G16B16A16_SFLOAT},
                                {F::R32Float, VK_FORMAT_R32_SFLOAT},
                                {F::RG32Float, VK_FORMAT_R32G32_SFLOAT},
                                {F::RGBA32Float, VK_FORMAT_R32G32B32A32_SFLOAT},
                                {F::R32Uint, VK_FORMAT_R32_UINT},
                                {F::Depth16, VK_FORMAT_D16_UNORM},
                                {F::Depth24, VK_FORMAT_X8_D24_UNORM_PACK32},
                                {F::Depth32Float, VK_FORMAT_D32_SFLOAT},
                                {F::Depth24Stencil8, VK_FORMAT_D24_UNORM_S8_UINT},
                                {F::ETC2_RGB8, VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK},
                                {F::ETC2_RGBA8, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK},
                                {F::ASTC_4x4, VK_FORMAT_ASTC_4x4_UNORM_BLOCK},
                                {F::ASTC_6x6, VK_FORMAT_ASTC_6x6_UNORM_BLOCK}};
struct Usage {
    U usage;
    VkImageUsageFlagBits native;
};
constexpr Usage usages[] = {
    {U::Sampled, VK_IMAGE_USAGE_SAMPLED_BIT},
    {U::ColorAttachment, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT},
    {U::DepthStencilAttachment, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT},
    {U::Storage, VK_IMAGE_USAGE_STORAGE_BIT},
    {U::TransferSrc, VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
    {U::TransferDst, VK_IMAGE_USAGE_TRANSFER_DST_BIT},
    {U::TransientAttachment, VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT}};
} // namespace
VkFormat NativeFormat(rhi::Format format) {
    auto it = std::ranges::find(mappings, format, &Mapping::format);
    return it == std::end(mappings) ? VK_FORMAT_UNDEFINED : it->native;
}
VkImageUsageFlags NativeUsage(rhi::ImageUsage usage) {
    VkImageUsageFlags result = 0;
    for (auto [bit, flag] : usages) {
        if (Contains(usage, bit)) {
            result |= static_cast<VkImageUsageFlags>(flag);
        }
    }
    return result;
}
bool VulkanContext::SupportsImage(const rhi::ImageDesc &d) const noexcept {
    if (d.samples != rhi::SampleCount::X1 && Contains(d.usage, U::Storage) &&
        !enabled_.shaderStorageImageMultisample) {
        return false;
    }
    const auto usage = NativeUsage(d.usage);
    const bool cube = d.type == rhi::ImageType::Cube;
    VkImageFormatProperties props{};
    auto result = vkGetPhysicalDeviceImageFormatProperties(
        physical, NativeFormat(d.format),
        d.type == rhi::ImageType::Image3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, usage, cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, &props);
    return result == VK_SUCCESS && d.extent.width <= props.maxExtent.width &&
           d.extent.height <= props.maxExtent.height && d.extent.depth <= props.maxExtent.depth &&
           d.mipLevels <= props.maxMipLevels &&
           (cube ? 6U : d.arrayLayers) <= props.maxArrayLayers &&
           (props.sampleCounts & static_cast<unsigned>(d.samples)) != 0;
}

void VulkanContext::ReadHardware(HardwareInfo &hw, const VkPhysicalDeviceProperties &props,
                                 const VkPhysicalDeviceFeatures &enabled) const {
    using E = rhi::Extension;
    hw.device.backend = rhi::Backend::Vulkan;
    hw.device.deviceName = props.deviceName;
    hw.device.apiVersion = "Vulkan 1.1";
    hw.device.driverVersion = std::to_string(props.driverVersion);
    hw.device.deviceId = props.deviceID;
    hw.device.vendorId = props.vendorID;
    hw.device.vendorName = std::to_string(props.vendorID);
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    hw.Enable(E::ShaderObject);
    hw.Enable(E::DynamicRendering);
#endif
    hw.Enable(E::StorageBuffer);
    hw.Enable(E::StorageImage);
    hw.Enable(E::DrawIndirect);
    hw.Enable(E::MultiDrawIndirect, enabled.multiDrawIndirect);
    hw.Enable(E::TextureView);
    hw.Enable(E::IndependentBlend, enabled.independentBlend);
    hw.Enable(E::NonSolidFill, enabled.fillModeNonSolid);
    hw.Enable(E::SamplerAnisotropy, enabled.samplerAnisotropy);
    hw.Enable(E::TextureCompressionETC2, enabled.textureCompressionETC2);
    hw.Enable(E::TextureCompressionASTC, enabled.textureCompressionASTC_LDR);
    auto &l = hw.limits;
    l.maxImageDimension2D = limits.maxImageDimension2D;
    l.maxImageDimension3D = limits.maxImageDimension3D;
    l.maxImageArrayLayers = limits.maxImageArrayLayers;
    l.maxCubeSize = limits.maxImageDimensionCube;
    l.maxColorAttachments = limits.maxColorAttachments;
    l.maxVertexAttributes = limits.maxVertexInputAttributes;
    l.uniformBufferOffsetAlignment = limits.minUniformBufferOffsetAlignment;
    l.storageBufferOffsetAlignment = limits.minStorageBufferOffsetAlignment;
    l.maxUniformBufferRange = limits.maxUniformBufferRange;
    l.maxStorageBufferRange = limits.maxStorageBufferRange;
    if (enabled.samplerAnisotropy) {
        l.maxSamplerAnisotropy = limits.maxSamplerAnisotropy;
    }
    if (hw.Supports(E::ComputeShader)) {
        l.maxComputeWorkGroupInvocations = limits.maxComputeWorkGroupInvocations;
        std::copy_n(limits.maxComputeWorkGroupCount, 3, l.maxComputeWorkGroupCount.begin());
        std::copy_n(limits.maxComputeWorkGroupSize, 3, l.maxComputeWorkGroupSize.begin());
    }
    for (auto [format, native] : mappings) {
        if ((format == F::ETC2_RGB8 || format == F::ETC2_RGBA8) &&
            !enabled.textureCompressionETC2) {
            continue;
        }
        if ((format == F::ASTC_4x4 || format == F::ASTC_6x6) &&
            !enabled.textureCompressionASTC_LDR) {
            continue;
        }
        auto &f = hw.formats[static_cast<std::size_t>(format)];
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, native, &properties);
        auto bits = properties.optimalTilingFeatures;
        f.linearFiltering = (bits & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        f.blending = (bits & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0;
        f.blitSrc = (bits & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0;
        f.blitDst = (bits & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
        for (auto [bit, flag] : usages) {
            if (bit == U::TransientAttachment) {
                continue;
            }
            VkImageFormatProperties image{};
            const auto result = vkGetPhysicalDeviceImageFormatProperties(
                physical, native, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                static_cast<VkImageUsageFlags>(flag), 0, &image);
            if (result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
                continue;
            }
            CheckVk(result, "Query image support");
            f.supportedUsage = f.supportedUsage | bit;
            if (bit == U::ColorAttachment || bit == U::DepthStencilAttachment) {
                f.supportedUsage = f.supportedUsage | U::TransientAttachment;
            }
            f.supportedSamples =
                f.supportedSamples | static_cast<rhi::SampleCount>(image.sampleCounts & 15U);
        }
    }
}
} // namespace pocketscene::rhi::detail::vulkan
