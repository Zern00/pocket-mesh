// Shared WSI path for ANativeWindow and the headless validation tests.
class VulkanScreen final : public Screen {
    struct Slot {
        VkImage image{};
        VkSemaphore present{};
        VkFence shown{};
        bool armed = false;
    };
    struct Generation {
        VkSwapchainKHR chain{};
        std::vector<Slot> slots;
    };
    VulkanDriver &driver;
    VkDevice device;
    void *window;
    VkSurfaceKHR surface{};
    Generation active;
    std::vector<Generation> retired;
    std::uint32_t index = 0, preferred = 3;
    bool held = false;
    bool maintenance = false;
    PFN_vkReleaseSwapchainImagesEXT releaseImages = nullptr;
    VkFence acquiredFence{};
    bool waitAcquire = false;
    SwapchainStatus Status(VkResult result) {
        switch (result) {
        case VK_SUCCESS:
            return SwapchainStatus::Success;
        case VK_SUBOPTIMAL_KHR:
            return SwapchainStatus::Suboptimal;
        case VK_NOT_READY:
        case VK_TIMEOUT:
            return SwapchainStatus::Unavailable;
        case VK_ERROR_OUT_OF_DATE_KHR:
            return SwapchainStatus::OutOfDate;
        case VK_ERROR_SURFACE_LOST_KHR:
            return SwapchainStatus::SurfaceLost;
        case VK_ERROR_DEVICE_LOST:
            driver.storage.Lost();
            return SwapchainStatus::DeviceLost;
        default:
            return SwapchainStatus::Error;
        }
    }
    void Drop(Generation &g) noexcept {
        for (auto &slot : g.slots) {
            if (slot.armed && slot.shown) {
                vkWaitForFences(device, 1, &slot.shown, VK_TRUE, UINT64_MAX);
            }
            if (slot.shown) {
                vkDestroyFence(device, slot.shown, nullptr);
            }
            if (slot.present) {
                vkDestroySemaphore(device, slot.present, nullptr);
            }
        }
        if (g.chain) {
            vkDestroySwapchainKHR(device, g.chain, nullptr);
        }
        g = {};
    }
    void DrainRetired() noexcept {
        for (auto &g : retired) {
            Drop(g);
        }
        retired.clear();
    }
    void WaitAcquired() {
        if (waitAcquire) {
            CheckVk(vkWaitForFences(device, 1, &acquiredFence, VK_TRUE, UINT64_MAX),
                    "Wait acquired image");
            CheckVk(vkResetFences(device, 1, &acquiredFence), "Reset acquire fence");
            waitAcquire = false;
        }
    }
    void Close() noexcept override {
        if (waitAcquire) {
            vkWaitForFences(device, 1, &acquiredFence, VK_TRUE, UINT64_MAX);
        }
        // Without present fences the final detach has no subsequent acquire.
        if (!maintenance) {
            vkQueueWaitIdle(driver.context.queue);
        }
        Drop(active);
        DrainRetired();
        if (acquire) {
            vkDestroySemaphore(device, acquire, nullptr);
        }
        if (acquiredFence) {
            vkDestroyFence(device, acquiredFence, nullptr);
        }
        if (surface) {
            vkDestroySurfaceKHR(driver.context.Instance(), surface, nullptr);
        }
#ifdef __ANDROID__
        ANativeWindow_release(static_cast<ANativeWindow *>(window));
#endif
    }
    SwapchainStatus Configure(Extent2D requested) override {
        auto &ctx = driver.context;
        if (!surface) {
#ifdef __ANDROID__
            VkAndroidSurfaceCreateInfoKHR info{};
            info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
            info.window = static_cast<ANativeWindow *>(window);
            CheckVk(vkCreateAndroidSurfaceKHR(ctx.Instance(), &info, nullptr, &surface),
                    "Android surface");
#else
            Require(ctx.wsi, "Headless WSI unavailable");
            auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
                vkGetInstanceProcAddr(ctx.Instance(), "vkCreateHeadlessSurfaceEXT"));
            Require(create, "Headless surface extension unavailable");
            VkHeadlessSurfaceCreateInfoEXT info{};
            info.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
            CheckVk(create(ctx.Instance(), &info, nullptr, &surface), "Headless surface");
#endif
            VkBool32 supported = 0;
            CheckVk(vkGetPhysicalDeviceSurfaceSupportKHR(ctx.physical, ctx.Family(), surface,
                                                         &supported),
                    "Check present queue");
            Require(supported, "Graphics queue cannot present");
            VkFenceCreateInfo f{};
            f.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            CheckVk(vkCreateFence(device, &f, nullptr, &acquiredFence), "Acquire fence");
        }
        WaitAcquired();
        VkSurfaceCapabilitiesKHR caps{};
        auto status = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx.physical, surface, &caps);
        if (status != VK_SUCCESS) {
            return Status(status);
        }
        Require((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0,
                "Surface needs transfer destination support");
        std::uint32_t n = 0;
        CheckVk(vkGetPhysicalDeviceSurfaceFormatsKHR(ctx.physical, surface, &n, nullptr),
                "Surface formats");
        std::vector<VkSurfaceFormatKHR> formats(n);
        CheckVk(vkGetPhysicalDeviceSurfaceFormatsKHR(ctx.physical, surface, &n, formats.data()),
                "Query surface format");
        auto found = formats.end();
        for (auto f :
             {Format::RGBA8Unorm, Format::BGRA8Unorm, Format::RGBA8Srgb, Format::BGRA8Srgb}) {
            found = std::ranges::find_if(formats, [&](auto a) {
                return a.format == vk::NativeFormat(f) &&
                       a.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
            if (found != formats.end()) {
                format_ = f;
                break;
            }
        }
        Require(found != formats.end(), "Surface has no compatible RGB format");
        VkSwapchainCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        info.surface = surface;
        info.minImageCount = std::max(caps.minImageCount, preferred);
        if (caps.maxImageCount) {
            info.minImageCount = std::min(caps.maxImageCount, info.minImageCount);
        }
        info.imageColorSpace = found->colorSpace;
        info.imageFormat = found->format;
        info.imageExtent = caps.currentExtent;
        if (info.imageExtent.width == UINT32_MAX) {
            info.imageExtent = {
                std::clamp(requested.width, caps.minImageExtent.width, caps.maxImageExtent.width),
                std::clamp(requested.height, caps.minImageExtent.height,
                           caps.maxImageExtent.height)};
        }
        if (!info.imageExtent.width || !info.imageExtent.height) {
            return SwapchainStatus::Unavailable;
        }
        size_ = {info.imageExtent.width, info.imageExtent.height};
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha &
                                                          (~caps.supportedCompositeAlpha + 1u));
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        info.clipped = VK_TRUE;
        info.oldSwapchain = active.chain;
        if (retired.size() >= 3) {
            vkQueueWaitIdle(ctx.queue);
            DrainRetired();
        }
        if (active.chain) {
            retired.push_back(std::exchange(active, {}));
        }
        VkSwapchainKHR chain{};
        status = vkCreateSwapchainKHR(device, &info, nullptr, &chain);
        if (status != VK_SUCCESS) {
            return Status(status);
        }
        active.chain = chain;
        if (maintenance) {
            DrainRetired();
        }
        CheckVk(vkGetSwapchainImagesKHR(device, chain, &n, nullptr), "Count swapchain images");
        std::vector<VkImage> images(n);
        CheckVk(vkGetSwapchainImagesKHR(device, chain, &n, images.data()), "Swapchain images");
        active.slots.resize(n);
        for (unsigned i = 0; i < n; i++) {
            auto &slot = active.slots[i];
            slot.image = images[i];
            VkSemaphoreCreateInfo sem{};
            sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            CheckVk(vkCreateSemaphore(device, &sem, nullptr, &slot.present), "Present semaphore");
            if (maintenance) {
                VkFenceCreateInfo fence{};
                fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                CheckVk(vkCreateFence(device, &fence, nullptr, &slot.shown), "Present fence");
            }
        }
        return SwapchainStatus::Success;
    }
    SwapchainStatus Next() override {
        WaitAcquired();
        if (!acquire) {
            VkSemaphoreCreateInfo sem{};
            sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            CheckVk(vkCreateSemaphore(device, &sem, nullptr, &acquire), "Acquire semaphore");
        }
        auto result =
            vkAcquireNextImageKHR(device, active.chain, 16000000, acquire, acquiredFence, &index);
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            return Status(result);
        }
        held = waitAcquire = true;
        auto &slot = Current();
        if (slot.armed) {
            if (slot.shown) {
                CheckVk(vkWaitForFences(device, 1, &slot.shown, VK_TRUE, UINT64_MAX),
                        "Wait presentation");
                CheckVk(vkResetFences(device, 1, &slot.shown), "Reset presentation");
            } else if (!retired.empty()) {
                WaitAcquired();
                DrainRetired();
            }
            slot.armed = false;
        }
        return Status(result);
    }
    SwapchainStatus Show() override {
        auto &slot = Current();
        VkPresentInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &slot.present;
        info.swapchainCount = 1;
        info.pSwapchains = &active.chain;
        info.pImageIndices = &index;
        VkSwapchainPresentFenceInfoEXT done{};
        if (slot.shown) {
            done.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
            done.swapchainCount = 1;
            done.pFences = &slot.shown;
            info.pNext = &done;
        }
        auto result = vkQueuePresentKHR(driver.context.queue, &info);
        slot.armed = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
        if (!slot.armed) {
            vkQueueWaitIdle(driver.context.queue);
        }
        held = false;
        return Status(result);
    }
    void Release() override {
        if (!held) {
            return;
        }
        WaitAcquired();
        if (acquire) {
            vkDestroySemaphore(device, std::exchange(acquire, VK_NULL_HANDLE), nullptr);
        }
        held = false;
        if (releaseImages) {
            VkReleaseSwapchainImagesInfoEXT release{};
            release.sType = VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_EXT;
            release.swapchain = active.chain;
            release.imageIndexCount = 1;
            release.pImageIndices = &index;
            CheckVk(releaseImages(device, &release), "Release discarded image");
            // A discarded submission signalled its semaphore without a present wait.
            if (submitted) {
                auto &s = Current();
                vkDestroySemaphore(device, s.present, nullptr);
                s.present = {};
                VkSemaphoreCreateInfo sem{};
                sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
                CheckVk(vkCreateSemaphore(device, &sem, nullptr, &s.present),
                        "Replace discarded semaphore");
            }
        } else {
            if (Configure(size_) != SwapchainStatus::Success) {
                target.Reset();
            }
        }
    }

  public:
    VkSemaphore acquire{};
    VulkanScreen(Queue &q, const SwapchainDesc &d, VulkanDriver &owner)
        : Screen(q, d), driver(owner), device(driver.context.device), window(d.window.window),
          preferred(d.imageCount) {
        retired.reserve(3);
#ifdef __ANDROID__
        ANativeWindow_acquire(static_cast<ANativeWindow *>(window));
#endif
        if (driver.storage.Hardware().Supports(Extension::SwapchainMaintenance)) {
            maintenance = true;
            // Mesa 25.0's headless WSI advertises maintenance but invokes a null
            // release hook. Test present fences, retire the chain on discard.
#ifdef __ANDROID__
            releaseImages = driver.context.releaseImages;
#endif
        }
    }
    ~VulkanScreen() override { Detach(); }
    Slot &Current() { return active.slots[index]; }
    std::uint32_t GetImageCount() const noexcept override { return unsigned(active.slots.size()); }
};
std::unique_ptr<Swapchain> VulkanDriver::Window(Queue &q, const SwapchainDesc &d) {
    auto screen = std::make_unique<VulkanScreen>(q, d, *this);
    if (screen->Resize(d.extent) != SwapchainStatus::Success) {
        return {};
    }
    return screen;
}
