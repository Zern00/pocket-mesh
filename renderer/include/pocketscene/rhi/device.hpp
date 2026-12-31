#pragma once
#include "pocketscene/rhi/command_buffer.hpp"
#include "pocketscene/rhi/swapchain.hpp"
namespace pocketscene::rhi {
class Device {
  public:
    virtual ~Device() = default;
    Device(const Device &) = delete;
    Device &operator=(const Device &) = delete;
    virtual DeviceStatus GetStatus() const noexcept = 0;
    virtual const DeviceDesc &GetDesc() const noexcept = 0;
    virtual const DeviceInfo &GetInfo() const noexcept = 0;
    virtual const DeviceLimits &GetLimits() const noexcept = 0;
    virtual bool SupportsExtension(Extension) const noexcept = 0;
    bool SupportsExtensions(std::initializer_list<Extension> all) const noexcept {
        return std::ranges::all_of(all, [this](auto ext) { return SupportsExtension(ext); });
    }
    virtual const FormatProperties &GetFormatProperties(Format) const noexcept = 0;
    virtual bool SupportsImage(const ImageDesc &) const noexcept = 0;
    virtual MemoryStats GetMemoryStats() const noexcept = 0;
    virtual void TrimMemory() noexcept = 0;
    [[nodiscard]] virtual bool
    GetPipelineCacheData(std::vector<std::byte> &data) const noexcept = 0;

    virtual Ref<Buffer> CreateBuffer(const BufferDesc &,
                                     std::span<const std::byte> initial = {}) noexcept = 0;
    virtual Ref<Image> CreateImage(const ImageDesc &) noexcept = 0;
    virtual Ref<Sampler> CreateSampler(const SamplerDesc &) noexcept = 0;
    virtual Ref<Shader> CreateShader(const ShaderDesc &) noexcept = 0;
    virtual Ref<DescriptorSetLayout>
    CreateDescriptorSetLayout(const DescriptorSetLayoutDesc &) noexcept = 0;
    virtual Ref<PipelineLayout> CreatePipelineLayout(const PipelineLayoutDesc &) noexcept = 0;
    virtual Ref<DescriptorSet> CreateDescriptorSet(Ref<DescriptorSetLayout>) noexcept = 0;
    virtual std::unique_ptr<Swapchain> CreateSwapchain(const SwapchainDesc &) noexcept = 0;
    virtual CommandBufferPtr CreateCommandBuffer() noexcept = 0;
    virtual SubmitStatus Submit(CommandBufferPtr) noexcept = 0;
    virtual SubmitStatus Submit(CommandBufferPtr, SwapchainFrame &) noexcept = 0;
    virtual void CollectCompleted() noexcept = 0;

  protected:
    Device() = default;
};
[[nodiscard]] std::unique_ptr<Device> CreateDevice(const DeviceDesc &desc = {}) noexcept;
} // namespace pocketscene::rhi
