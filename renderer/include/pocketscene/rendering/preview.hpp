#pragma once
#include "pocketscene/rhi/device.hpp"
#include <filesystem>

namespace pocketscene::rendering {
enum class Output { Shaded, Normals, ObjectId, Depth };
struct PreviewOptions {
    Output output = Output::Shaded;
    float angle = 0;
    unsigned placements = 1;
    bool preferHDR = true;
};
struct ImportConfig {
    size_t maxPreparedBytes = 256u << 20;
    size_t maxInFlightBytes = 32u << 20;
    size_t maxUploadBytesPerFrame = 8u << 20;
    // Optional ceiling for the textures of one model, including mipmaps.
    size_t maxTextureBytes = 0;
    unsigned workerCount = 2;
    bool enableModelCache = true;
};
enum class ImportStatus { Idle, Loading, Ready, Failed, Cancelled };
struct ModelStats {
    size_t meshes{}, primitives{}, instances{}, triangles{}, materials{}, textures{},
        textureBytes{};
};
class Preview {
  public:
    explicit Preview(ImportConfig = {});
    // Render thread. PollImport advances one upload batch per call.
    void OpenModel(const std::filesystem::path &) noexcept;
    void CancelImport() noexcept;
    void CloseModel() noexcept;
    ImportStatus PollImport() noexcept;
    ModelStats GetModelStats() const noexcept;
    void TrimMemory() noexcept;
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
