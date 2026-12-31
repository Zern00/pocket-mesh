#include "../execution.hpp"
#include "context.hpp"
#include <vk_mem_alloc.h>

namespace pocketscene::rhi::detail {
namespace {
namespace vk = vulkan;
using vk::CheckVk;

class VulkanStorage final : public Storage {
  public:
    explicit VulkanStorage(const DeviceDesc &desc)
        : Storage(desc.logCallback),
          context(std::make_unique<vk::VulkanContext>(desc.logCallback)) {
        context->Initialize(desc.debug, hardware_);
        context->CreateCache(desc.pipelineCacheData);
        InitAllocator();
    }
    ~VulkanStorage() override { ReleaseAllocator(); }
    bool SupportsImage(const ImageDesc &d) const noexcept override {
        return context->SupportsImage(d);
    }
    std::unique_ptr<Driver> OpenDriver() override { return OpenVK(*this, *context); }
    Ref<Buffer> NewBuffer(const BufferDesc &, std::span<const std::byte>) override;
    Ref<Image> NewImage(const ImageDesc &) override;
    Ref<ImageView> NewView(StoredImage &, const ImageViewDesc &, bool) override;
    Ref<Sampler> NewSampler(const SamplerDesc &) override;
    MemoryStats Stats() const noexcept override {
        MemoryStats result = stats_;
        if (!allocator) {
            return result;
        }
        VmaBudget heaps[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(allocator, heaps);
        result.allocatedBytes = result.usedBytes = 0;
        std::uint64_t total = 0;
        for (std::uint32_t i = 0; i < context->memory.memoryHeapCount; ++i) {
            result.allocatedBytes += heaps[i].statistics.blockBytes;
            result.usedBytes += heaps[i].statistics.allocationBytes;
            if (context->memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                total += heaps[i].budget;
            }
        }
        if (Hardware().Supports(Extension::MemoryBudget)) {
            result.budgetBytes = total;
        }
        return result;
    }
    bool ExportCache(std::vector<std::byte> &out) noexcept override {
        try {
            size_t bytes = 0;
            CheckVk(vkGetPipelineCacheData(context->device, context->cache, &bytes, nullptr),
                    "Query pipeline cache size");
            if (bytes < sizeof(context->cacheHeader)) {
                return false;
            }
            std::vector<std::byte> snapshot(bytes);
            CheckVk(
                vkGetPipelineCacheData(context->device, context->cache, &bytes, snapshot.data()),
                "Export pipeline cache");
            snapshot.resize(bytes);
            out.swap(snapshot);
            return true;
        } catch (const DeviceLostError &e) {
            Lost();
            Error(e.what());
        } catch (...) {
            Error("Pipeline cache export failed");
        }
        return false;
    }
    void Trim() noexcept override {
        // VMA retains its last empty block per memory type. Reclaim those blocks
        // only when there are no live allocations.
        if (!stats_.usedBytes && allocator) {
            ReleaseAllocator();
            try {
                InitAllocator();
            } catch (const DeviceLostError &e) {
                Lost();
                Error(e.what());
            } catch (const std::exception &e) {
                Error(e.what());
            } catch (...) {
                Error("VMA initialization after trim failed");
            }
        }
    }
    void Shutdown() noexcept override {
        ReleaseAllocator();
        context.reset();
    }
    std::unique_ptr<vk::VulkanContext> context;
    VmaAllocator allocator = nullptr;
    std::uint32_t samplerCount = 0;

  private:
    void ReleaseAllocator() noexcept {
        if (allocator) {
            vmaDestroyAllocator(std::exchange(allocator, nullptr));
        }
    }
    void InitAllocator() {
        if (allocator) {
            return;
        }
        VmaVulkanFunctions functions{};
        functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        VmaAllocatorCreateInfo info{};
        info.instance = context->Instance();
        info.device = context->device;
        info.physicalDevice = context->physical;
        info.vulkanApiVersion = context->apiVersion;
        info.pVulkanFunctions = &functions;
        if (Hardware().Supports(Extension::MemoryBudget)) {
            info.flags = VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
        }
        VmaAllocator result{};
        CheckVk(vmaCreateAllocator(&info, &result), "vmaCreateAllocator");
        allocator = result;
    }
};

template <class Base> class VulkanResource : public Base {
  public:
    using Base::Base;
    VulkanStorage &Store() const { return static_cast<VulkanStorage &>(*this->storage); }
    VmaAllocator Allocator() const { return Store().allocator; }
    vk::VulkanContext &Context() const { return *Store().context; }
};

class VulkanBuffer final : public VulkanResource<StoredBuffer> {
  public:
    using VulkanResource::VulkanResource;
    VkBuffer handle{};
    VmaAllocation memory{};
    VkDeviceSize bytes = 0;
    void DestroyNative() noexcept override {
        if (!handle) {
            return;
        }
        if (length_) {
            vmaUnmapMemory(Allocator(), memory);
        }
        vmaDestroyBuffer(Allocator(), handle, memory);
        storage->Account(GetType(), bytes, false);
    }
    void Label(const std::string &name) noexcept override {
        Context().debug.Label(VK_OBJECT_TYPE_BUFFER, handle, name);
    }
    bool Ok(VkResult result) const noexcept {
        if (result == VK_ERROR_DEVICE_LOST) {
            storage->Lost();
        }
        return result == VK_SUCCESS;
    }
    void *MapNative(std::uint64_t offset, std::uint64_t, bool) noexcept override {
        void *data = nullptr;
        if (!Ok(vmaMapMemory(Allocator(), memory, &data))) {
            return nullptr;
        }
        return static_cast<std::byte *>(data) + offset;
    }
    bool UnmapNative() noexcept override {
        vmaUnmapMemory(Allocator(), memory);
        return true;
    }
    bool Sync(std::uint64_t offset, std::uint64_t size, bool read) noexcept override {
        return Ok(read ? vmaInvalidateAllocation(Allocator(), memory, offset, size)
                       : vmaFlushAllocation(Allocator(), memory, offset, size));
    }
};
Ref<Buffer> VulkanStorage::NewBuffer(const BufferDesc &d, std::span<const std::byte> data) {
    if (d.size > context->maxBufferSize) {
        throw std::invalid_argument("Vulkan buffer exceeds device limit");
    }
    InitAllocator();
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = d.size;
    if (Contains(d.usage, BufferUsage::Vertex)) {
        info.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if (Contains(d.usage, BufferUsage::Index)) {
        info.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if (Contains(d.usage, BufferUsage::TransferSrc)) {
        info.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if (Contains(d.usage, BufferUsage::TransferDst)) {
        info.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    if (Contains(d.usage, BufferUsage::Uniform)) {
        info.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if (Contains(d.usage, BufferUsage::Storage)) {
        info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    VmaAllocationCreateInfo request{};
    request.usage = d.memory == MemoryUsage::GpuOnly ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE
                                                     : VMA_MEMORY_USAGE_AUTO;
    if (d.memory == MemoryUsage::GpuToCpu) {
        request.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    } else if (d.memory != MemoryUsage::GpuOnly || !data.empty()) {
        request.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    }
    auto buf = MakeRef<VulkanBuffer>(*this, d);
    VmaAllocationInfo allocation{};
    CheckVk(vmaCreateBuffer(allocator, &info, &request, &buf->handle, &buf->memory, &allocation),
            "vmaCreateBuffer");
    buf->bytes = allocation.size;
    Account(ResourceType::Buffer, allocation.size, true);
    if (!data.empty()) {
        CheckVk(vmaCopyMemoryToAllocation(allocator, data.data(), buf->memory, 0, data.size()),
                "Initialize buffer");
    }
    return buf;
}

class VulkanImage final : public VulkanResource<StoredImage> {
  public:
    using VulkanResource::VulkanResource;
    VkImage handle{};
    VmaAllocation memory{};
    VkDeviceSize bytes = 0;
    void DestroyNative() noexcept override {
        if (!handle) {
            return;
        }
        vmaDestroyImage(Allocator(), handle, memory);
        storage->Account(GetType(), bytes, false);
    }
    void Label(const std::string &name) noexcept override {
        Context().debug.Label(VK_OBJECT_TYPE_IMAGE, handle, name);
    }
};
Ref<Image> VulkanStorage::NewImage(const ImageDesc &d) {
    InitAllocator();
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = d.type == ImageType::Image3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.extent = {d.extent.width, d.extent.height, d.extent.depth};
    info.format = vk::NativeFormat(d.format);
    info.usage = vk::NativeUsage(d.usage);
    info.samples = static_cast<VkSampleCountFlagBits>(d.samples);
    info.arrayLayers = d.type == ImageType::Cube ? 6 : d.arrayLayers;
    if (d.type == ImageType::Cube) {
        info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }
    info.mipLevels = d.mipLevels;
    VmaAllocationCreateInfo request{};
    request.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (Contains(d.usage, ImageUsage::TransientAttachment)) {
        request.preferredFlags = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    }
    auto image = MakeRef<VulkanImage>(*this, d);
    VmaAllocationInfo allocation{};
    CheckVk(vmaCreateImage(allocator, &info, &request, &image->handle, &image->memory, &allocation),
            "vmaCreateImage");
    image->bytes = allocation.size;
    Account(ResourceType::Image, allocation.size, true);
    return image;
}

class VulkanView final : public VulkanResource<StoredView> {
  public:
    using VulkanResource::VulkanResource;
    VkImageView handle{};
    void DestroyNative() noexcept override {
        if (handle) {
            vkDestroyImageView(Context().device, handle, nullptr);
        }
    }
    void Label(const std::string &name) noexcept override {
        Context().debug.Label(VK_OBJECT_TYPE_IMAGE_VIEW, handle, name);
    }
};
Ref<ImageView> VulkanStorage::NewView(StoredImage &image, const ImageViewDesc &d, bool full) {
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = static_cast<VulkanImage &>(image).handle;
    info.format = vk::NativeFormat(d.format);
    info.viewType = d.type == ImageViewType::Cube           ? VK_IMAGE_VIEW_TYPE_CUBE
                    : d.type == ImageViewType::Image3D      ? VK_IMAGE_VIEW_TYPE_3D
                    : d.type == ImageViewType::Image2DArray ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                            : VK_IMAGE_VIEW_TYPE_2D;
    auto &r = d.range;
    VkImageAspectFlags mask = r.aspect == ImageAspect::Color   ? VK_IMAGE_ASPECT_COLOR_BIT
                              : r.aspect == ImageAspect::Depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                              : r.aspect == ImageAspect::Stencil
                                  ? VK_IMAGE_ASPECT_STENCIL_BIT
                                  : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    info.subresourceRange = {mask, r.baseMipLevel, r.mipLevelCount, r.baseArrayLayer,
                             r.arrayLayerCount};
    auto view = MakeRef<VulkanView>(image, d, full);
    VkImageView handle{};
    CheckVk(vkCreateImageView(context->device, &info, nullptr, &handle), "vkCreateImageView");
    view->handle = handle;
    return view;
}

class VulkanSampler final : public VulkanResource<StoredSampler> {
  public:
    using VulkanResource::VulkanResource;
    VkSampler handle{};
    void DestroyNative() noexcept override {
        if (handle) {
            vkDestroySampler(Context().device, handle, nullptr);
            --Store().samplerCount;
        }
    }
    void Label(const std::string &name) noexcept override {
        Context().debug.Label(VK_OBJECT_TYPE_SAMPLER, handle, name);
    }
};
Ref<Sampler> VulkanStorage::NewSampler(const SamplerDesc &d) {
    if (samplerCount >= context->limits.maxSamplerAllocationCount) {
        Collect();
        if (samplerCount >= context->limits.maxSamplerAllocationCount) {
            throw std::runtime_error("Sampler limit reached");
        }
    }
    const auto address = [](Wrap w) {
        return w == Wrap::Repeat        ? VK_SAMPLER_ADDRESS_MODE_REPEAT
               : w == Wrap::ClampToEdge ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                        : VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    };
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.minFilter = d.minFilter == Filter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.magFilter = d.magFilter == Filter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.mipmapMode = d.mipFilter == Filter::Nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST
                                                     : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = address(d.wrapU);
    info.addressModeV = address(d.wrapV);
    info.addressModeW = address(d.wrapW);
    info.anisotropyEnable = d.anisotropy > 1;
    info.maxAnisotropy = d.anisotropy;
    info.maxLod = VK_LOD_CLAMP_NONE;
    auto sampler = MakeRef<VulkanSampler>(*this, d);
    VkSampler handle{};
    CheckVk(vkCreateSampler(context->device, &info, nullptr, &handle), "vkCreateSampler");
    sampler->handle = handle;
    ++samplerCount;
    return sampler;
}
} // namespace
VkBuffer VKHandle(Buffer &b) { return static_cast<VulkanBuffer &>(b).handle; }
VkImage VKHandle(Image &im) { return static_cast<VulkanImage &>(im).handle; }
VkSampler VKHandle(Sampler &s) { return static_cast<VulkanSampler &>(s).handle; }
VkImageView VKHandle(ImageView &v) { return static_cast<VulkanView &>(v).handle; }
Ref<Storage> OpenVulkanStorage(const DeviceDesc &desc) { return MakeRef<VulkanStorage>(desc); }
} // namespace pocketscene::rhi::detail
