#pragma once
#include "pocketscene/core/ref.hpp"
#include "pocketscene/rhi/types.hpp"
#include <algorithm>
#include <span>
#include <vector>
namespace pocketscene::rhi {
using pocketscene::MakeRef;
using pocketscene::Ref;
enum class ResourceType {
    Buffer,
    Image,
    ImageView,
    Sampler,
    Shader,
    DescriptorSetLayout,
    DescriptorSet,
    PipelineLayout
};
class Resource : public RefCounted {
  public:
    virtual ResourceType GetType() const noexcept = 0;
    virtual void SetDebugName(std::string_view name) noexcept = 0;
    virtual std::string_view GetDebugName() const noexcept = 0;
};
class ResourceDependencies {
  public:
    [[nodiscard]] bool Add(Ref<Resource> ref) noexcept {
        if (!ref) {
            return false;
        }
        if (Contains(*ref)) {
            return true;
        }
        try {
            refs_.push_back(std::move(ref));
            return true;
        } catch (...) {
            return false;
        }
    }
    bool Contains(const Resource &r) const noexcept {
        return std::ranges::any_of(refs_, [&](const auto &ref) { return ref.Get() == &r; });
    }
    template <class Predicate> void RemoveIf(Predicate pred) {
        std::erase_if(refs_, [&](const auto &ref) { return pred(*ref); });
    }
    void Remove(const Resource &r) noexcept {
        RemoveIf([&](const Resource &item) { return &item == &r; });
    }
    void Clear() noexcept { refs_.clear(); }
    std::size_t Size() const noexcept { return refs_.size(); }
    bool Empty() const noexcept { return refs_.empty(); }

  private:
    std::vector<Ref<Resource>> refs_;
};

struct BufferDesc {
    std::uint64_t size = 0;
    BufferUsage usage = BufferUsage::None;
    MemoryUsage memory = MemoryUsage::Auto;
};
class Buffer : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::Buffer; }
    virtual const BufferDesc &GetDesc() const noexcept = 0;
    virtual void *Map(std::uint64_t offset = 0, std::uint64_t size = WholeSize) noexcept = 0;
    virtual void Unmap() noexcept = 0;
    virtual void Flush(std::uint64_t offset = 0, std::uint64_t size = WholeSize) noexcept = 0;
    virtual void Invalidate(std::uint64_t offset = 0, std::uint64_t size = WholeSize) noexcept = 0;
    virtual bool Write(std::span<const std::byte>, std::uint64_t offset = 0) noexcept = 0;
};
struct ImageViewDesc {
    bool operator==(const ImageViewDesc &) const = default;
    ImageViewType type = ImageViewType::Auto;
    Format format = Format::Undefined;
    ImageSubresourceRange range{};
};
class Image;
class ImageView : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::ImageView; }
    virtual bool IsSwapchain() const noexcept { return false; }
    virtual Image &GetImage() const noexcept = 0;
    virtual const ImageViewDesc &GetDesc() const noexcept = 0;
    virtual Extent3D GetExtent() const noexcept = 0;
    virtual Format GetFormat() const noexcept = 0;
};
class Image : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::Image; }
    virtual const ImageDesc &GetDesc() const noexcept = 0;
    virtual ImageState GetState() const noexcept = 0;
    ImageLayout GetLayout() const noexcept { return GetState().layout; }
    virtual Ref<ImageView> GetView(const ImageViewDesc &desc = {}) noexcept = 0;
};
enum class Filter { Nearest, Linear };
enum class Wrap { Repeat, ClampToEdge, MirroredRepeat };
struct SamplerDesc {
    Filter minFilter = Filter::Linear, magFilter = Filter::Linear, mipFilter = Filter::Linear;
    Wrap wrapU = Wrap::Repeat, wrapV = Wrap::Repeat, wrapW = Wrap::Repeat;
    float anisotropy = 1;
};
class Sampler : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::Sampler; }
    virtual const SamplerDesc &GetDesc() const noexcept = 0;
};
enum class DescriptorType { UniformBuffer, CombinedImageSampler, StorageBuffer, StorageImage };
struct BindingDesc {
    std::uint32_t binding;
    DescriptorType type;
    ShaderStage stages;
    std::uint32_t count = 1;
};
struct DescriptorSetLayoutDesc {
    std::vector<BindingDesc> bindings;
};
class DescriptorSetLayout : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::DescriptorSetLayout; }
    virtual const DescriptorSetLayoutDesc &GetDesc() const noexcept = 0;
};
struct PipelineLayoutDesc {
    std::vector<Ref<DescriptorSetLayout>> sets;
    std::uint32_t pushConstantSize = 0;
};
class PipelineLayout : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::PipelineLayout; }
    virtual const PipelineLayoutDesc &GetDesc() const noexcept = 0;
};
class DescriptorSet : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::DescriptorSet; }
    virtual const DescriptorSetLayout &GetLayout() const noexcept = 0;
    virtual bool WriteBuffer(std::uint32_t binding, Ref<Buffer>, std::uint64_t offset = 0,
                             std::uint64_t size = WholeSize,
                             std::uint32_t element = 0) noexcept = 0;
    virtual bool WriteImage(std::uint32_t binding, Ref<ImageView>, Ref<Sampler> sampler = {},
                            std::uint32_t element = 0) noexcept = 0;
};
struct ShaderBinding {
    std::uint32_t set;
    BindingDesc desc;
    std::string_view name;
    std::uint32_t blockSize = 0;
    std::uint32_t glSlot = 0;
};
struct ShaderReflection {
    std::span<const ShaderBinding> bindings;
    std::uint32_t pushConstantSize = 0;
    std::string_view pushBlock{};
};
struct ShaderAsset {
    ShaderStage stage;
    std::span<const std::uint32_t> spirv;
    std::string_view glslES;
    ShaderReflection reflection;
    std::string_view flattenedES{};
};
struct ShaderDesc {
    ShaderAsset asset;
    Ref<PipelineLayout> layout;
};
class Shader : public Resource {
  public:
    ResourceType GetType() const noexcept final { return ResourceType::Shader; }
    virtual ShaderStage GetStage() const noexcept = 0;
    virtual const PipelineLayout &GetLayout() const noexcept = 0;
};
} // namespace pocketscene::rhi
