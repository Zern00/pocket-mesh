#include "execution.hpp"
#include "pocketscene/core/profiling.hpp"
#include <bit>
#include <cassert>
#include <cmath>
#include <utility>

namespace pocketscene::rhi::detail {
ProgramStage::ProgramStage(Storage &s, const ShaderDesc &d)
    : Managed(s), stage(d.asset.stage), layout(d.layout), pushBlock(d.asset.reflection.pushBlock),
      pushSize(d.asset.reflection.pushConstantSize) {
    Require(Owns(s, layout), "Missing or foreign pipeline layout");
    Require(stage == ShaderStage::Vertex || stage == ShaderStage::Fragment ||
                (stage == ShaderStage::Compute && s.Hardware().Supports(Extension::ComputeShader)),
            "Invalid or unsupported stage");
    const auto &l = layout->GetDesc();
    Require(pushSize <= l.pushConstantSize && pushSize % 4 == 0, "Push constant range mismatch");
    for (const auto &b : d.asset.reflection.bindings) {
        Require(b.set < l.sets.size() && b.desc.stages == stage,
                "Shader set or visibility mismatch");
        const auto &entries = l.sets[b.set]->GetDesc().bindings;
        auto it = std::ranges::find(entries, b.desc.binding, &BindingDesc::binding);
        Require(it != entries.end() && it->type == b.desc.type && it->count == b.desc.count &&
                    Contains(it->stages, stage),
                "Shader binding mismatch");
        Require(std::ranges::none_of(bindings,
                                     [&](auto &other) {
                                         return other.set == b.set &&
                                                other.desc.binding == b.desc.binding;
                                     }),
                "Duplicate shader binding");
        bindings.push_back({b.set, b.desc, std::string(b.name), b.blockSize, b.glSlot});
    }
}
std::uint32_t PixelBytes(Format f) {
    switch (f) {
    case Format::R8Unorm:
        return 1;
    case Format::RG8Unorm:
    case Format::R16Float:
    case Format::Depth16:
        return 2;
    case Format::RGBA16Float:
    case Format::RG32Float:
        return 8;
    case Format::RGBA32Float:
        return 16;
    default:
        Require(f > Format::Undefined && f < Format::ETC2_RGB8, "Unsupported compressed transfer");
        return 4;
    }
}
namespace {
bool Fits(std::uint64_t offset, std::uint64_t size, std::uint64_t limit) {
    return offset < limit && size > 0 && size <= limit - offset;
}
ImageState State(ImageLayout l) {
    using P = PipelineStage;
    using A = Access;
    switch (l) {
    case ImageLayout::ColorAttachment:
        return ImageStates::ColorAttachment;
    case ImageLayout::DepthAttachment:
        return ImageStates::DepthAttachment;
    case ImageLayout::DepthReadOnly:
        return {l, P::DepthStencilTests | P::FragmentShader, A::DepthRead | A::ShaderRead};
    case ImageLayout::ShaderReadOnly:
        return {l, P::AllCommands, A::ShaderRead};
    case ImageLayout::TransferSrc:
        return {l, P::Transfer, A::TransferRead};
    case ImageLayout::TransferDst:
        return {l, P::Transfer, A::TransferWrite};
    case ImageLayout::General:
        return {l, P::AllCommands, A::ShaderRead | A::ShaderWrite};
    default:
        return {};
    }
}
ImageUsage Usage(ImageLayout l) {
    using L = ImageLayout;
    using U = ImageUsage;
    switch (l) {
    case L::ColorAttachment:
        return U::ColorAttachment;
    case L::DepthAttachment:
    case L::DepthReadOnly:
        return U::DepthStencilAttachment;
    case L::ShaderReadOnly:
        return U::Sampled;
    case L::TransferSrc:
        return U::TransferSrc;
    case L::TransferDst:
        return U::TransferDst;
    case L::General:
        return U::Storage;
    default:
        throw std::invalid_argument("Unsupported transition layout");
    }
}
} // namespace
class Recording final : public CommandBuffer {
  public:
    Recording(Queue &q, std::unique_ptr<Encoder> e) : queue(&q), encoder(std::move(e)) {
        q.active_.push_back(this);
    }
    ~Recording() override {
        assert((!queue || queue->storage.IsOwner()) && "Destroy CommandBuffer on render thread");
        Finish(queue && !queue->storage.Alive() ? CompletionStatus::DeviceLost
                                                : CompletionStatus::Cancelled);
    }
    CommandBufferState GetState() const noexcept override { return state; }
    void Begin() noexcept override {
        if (!queue || state != CommandBufferState::Initial) {
            Invalid("Begin requires an initial command buffer");
            return;
        }
        state = CommandBufferState::Recording;
        Run([&] { encoder->Begin(); });
    }
    void End() noexcept override {
        Run([&] {
            Require(!rendering && groups == 0, "Unbalanced rendering or debug scope");
            if (output) {
                Require(output->screen && output->acquisition == acquisition, "Expired output");
                if (queue->storage.Hardware().device.backend == Backend::Vulkan) {
                    auto &image = output->GetImage();
                    Barrier({&image, image.GetState(), State(ImageLayout::TransferSrc)});
                }
                Emit(Op::Output, output->screen);
            }
            encoder->End();
            state = CommandBufferState::Executable;
        });
    }
    bool OnComplete(CompletionCallback callback) noexcept override {
        if (!queue || !queue->storage.IsOwner() || !callback ||
            state == CommandBufferState::Invalid || state == CommandBufferState::Pending) {
            return false;
        }
        try {
            callbacks.push_back(std::move(callback));
            return true;
        } catch (...) {
            Invalid("Completion registration failed", true);
            return false;
        }
    }
    void Finish(CompletionStatus result) noexcept {
        if (!queue) {
            return;
        }
        assert(queue->storage.IsOwner());
        auto &q = *queue;
        std::erase(q.active_, this);
        queue = nullptr;
        Unlock(false);
        state = CommandBufferState::Invalid;
        if (encoder) {
            encoder->ReleaseRecording();
        }
        for (auto *b : buffersInUse) {
            --b->uses;
        }
        if (encoder && result == CompletionStatus::Success && q.spare_.size() < q.capacity_) {
            q.spare_.push_back(std::move(encoder));
        }
        encoder.reset();
        auto handlers = std::move(callbacks);
        for (auto &cb : handlers) {
            try {
                cb(result);
            } catch (...) {
                q.storage.Error("Completion callback threw");
            }
        }
        pins.clear();
        dependencies.Clear();
    }
    void Unlock(bool commit, bool partial = false) noexcept {
        for (auto *image : reads) {
            --image->readers_;
        }
        reads.clear();
        for (auto [image, old] : snapshots) {
            if (!commit) {
                image->state_ = partial ? ImageState{} : old;
            }
            image->writer_ = nullptr;
        }
        snapshots.clear();
    }
    void BeginRendering(const RenderingInfo &info) noexcept override {
        Run([&] {
            Outside();
            Pass p{};
            p.area = info.renderArea;
            Require((!info.colors.empty() || info.depth || info.stencil) &&
                        info.colors.size() <=
                            std::min(8u, queue->storage.Hardware().limits.maxColorAttachments),
                    "Invalid attachment count");
            bool first = true;
            auto add = [&](const Ref<ImageView> &v, ImageLayout l, bool resolve = false) {
                Require(Owns(queue->storage, v), "Foreign attachment");
                auto &view = static_cast<StoredView &>(*v);
                if (view.acquisition) {
                    Require(view.screen && view.screen == queue->screen &&
                                (!output || output == &view),
                            "Invalid screen target");
                    output = &view;
                    acquisition = view.acquisition;
                    if (view.GetImage().GetLayout() != l) {
                        Barrier({&view.GetImage(), view.GetImage().GetState(), State(l)});
                    }
                }
                Hold(*v);
                auto &im =
                    Use(view.GetImage(), l,
                        l == ImageLayout::DepthReadOnly && info.depth->storeOp == StoreOp::Store);
                const auto ext = v->GetExtent();
                Require(v->GetDesc().range.mipLevelCount == 1 &&
                            v->GetDesc().range.arrayLayerCount == 1 &&
                            v->GetDesc().type == ImageViewType::Image2D &&
                            Fits(p.area.x, p.area.width, ext.width) &&
                            Fits(p.area.y, p.area.height, ext.height),
                        "Invalid rendering area or attachment view");
                if (first) {
                    p.samples = im.GetDesc().samples;
                    first = false;
                }
                Require(resolve ? im.GetDesc().samples == SampleCount::X1
                                : im.GetDesc().samples == p.samples,
                        "Sample count mismatch");
            };
            for (const auto &c : info.colors) {
                add(c.view, ImageLayout::ColorAttachment);
                if (c.resolveView) {
                    add(c.resolveView, ImageLayout::ColorAttachment, true);
                    Require(p.samples != SampleCount::X1 &&
                                c.resolveView->GetFormat() == c.view->GetFormat() &&
                                c.view->GetFormat() != Format::R32Uint,
                            "Unsupported color resolve");
                }
                p.colors[p.count++] = {c.view.Get(), c.resolveView.Get(), c.loadOp, c.storeOp,
                                       c.clearColor};
            }
            if (info.depth) {
                auto &d = *info.depth;
                add(d.view, d.readOnly ? ImageLayout::DepthReadOnly : ImageLayout::DepthAttachment);
                Require(d.view->GetDesc().range.aspect != ImageAspect::Stencil &&
                            (!d.readOnly || d.loadOp == LoadOp::Load) && d.clearDepth >= 0 &&
                            d.clearDepth <= 1,
                        "Invalid depth attachment");
                p.depth = {d.view.Get(), nullptr, d.loadOp, d.storeOp};
                p.clearDepth = d.clearDepth;
                p.readOnly = d.readOnly;
            }
            if (info.stencil) {
                auto &s = *info.stencil;
                add(s.view, ImageLayout::DepthAttachment);
                Require(s.view->GetFormat() == Format::Depth24Stencil8 &&
                            s.view->GetDesc().range.aspect != ImageAspect::Depth &&
                            (!p.depth.view || p.depth.view == s.view.Get()),
                        "Incompatible stencil attachment");
                p.stencil = {s.view.Get(), nullptr, s.loadOp, s.storeOp};
                p.clearStencil = s.clearStencil;
            }
            pass = p;
            rendering = true;
            hasState = false;
            hasInput = false;
            Emit(Op::BeginPass, p);
            Emit(Op::Viewport, Viewport{float(p.area.x), float(p.area.y), float(p.area.width),
                                        float(p.area.height)});
            Emit(Op::Scissor, p.area);
        });
    }
    void EndRendering() noexcept override {
        Run([&] {
            Inside();
            Emit(Op::EndPass, 0u);
            rendering = false;
        });
    }
    void SetRenderingState(const RenderingState &s) noexcept override {
        Run([&] {
            Inside();
            auto valid = [](auto value, auto last) { return unsigned(value) <= unsigned(last); };
            Require(valid(s.cullMode, CullMode::FrontAndBack) &&
                        valid(s.frontFace, FrontFace::CounterClockwise) &&
                        valid(s.polygonMode, PolygonMode::Point) &&
                        valid(s.topology, PrimitiveTopology::TriangleFan) &&
                        valid(s.depthCompare, CompareOp::Always) &&
                        valid(s.stencilCompare, CompareOp::Always) &&
                        valid(s.stencilFail, StencilOp::DecrementWrap) &&
                        valid(s.stencilPass, StencilOp::DecrementWrap) &&
                        valid(s.stencilDepthFail, StencilOp::DecrementWrap) &&
                        valid(s.colorWriteMask, ColorWriteMask::RGBA) &&
                        valid(s.srcColor, BlendFactor::OneMinusDstAlpha) &&
                        valid(s.dstColor, BlendFactor::OneMinusDstAlpha) &&
                        valid(s.srcAlpha, BlendFactor::OneMinusDstAlpha) &&
                        valid(s.dstAlpha, BlendFactor::OneMinusDstAlpha) &&
                        valid(s.alphaOp, BlendOp::Max) && valid(s.colorOp, BlendOp::Max),
                    "Invalid rendering state");
            Require(s.lineWidth == 1 &&
                        (s.polygonMode == PolygonMode::Fill ||
                         queue->storage.Hardware().Supports(Extension::NonSolidFill)),
                    "Unsupported rasterization state");
            Require((!s.depthTest && !s.depthWrite) || pass.depth.view, "No depth target");
            Require(!s.depthWrite || !pass.readOnly, "Depth target read-only");
            Require(!s.stencilTest || pass.stencil.view, "No stencil target");
            if (s.blend) {
                for (unsigned i = 0; i < pass.count; ++i) {
                    Require(queue->storage.Hardware()
                                .formats[static_cast<size_t>(pass.colors[i].view->GetFormat())]
                                .blending,
                            "Unsupported blending");
                }
            }
            if (!hasState || !(current == s)) {
                Emit(Op::State, s);
                current = s;
                hasState = true;
            }
        });
    }
    void SetViewport(Viewport v) noexcept override {
        Run([&] {
            Inside();
            Require(v.width > 0 && v.height > 0 && v.width < 2147483648.f &&
                        v.height < 2147483648.f && std::abs(v.x) < 2147483648.f &&
                        std::abs(v.y) < 2147483648.f && v.minDepth >= 0 &&
                        v.minDepth <= v.maxDepth && v.maxDepth <= 1,
                    "Invalid viewport");
            Emit(Op::Viewport, v);
        });
    }
    void SetScissor(Scissor s) noexcept override {
        Run([&] {
            Inside();
            Require(Fits(s.x, s.width, INT32_MAX) && Fits(s.y, s.height, INT32_MAX),
                    "Invalid scissor");
            Emit(Op::Scissor, s);
        });
    }
    void SetVertexInput(VertexInput v) noexcept override {
        Run([&] {
            Inside();
            Require(v.bindings.size() <= 16 && v.attributes.size() <= 16, "Vertex input limit");
            Input next{};
            for (auto b : v.bindings) {
                Require(b.slot < 16 && b.stride && b.stride <= 2048, "Vertex binding out of range");
                for (unsigned i = 0; i < next.bindingCount; i++) {
                    Require(next.bindings[i].slot != b.slot, "Duplicate vertex binding");
                }
                next.bindings[next.bindingCount++] = b;
            }
            for (auto a : v.attributes) {
                auto it = std::ranges::find(v.bindings, a.slot, &VertexBinding::slot);
                Require(
                    it != v.bindings.end() &&
                        a.location <
                            std::min(16u, queue->storage.Hardware().limits.maxVertexAttributes) &&
                        a.format >= VertexFormat::Float2 && a.format <= VertexFormat::Float4 &&
                        Fits(a.offset, 8 + 4 * unsigned(a.format), it->stride),
                    "Invalid attribute");
                for (unsigned i = 0; i < next.attributeCount; i++) {
                    Require(next.attributes[i].location != a.location, "Duplicate vertex location");
                }
                next.attributes[next.attributeCount++] = a;
            }
            input = next;
            hasInput = true;
            Emit(Op::Input, input);
        });
    }
    void BindShaders(std::span<const Ref<Shader>> shaders) noexcept override {
        Run([&] {
            Stages next{};
            const PipelineLayout *l = nullptr;
            for (auto &shader : shaders) {
                Require(Owns(queue->storage, shader) && (!l || l == &shader->GetLayout()),
                        "Shader layout mismatch");
                Hold(*shader);
                l = &shader->GetLayout();
                auto *s = static_cast<ProgramStage *>(shader.Get());
                if (s->stage == ShaderStage::Vertex) {
                    next.vertex = s;
                }
                if (s->stage == ShaderStage::Fragment) {
                    next.fragment = s;
                }
                if (s->stage == ShaderStage::Compute) {
                    next.compute = s;
                }
            }
            Require((shaders.size() == 2 && next.vertex && next.fragment) ||
                        (shaders.size() == 1 && next.compute && !rendering),
                    "Invalid stage combination");
            stages = next;
            sets.fill(nullptr);
            pushed = 0;
            Emit(Op::Shaders, stages);
        });
    }
    void BindDescriptorSet(std::uint32_t index, Ref<DescriptorSet> set) noexcept override {
        Run([&] {
            const auto &l = Layout();
            Require(Owns(queue->storage, set) && index < sets.size() && index < l.sets.size() &&
                        l.sets[index].Get() == &set->GetLayout(),
                    "Incompatible set");
            auto &snapshot = static_cast<StoredSet &>(*set).current;
            if (!dependencies.Contains(*set)) {
                Hold(*set);
            }
            pins.push_back(snapshot);
            sets[index] = snapshot.get();
            Emit(Op::Descriptors, Descriptors{index, snapshot.get()});
        });
    }
    void BindVertexBuffer(std::uint32_t slot, Ref<Buffer> b, std::uint64_t off) noexcept override {
        Run([&] {
            Require(slot < vertices.size() && b, "Invalid vertex slot");
            BufferRange(*b, BufferUsage::Vertex, off, 1);
            vertices[slot] = {slot, b.Get(), off};
            Emit(Op::Vertex, vertices[slot]);
        });
    }
    void BindIndexBuffer(Ref<Buffer> b, IndexType type, std::uint64_t off) noexcept override {
        Run([&] {
            Require(b && (type == IndexType::UInt16 || type == IndexType::UInt32) &&
                        off % (type == IndexType::UInt16 ? 2 : 4) == 0,
                    "Invalid index binding");
            BufferRange(*b, BufferUsage::Index, off, 1);
            indexBuffer = {b.Get(), type, off};
            Emit(Op::Index, indexBuffer);
        });
    }
    void SetPushConstants(std::span<const std::byte> bytes) noexcept override {
        Run([&] {
            Require(!bytes.empty() && bytes.size() <= Layout().pushConstantSize &&
                        bytes.size() % 4 == 0,
                    "Push constant range");
            Push p{};
            pushed = p.size = static_cast<unsigned>(bytes.size());
            std::memcpy(p.data, bytes.data(), bytes.size());
            Emit(Op::Push, p);
        });
    }
    void Draw(std::uint32_t count, std::uint32_t n, std::uint32_t first) noexcept override {
        DrawImpl({count, n, first, 0}, false);
    }
    void DrawIndexed(std::uint32_t count, std::uint32_t n, std::uint32_t first,
                     std::int32_t offset) noexcept override {
        DrawImpl({count, n, first, offset}, true);
    }
    void Dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept override {
        Run([&] {
            Outside();
            auto &limits = queue->storage.Hardware().limits.maxComputeWorkGroupCount;
            Require(stages.compute && x && y && z && x <= limits[0] && y <= limits[1] &&
                        z <= limits[2],
                    "Invalid dispatch");
            ValidateBindings(*stages.compute);
            Emit(Op::Dispatch, DispatchArgs{x, y, z});
        });
    }

    void SetBarriers(std::span<const ImageBarrier> images,
                     std::span<const BufferBarrier> buffers) noexcept override {
        Run([&] {
            Outside();
            for (const auto &b : images) {
                Barrier(b);
            }
            for (auto b : buffers) {
                Require(b.buffer && Own(b.buffer), "Invalid buffer barrier");
                if (b.size == WholeSize) {
                    b.size = b.buffer->GetDesc().size - b.offset;
                }
                BufferRange(*b.buffer, BufferUsage::None, b.offset, b.size);
                Emit(Op::BufferBarrier, b);
            }
        });
    }
    void Transition(Image &im, ImageState after) noexcept override {
        SetImageBarrier({&im, im.GetState(), after});
    }
    void Transition(Image &im, ImageLayout layout) noexcept override {
        Transition(im, State(layout));
    }
    void CopyBuffer(Buffer &src, Buffer &dst, std::uint64_t size, std::uint64_t from,
                    std::uint64_t to) noexcept override {
        Run([&] {
            Outside();
            BufferRange(src, BufferUsage::TransferSrc, from, size);
            BufferRange(dst, BufferUsage::TransferDst, to, size);
            Require(&src != &dst || from + size <= to || to + size <= from, "Overlapping copy");
            Emit(Op::CopyBuffer, Copy{&src, &dst, size, from, to});
        });
    }
    void CopyBufferToImage(Buffer &b, Image &im, const ImageRegion &r) noexcept override {
        TransferImpl(b, im, r, true);
    }
    void CopyImageToBuffer(Image &im, Buffer &b, const ImageRegion &r) noexcept override {
        TransferImpl(b, im, r, false);
    }
    void CopyImage(Image &a, Image &b, const ImageRegion &from,
                   const ImageRegion &to) noexcept override {
        BlitImpl({&a, &b, from, to, Filter::Nearest, true});
    }
    void BlitImage(Image &a, Image &b, const ImageRegion &from, const ImageRegion &to,
                   Filter f) noexcept override {
        BlitImpl({&a, &b, from, to, f, false});
    }
    void UploadBuffer(Buffer &b, std::span<const std::byte> data,
                      std::uint64_t off) noexcept override {
        Run([&] {
            auto staging = Stage(data);
            CopyBuffer(*staging, b, data.size(), 0, off);
        });
    }
    void UploadImage(Image &im, std::span<const std::byte> data,
                     const ImageRegion &r) noexcept override {
        Run([&] {
            auto staging = Stage(data);
            CopyBufferToImage(*staging, im, r);
        });
    }
    void GenerateMipmaps(Image &im) noexcept override {
        Run([&] {
            Outside();
            Use(im, ImageLayout::TransferDst);
            auto &d = im.GetDesc();
            const auto &f = queue->storage.Hardware().formats[static_cast<size_t>(d.format)];
            Require(d.mipLevels > 1 && d.samples == SampleCount::X1 &&
                        Contains(d.usage, ImageUsage::TransferSrc) && f.blitSrc && f.blitDst &&
                        f.linearFiltering && !IsDepth(d.format),
                    "Mipmap generation unavailable");
            Emit(Op::Mips, &im);
        });
    }
    void BeginDebugGroup(std::string_view text) noexcept override {
        Run([&] {
            Label l{};
            Require(!text.empty(), "Empty debug group");
            std::memcpy(l.text, text.data(), std::min(text.size(), sizeof(l.text) - 1));
            Emit(Op::Debug, l);
            ++groups;
        });
    }
    void EndDebugGroup() noexcept override {
        Run([&] {
            Require(groups > 0, "No debug group");
            --groups;
            Emit(Op::EndDebug, 0u);
        });
    }
    Queue *queue;
    std::unique_ptr<Encoder> encoder;
    CommandBufferState state = CommandBufferState::Initial;
    StoredView *output = nullptr;
    std::uint64_t acquisition = 0;
    bool oom = false;

  private:
    void Invalid(const char *text, bool allocation = false) noexcept {
        if (!queue || state == CommandBufferState::Invalid) {
            return;
        }
        state = CommandBufferState::Invalid;
        oom = allocation;
        queue->storage.Error(text);
    }
    template <class F> void Run(F fn) noexcept {
        if (!queue || state == CommandBufferState::Invalid) {
            return;
        }
        if (state != CommandBufferState::Recording || !queue->storage.Ready()) {
            Invalid("Not recording on device thread");
            return;
        }
        try {
            fn();
        } catch (const std::bad_alloc &) {
            Invalid("Command allocation failed", true);
        } catch (const DeviceLostError &e) {
            queue->storage.Lost();
            Invalid(e.what());
        } catch (const std::exception &e) {
            Invalid(e.what());
        } catch (...) {
            Invalid("Command recording failed");
        }
    }
    template <class T> void Emit(Op op, const T &data) {
        static_assert(std::is_trivially_copyable_v<T>);
        encoder->Encode(op, std::as_bytes(std::span(&data, 1)));
    }
    bool Own(Resource *r) const {
        auto *node = dynamic_cast<Node *>(r);
        return node && node->storage.Get() == &queue->storage;
    }
    void Hold(Resource &r) {
        Require(Own(&r), "Foreign resource");
        if (!dependencies.Add(Ref<Resource>(&r))) {
            throw std::bad_alloc();
        }
    }
    void Outside() { Require(!rendering, "Command inside rendering scope"); }
    void Inside() { Require(rendering, "Command outside rendering scope"); }
    void BufferRange(Buffer &b, BufferUsage usage, std::uint64_t offset, std::uint64_t size) {
        if (!dependencies.Contains(b)) {
            Hold(b);
            auto *stored = static_cast<StoredBuffer *>(&b);
            buffersInUse.push_back(stored);
            ++stored->uses;
        }
        Require(!static_cast<StoredBuffer &>(b).Mapped() && Contains(b.GetDesc().usage, usage) &&
                    Fits(offset, size, b.GetDesc().size),
                "Invalid buffer range or usage");
    }
    Ref<Buffer> Stage(std::span<const std::byte> data) {
        Outside();
        Require(!data.empty(), "Empty upload");
        return queue->storage.NewBuffer(
            {data.size(), BufferUsage::TransferSrc, MemoryUsage::CpuToGpu}, data);
    }
    StoredImage &Use(Image &im, ImageLayout expected, bool readOnly = false) {
        Hold(im);
        auto &image = static_cast<StoredImage &>(im);
        Require(!image.presentation || (output && output->screen && &output->GetImage() == &im),
                "Expired or unbound swapchain view");
        Require(im.GetLayout() == expected && (!image.writer_ || image.writer_ == this),
                "Image state conflict");
        if (image.writer_ == this) {
            return image;
        }
        // Count a reader once per recording, regardless of draw count.
        auto it = std::ranges::find(reads, &image);
        if (readOnly) {
            if (it == reads.end()) {
                reads.push_back(&image);
                ++image.readers_;
            }
            return image;
        }
        // A sole reader can upgrade. Allocate the rollback entry before
        // changing ownership so allocation failure keeps the read pin intact.
        Require(image.readers_ == (it != reads.end() ? 1u : 0u), "Image has other readers");
        snapshots.push_back({&image, im.GetState()});
        if (it != reads.end()) {
            reads.erase(it);
            --image.readers_;
        }
        image.writer_ = this;
        return image;
    }
    void Barrier(ImageBarrier b) {
        Require(b.image && Own(b.image) && b.before == b.image->GetState(),
                "Barrier source mismatch");
        auto &im = Use(*b.image, b.before.layout);
        const auto &d = im.GetDesc();
        Require(Contains(d.usage, Usage(b.after.layout)), "Image usage incompatible with layout");
        auto &r = b.range;
        const auto aspect = d.format == Format::Depth24Stencil8 ? ImageAspect::DepthStencil
                            : IsDepth(d.format)                 ? ImageAspect::Depth
                                                                : ImageAspect::Color;
        if (r.aspect == ImageAspect::Auto) {
            r.aspect = aspect;
        }
        const auto layers = d.type == ImageType::Cube ? 6u : d.arrayLayers;
        if (r.mipLevelCount == RemainingMipLevels) {
            r.mipLevelCount = d.mipLevels;
        }
        if (r.arrayLayerCount == RemainingArrayLayers) {
            r.arrayLayerCount = layers;
        }
        Require(r.aspect == aspect && r.baseMipLevel == 0 && r.mipLevelCount == d.mipLevels &&
                    r.baseArrayLayer == 0 && r.arrayLayerCount == layers,
                "Only whole-image state supported");
        Emit(Op::ImageBarrier, b);
        im.state_ = b.after;
    }
    const PipelineLayoutDesc &Layout() const {
        auto *s = stages.compute ? stages.compute : stages.vertex;
        Require(s, "Bind shaders first");
        return s->layout->GetDesc();
    }
    void ValidateBindings(ProgramStage &s) {
        Require(pushed >= s.pushSize, "Missing push constants");
        for (auto &b : s.bindings) {
            Require(b.set < sets.size() && sets[b.set], "Missing descriptor set");
            const auto &slots = sets[b.set]->slots_;
            for (std::uint32_t i = 0; i < b.desc.count; i++) {
                auto it = std::ranges::find_if(
                    slots, [&](auto &a) { return a.binding == b.desc.binding && a.element == i; });
                Require(it != slots.end(), "Unbound descriptor");
                if (auto *v = dynamic_cast<ImageView *>(it->resource.Get())) {
                    auto &im = v->GetImage();
                    const bool sampled = b.desc.type == DescriptorType::CombinedImageSampler;
                    Use(im,
                        !sampled ? ImageLayout::General
                        : im.GetLayout() == ImageLayout::DepthReadOnly
                            ? ImageLayout::DepthReadOnly
                            : ImageLayout::ShaderReadOnly,
                        sampled);
                } else {
                    Require(it->size >= b.blockSize, "Invalid shader buffer");
                    BufferRange(static_cast<Buffer &>(*it->resource), BufferUsage::None, it->offset,
                                it->size);
                }
            }
        }
    }
    void DrawImpl(DrawArgs args, bool indexed) noexcept {
        Run([&] {
            Inside();
            Require(stages.vertex && stages.fragment && hasState && hasInput && args.count &&
                        args.instances && args.count <= INT32_MAX && args.first <= INT32_MAX &&
                        args.instances <= INT32_MAX,
                    "Incomplete draw state");
            if (indexed) {
                auto unit = indexBuffer.type == IndexType::UInt16 ? 2ull : 4ull;
                Require(indexBuffer.buffer && Fits(indexBuffer.offset,
                                                   (std::uint64_t(args.first) + args.count) * unit,
                                                   indexBuffer.buffer->GetDesc().size),
                        "Invalid index range");
            }
            for (unsigned i = 0; i < input.bindingCount; ++i) {
                auto b = input.bindings[i];
                auto &v = vertices[b.slot];
                std::uint64_t count = b.instanced ? args.instances
                                      : indexed   ? 1
                                                  : std::uint64_t(args.first) + args.count;
                Require(v.buffer && Fits(v.offset, count * b.stride, v.buffer->GetDesc().size),
                        "Invalid vertex range");
            }
            ValidateBindings(*stages.vertex);
            ValidateBindings(*stages.fragment);
            Emit(indexed ? Op::DrawIndexed : Op::Draw, args);
        });
    }
    void Region(Image &im, ImageRegion &r, bool upload) {
        Use(im, upload ? ImageLayout::TransferDst : ImageLayout::TransferSrc, !upload);
        const auto &d = im.GetDesc();
        auto level = r.mipLevel;
        Require(d.samples == SampleCount::X1 && level < d.mipLevels &&
                    r.layer < (d.type == ImageType::Cube ? 6u : d.arrayLayers) &&
                    Fits(r.x, r.extent.width, std::max(1u, d.extent.width >> level)) &&
                    Fits(r.y, r.extent.height, std::max(1u, d.extent.height >> level)) &&
                    Fits(r.z, r.extent.depth, std::max(1u, d.extent.depth >> level)),
                "Invalid image region");
        auto aspect = IsDepth(d.format) ? ImageAspect::Depth : ImageAspect::Color;
        if (r.aspect == ImageAspect::Auto) {
            r.aspect = aspect;
        }
        Require(r.aspect == aspect && d.format != Format::Depth24Stencil8,
                "Unsupported copy aspect");
    }
    void TransferImpl(Buffer &b, Image &im, ImageRegion r, bool upload) noexcept {
        Run([&] {
            Outside();
            Region(im, r, upload);
            auto bytes = PixelBytes(im.GetDesc().format);
            auto row = std::uint64_t(r.extent.width) * bytes;
            if (!r.rowPitch) {
                r.rowPitch = row;
            }
            auto rows = std::uint64_t(r.extent.height) * r.extent.depth;
            Require(r.bufferOffset % bytes == 0 && r.rowPitch >= row && !(r.rowPitch % bytes) &&
                        r.rowPitch / bytes <= INT32_MAX && r.rowPitch <= WholeSize / rows,
                    "Invalid buffer/image pitch");
            BufferRange(b, upload ? BufferUsage::TransferSrc : BufferUsage::TransferDst,
                        r.bufferOffset, r.rowPitch * (rows - 1) + row);
            Emit(upload ? Op::Upload : Op::Read, Transfer{&b, &im, r});
        });
    }
    void BlitImpl(Blit b) noexcept {
        Run([&] {
            Outside();
            Region(*b.src, b.from, false);
            Region(*b.dst, b.to, true);
            auto &a = b.from.extent;
            auto &z = b.to.extent;
            auto f = b.src->GetDesc().format;
            Require(f == b.dst->GetDesc().format &&
                        (!b.copy ||
                         (a.width == z.width && a.height == z.height && a.depth == z.depth)) &&
                        (b.filter == Filter::Nearest ||
                         queue->storage.Hardware().formats[static_cast<size_t>(f)].linearFiltering),
                    "Invalid image blit");
            Emit(Op::Blit, b);
        });
    }
    ResourceDependencies dependencies;
    std::vector<StoredImage *> reads;
    std::vector<std::pair<StoredImage *, ImageState>> snapshots;
    std::vector<std::shared_ptr<StoredSet::Version>> pins;
    std::vector<StoredBuffer *> buffersInUse;
    std::vector<CompletionCallback> callbacks;
    Pass pass{};
    Stages stages{};
    Input input{};
    Index indexBuffer{};
    std::array<Vertex, 16> vertices{};
    std::array<StoredSet::Version *, 8> sets{};
    unsigned groups = 0, pushed = 0;
    bool rendering = false, hasState = false, hasInput = false;
    RenderingState current{};
};

Queue::Queue(Storage &s, std::uint32_t n) : storage(s), driver(s.OpenDriver()), capacity_(n) {
    pending_.reserve(n);
    spare_.reserve(n);
}
Queue::~Queue() { Close(); }
CommandBufferPtr Queue::Create() noexcept {
    if (closing_) {
        return {};
    }
    return storage.Create([&]() -> CommandBufferPtr {
        auto e = spare_.empty() ? driver->CreateEncoder() : std::move(spare_.back());
        if (!spare_.empty()) {
            spare_.pop_back();
        }
        return std::make_unique<Recording>(*this, std::move(e));
    });
}
void Queue::FinishFirst(bool wait) {
    auto &r = static_cast<Recording &>(*pending_.front());
    if (!r.encoder->Complete(wait)) {
        return;
    }
    auto command = std::move(pending_.front());
    pending_.erase(pending_.begin());
    r.Finish(CompletionStatus::Success);
}
void Queue::Fail() noexcept {
    storage.Lost();
    while (!pending_.empty()) {
        auto cmd = std::move(pending_.back());
        pending_.pop_back();
        static_cast<Recording &>(*cmd).Finish(CompletionStatus::DeviceLost);
    }
}
void Queue::Collect(bool wait) noexcept {
    if (!storage.Alive()) {
        Fail();
        return;
    }
    try {
        while (!pending_.empty()) {
            const auto n = pending_.size();
            FinishFirst(wait);
            if (!wait && n == pending_.size()) {
                break;
            }
        }
    } catch (...) {
        storage.Error("GPU completion failed");
        Fail();
    }
}
SubmitStatus Queue::Submit(CommandBufferPtr cmd, SwapchainFrame *frame) noexcept {
    PS_PROFILE_SCOPE("RHI Submit");
    auto *r = dynamic_cast<Recording *>(cmd.get());
    if (!r || r->queue != this) {
        return SubmitStatus::InvalidCommandBuffer;
    }
    auto reject = [&](SubmitStatus result) {
        r->Finish(result == SubmitStatus::DeviceLost ? CompletionStatus::DeviceLost
                                                     : CompletionStatus::Error);
        return result;
    };
    if (closing_ || !storage.Ready()) {
        return reject(SubmitStatus::DeviceLost);
    }
    if (r->state != CommandBufferState::Executable ||
        (frame ? (!screen || !screen->Matches(*frame, r->output)) : r->output != nullptr)) {
        return reject(r->oom ? SubmitStatus::OutOfMemory : SubmitStatus::InvalidCommandBuffer);
    }
    SubmitStatus failure = SubmitStatus::Error;
    try {
        while (pending_.size() >= capacity_) {
            FinishFirst(true);
        }
        if (!storage.Ready()) {
            return reject(SubmitStatus::DeviceLost);
        }
        // Waiting for a slot can run application callbacks and retire this window.
        if (frame && (!screen || !screen->Matches(*frame, r->output))) {
            return reject(SubmitStatus::InvalidCommandBuffer);
        }
        r->encoder->Submit(frame ? screen : nullptr);
        if (frame) {
            screen->submitted = true;
        }
        r->Unlock(true);
        r->state = CommandBufferState::Pending;
        pending_.push_back(std::move(cmd));
        return SubmitStatus::Success;
    } catch (const DeviceLostError &e) {
        storage.Error(e.what());
        failure = SubmitStatus::DeviceLost;
    } catch (const std::bad_alloc &) {
        failure = SubmitStatus::OutOfMemory;
    } catch (const std::exception &e) {
        storage.Error(e.what());
    } catch (...) {
        storage.Error("Submission failed");
    }
    if (r->encoder->started) {
        r->Unlock(false, true);
    }
    if (failure == SubmitStatus::DeviceLost) {
        Fail();
    }
    return reject(failure);
}
void Queue::Close() noexcept {
    if (closing_) {
        return;
    }
    closing_ = true;
    Collect(true);
    while (!active_.empty()) {
        active_.back()->Finish(storage.Ready() ? CompletionStatus::Cancelled
                                               : CompletionStatus::DeviceLost);
    }
    spare_.clear();
    if (screen) {
        screen->Detach();
    }
    driver.reset();
}
std::unique_ptr<Swapchain> Driver::Window(Queue &, const SwapchainDesc &) {
    throw std::runtime_error("Window output requires Android");
}
Screen::Screen(Queue &q, const SwapchainDesc &desc) : queue_(&q) {
    Require(!q.screen && desc.window.window, "Missing window or duplicate swapchain");
    q.screen = this;
}
Screen::~Screen() {
    Invalidate();
    if (queue_) {
        queue_->screen = nullptr;
    }
}
void Screen::Detach() noexcept {
    if (!queue_) {
        return;
    }
    Invalidate();
    queue_->Collect(true);
    target.Reset();
    Close();
    queue_->screen = nullptr;
    queue_ = nullptr;
}
void Screen::Invalidate() noexcept {
    if (view_) {
        static_cast<StoredView &>(*view_).screen = nullptr;
    }
    view_.Reset();
    submitted = false;
}
SwapchainStatus Screen::Resize(Extent2D extent) noexcept {
    if (!queue_ || !queue_->storage.Ready()) {
        return SwapchainStatus::DeviceLost;
    }
    if (view_) {
        return SwapchainStatus::Error;
    }
    queue_->Collect(true);
    target.Reset();
    size_ = {};
    if (!extent.width || !extent.height) {
        return SwapchainStatus::Unavailable;
    }
    try {
        if (!queue_->storage.Ready()) {
            return SwapchainStatus::DeviceLost;
        }
        auto status = Configure(extent);
        if (status == SwapchainStatus::DeviceLost) {
            queue_->storage.Lost();
        }
        if (status != SwapchainStatus::Success) {
            return status;
        }
        target = CreateTarget({.format = format_,
                               .extent = {size_.width, size_.height, 1},
                               .usage = ImageUsage::ColorAttachment | ImageUsage::TransferSrc});
        Require(bool(target), "No presentation target");
        static_cast<StoredImage &>(*target).presentation = true;
        return status;
    } catch (const DeviceLostError &e) {
        return Failure(e);
    } catch (const std::exception &e) {
        queue_->storage.Error(e.what());
    }
    return SwapchainStatus::Error;
}
SwapchainStatus Screen::Failure(const DeviceLostError &e) noexcept {
    queue_->storage.Error(e.what());
    queue_->storage.Lost();
    return SwapchainStatus::DeviceLost;
}
SwapchainStatus Screen::Acquire(SwapchainFrame &frame) noexcept {
    if (!queue_ || !queue_->storage.Ready()) {
        return SwapchainStatus::DeviceLost;
    }
    if (frame || view_) {
        return SwapchainStatus::Error;
    }
    if (!target) {
        return SwapchainStatus::Unavailable;
    }
    try {
        auto v = queue_->storage.NewView(
            static_cast<StoredImage &>(*target),
            {ImageViewType::Image2D, format_, {ImageAspect::Color, 0, 1, 0, 1}}, false);
        auto status = Next();
        if (status == SwapchainStatus::DeviceLost) {
            queue_->storage.Lost();
        }
        if (status != SwapchainStatus::Success && status != SwapchainStatus::Suboptimal) {
            return status;
        }
        view_ = v;
        auto &stored = static_cast<StoredView &>(*v);
        stored.screen = this;
        stored.acquisition = ++id_;
        SetFrame(frame, v, size_, id_);
        return status;
    } catch (const DeviceLostError &e) {
        return Failure(e);
    } catch (const std::exception &e) {
        queue_->storage.Error(e.what());
        return SwapchainStatus::Error;
    }
}
bool Screen::Matches(SwapchainFrame &f, StoredView *v) const {
    return !submitted && f && view_ && v == view_.Get() && &f.GetColorView() == v &&
           Acquisition(f) == id_;
}
SwapchainStatus Screen::Present(SwapchainFrame &&f) noexcept {
    if (!queue_ || !submitted || !f || &f.GetColorView() != view_.Get() || Acquisition(f) != id_) {
        return SwapchainStatus::Error;
    }
    auto result = SwapchainStatus::Error;
    try {
        result = Show();
        if (result == SwapchainStatus::DeviceLost) {
            queue_->storage.Lost();
        }
    } catch (const DeviceLostError &e) {
        result = Failure(e);
    } catch (...) {
        queue_->storage.Error("Presentation failed");
    }
    Invalidate();
    SetFrame(f, {}, {}, 0);
    return result;
}
void Screen::Discard(SwapchainFrame &&f) noexcept {
    if (!queue_ || !f || &f.GetColorView() != view_.Get() || Acquisition(f) != id_) {
        return;
    }
    // A completion handler can close this screen while Collect waits.
    // Consume the token first and use the retained view to detect detach.
    auto view = view_;
    SetFrame(f, {}, {}, 0);
    queue_->Collect(true);
    if (!static_cast<StoredView &>(*view).screen) {
        return;
    }
    try {
        if (queue_->storage.Alive()) {
            Release();
        }
    } catch (const DeviceLostError &e) {
        target.Reset();
        Failure(e);
    } catch (...) {
        target.Reset();
        queue_->storage.Error("Discard failed");
    }
    Invalidate();
}
} // namespace pocketscene::rhi::detail

namespace pocketscene::rhi {
SwapchainFrame::~SwapchainFrame() {
    // Each acquisition owns a distinct view. Detach and consumption clear
    // its backlink before the screen or frame can go away.
    auto *view = dynamic_cast<detail::StoredView *>(view_.Get());
    if (view && view->screen) {
        assert(view->storage->IsOwner());
        view->screen->Discard(std::move(*this));
    }
}
SwapchainFrame &SwapchainFrame::operator=(SwapchainFrame &&other) noexcept {
    if (this != &other) {
        SwapchainFrame old(std::move(*this));
        view_ = std::move(other.view_);
        extent_ = other.extent_;
        acquisition_ = other.acquisition_;
    }
    return *this;
}
} // namespace pocketscene::rhi
