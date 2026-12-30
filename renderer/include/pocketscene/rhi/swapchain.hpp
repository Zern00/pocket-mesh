#pragma once
#include "pocketscene/rhi/resources.hpp"
#include <memory>
namespace pocketscene::rhi {
struct NativeWindowHandle {
    void *window = nullptr;
};
enum class PresentMode { Fifo, Mailbox, Immediate };
struct SwapchainDesc {
    NativeWindowHandle window;
    Extent2D extent;
    Format format = Format::RGBA8Unorm;
    PresentMode presentMode = PresentMode::Fifo;
    std::uint32_t imageCount = 3;
};
enum class SwapchainStatus {
    Success,
    Suboptimal,
    Unavailable,
    OutOfDate,
    SurfaceLost,
    DeviceLost,
    Error
};
// Render thread only. Present or Discard consumes the acquisition. Destruction
// and move assignment discard any outstanding acquisition while its surface is live.
class SwapchainFrame {
  public:
    SwapchainFrame() = default;
    SwapchainFrame(SwapchainFrame &&) noexcept = default;
    SwapchainFrame &operator=(SwapchainFrame &&) noexcept;
    ~SwapchainFrame();
    explicit operator bool() const noexcept { return bool(view_); }
    ImageView &GetColorView() const noexcept { return *view_; }
    Extent2D GetExtent() const noexcept { return extent_; }

  private:
    friend class Swapchain;
    Ref<ImageView> view_;
    Extent2D extent_;
    std::uint64_t acquisition_ = 0;
};
class Swapchain {
  public:
    virtual ~Swapchain() = default;
    virtual Extent2D GetExtent() const noexcept = 0;
    virtual Format GetFormat() const noexcept = 0;
    virtual PresentMode GetPresentMode() const noexcept = 0;
    // Zero if the platform hides its image count.
    virtual std::uint32_t GetImageCount() const noexcept = 0;
    virtual SwapchainStatus Acquire(SwapchainFrame &) noexcept = 0;
    virtual SwapchainStatus Present(SwapchainFrame &&) noexcept = 0;
    virtual void Discard(SwapchainFrame &&) noexcept = 0;
    virtual SwapchainStatus Resize(Extent2D) noexcept = 0;

  protected:
    static void SetFrame(SwapchainFrame &frame, Ref<ImageView> view, Extent2D extent,
                         std::uint64_t id) noexcept {
        frame.view_ = std::move(view);
        frame.extent_ = extent;
        frame.acquisition_ = id;
    }
    static std::uint64_t Acquisition(const SwapchainFrame &frame) noexcept {
        return frame.acquisition_;
    }
};
} // namespace pocketscene::rhi
