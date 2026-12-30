#pragma once
#include "pocketscene/rhi/device.hpp"

namespace pocketscene::rendering {
enum class Output { Shaded, Normals, ObjectId, Depth };
struct PreviewOptions {
    Output output = Output::Shaded;
    float angle = 0;
    unsigned placements = 1;
    bool preferHDR = true;
};
// The CPU mesh survives replacement of the device or surface.
class Preview {
  public:
    Preview();
    ~Preview();
    Preview(const Preview &) = delete;
    Preview &operator=(const Preview &) = delete;
    bool Restore(rhi::Device &) noexcept;
    void Release() noexcept;
    bool Record(rhi::CommandBuffer &, rhi::ImageView &, PreviewOptions = {}) noexcept;
    bool UsesHDR() const noexcept;

  private:
    struct Cache;
    struct Resources;
    std::unique_ptr<Cache> cache_;
    std::unique_ptr<Resources> gpu_;
};
} // namespace pocketscene::rendering
