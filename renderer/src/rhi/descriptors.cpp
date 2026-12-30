#include "descriptors.hpp"
namespace pocketscene::rhi::detail {
namespace {
template <class Base, class Desc> class Layout final : public Managed<Base> {
  public:
    Layout(Storage &s, const Desc &d) : Managed<Base>(s), desc_(d) {}
    const Desc &GetDesc() const noexcept override { return desc_; }

  private:
    Desc desc_;
};
} // namespace
Ref<DescriptorSetLayout> Storage::SetLayout(const DescriptorSetLayoutDesc &desc) {
    for (auto it = desc.bindings.begin(); it != desc.bindings.end(); ++it) {
        if (!it->count || it->stages == ShaderStage::None ||
            !Contains(ShaderStage::All, it->stages) || it->type < DescriptorType::UniformBuffer ||
            it->type > DescriptorType::StorageImage ||
            (it->type == DescriptorType::StorageImage &&
             !Hardware().Supports(Extension::StorageImage)) ||
            (it->type == DescriptorType::StorageBuffer &&
             !Hardware().Supports(Extension::StorageBuffer)) ||
            std::any_of(desc.bindings.begin(), it,
                        [&](const auto &b) { return b.binding == it->binding; })) {
            Error("Invalid, unsupported or duplicate layout binding");
            return {};
        }
    }
    return MakeRef<Layout<DescriptorSetLayout, DescriptorSetLayoutDesc>>(*this, desc);
}
Ref<PipelineLayout> Storage::Pipeline(const PipelineLayoutDesc &d) {
    if (d.sets.size() > 8 || d.pushConstantSize % 4 ||
        d.pushConstantSize > Hardware().limits.maxPushConstantsSize ||
        !std::ranges::all_of(d.sets, [&](const auto &set) { return Owns(*this, set); })) {
        Error("Invalid push constant range or foreign layout");
        return {};
    }
    return MakeRef<StoredPipeline>(*this, d);
}
Ref<DescriptorSet> Storage::Set(Ref<DescriptorSetLayout> layout) {
    if (!Owns(*this, layout)) {
        Error("Invalid descriptor set layout or device");
        return {};
    }
    return MakeRef<StoredSet>(*this, std::move(layout));
}
} // namespace pocketscene::rhi::detail
