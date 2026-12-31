#pragma once
#include "descriptors.hpp"
#include "pocketscene/rhi/device.hpp"
#include <cstring>
#include <stdexcept>

namespace pocketscene::rhi::detail {
namespace gles3 {
class EglContext;
class GlDebug;
} // namespace gles3
namespace vulkan {
class VulkanContext;
}

inline void Require(bool value, const char *message) {
    if (!value) {
        throw std::invalid_argument(message);
    }
}
struct Binding {
    std::uint32_t set;
    BindingDesc desc;
    std::string name;
    std::uint32_t blockSize, glSlot;
};
class ProgramStage : public Managed<Shader> {
  public:
    ProgramStage(Storage &, const ShaderDesc &);
    ShaderStage GetStage() const noexcept final { return stage; }
    const PipelineLayout &GetLayout() const noexcept final { return *layout; }
    ShaderStage stage;
    Ref<PipelineLayout> layout;
    std::vector<Binding> bindings;
    std::string pushBlock;
    std::uint32_t pushSize;
};

enum class Op {
    BeginPass,
    EndPass,
    State,
    Viewport,
    Scissor,
    Input,
    Shaders,
    Descriptors,
    Vertex,
    Index,
    Push,
    Draw,
    DrawIndexed,
    Dispatch,
    ImageBarrier,
    BufferBarrier,
    CopyBuffer,
    Upload,
    Read,
    Blit,
    Mips,
    Debug,
    EndDebug,
    Output
};
struct Attachment {
    ImageView *view = nullptr, *resolve = nullptr;
    LoadOp load{};
    StoreOp store{};
    ClearColor clear{};
};
struct Pass {
    Rect2D area{};
    Attachment colors[8]{};
    std::uint32_t count = 0;
    Attachment depth{}, stencil{};
    float clearDepth = 0;
    std::uint32_t clearStencil = 0;
    bool readOnly = false;
    SampleCount samples = SampleCount::X1;
};
struct Input {
    std::uint32_t bindingCount = 0, attributeCount = 0;
    VertexBinding bindings[16]{};
    VertexAttribute attributes[16]{};
};
struct Stages {
    ProgramStage *vertex = nullptr, *fragment = nullptr, *compute = nullptr;
};
struct Descriptors {
    std::uint32_t index;
    StoredSet::Version *set;
};
struct Vertex {
    std::uint32_t index;
    Buffer *buffer;
    std::uint64_t offset;
};
struct Index {
    Buffer *buffer;
    IndexType type;
    std::uint64_t offset;
};
struct Push {
    std::uint32_t size;
    std::byte data[128];
};
struct DrawArgs {
    std::uint32_t count, instances, first;
    std::int32_t offset;
};
struct DispatchArgs {
    std::uint32_t x, y, z;
};
struct Copy {
    Buffer *src, *dst;
    std::uint64_t size, from, to;
};
struct Transfer {
    Buffer *buffer;
    Image *image;
    ImageRegion region;
};
struct Blit {
    Image *src, *dst;
    ImageRegion from, to;
    Filter filter;
    bool copy;
};
struct Label {
    char text[128];
};

template <class T> T Read(std::span<const std::byte> data) {
    static_assert(std::is_trivially_copyable_v<T>);
    Require(sizeof(T) == data.size(), "Invalid command payload");
    T value;
    std::memcpy(&value, data.data(), sizeof(T));
    return value;
}
std::uint32_t PixelBytes(Format);
class Encoder {
  public:
    virtual ~Encoder() = default;
    virtual void Begin() = 0;
    virtual void Encode(Op, std::span<const std::byte>) = 0;
    virtual void End() = 0;
    virtual void Submit(Screen *) = 0;
    virtual bool Complete(bool wait) = 0;
    virtual void ReleaseRecording() noexcept {}
    bool started = false;
};

class Queue;
class Driver {
  public:
    virtual ~Driver() = default;
    virtual void Trim() noexcept {}
    virtual Ref<Shader> Compile(const ShaderDesc &) = 0;
    virtual std::unique_ptr<Encoder> CreateEncoder() = 0;
    virtual std::unique_ptr<Swapchain> Window(Queue &, const SwapchainDesc &);
};
std::unique_ptr<Driver> OpenGL(Storage &, gles3::EglContext &, gles3::GlDebug &);
std::unique_ptr<Driver> OpenVK(Storage &, vulkan::VulkanContext &);

class Queue {
  public:
    Queue(Storage &, std::uint32_t);
    ~Queue();
    DeviceStatus Status() const noexcept {
        if (closing_ || storage.Closed()) {
            return DeviceStatus::ShuttingDown;
        }
        return storage.Alive() ? DeviceStatus::Ready : DeviceStatus::Lost;
    }
    CommandBufferPtr Create() noexcept;
    SubmitStatus Submit(CommandBufferPtr, SwapchainFrame *) noexcept;
    void Collect(bool wait = false) noexcept;
    void Close() noexcept;
    Storage &storage;
    std::unique_ptr<Driver> driver;
    Screen *screen = nullptr;

  private:
    friend class Recording;
    void FinishFirst(bool wait);
    void Fail() noexcept;
    std::uint32_t capacity_;
    bool closing_ = false;
    std::vector<Recording *> active_;
    std::vector<CommandBufferPtr> pending_;
    std::vector<std::unique_ptr<Encoder>> spare_;
};

// Surface-specific APIs never appear in a public frame. A generation owns its
// intermediate target. Each acquisition has a fresh, expiring view.
class Screen : public Swapchain {
  public:
    Screen(Queue &, const SwapchainDesc &);
    ~Screen() override;
    Extent2D GetExtent() const noexcept final { return size_; }
    Format GetFormat() const noexcept final { return format_; }
    PresentMode GetPresentMode() const noexcept final { return PresentMode::Fifo; }
    std::uint32_t GetImageCount() const noexcept override { return 0; }
    SwapchainStatus Acquire(SwapchainFrame &) noexcept final;
    SwapchainStatus Present(SwapchainFrame &&) noexcept final;
    void Discard(SwapchainFrame &&) noexcept final;
    SwapchainStatus Resize(Extent2D) noexcept final;
    bool Matches(SwapchainFrame &, StoredView *) const;
    virtual void Close() noexcept = 0;
    void Detach() noexcept;
    bool submitted = false;
    Ref<Image> target;

  protected:
    virtual Ref<Image> CreateTarget(const ImageDesc &desc) {
        return queue_->storage.NewImage(desc);
    }
    virtual SwapchainStatus Configure(Extent2D) = 0;
    virtual SwapchainStatus Next() = 0;
    virtual SwapchainStatus Show() = 0;
    virtual void Release() = 0;
    Queue *queue_;
    Extent2D size_{};
    Format format_ = Format::RGBA8Unorm;

  private:
    void Invalidate() noexcept;
    SwapchainStatus Failure(const DeviceLostError &) noexcept;
    std::uint64_t id_ = 0;
    Ref<ImageView> view_;
};
} // namespace pocketscene::rhi::detail
