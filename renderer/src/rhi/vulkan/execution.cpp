#include "../execution.hpp"
#include "context.hpp"
#include "pocketscene/core/profiling.hpp"
#include <map>
#include <unordered_map>
#ifdef __ANDROID__
#include <android/native_window.h>
#include <vulkan/vulkan_android.h>
#endif
namespace pocketscene::rhi::detail {
VkBuffer VKHandle(Buffer &);
VkImage VKHandle(Image &);
VkImageView VKHandle(ImageView &);
VkSampler VKHandle(Sampler &);
namespace {
namespace vk = vulkan;
using vk::CheckVk;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
template <class T> T Proc(VkDevice device, const char *name) {
    auto f = reinterpret_cast<T>(vkGetDeviceProcAddr(device, name));
    Require(f, name);
    return f;
}
struct DispatchTable {
    VkDevice device;
    explicit DispatchTable(VkDevice d) : device(d) {}
#define LOAD(name) PFN_vk##name name = Proc<PFN_vk##name>(device, "vk" #name)
    LOAD(CreateShadersEXT);
    LOAD(DestroyShaderEXT);
    LOAD(CmdBindShadersEXT);
    LOAD(CmdBeginRenderingKHR);
    LOAD(CmdEndRenderingKHR);
    LOAD(CmdSetVertexInputEXT);
    LOAD(CmdSetViewportWithCountEXT);
    LOAD(CmdSetScissorWithCountEXT);
    LOAD(CmdSetCullModeEXT);
    LOAD(CmdSetFrontFaceEXT);
    LOAD(CmdSetPrimitiveTopologyEXT);
    LOAD(CmdSetPrimitiveRestartEnableEXT);
    LOAD(CmdSetDepthTestEnableEXT);
    LOAD(CmdSetDepthWriteEnableEXT);
    LOAD(CmdSetDepthCompareOpEXT);
    LOAD(CmdSetStencilTestEnableEXT);
    LOAD(CmdSetStencilOpEXT);
    LOAD(CmdSetDepthBiasEnableEXT);
    LOAD(CmdSetRasterizerDiscardEnableEXT);
    LOAD(CmdSetPolygonModeEXT);
    LOAD(CmdSetColorBlendEnableEXT);
    LOAD(CmdSetColorBlendEquationEXT);
    LOAD(CmdSetColorWriteMaskEXT);
    LOAD(CmdSetRasterizationSamplesEXT);
    LOAD(CmdSetSampleMaskEXT);
    LOAD(CmdSetAlphaToCoverageEnableEXT);
#undef LOAD
};
#endif
VkShaderStageFlags ShaderFlags(ShaderStage s) {
    VkShaderStageFlags flags = 0;
    if (Contains(s, ShaderStage::Vertex)) {
        flags |= VK_SHADER_STAGE_VERTEX_BIT;
    }
    if (Contains(s, ShaderStage::Fragment)) {
        flags |= VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    if (Contains(s, ShaderStage::Compute)) {
        flags |= VK_SHADER_STAGE_COMPUTE_BIT;
    }
    return flags;
}
VkDescriptorType Descriptor(DescriptorType type) {
    switch (type) {
    case DescriptorType::CombinedImageSampler:
        return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    case DescriptorType::UniformBuffer:
        return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case DescriptorType::StorageBuffer:
        return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case DescriptorType::StorageImage:
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    throw std::invalid_argument("Invalid descriptor");
}
VkImageLayout Layout(ImageLayout layout) {
    switch (layout) {
    case ImageLayout::ColorAttachment:
        return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case ImageLayout::DepthAttachment:
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    case ImageLayout::DepthReadOnly:
        return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    case ImageLayout::ShaderReadOnly:
        return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case ImageLayout::TransferSrc:
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case ImageLayout::TransferDst:
        return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case ImageLayout::Present:
        return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    case ImageLayout::General:
        return VK_IMAGE_LAYOUT_GENERAL;
    default:
        return VK_IMAGE_LAYOUT_UNDEFINED;
    }
}
VkImageAspectFlags Aspect(ImageAspect a) {
    switch (a) {
    case ImageAspect::Color:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    case ImageAspect::Depth:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case ImageAspect::Stencil:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
}
VkPipelineStageFlags StagesMask(PipelineStage bits) {
    using P = PipelineStage;
    VkPipelineStageFlags mask = 0;
    if (Contains(bits, P::VertexInput)) {
        mask |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    }
    if (Contains(bits, P::VertexShader)) {
        mask |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    }
    if (Contains(bits, P::FragmentShader)) {
        mask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    }
    if (Contains(bits, P::ComputeShader)) {
        mask |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    }
    if (Contains(bits, P::ColorAttachmentOutput)) {
        mask |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    }
    if (Contains(bits, P::DepthStencilTests)) {
        mask |=
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    }
    if (Contains(bits, P::Transfer)) {
        mask |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    }
    if (Contains(bits, P::Host)) {
        mask |= VK_PIPELINE_STAGE_HOST_BIT;
    }
    if (Contains(bits, P::AllCommands)) {
        mask |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
    return mask;
}
VkAccessFlags AccessMask(Access bits) {
    constexpr VkAccessFlags masks[] = {VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT,
                                       VK_ACCESS_INDEX_READ_BIT,
                                       VK_ACCESS_UNIFORM_READ_BIT,
                                       VK_ACCESS_SHADER_READ_BIT,
                                       VK_ACCESS_SHADER_WRITE_BIT,
                                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                       VK_ACCESS_TRANSFER_READ_BIT,
                                       VK_ACCESS_TRANSFER_WRITE_BIT,
                                       VK_ACCESS_HOST_READ_BIT,
                                       VK_ACCESS_HOST_WRITE_BIT};
    VkAccessFlags result = 0;
    for (unsigned i = 0; i < std::size(masks); i++) {
        if (unsigned(bits) & (1u << i)) {
            result |= masks[i];
        }
    }
    return result;
}
#include "descriptor_pool.inl"
struct Pipeline final : NativePipeline {
    VkDevice device{};
    std::vector<VkDescriptorSetLayout> sets;
    VkPipelineLayout pipeline{};
    ~Pipeline() override {
        if (pipeline) {
            vkDestroyPipelineLayout(device, pipeline, nullptr);
        }
        for (auto s : sets) {
            if (s) {
                vkDestroyDescriptorSetLayout(device, s, nullptr);
            }
        }
    }
};
struct Caches;
struct Stage final : ProgramStage {
    using ProgramStage::ProgramStage;
    Pipeline *native = nullptr;
    VkDevice device{};
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    PFN_vkDestroyShaderEXT destroy{};
    VkShaderEXT shader{};
    void DestroyNative() noexcept override {
        if (shader) {
            destroy(device, shader, nullptr);
        }
    }
#else
    VkShaderModule module{};
    std::weak_ptr<Caches> caches;
    void DestroyNative() noexcept override;
    VkPipelineShaderStageCreateInfo Describe() const {
        VkPipelineShaderStageCreateInfo i{};
        i.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        i.stage = VkShaderStageFlagBits(ShaderFlags(stage));
        i.module = module;
        i.pName = "main";
        return i;
    }
#endif
};
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
#include "pipeline_stage.inl"
#endif
struct VulkanDriver final : Driver {
    DescriptorAllocator allocator;
    void Trim() noexcept override {
        allocator.Trim();
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
        caches->Trim();
#endif
    }
    Storage &storage;
    vk::VulkanContext &context;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    DispatchTable fn;
    VulkanDriver(Storage &s, vk::VulkanContext &c) : storage(s), context(c), fn(c.device) {}
#else
    std::shared_ptr<Caches> caches = std::make_shared<Caches>(context);
    VulkanDriver(Storage &s, vk::VulkanContext &c) : storage(s), context(c) {}
#endif
    Ref<Shader> Compile(const ShaderDesc &d) override {
        auto stage = MakeRef<Stage>(storage, d);
        auto device = stage->device = context.device;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
        stage->destroy = fn.DestroyShaderEXT;
#endif
        const auto &l = d.layout->GetDesc();
        auto code = d.asset.spirv;
        Require(code.size() >= 5 && code.front() == 0x07230203 &&
                    l.sets.size() <= context.limits.maxBoundDescriptorSets,
                "Invalid SPIR-V or set count");
        auto &cached = static_cast<StoredPipeline &>(*d.layout).native;
        VkPushConstantRange range{ShaderFlags(ShaderStage::All), 0, l.pushConstantSize};
        if (!cached) {
            auto fresh = std::make_unique<Pipeline>();
            fresh->device = device;
            fresh->sets.resize(l.sets.size());
            for (unsigned i = 0; i < l.sets.size(); ++i) {
                std::vector<VkDescriptorSetLayoutBinding> bindings;
                for (auto &b : l.sets[i]->GetDesc().bindings) {
                    bindings.push_back(
                        {b.binding, Descriptor(b.type), b.count, ShaderFlags(b.stages), nullptr});
                }
                VkDescriptorSetLayoutCreateInfo info{};
                info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
                info.bindingCount = unsigned(bindings.size());
                info.pBindings = bindings.data();
                CheckVk(vkCreateDescriptorSetLayout(device, &info, nullptr, &fresh->sets[i]),
                        "Create set layout");
            }
            VkPipelineLayoutCreateInfo layout{};
            layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            layout.setLayoutCount = unsigned(fresh->sets.size());
            layout.pSetLayouts = fresh->sets.data();
            layout.pushConstantRangeCount = range.size ? 1u : 0u;
            layout.pPushConstantRanges = &range;
            CheckVk(vkCreatePipelineLayout(device, &layout, nullptr, &fresh->pipeline),
                    "Create pipeline layout");
            cached = std::move(fresh);
        }
        stage->native = static_cast<Pipeline *>(cached.get());
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
        VkShaderCreateInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT;
        info.stage = VkShaderStageFlagBits(ShaderFlags(stage->stage));
        if (stage->stage == ShaderStage::Vertex) {
            info.nextStage = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        info.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
        info.codeSize = code.size_bytes();
        info.pCode = code.data();
        info.pName = "main";
        info.setLayoutCount = unsigned(stage->native->sets.size());
        info.pSetLayouts = stage->native->sets.data();
        info.pushConstantRangeCount = range.size ? 1u : 0u;
        info.pPushConstantRanges = &range;
        CheckVk(fn.CreateShadersEXT(device, 1, &info, nullptr, &stage->shader),
                "Create Shader Object");
#else
        stage->caches = caches;
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = code.size_bytes();
        info.pCode = code.data();
        CheckVk(vkCreateShaderModule(device, &info, nullptr, &stage->module),
                "Create shader module");
#endif
        return stage;
    }
    std::unique_ptr<Encoder> CreateEncoder() override;
#if defined(__ANDROID__) || defined(POCKETSCENE_TEST_WSI)
    std::unique_ptr<Swapchain> Window(Queue &, const SwapchainDesc &) override;
#endif
};
#if defined(__ANDROID__) || defined(POCKETSCENE_TEST_WSI)
#include "screen.inl"
#endif
struct VulkanEncoder final : Encoder {
    vk::VulkanContext &ctx;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    DispatchTable &fn;
#endif
    VkDevice device;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkSemaphore acquired{};
    DescriptorAllocator &allocator;
    std::vector<std::shared_ptr<Lease>> leases;
    void ReleaseRecording() noexcept override {
        leases.clear();
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
        retained.clear();
#endif
    }
    Stage *stage = nullptr;
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    unsigned count = 0;
    VkSampleCountFlagBits samples{};
    explicit VulkanEncoder(VulkanDriver &driver)
        : ctx(driver.context), fn(driver.fn), device(ctx.device), allocator(driver.allocator) {}
#else
#include "render_pass.inl"
    explicit VulkanEncoder(VulkanDriver &driver)
        : ctx(driver.context), device(ctx.device), allocator(driver.allocator),
          caches(*driver.caches) {}
#endif
    ~VulkanEncoder() override {
        if (pool) {
            vkDestroyCommandPool(device, pool, nullptr);
        }
        if (fence) {
            vkDestroyFence(device, fence, nullptr);
        }
        if (acquired) {
            vkDestroySemaphore(device, acquired, nullptr);
        }
    }
    void Begin() override {
        if (!pool) {
            VkCommandPoolCreateInfo p{};
            p.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            p.queueFamilyIndex = ctx.Family();
            p.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            CheckVk(vkCreateCommandPool(device, &p, nullptr, &pool), "Command pool");
            VkCommandBufferAllocateInfo a{};
            a.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            a.commandPool = pool;
            a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            a.commandBufferCount = 1;
            CheckVk(vkAllocateCommandBuffers(device, &a, &cmd), "Allocate recording");
            VkFenceCreateInfo f{};
            f.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            CheckVk(vkCreateFence(device, &f, nullptr, &fence), "Create completion fence");
        } else {
            CheckVk(vkResetCommandPool(device, pool, 0), "Reset command pool");
            CheckVk(vkResetFences(device, 1, &fence), "Reset fence");
            if (acquired) {
                vkDestroySemaphore(device, std::exchange(acquired, VK_NULL_HANDLE), nullptr);
            }
        }
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
        pass = VK_NULL_HANDLE;
        key = {};
        fragment = nullptr;
#endif
        stage = nullptr;

        started = false;
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        CheckVk(vkBeginCommandBuffer(cmd, &begin), "Begin recording");
    }
    void End() override { CheckVk(vkEndCommandBuffer(cmd), "End recording"); }
    void Submit(Screen *screen) override {
        VkSubmitInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info.commandBufferCount = 1;
        info.pCommandBuffers = &cmd;
#if defined(__ANDROID__) || defined(POCKETSCENE_TEST_WSI)
        auto *w = static_cast<VulkanScreen *>(screen);
        VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
        if (w) {
            info.waitSemaphoreCount = info.signalSemaphoreCount = 1;
            info.pWaitSemaphores = &w->acquire;
            info.pWaitDstStageMask = &wait;
            info.pSignalSemaphores = &w->Current().present;
        }
#else
        (void)screen;
#endif
        CheckVk(vkQueueSubmit(ctx.queue, 1, &info, fence), "Submit commands");
        started = true;
#if defined(__ANDROID__) || defined(POCKETSCENE_TEST_WSI)
        if (w) {
            acquired = std::exchange(w->acquire, VK_NULL_HANDLE);
        }
#endif
    }
    bool Complete(bool wait) override {
        auto result = wait ? vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX)
                           : vkGetFenceStatus(device, fence);
        if (result == VK_NOT_READY) {
            return false;
        }
        CheckVk(result, "Completion fence");
        return true;
    }
    void Bind(Descriptors d) {
        auto &version = *d.set;
        auto lease = std::static_pointer_cast<Lease>(version.native);
        auto layoutOf = [](ImageView &view) {
            return view.GetImage().GetLayout() == ImageLayout::DepthReadOnly
                       ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                       : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        };
        // A depth texture may be bound under either of two legal sampled layouts.
        if (lease) {
            for (auto [view, layout] : lease->depthViews) {
                if (layoutOf(*view) != layout) {
                    lease.reset();
                    break;
                }
            }
        }
        if (!lease) {
            lease = allocator.Allocate(device, *version.layout, stage->native->sets[d.index]);
            for (auto &slot : d.set->slots_) {
                auto &entries = version.layout->GetDesc().bindings;
                auto it = std::ranges::find(entries, slot.binding, &BindingDesc::binding);
                VkWriteDescriptorSet write{};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = lease->set;
                write.dstBinding = slot.binding;
                write.dstArrayElement = slot.element;
                write.descriptorType = Descriptor(it->type);
                write.descriptorCount = 1;
                VkDescriptorBufferInfo buf{};
                VkDescriptorImageInfo image{};
                if (auto *b = dynamic_cast<Buffer *>(slot.resource.Get())) {
                    buf = {VKHandle(*b), slot.offset, slot.size};
                    write.pBufferInfo = &buf;
                } else {
                    auto &v = static_cast<ImageView &>(*slot.resource);
                    image.imageView = VKHandle(v);
                    image.imageLayout = it->type == DescriptorType::StorageImage
                                            ? VK_IMAGE_LAYOUT_GENERAL
                                            : layoutOf(v);
                    if (slot.sampler && IsDepth(v.GetFormat())) {
                        lease->depthViews.emplace_back(&v, image.imageLayout);
                    }
                    if (slot.sampler) {
                        image.sampler = VKHandle(*slot.sampler);
                    }
                    write.pImageInfo = &image;
                }
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }
            version.native = lease;
        }
        leases.push_back(lease);
        auto set = lease->set;
        vkCmdBindDescriptorSets(cmd,
                                stage->stage == ShaderStage::Compute
                                    ? VK_PIPELINE_BIND_POINT_COMPUTE
                                    : VK_PIPELINE_BIND_POINT_GRAPHICS,
                                stage->native->pipeline, d.index, 1, &set, 0, nullptr);
    }
    void Barrier(VkImage image, VkImageSubresourceRange range, ImageState from, ImageState to) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = AccessMask(from.access);
        b.dstAccessMask = AccessMask(to.access);
        b.oldLayout = Layout(from.layout);
        b.newLayout = Layout(to.layout);
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = range;
        auto src = StagesMask(from.stages), dst = StagesMask(to.stages);
        if (!src) {
            src = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        }
        if (!dst) {
            dst = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        }
        vkCmdPipelineBarrier(cmd, src, dst, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    void BufferSync(BufferBarrier x) {
        VkBufferMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        b.srcAccessMask = AccessMask(x.before.access);
        b.dstAccessMask = AccessMask(x.after.access);
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.buffer = VKHandle(*x.buffer);
        b.offset = x.offset;
        b.size = x.size;
        auto src = StagesMask(x.before.stages), dst = StagesMask(x.after.stages);
        if (!src) {
            src = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        }
        if (!dst) {
            dst = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        }
        vkCmdPipelineBarrier(cmd, src, dst, 0, 0, nullptr, 1, &b, 0, nullptr);
    }

#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
    void BeginPass(Pass p) {
        auto describe = [](const Attachment &a, VkImageLayout layout) {
            VkRenderingAttachmentInfo i{};
            i.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            if (a.view) {
                i.imageView = VKHandle(*a.view);
            }
            i.imageLayout = layout;
            if (a.resolve) {
                i.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
                i.resolveImageView = VKHandle(*a.resolve);
                i.resolveImageLayout = layout;
            }
            i.loadOp = VkAttachmentLoadOp(a.load);
            i.storeOp = VkAttachmentStoreOp(a.store);
            std::memcpy(&i.clearValue.color, &a.clear, sizeof(a.clear));
            return i;
        };
        VkRenderingAttachmentInfo colors[8]{};
        for (unsigned i = 0; i < p.count; i++) {
            colors[i] = describe(p.colors[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        auto depth =
            describe(p.depth, p.readOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        auto stencil = describe(p.stencil, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        depth.clearValue.depthStencil =
            stencil.clearValue.depthStencil = {p.clearDepth, p.clearStencil};
        VkRenderingInfo info{};
        info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        info.renderArea = {{int(p.area.x), int(p.area.y)}, { p.area.width, p.area.height }};
        info.layerCount = 1;
        info.colorAttachmentCount = count = p.count;
        info.pColorAttachments = colors;
        if (p.depth.view) {
            info.pDepthAttachment = &depth;
        }
        if (p.stencil.view) {
            info.pStencilAttachment = &stencil;
        }
        samples = VkSampleCountFlagBits(p.samples);
        fn.CmdBeginRenderingKHR(cmd, &info);
    }
    void Apply(RenderingState s) {
        constexpr VkPrimitiveTopology topology[] = {
            VK_PRIMITIVE_TOPOLOGY_POINT_LIST,     VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
            VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN};
        fn.CmdSetPrimitiveTopologyEXT(cmd, topology[unsigned(s.topology)]);
        fn.CmdSetPrimitiveRestartEnableEXT(cmd, VK_FALSE);
        fn.CmdSetRasterizerDiscardEnableEXT(cmd, VK_FALSE);
        fn.CmdSetPolygonModeEXT(cmd, VkPolygonMode(s.polygonMode));
        fn.CmdSetCullModeEXT(cmd, unsigned(s.cullMode));
        fn.CmdSetFrontFaceEXT(cmd, s.frontFace == FrontFace::CounterClockwise
                                       ? VK_FRONT_FACE_CLOCKWISE
                                       : VK_FRONT_FACE_COUNTER_CLOCKWISE);
        vkCmdSetLineWidth(cmd, 1);
        fn.CmdSetDepthBiasEnableEXT(cmd, s.depthBias);
        vkCmdSetDepthBias(cmd, s.depthBiasConstant, 0, s.depthBiasSlope);
        fn.CmdSetDepthTestEnableEXT(cmd, s.depthTest);
        fn.CmdSetDepthWriteEnableEXT(cmd, s.depthWrite);
        fn.CmdSetDepthCompareOpEXT(cmd, VkCompareOp(s.depthCompare));
        fn.CmdSetStencilTestEnableEXT(cmd, s.stencilTest);
        fn.CmdSetStencilOpEXT(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VkStencilOp(s.stencilFail),
                              VkStencilOp(s.stencilPass), VkStencilOp(s.stencilDepthFail),
                              VkCompareOp(s.stencilCompare));
        vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, s.stencilReadMask);
        vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, s.stencilWriteMask);
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, s.stencilReference);
        fn.CmdSetRasterizationSamplesEXT(cmd, samples);
        fn.CmdSetSampleMaskEXT(cmd, samples, &s.sampleMask);
        fn.CmdSetAlphaToCoverageEnableEXT(cmd, s.alphaToCoverage);
        if (count) {
            VkBool32 blend[8];
            VkColorComponentFlags masks[8];
            VkColorBlendEquationEXT equations[8];
            for (unsigned i = 0; i < count; i++) {
                blend[i] = s.blend;
                masks[i] = unsigned(s.colorWriteMask);
                equations[i] = {VkBlendFactor(s.srcColor), VkBlendFactor(s.dstColor),
                                VkBlendOp(s.colorOp),      VkBlendFactor(s.srcAlpha),
                                VkBlendFactor(s.dstAlpha), VkBlendOp(s.alphaOp)};
            }
            fn.CmdSetColorBlendEnableEXT(cmd, 0, count, blend);
            fn.CmdSetColorBlendEquationEXT(cmd, 0, count, equations);
            fn.CmdSetColorWriteMaskEXT(cmd, 0, count, masks);
        }
    }
    void SetInput(Input v) {
        VkVertexInputBindingDescription2EXT binds[16]{};
        VkVertexInputAttributeDescription2EXT attrs[16]{};
        for (unsigned i = 0; i < v.bindingCount; i++) {
            auto &b = v.bindings[i];
            binds[i] = {VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT,
                        nullptr,
                        b.slot,
                        b.stride,
                        b.instanced ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX,
                        1};
        }
        for (unsigned i = 0; i < v.attributeCount; i++) {
            auto &a = v.attributes[i];
            attrs[i] = {VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT,
                        nullptr,
                        a.location,
                        a.slot,
                        a.format == VertexFormat::Float2   ? VK_FORMAT_R32G32_SFLOAT
                        : a.format == VertexFormat::Float3 ? VK_FORMAT_R32G32B32_SFLOAT
                                                           : VK_FORMAT_R32G32B32A32_SFLOAT,
                        a.offset};
        }
        fn.CmdSetVertexInputEXT(cmd, v.bindingCount, binds, v.attributeCount, attrs);
    }
    void BindStages(Stages s) {
        stage = static_cast<Stage *>(s.compute ? s.compute : s.vertex);
        VkShaderStageFlagBits flags[] = {s.compute ? VK_SHADER_STAGE_COMPUTE_BIT
                                                   : VK_SHADER_STAGE_VERTEX_BIT,
                                         VK_SHADER_STAGE_FRAGMENT_BIT};
        VkShaderEXT handles[] = {
            stage->shader, s.fragment ? static_cast<Stage *>(s.fragment)->shader : VK_NULL_HANDLE};
        fn.CmdBindShadersEXT(cmd, s.compute ? 1u : 2u, flags, handles);
    }
#endif
    static VkImageSubresourceLayers Layers(ImageRegion r) {
        return {Aspect(r.aspect), r.mipLevel, r.layer, 1};
    }
    static VkOffset3D Offset(ImageRegion r, bool end = false) {
        return {int(r.x + (end ? r.extent.width : 0)), int(r.y + (end ? r.extent.height : 0)),
                int(r.z + (end ? r.extent.depth : 0))};
    }
    void TransferImage(Transfer t, bool upload) {
        auto &r = t.region;
        VkBufferImageCopy c{r.bufferOffset,
                            unsigned(r.rowPitch / PixelBytes(t.image->GetDesc().format)),
                            0,
                            Layers(r),
                            Offset(r),
                            {r.extent.width, r.extent.height, r.extent.depth}};
        if (upload) {
            vkCmdCopyBufferToImage(cmd, VKHandle(*t.buffer), VKHandle(*t.image),
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        } else {
            vkCmdCopyImageToBuffer(cmd, VKHandle(*t.image), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VKHandle(*t.buffer), 1, &c);
        }
    }
    void BlitImage(Blit b) {
        auto src = VKHandle(*b.src), dst = VKHandle(*b.dst);
        if (b.copy) {
            VkImageCopy c{Layers(b.from),
                          Offset(b.from),
                          Layers(b.to),
                          Offset(b.to),
                          {b.from.extent.width, b.from.extent.height, b.from.extent.depth}};
            vkCmdCopyImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        } else {
            VkImageBlit blit{Layers(b.from),
                             {Offset(b.from), Offset(b.from, true)},
                             Layers(b.to),
                             {Offset(b.to), Offset(b.to, true)}};
            vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                           b.filter == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        }
    }
    void Mips(Image &image) {
        auto im = VKHandle(image);
        auto &d = image.GetDesc();
        unsigned layers = d.type == ImageType::Cube ? 6 : d.arrayLayers;
        constexpr ImageState src{ImageLayout::TransferSrc, PipelineStage::Transfer,
                                 Access::TransferRead};
        constexpr ImageState dst{ImageLayout::TransferDst, PipelineStage::Transfer,
                                 Access::TransferWrite};
        auto [w, h, z] = d.extent;
        for (unsigned i = 1; i < d.mipLevels; i++) {
            VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, layers};
            Barrier(im, range, dst, src);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, layers};
            blit.srcOffsets[1] = {int(w), int(h), int(z)};
            w = std::max(1u, w / 2);
            h = std::max(1u, h / 2);
            z = std::max(1u, z / 2);
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, layers};
            blit.dstOffsets[1] = {int(w), int(h), int(z)};
            vkCmdBlitImage(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            Barrier(im, range, src, dst);
        }
    }
    void Encode(Op op, std::span<const std::byte> data) override {
        switch (op) {
        case Op::BeginPass:
            BeginPass(Read<Pass>(data));
            break;
        case Op::EndPass:
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
            fn.CmdEndRenderingKHR(cmd);
#else
            vkCmdEndRenderPass(cmd);
#endif
            break;
        case Op::State:
            Apply(Read<RenderingState>(data));
            break;
        case Op::Viewport: {
            auto v = Read<Viewport>(data);
            VkViewport vp{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
            fn.CmdSetViewportWithCountEXT(cmd, 1, &vp);
#else
            vkCmdSetViewport(cmd, 0, 1, &vp);
#endif
            break;
        }
        case Op::Scissor: {
            auto s = Read<Scissor>(data);
            VkRect2D r{{int(s.x), int(s.y)}, {s.width, s.height}};
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
            fn.CmdSetScissorWithCountEXT(cmd, 1, &r);
#else
            vkCmdSetScissor(cmd, 0, 1, &r);
#endif
            break;
        }
        case Op::Input:
            SetInput(Read<Input>(data));
            break;
        case Op::Shaders:
            BindStages(Read<Stages>(data));
            break;
        case Op::Descriptors:
            Bind(Read<Descriptors>(data));
            break;
        case Op::Vertex: {
            auto v = Read<Vertex>(data);
            auto b = VKHandle(*v.buffer);
            vkCmdBindVertexBuffers(cmd, v.index, 1, &b, &v.offset);
            break;
        }
        case Op::Index: {
            auto i = Read<Index>(data);
            vkCmdBindIndexBuffer(cmd, VKHandle(*i.buffer), i.offset,
                                 i.type == IndexType::UInt16 ? VK_INDEX_TYPE_UINT16
                                                             : VK_INDEX_TYPE_UINT32);
            break;
        }
        case Op::Push: {
            auto p = Read<Push>(data);
            vkCmdPushConstants(cmd, stage->native->pipeline, ShaderFlags(ShaderStage::All), 0,
                               p.size, p.data);
            break;
        }
        case Op::Draw: {
            auto a = Read<DrawArgs>(data);
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
            BindGraphics();
#endif
            vkCmdDraw(cmd, a.count, a.instances, a.first, 0);
            break;
        }
        case Op::DrawIndexed: {
            auto a = Read<DrawArgs>(data);
#ifndef POCKETSCENE_TEST_SHADER_OBJECTS
            BindGraphics();
#endif
            vkCmdDrawIndexed(cmd, a.count, a.instances, a.first, a.offset, 0);
            break;
        }
        case Op::Dispatch: {
            auto d = Read<DispatchArgs>(data);
            vkCmdDispatch(cmd, d.x, d.y, d.z);
            break;
        }
        case Op::ImageBarrier: {
            auto b = Read<ImageBarrier>(data);
            auto &r = b.range;
            Barrier(VKHandle(*b.image),
                    {Aspect(r.aspect), r.baseMipLevel, r.mipLevelCount, r.baseArrayLayer,
                     r.arrayLayerCount},
                    b.before, b.after);
            break;
        }
        case Op::BufferBarrier:
            BufferSync(Read<BufferBarrier>(data));
            break;
        case Op::CopyBuffer: {
            auto b = Read<Copy>(data);
            VkBufferCopy c{b.from, b.to, b.size};
            vkCmdCopyBuffer(cmd, VKHandle(*b.src), VKHandle(*b.dst), 1, &c);
            break;
        }
        case Op::Upload:
        case Op::Read:
            TransferImage(Read<Transfer>(data), op == Op::Upload);
            break;
        case Op::Blit:
            BlitImage(Read<Blit>(data));
            break;
        case Op::Mips:
            Mips(*Read<Image *>(data));
            break;
        case Op::Debug:
            ctx.debug.Begin(cmd, Read<Label>(data).text);
            break;
        case Op::EndDebug:
            ctx.debug.End(cmd);
            break;
        case Op::Output: {
#if defined(__ANDROID__) || defined(POCKETSCENE_TEST_WSI)
            auto &w = *static_cast<VulkanScreen *>(Read<Screen *>(data));
            auto img = w.Current().image;
            VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            ImageState write{ImageLayout::TransferDst, PipelineStage::Transfer,
                             Access::TransferWrite};
            Barrier(img, range, {}, write);
            auto size = w.GetExtent();
            VkImageCopy region{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               {},
                               {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               {},
                               {size.width, size.height, 1}};
            vkCmdCopyImage(cmd, VKHandle(*w.target), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            Barrier(img, range, write, {ImageLayout::Present});
#endif
            break;
        }
        }
    }
};
std::unique_ptr<Encoder> VulkanDriver::CreateEncoder() {
    return std::make_unique<VulkanEncoder>(*this);
}
} // namespace
std::unique_ptr<Driver> OpenVK(Storage &s, vk::VulkanContext &c) {
    return std::make_unique<VulkanDriver>(s, c);
}
} // namespace pocketscene::rhi::detail
