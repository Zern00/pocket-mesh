#pragma once
#include "pocketscene/rhi/rendering_state.hpp"
#include <functional>
#include <memory>
namespace pocketscene::rhi {
enum class CompletionStatus { Success, Cancelled, DeviceLost, Error };
enum class SubmitStatus { Success, InvalidCommandBuffer, OutOfMemory, DeviceLost, Error };
enum class CommandBufferState { Initial, Recording, Executable, Pending, Invalid };
using CompletionCallback = std::function<void(CompletionStatus)>;
struct ImageBarrier {
    Image *image;
    ImageState before, after;
    ImageSubresourceRange range = {};
};
struct BufferBarrier {
    Buffer *buffer;
    BufferState before, after;
    std::uint64_t offset = 0, size = WholeSize;
};
struct ImageRegion {
    ImageAspect aspect = ImageAspect::Auto;
    std::uint32_t mipLevel = 0, layer = 0;
    std::uint32_t x = 0, y = 0, z = 0;
    Extent3D extent{};
    std::uint64_t bufferOffset = 0, rowPitch = 0;
};
// Render thread only, including cancellation and destruction. Borrowed input is consumed or
// retained before returning.
class CommandBuffer {
  public:
    virtual ~CommandBuffer() = default;
    CommandBuffer(const CommandBuffer &) = delete;
    CommandBuffer &operator=(const CommandBuffer &) = delete;
    virtual CommandBufferState GetState() const noexcept = 0;
    virtual void Begin() noexcept = 0;
    virtual void End() noexcept = 0;
    [[nodiscard]] virtual bool OnComplete(CompletionCallback) noexcept = 0;
    virtual void BeginRendering(const RenderingInfo &) noexcept = 0;
    virtual void EndRendering() noexcept = 0;
    virtual void SetRenderingState(const RenderingState &) noexcept = 0;
    virtual void SetViewport(Viewport) noexcept = 0;
    virtual void SetScissor(Scissor) noexcept = 0;
    virtual void SetVertexInput(VertexInput) noexcept = 0;
    virtual void BindShaders(std::span<const Ref<Shader>>) noexcept = 0;
    void BindShaders(std::initializer_list<Ref<Shader>> stages) noexcept {
        BindShaders(std::span{stages});
    }
    virtual void BindDescriptorSet(std::uint32_t set, Ref<DescriptorSet>) noexcept = 0;
    virtual void BindVertexBuffer(std::uint32_t slot, Ref<Buffer>,
                                  std::uint64_t offset = 0) noexcept = 0;
    virtual void BindIndexBuffer(Ref<Buffer>, IndexType, std::uint64_t offset = 0) noexcept = 0;
    virtual void SetPushConstants(std::span<const std::byte> data) noexcept = 0;
    template <class T>
        requires(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T> &&
                 !std::convertible_to<const T &, std::span<const std::byte>>)
    void SetPushConstants(const T &value) noexcept {
        static_assert(sizeof(T) <= 128);
        SetPushConstants(std::span<const std::byte>{std::as_bytes(std::span{&value, 1})});
    }
    virtual void Draw(std::uint32_t count, std::uint32_t instances = 1,
                      std::uint32_t first = 0) noexcept = 0;
    virtual void DrawIndexed(std::uint32_t count, std::uint32_t instances = 1,
                             std::uint32_t first = 0, std::int32_t vertexOffset = 0) noexcept = 0;
    virtual void Dispatch(std::uint32_t x, std::uint32_t y = 1, std::uint32_t z = 1) noexcept = 0;
    virtual void SetBarriers(std::span<const ImageBarrier>,
                             std::span<const BufferBarrier>) noexcept = 0;
    void SetImageBarrier(const ImageBarrier &b) noexcept { SetBarriers({&b, 1}, {}); }
    void SetBufferBarrier(const BufferBarrier &b) noexcept { SetBarriers({}, {&b, 1}); }
    virtual void Transition(Image &, ImageState) noexcept = 0;
    virtual void Transition(Image &, ImageLayout) noexcept = 0;
    virtual void CopyBuffer(Buffer &, Buffer &, std::uint64_t size, std::uint64_t srcOffset = 0,
                            std::uint64_t dstOffset = 0) noexcept = 0;
    virtual void CopyBufferToImage(Buffer &, Image &, const ImageRegion &) noexcept = 0;
    virtual void CopyImageToBuffer(Image &, Buffer &, const ImageRegion &) noexcept = 0;
    virtual void CopyImage(Image &, Image &, const ImageRegion &src,
                           const ImageRegion &dst) noexcept = 0;
    virtual void BlitImage(Image &, Image &, const ImageRegion &src, const ImageRegion &dst,
                           Filter) noexcept = 0;
    virtual void UploadBuffer(Buffer &, std::span<const std::byte>,
                              std::uint64_t offset = 0) noexcept = 0;
    virtual void UploadImage(Image &, std::span<const std::byte>, const ImageRegion &) noexcept = 0;
    virtual void GenerateMipmaps(Image &) noexcept = 0;
    virtual void BeginDebugGroup(std::string_view) noexcept = 0;
    virtual void EndDebugGroup() noexcept = 0;

  protected:
    CommandBuffer() = default;
};
using CommandBufferPtr = std::unique_ptr<CommandBuffer>;
} // namespace pocketscene::rhi
