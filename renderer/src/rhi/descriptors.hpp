#pragma once
#include "storage.hpp"
namespace pocketscene::rhi::detail {
template <class T> bool Owns(const Storage &store, const Ref<T> &resource) {
    auto *node = dynamic_cast<Node *>(resource.Get());
    return node && node->storage.Get() == &store;
}
struct NativePipeline {
    virtual ~NativePipeline() = default;
};
class StoredPipeline final : public Managed<PipelineLayout> {
    PipelineLayoutDesc desc_;

  public:
    StoredPipeline(Storage &s, const PipelineLayoutDesc &d) : Managed(s), desc_(d) {}
    const PipelineLayoutDesc &GetDesc() const noexcept override { return desc_; }
    void DestroyNative() noexcept override { native.reset(); }
    std::unique_ptr<NativePipeline> native;
};
class StoredLayout final : public Managed<DescriptorSetLayout> {
    DescriptorSetLayoutDesc desc_;

  public:
    StoredLayout(Storage &s, const DescriptorSetLayoutDesc &d) : Managed(s), desc_(d) {}
    const DescriptorSetLayoutDesc &GetDesc() const noexcept override { return desc_; }
    std::shared_ptr<void> allocator;
    void DestroyNative() noexcept override { allocator.reset(); }
};
class StoredSet final : public Managed<DescriptorSet> {
  public:
    StoredSet(Storage &s, Ref<DescriptorSetLayout> layout)
        : Managed(s), layout_(std::move(layout)) {
        current->layout = static_cast<StoredLayout *>(layout_.Get());
    }
    const DescriptorSetLayout &GetLayout() const noexcept override { return *layout_; }
    bool WriteBuffer(std::uint32_t binding, Ref<Buffer> buffer, std::uint64_t offset,
                     std::uint64_t size, std::uint32_t element) noexcept override {
        auto *b = Find(binding, element);
        if (!b || !Owns(*storage, buffer) ||
            (b->type != DescriptorType::UniformBuffer &&
             b->type != DescriptorType::StorageBuffer)) {
            return Invalid();
        }
        const auto &d = buffer->GetDesc();
        bool uniform = b->type == DescriptorType::UniformBuffer;
        const auto &l = storage->Hardware().limits;
        if (!Contains(d.usage, uniform ? BufferUsage::Uniform : BufferUsage::Storage) ||
            offset >= d.size ||
            offset % (uniform ? l.uniformBufferOffsetAlignment : l.storageBufferOffsetAlignment)) {
            return Invalid();
        }
        if (size == WholeSize) {
            size = d.size - offset;
        }
        if (!size || size > d.size - offset ||
            size > (uniform ? l.maxUniformBufferRange : l.maxStorageBufferRange)) {
            return Invalid();
        }
        return Save({binding, element, buffer, {}, offset, size});
    }
    bool WriteImage(std::uint32_t binding, Ref<ImageView> view, Ref<Sampler> sampler,
                    std::uint32_t element) noexcept override {
        auto *b = Find(binding, element);
        if (!b || !Owns(*storage, view)) {
            return Invalid();
        }
        const auto &image = view->GetImage().GetDesc();
        if (b->type == DescriptorType::CombinedImageSampler) {
            if (!Owns(*storage, sampler) || !Contains(image.usage, ImageUsage::Sampled) ||
                !static_cast<StoredView &>(*view).Sampleable() ||
                image.samples != SampleCount::X1 ||
                view->GetDesc().range.aspect == ImageAspect::DepthStencil) {
                return Invalid();
            }
            const auto &s = sampler->GetDesc();
            const auto &f = storage->Hardware().formats[static_cast<std::size_t>(image.format)];
            if (!f.linearFiltering &&
                (s.minFilter == Filter::Linear || s.magFilter == Filter::Linear ||
                 s.mipFilter == Filter::Linear || s.anisotropy > 1)) {
                return Invalid();
            }
        } else if (b->type != DescriptorType::StorageImage || sampler ||
                   !Contains(image.usage, ImageUsage::Storage) ||
                   view->GetDesc().range.mipLevelCount != 1) {
            return Invalid();
        }
        return Save({binding, element, view, std::move(sampler), 0, 0});
    }

    struct Slot {
        std::uint32_t binding, element;
        Ref<Resource> resource;
        Ref<Sampler> sampler;
        std::uint64_t offset, size;
        bool operator==(const Slot &) const = default;
    };
    struct Version {
        StoredLayout *layout{};
        std::vector<Slot> slots_;
        std::shared_ptr<void> native;
    };
    std::shared_ptr<Version> current = std::make_shared<Version>();
    void DestroyNative() noexcept override { current->native.reset(); }
    const BindingDesc *Find(std::uint32_t binding, std::uint32_t element) const noexcept {
        if (!storage->Ready()) {
            return nullptr;
        }
        for (const auto &b : layout_->GetDesc().bindings) {
            if (b.binding == binding && element < b.count) {
                return &b;
            }
        }
        return nullptr;
    }
    bool Invalid() const noexcept {
        storage->Error("Invalid descriptor binding, device or resource");
        return false;
    }
    bool Save(Slot slot) noexcept {
        try {
            auto i = std::ranges::find_if(current->slots_, [&](const Slot &old) {
                return old.binding == slot.binding && old.element == slot.element;
            });
            if (i != current->slots_.end() && *i == slot) {
                return true;
            }
            auto idx = static_cast<size_t>(i - current->slots_.begin());
            if (current.use_count() != 1) {
                auto fresh = std::make_shared<Version>();
                fresh->slots_ = current->slots_;
                current = std::move(fresh);
            }
            current->layout = static_cast<StoredLayout *>(layout_.Get());
            if (idx == current->slots_.size()) {
                current->slots_.push_back(std::move(slot));
            } else {
                current->slots_[idx] = std::move(slot);
            }
            current->native.reset();
            return true;
        } catch (...) {
            storage->Error("Cannot retain descriptor resources");
            return false;
        }
    }
    Ref<DescriptorSetLayout> layout_;
};

} // namespace pocketscene::rhi::detail
