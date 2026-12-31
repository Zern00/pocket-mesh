#pragma once
#include "backend.hpp"
#include "pocketscene/rhi/resources.hpp"
#include <memory>
#include <mutex>
#include <thread>

namespace pocketscene::rhi::detail {
class Storage;
Ref<Storage> OpenVulkanStorage(const DeviceDesc &);
Ref<Storage> OpenGlStorage(const DeviceDesc &);
class Driver;
class Screen;
class Recording;
class Node;
class StoredImage;
class StoredView;

// One generation per Device. CPU wrappers retain this small registry after shutdown.
// Only the render thread manipulates the live list, view caches and driver handles.
class Storage : public RefCounted {
  public:
    explicit Storage(LogCallback log) : log_(log) {}
    virtual std::unique_ptr<Driver> OpenDriver() = 0;
    virtual bool SupportsImage(const ImageDesc &) const noexcept = 0;
    void Lost() noexcept { lost_ = true; }
    bool Alive() const noexcept { return !closed_ && !lost_; }
    virtual Ref<Buffer> NewBuffer(const BufferDesc &, std::span<const std::byte>) = 0;
    virtual Ref<Image> NewImage(const ImageDesc &) = 0;
    virtual Ref<ImageView> NewView(StoredImage &, const ImageViewDesc &, bool full) = 0;
    virtual Ref<Sampler> NewSampler(const SamplerDesc &) = 0;
    virtual MemoryStats Stats() const noexcept { return stats_; }
    virtual void Trim() noexcept {}
    virtual bool ExportCache(std::vector<std::byte> &) noexcept { return false; }
    bool IsOwner() const noexcept { return std::this_thread::get_id() == owner_; }
    bool Ready() const noexcept { return IsOwner() && Alive() && Current(); }
    bool Closed() const noexcept { return closed_; }
    const HardwareInfo &Hardware() const noexcept { return hardware_; }
    void Error(std::string_view message) const noexcept;
    void Collect() noexcept;
    void Close() noexcept;
    void Retire(Node *node) noexcept;
    template <class F> auto Create(F make) noexcept -> decltype(make()) {
        if (!Ready()) {
            Error("Resource creation requires a live device on its render thread");
            return {};
        }
        try {
            return make();
        } catch (const DeviceLostError &e) {
            Lost();
            Error(e.what());
        } catch (const std::exception &e) {
            Error(e.what());
        } catch (...) {
            Error("Resource creation failed");
        }
        return {};
    }
    Ref<DescriptorSetLayout> SetLayout(const DescriptorSetLayoutDesc &);
    Ref<PipelineLayout> Pipeline(const PipelineLayoutDesc &);
    Ref<DescriptorSet> Set(Ref<DescriptorSetLayout>);
    void Account(ResourceType type, std::uint64_t size, bool add) noexcept;

  protected:
    virtual void Shutdown() noexcept {}
    virtual bool Current() const noexcept { return true; }
    HardwareInfo hardware_;
    MemoryStats stats_;

  private:
    friend class Node;
    std::atomic_bool lost_{false};
    LogCallback log_;
    const std::thread::id owner_ = std::this_thread::get_id();
    std::mutex mutex_;
    Node *live_ = nullptr, *pending_ = nullptr;
    std::atomic_bool closed_{false};
};

// All links are intrusive so final release and device shutdown never allocate.
class Node {
  public:
    explicit Node(Storage &s) noexcept;
    virtual ~Node();
    virtual void DestroyNative() noexcept {}
    Ref<Storage> storage;

  private:
    friend class Storage;
    Node *next_ = nullptr, *prev_ = nullptr, *pending_ = nullptr;
};

template <class Base> class Managed : public Base, public Node {
  public:
    using Node::Node;
    void SetDebugName(std::string_view name) noexcept final {
        if (!storage->Ready()) {
            return;
        }
        try {
            name_ = name;
            Label(name_);
        } catch (...) {
            storage->Error("Cannot assign resource name");
        }
    }
    std::string_view GetDebugName() const noexcept final { return name_; }

  protected:
    virtual void Label(const std::string &) noexcept {}

  private:
    void OnLastRef() const noexcept final { storage->Retire(const_cast<Managed *>(this)); }
    std::string name_;
};

class StoredBuffer : public Managed<Buffer> {
  public:
    StoredBuffer(Storage &s, BufferDesc desc) : Managed(s), desc_(desc) {}
    unsigned uses = 0;
    bool Mapped() const noexcept { return length_ != 0; }
    const BufferDesc &GetDesc() const noexcept final { return desc_; }
    void *Map(std::uint64_t, std::uint64_t) noexcept final;
    void Unmap() noexcept final;
    void Flush(std::uint64_t, std::uint64_t) noexcept final;
    void Invalidate(std::uint64_t, std::uint64_t) noexcept final;
    bool Write(std::span<const std::byte>, std::uint64_t) noexcept final;

  protected:
    virtual void *MapNative(std::uint64_t, std::uint64_t, bool read) noexcept = 0;
    virtual bool UnmapNative() noexcept = 0;
    virtual bool Sync(std::uint64_t, std::uint64_t, bool read) noexcept = 0;
    BufferDesc desc_;
    std::uint64_t start_ = 0, length_ = 0;

  private:
    void SyncMapped(std::uint64_t, std::uint64_t, bool read) noexcept;
    bool Finish() noexcept;
};
class StoredImage : public Managed<Image> {
  public:
    StoredImage(Storage &s, ImageDesc desc) : Managed(s), desc_(desc) {}
    const ImageDesc &GetDesc() const noexcept final { return desc_; }
    bool presentation = false;
    ImageState GetState() const noexcept final { return state_; }
    Ref<ImageView> GetView(const ImageViewDesc &) noexcept final;

  private:
    friend class StoredView;
    friend class Recording;
    Recording *writer_ = nullptr;
    unsigned readers_ = 0;
    ImageDesc desc_;
    ImageState state_;
    StoredView *full_ = nullptr, *others_ = nullptr;
};
class StoredView : public Managed<ImageView> {
  public:
    StoredView(StoredImage &image, ImageViewDesc desc, bool full);
    ~StoredView() override;
    Image &GetImage() const noexcept final { return *image_; }
    const ImageViewDesc &GetDesc() const noexcept final { return desc_; }
    Extent3D GetExtent() const noexcept final;
    Format GetFormat() const noexcept final { return desc_.format; }
    bool IsSwapchain() const noexcept override { return acquisition != 0; }
    Screen *screen = nullptr;
    std::uint64_t acquisition = 0;
    virtual bool Sampleable() const noexcept { return true; }

  protected:
    Ref<StoredImage> image_;
    ImageViewDesc desc_;
    bool full_;

  private:
    friend class StoredImage;
    StoredView *nextView_ = nullptr;
};
class StoredSampler : public Managed<Sampler> {
  public:
    StoredSampler(Storage &s, SamplerDesc desc) : Managed(s), desc_(desc) {}
    const SamplerDesc &GetDesc() const noexcept final { return desc_; }

  protected:
    SamplerDesc desc_;
};
} // namespace pocketscene::rhi::detail
