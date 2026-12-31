#include "context.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <vector>

namespace pocketscene::rhi::detail::vulkan {

void CheckVk(VkResult result, const char *operation) {
    if (result == VK_SUCCESS) {
        return;
    }
    auto message = std::string{operation} + " failed (VkResult " + std::to_string(result) + ")";
    if (result == VK_ERROR_DEVICE_LOST) {
        throw DeviceLostError(message);
    }
    throw std::runtime_error(message);
}

namespace {
constexpr const char *requiredExtensions[] = {VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
                                              VK_KHR_IMAGELESS_FRAMEBUFFER_EXTENSION_NAME,
                                              VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME,
                                              VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME};
struct PipelineFeatures {
    VkPhysicalDeviceImagelessFramebufferFeaturesKHR images{};
    VkPhysicalDevicePipelineCreationCacheControlFeaturesEXT control{};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT dynamic{};
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT library{};
    void *Chain(void *tail, bool state, bool gpl) {
        library.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
        dynamic.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
        images.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES_KHR;
        control.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES_EXT;
        if (gpl) {
            library.pNext = tail;
            tail = &library;
        }
        if (state) {
            dynamic.pNext = tail;
            tail = &dynamic;
        }
        images.pNext = tail;
        control.pNext = &images;
        return &control;
    }
};
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
constexpr const char *objectExtensions[] = {
    VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
    VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_EXT_SHADER_OBJECT_EXTENSION_NAME};
#endif

template <typename T, typename Query> std::vector<T> Enumerate(const char *operation, Query query) {
    for (;;) {
        std::uint32_t count = 0;
        CheckVk(query(&count, nullptr), operation);
        if (!count) {
            return {};
        }
        std::vector<T> items(count);
        const auto result = query(&count, items.data());
        if (result != VK_INCOMPLETE) {
            CheckVk(result, operation);
            items.resize(count);
            return items;
        }
    }
}

bool HasExtension(const std::vector<VkExtensionProperties> &extensions, std::string_view name) {
    return std::ranges::any_of(extensions, [&](const auto &e) { return e.extensionName == name; });
}

#ifdef TRACY_ENABLE
TracyVkCtx StartProfiler(VulkanContext &ctx, std::uint32_t family) {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = family;
    VkCommandPool pool{};
    if (vkCreateCommandPool(ctx.device, &poolInfo, nullptr, &pool) != VK_SUCCESS) {
        return nullptr;
    }
    VkCommandBufferAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    info.commandPool = pool;
    info.commandBufferCount = 1;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VkCommandBuffer cmd{};
    TracyVkCtx profiler = nullptr;
    if (vkAllocateCommandBuffers(ctx.device, &info, &cmd) == VK_SUCCESS) {
        profiler = TracyVkContext(ctx.Instance(), ctx.physical, ctx.device, ctx.queue, cmd,
                                  vkGetInstanceProcAddr, vkGetDeviceProcAddr);
    }
    vkDestroyCommandPool(ctx.device, pool, nullptr);
    return profiler;
}
#endif

std::vector<VkExtensionProperties> InstanceExtensions() {
    return Enumerate<VkExtensionProperties>(
        "vkEnumerateInstanceExtensionProperties", [](auto *count, VkExtensionProperties *items) {
            return vkEnumerateInstanceExtensionProperties(nullptr, count, items);
        });
}

constexpr const char *validationName = "VK_LAYER_KHRONOS_validation";

bool HasValidationLayer() {
    const auto layers = Enumerate<VkLayerProperties>("vkEnumerateInstanceLayerProperties",
                                                     vkEnumerateInstanceLayerProperties);
    return std::any_of(layers.begin(), layers.end(), [](const auto &layer) {
        return std::string_view{layer.layerName} == validationName;
    });
}

VkDeviceSize BufferLimit(const VulkanContext &context) {
    VkDeviceSize limit = 0;
    for (std::uint32_t i = 0; i < context.memory.memoryHeapCount; ++i) {
        limit = std::max(limit, context.memory.memoryHeaps[i].size);
    }
    if (context.apiVersion < VK_API_VERSION_1_1) {
        return limit;
    }
    const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        vkGetInstanceProcAddr(context.Instance(), "vkGetPhysicalDeviceProperties2"));
    if (!query) {
        return limit;
    }
    VkPhysicalDeviceMaintenance3Properties allocations{};
    allocations.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES;
    VkPhysicalDeviceProperties2 info{};
    info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    info.pNext = &allocations;
    query(context.physical, &info);
    return std::min(limit, allocations.maxMemoryAllocationSize);
}

} // namespace

void VulkanContext::CreateCache(std::span<const std::byte> data) {
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    // Vulkan stores the version-one header in little endian on our targets.
    if (data.size() >= sizeof(cacheHeader) &&
        std::memcmp(data.data(), &cacheHeader, sizeof(cacheHeader)) == 0) {
        info.initialDataSize = data.size();
        info.pInitialData = data.data();
        auto result = vkCreatePipelineCache(device, &info, nullptr, &cache);
        if (result == VK_SUCCESS) {
            return;
        }
        if (result == VK_ERROR_DEVICE_LOST) {
            CheckVk(result, "Import pipeline cache");
        }
        info.initialDataSize = 0;
        info.pInitialData = nullptr;
    }
    CheckVk(vkCreatePipelineCache(device, &info, nullptr, &cache), "Create pipeline cache");
}
VulkanContext::~VulkanContext() {
    if (!IsOwner()) {
        std::terminate();
    }
    if (device) {
#ifdef TRACY_ENABLE
        if (profiler) {
            TracyVkDestroy(profiler);
        }
#endif
        if (cache) {
            vkDestroyPipelineCache(device, cache, nullptr);
        }
        vkDestroyDevice(device, nullptr);
    }
    if (instance_) {
        debug.Detach(instance_);
        vkDestroyInstance(instance_, nullptr);
    }
}

void VulkanContext::Initialize(DebugMode mode, HardwareInfo &hw) {
    // Android API 24 has only the Vulkan 1.0 entry points in libvulkan.
    const auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (version) {
        CheckVk(version(&apiVersion), "vkEnumerateInstanceVersion");
        apiVersion = std::min(apiVersion, TargetVersion);
    }
    if (apiVersion < TargetVersion) {
        throw std::runtime_error{"Vulkan 1.1 loader required"};
    }
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "PocketScene";
    app.apiVersion = apiVersion;
    const bool layer = mode == DebugMode::Validation && HasValidationLayer();
    hw.device.validationLayer = layer;
    const auto available = InstanceExtensions();
    const bool utils =
        mode != DebugMode::Disabled && HasExtension(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    std::vector<const char *> extensions;
    if (utils) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
#if defined(__ANDROID__)
    wsi = true;
    extensions.push_back("VK_KHR_android_surface");
#elif defined(POCKETSCENE_TEST_WSI)
    wsi = HasExtension(available, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME) &&
          HasExtension(available, VK_KHR_SURFACE_EXTENSION_NAME);
    if (wsi) {
        extensions.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    }
#endif
    if (wsi) {
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    }
    if (wsi && HasExtension(available, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) {
        extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        surfaceKhr_ = HasExtension(available, "VK_KHR_surface_maintenance1");
        surfaceExt_ = HasExtension(available, "VK_EXT_surface_maintenance1");
        if (surfaceKhr_) {
            extensions.push_back("VK_KHR_surface_maintenance1");
        }
        if (surfaceExt_) {
            extensions.push_back("VK_EXT_surface_maintenance1");
        }
    }
    const auto messenger = debug.MessengerInfo();
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (utils) {
        info.pNext = &messenger;
    }
    if (layer) {
        info.enabledLayerCount = 1;
        info.ppEnabledLayerNames = &validationName;
    }
    VkInstance instance{};
    CheckVk(vkCreateInstance(&info, nullptr, &instance), "vkCreateInstance");
    instance_ = instance;
    if (utils) {
        debug.Attach(instance_, layer);
    }
    ChooseAdapter(hw);

    constexpr float priority = 1.0F;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = family_;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    std::vector<const char *> required(std::begin(requiredExtensions),
                                       std::end(requiredExtensions));
    if (extendedState) {
        required.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
    }
    if (fastLink) {
        required.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        required.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
    }
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    required.insert(required.end(), std::begin(objectExtensions), std::end(objectExtensions));
#endif
    if (wsi) {
        required.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{};
    maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
    maintenance.swapchainMaintenance1 = VK_TRUE;
    if (maintenance_) {
        required.push_back(maintenance_);
    }
    if (hw.Supports(Extension::MemoryBudget)) {
        required.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    }
    deviceInfo.pNext = maintenance_ ? &maintenance : nullptr;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    VkPhysicalDeviceShaderObjectFeaturesEXT shader{};
    shader.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT;
    shader.shaderObject = VK_TRUE;
    shader.pNext = maintenance_ ? &maintenance : nullptr;
    VkPhysicalDeviceDynamicRenderingFeaturesKHR rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR;
    rendering.dynamicRendering = VK_TRUE;
    rendering.pNext = &shader;
    deviceInfo.pNext = &rendering;
#endif
    PipelineFeatures pipeline{};
    pipeline.images.imagelessFramebuffer = pipeline.control.pipelineCreationCacheControl = VK_TRUE;
    pipeline.dynamic.extendedDynamicState = extendedState;
    pipeline.library.graphicsPipelineLibrary = fastLink;
    deviceInfo.pNext =
        pipeline.Chain(const_cast<void *>(deviceInfo.pNext), extendedState, fastLink);
    deviceInfo.pEnabledFeatures = &enabled_;
    deviceInfo.enabledExtensionCount = static_cast<std::uint32_t>(required.size());
    deviceInfo.ppEnabledExtensionNames = required.data();
    VkDevice logical{};
    CheckVk(vkCreateDevice(physical, &deviceInfo, nullptr, &logical), "vkCreateDevice");
    device = logical;
    vkGetDeviceQueue(device, family_, 0, &queue);
#ifdef TRACY_ENABLE
    if (hw.Supports(Extension::TimestampQueries)) {
        profiler = StartProfiler(*this, family_);
    }
#endif
    if (maintenance_) {
        const auto *release = std::string_view(maintenance_) == "VK_KHR_swapchain_maintenance1"
                                  ? "vkReleaseSwapchainImagesKHR"
                                  : "vkReleaseSwapchainImagesEXT";
        releaseImages =
            reinterpret_cast<PFN_vkReleaseSwapchainImagesEXT>(vkGetDeviceProcAddr(device, release));
        hw.Enable(rhi::Extension::SwapchainMaintenance, releaseImages != nullptr);
    }
    if (utils) {
        hw.Enable(Extension::DebugUtils, debug.Configure(instance_, device, queue));
    }
}

void VulkanContext::ChooseAdapter(HardwareInfo &hw) {
    auto getFeatures = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        vkGetInstanceProcAddr(instance_, "vkGetPhysicalDeviceFeatures2"));
    if (!getFeatures) {
        throw std::runtime_error{"Missing vkGetPhysicalDeviceFeatures2"};
    }
    const auto devices = Enumerate<VkPhysicalDevice>(
        "vkEnumeratePhysicalDevices", [&](auto *count, VkPhysicalDevice *items) {
            return vkEnumeratePhysicalDevices(instance_, count, items);
        });
    std::string_view missing = "Vulkan 1.1 graphics adapter";
    for (const auto candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        std::uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, families.data());
        std::optional<std::uint32_t> graphics;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (families[i].queueCount && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                graphics = i;
                if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    break;
                }
            }
        }
        if (!graphics) {
            continue;
        }
        if (properties.apiVersion < TargetVersion) {
            continue;
        }
        const auto available = Enumerate<VkExtensionProperties>(
            "vkEnumerateDeviceExtensionProperties", [&](auto *n, VkExtensionProperties *items) {
                return vkEnumerateDeviceExtensionProperties(candidate, nullptr, n, items);
            });
        auto absent = std::ranges::find_if(
            requiredExtensions, [&](auto name) { return !HasExtension(available, name); });
        if (absent != std::end(requiredExtensions)) {
            missing = *absent;
            continue;
        }
        bool dynamic = false, gpl = false;
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
        dynamic = HasExtension(available, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
        gpl = HasExtension(available, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) &&
              HasExtension(available, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
#ifdef POCKETSCENE_TEST_WSI
        if (std::getenv("POCKETSCENE_TEST_STATIC_PIPELINES")) {
            dynamic = gpl = false;
        }
#endif
#endif
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
        bool supported = true;
        for (auto name : objectExtensions) {
            if (!HasExtension(available, name)) {
                missing = name;
                supported = false;
                break;
            }
        }
        if (!supported) {
            continue;
        }
#endif
#ifdef __ANDROID__
        if (!HasExtension(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            missing = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
            continue;
        }
#endif
#ifdef POCKETSCENE_TEST_WSI
        wsi = wsi && HasExtension(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
#endif
        const char *maintenanceName = nullptr;
        if (surfaceKhr_ && HasExtension(available, "VK_KHR_swapchain_maintenance1")) {
            maintenanceName = "VK_KHR_swapchain_maintenance1";
        } else if (surfaceExt_ && HasExtension(available, "VK_EXT_swapchain_maintenance1")) {
            maintenanceName = "VK_EXT_swapchain_maintenance1";
        }
#ifdef POCKETSCENE_TEST_WSI
        if (!wsi || std::getenv("POCKETSCENE_TEST_NO_MAINTENANCE")) {
            maintenanceName = nullptr;
        }
#endif
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{};
        maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
        VkPhysicalDeviceFeatures2 query{};
        query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        query.pNext = maintenanceName ? &maintenance : nullptr;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
        VkPhysicalDeviceShaderObjectFeaturesEXT shader{};
        shader.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT;
        shader.pNext = query.pNext;
        VkPhysicalDeviceDynamicRenderingFeaturesKHR rendering{};
        rendering.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR;
        rendering.pNext = &shader;
        query.pNext = &rendering;
#endif
        PipelineFeatures pipeline{};
        query.pNext = pipeline.Chain(query.pNext, dynamic, gpl);
        getFeatures(candidate, &query);
        if (!pipeline.images.imagelessFramebuffer) {
            missing = "imagelessFramebuffer";
            continue;
        }
        if (!pipeline.control.pipelineCreationCacheControl) {
            missing = "pipelineCreationCacheControl";
            continue;
        }
        extendedState = pipeline.dynamic.extendedDynamicState;
        if (pipeline.library.graphicsPipelineLibrary) {
            VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT lib{};
            lib.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT;
            VkPhysicalDeviceProperties2 props{};
            props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props.pNext = &lib;
            auto getProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                vkGetInstanceProcAddr(instance_, "vkGetPhysicalDeviceProperties2"));
            if (getProps) {
                getProps(candidate, &props);
            }
            fastLink = lib.graphicsPipelineLibraryFastLinking;
        }
        cacheHeader.headerSize = sizeof(cacheHeader);
        cacheHeader.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
        cacheHeader.vendorID = properties.vendorID;
        cacheHeader.deviceID = properties.deviceID;
        std::memcpy(cacheHeader.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE);
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
        if (!shader.shaderObject || !rendering.dynamicRendering) {
            missing = "shaderObject or dynamicRendering";
            continue;
        }
#endif
        maintenance_ = maintenance.swapchainMaintenance1 ? maintenanceName : nullptr;
        enabled_.fillModeNonSolid = query.features.fillModeNonSolid;
        enabled_.samplerAnisotropy = query.features.samplerAnisotropy;
        enabled_.textureCompressionETC2 = query.features.textureCompressionETC2;
        enabled_.textureCompressionASTC_LDR = query.features.textureCompressionASTC_LDR;
        hw.Enable(rhi::Extension::MemoryBudget,
                  HasExtension(available, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME));
        physical = candidate;
        family_ = *graphics;
        limits = properties.limits;
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        apiVersion = std::min(apiVersion, properties.apiVersion);
        maxBufferSize = BufferLimit(*this);
        hw.Enable(Extension::ComputeShader,
                  (families[family_].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0);
        hw.Enable(Extension::TimestampQueries, families[family_].timestampValidBits != 0);
        ReadHardware(hw, properties, enabled_);
        return;
    }
    throw std::runtime_error{"No compatible Vulkan device. Missing " + std::string(missing)};
}

} // namespace pocketscene::rhi::detail::vulkan
