#include "pocketscene/rhi/device.hpp"
#include "execution.hpp"
#include "pocketscene/core/profiling.hpp"
#include <bit>
#include <cmath>
#include <cstdio>

namespace pocketscene::rhi {
void detail::Log(LogCallback sink, LogLevel level, LogSource source,
                 std::string_view text) noexcept {
    try {
        if (sink) {
            sink(level, source, text);
        } else if (level >= LogLevel::Warning) {
            std::fprintf(stderr, "[PocketScene RHI] %.*s\n", static_cast<int>(text.size()),
                         text.data());
        }
    } catch (...) { // A diagnostic callback cannot unwind through the device or driver.
    }
}

namespace {
using detail::Log;
class NativeDevice final : public Device {
  public:
    NativeDevice(DeviceDesc desc, Ref<detail::Storage> storage)
        : desc_(desc), storage_(std::move(storage)), hardware_(storage_->Hardware()),
          queue_(*storage_, desc.framesInFlight) {
        desc_.pipelineCacheData = {};
    }
    ~NativeDevice() override {
        queue_.Close();
        storage_->Close();
    }
    DeviceStatus GetStatus() const noexcept override { return queue_.Status(); }
    const DeviceDesc &GetDesc() const noexcept override { return desc_; }
    const DeviceInfo &GetInfo() const noexcept override { return hardware_.device; }
    const DeviceLimits &GetLimits() const noexcept override { return hardware_.limits; }
    bool SupportsExtension(Extension ext) const noexcept override {
        return hardware_.Supports(ext);
    }
    const FormatProperties &GetFormatProperties(Format fmt) const noexcept override {
        auto i = static_cast<std::size_t>(fmt);
        return hardware_.formats[i < hardware_.formats.size() ? i : 0];
    }
    bool SupportsImage(const ImageDesc &d) const noexcept override {
        const auto &f = GetFormatProperties(d.format);
        const auto [w, h, z] = d.extent;
        if (!w || !h || !z || !d.arrayLayers || !d.mipLevels ||
            d.mipLevels > static_cast<std::uint32_t>(std::bit_width(std::max({w, h, z}))) ||
            d.usage == ImageUsage::None || !Contains(f.supportedUsage, d.usage) ||
            !std::has_single_bit(static_cast<unsigned>(d.samples)) ||
            !Contains(f.supportedSamples, d.samples)) {
            return false;
        }
        if (d.samples != SampleCount::X1 &&
            (d.mipLevels != 1 || d.type == ImageType::Cube || d.type == ImageType::Image3D)) {
            return false;
        }
        if (Contains(d.usage, ImageUsage::TransientAttachment)) {
            constexpr auto allowed = ImageUsage::TransientAttachment | ImageUsage::ColorAttachment |
                                     ImageUsage::DepthStencilAttachment;
            if (!Contains(allowed, d.usage) || d.usage == ImageUsage::TransientAttachment) {
                return false;
            }
        }
        if (d.type != ImageType::Image3D && z != 1) {
            return false;
        }
        if (d.type != ImageType::Image2DArray && d.arrayLayers != 1) {
            return false;
        }
        if (d.type == ImageType::Cube && w != h) {
            return false;
        }
        return d.type >= ImageType::Image2D && d.type <= ImageType::Cube && storage_->Alive() &&
               storage_->SupportsImage(d);
    }
    Ref<Buffer> CreateBuffer(const BufferDesc &d,
                             std::span<const std::byte> data) noexcept override {
        constexpr auto allowed = BufferUsage::Index | BufferUsage::Vertex | BufferUsage::Uniform |
                                 BufferUsage::TransferSrc | BufferUsage::TransferDst |
                                 BufferUsage::Storage;
        if (!Contains(allowed, d.usage) || d.usage == BufferUsage::None || !d.size ||
            !std::in_range<std::ptrdiff_t>(d.size) || data.size() > d.size ||
            d.memory < MemoryUsage::Auto || d.memory > MemoryUsage::GpuToCpu ||
            (Contains(d.usage, BufferUsage::Storage) &&
             !SupportsExtension(Extension::StorageBuffer))) {
            Report("Invalid or unsupported buffer descriptor");
            return {};
        }
        return storage_->Create([&] { return storage_->NewBuffer(d, data); });
    }
    void CollectCompleted() noexcept override {
        if (!storage_->IsOwner()) {
            Report("CollectCompleted requires the render thread");
            return;
        }
        queue_.Collect();
        storage_->Collect();
    }
    void TrimMemory() noexcept override {
        CollectCompleted();
        if (storage_->Ready()) {
            queue_.driver->Trim();
            storage_->Trim();
        }
    }
    bool GetPipelineCacheData(std::vector<std::byte> &data) const noexcept override {
        return storage_->Ready() && storage_->ExportCache(data);
    }
    MemoryStats GetMemoryStats() const noexcept override {
        return storage_->Ready() ? storage_->Stats() : MemoryStats{};
    }
    Ref<Image> CreateImage(const ImageDesc &d) noexcept override {
        if (!SupportsImage(d)) {
            Report("Invalid or unsupported image descriptor");
            return {};
        }
        return storage_->Create([&] { return storage_->NewImage(d); });
    }
    Ref<Sampler> CreateSampler(const SamplerDesc &d) noexcept override {
        auto filter = [](Filter v) { return v == Filter::Nearest || v == Filter::Linear; };
        auto wrap = [](Wrap v) { return v >= Wrap::Repeat && v <= Wrap::MirroredRepeat; };
        if (!filter(d.minFilter) || !filter(d.magFilter) || !filter(d.mipFilter) ||
            !wrap(d.wrapU) || !wrap(d.wrapV) || !wrap(d.wrapW) || !std::isfinite(d.anisotropy) ||
            d.anisotropy < 1 || d.anisotropy > GetLimits().maxSamplerAnisotropy) {
            Report("Invalid sampler descriptor");
            return {};
        }
        return storage_->Create([&] { return storage_->NewSampler(d); });
    }
    Ref<DescriptorSetLayout>
    CreateDescriptorSetLayout(const DescriptorSetLayoutDesc &d) noexcept override {
        return storage_->Create([&] { return storage_->SetLayout(d); });
    }
    Ref<PipelineLayout> CreatePipelineLayout(const PipelineLayoutDesc &d) noexcept override {
        return storage_->Create([&] { return storage_->Pipeline(d); });
    }
    Ref<DescriptorSet> CreateDescriptorSet(Ref<DescriptorSetLayout> layout) noexcept override {
        return storage_->Create([&] { return storage_->Set(std::move(layout)); });
    }
    Ref<Shader> CreateShader(const ShaderDesc &d) noexcept override {
        return storage_->Create([&] { return queue_.driver->Compile(d); });
    }
    std::unique_ptr<Swapchain> CreateSwapchain(const SwapchainDesc &d) noexcept override {
        return storage_->Create([&] { return queue_.driver->Window(queue_, d); });
    }
    CommandBufferPtr CreateCommandBuffer() noexcept override { return queue_.Create(); }
    SubmitStatus Submit(CommandBufferPtr cmd) noexcept override {
        return queue_.Submit(std::move(cmd), nullptr);
    }
    SubmitStatus Submit(CommandBufferPtr cmd, SwapchainFrame &frame) noexcept override {
        return queue_.Submit(std::move(cmd), &frame);
    }

  private:
    void Report(std::string_view msg) const noexcept {
        Log(desc_.logCallback, LogLevel::Error, LogSource::RHI, msg);
    }
    DeviceDesc desc_;
    Ref<detail::Storage> storage_;
    const detail::HardwareInfo &hardware_;
    detail::Queue queue_;
};

std::unique_ptr<Device> Open(const DeviceDesc &desc, Backend backend) noexcept {
    const auto source = backend == Backend::Vulkan ? LogSource::Vulkan : LogSource::OpenGLES;
    try {
        auto storage = backend == Backend::Vulkan ? detail::OpenVulkanStorage(desc)
                                                  : detail::OpenGlStorage(desc);
        return std::make_unique<NativeDevice>(desc, std::move(storage));
    } catch (const std::exception &e) {
        Log(desc.logCallback,
            desc.backend == Backend::Auto && backend == Backend::Vulkan ? LogLevel::Warning
                                                                        : LogLevel::Error,
            source, e.what());
    } catch (...) {
        Log(desc.logCallback, LogLevel::Error, source, "Device creation failed");
    }
    return {};
}
} // namespace

std::unique_ptr<Device> CreateDevice(const DeviceDesc &desc) noexcept {
    PS_PROFILE_SCOPE("RHI CreateDevice");
    if (desc.framesInFlight < 2 || desc.framesInFlight > 3 || desc.debug < DebugMode::Disabled ||
        desc.debug > DebugMode::Validation || desc.backend < Backend::Auto ||
        desc.backend > Backend::OpenGLES) {
        Log(desc.logCallback, LogLevel::Error, LogSource::RHI, "Invalid DeviceDesc");
        return {};
    }
    if (desc.backend != Backend::Auto) {
        return Open(desc, desc.backend);
    }
    if (auto vk = Open(desc, Backend::Vulkan)) {
        return vk;
    }
    Log(desc.logCallback, LogLevel::Info, LogSource::RHI, "Auto: trying OpenGL ES");
    return Open(desc, Backend::OpenGLES);
}
} // namespace pocketscene::rhi
