#include "model.hpp"
#include "pocketscene/core/profiling.hpp"
#include "pocketscene/core/thread_pool.hpp"
#include "scene_shaders.hpp"
#include <bit>
#include <cstring>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>

namespace pocketscene::rendering::model {
namespace {
template <class T> T Need(T value) {
    if (!value) {
        throw std::runtime_error("Model resource creation or upload failed");
    }
    return value;
}
template <class T> bool Ready(std::future<T> &f) {
    return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}
struct Slot {
    Ref<Buffer> parameters;
    std::vector<Ref<DescriptorSet>> materials;
};
struct DrawItem {
    const Primitive *geometry;
    const Instance *instance;
    float depth;
};
struct Model {
    std::filesystem::path path;
    Scene scene;
    Ref<Buffer> vertices, indices;
    std::vector<Ref<ImageView>> images;
    std::vector<Slot> slots;
    std::vector<DrawItem> opaque, transparent;
    Ref<DescriptorSet> camera;
    Extent2D viewport{};
    size_t slot = 0;
};
struct Completion {
    size_t bytes = 0;
    bool failed = false;
};
struct Request {
    std::stop_source stop;
    std::future<Prepared> parse;
    std::future<Pixels> decode;
    std::unique_ptr<Model> model = std::make_unique<Model>();
    std::shared_ptr<Completion> completion = std::make_shared<Completion>();
    Prepared data;
    Pixels pixels;
    Ref<Image> image;
    size_t offset = 0;
    ~Request() { stop.request_stop(); }
};
struct Camera {
    glm::mat4 viewProjection;
    glm::vec4 eye;
};
Camera Fit(const Scene &scene, Extent2D extent) {
    auto center = scene.lo + 0.5f * (scene.hi - scene.lo);
    auto halfSize = (scene.hi - scene.lo) * 0.5f;
    float aspect = float(extent.width) / float(extent.height);
    constexpr float halfFov = glm::radians(22.5f);
    float fit = std::max(halfSize.x / aspect, halfSize.y) / std::tan(halfFov);
    float nearZ = std::max(fit * 1.1f, halfSize.z * 0.05f);
    float distance = halfSize.z + nearZ;
    auto eye = center + glm::vec3(0, 0, distance);
    auto view = glm::lookAtRH(eye, center, glm::vec3(0, 1, 0));
    auto proj = glm::perspectiveRH_ZO(halfFov * 2, aspect, distance + halfSize.z + nearZ * 0.1f,
                                      nearZ * 0.9f);
    return {proj * view, glm::vec4(eye, 1)};
}
} // namespace
struct Models::State {
    Device &d;
    ImportConfig config;
    ThreadPool workers;
    std::unique_ptr<Model> active, cached;
    std::unique_ptr<Request> pending;
    ImportStatus status = ImportStatus::Idle;
    Ref<DescriptorSetLayout> cameraLayout, materialLayout;
    Ref<PipelineLayout> layout;
    Ref<Shader> gbuffer, forward;
    std::array<Ref<Shader>, std::size(assets::model_variants)> vertices;
    Ref<ImageView> white, flat;
    Ref<Sampler> fallbackSampler;
    std::shared_ptr<size_t> outstanding = std::make_shared<size_t>(0);
    State(Device &dev, ImportConfig c) : d(dev), config(c), workers(c.workerCount) {
        Need(config.maxUploadBytesPerFrame >= 4 && config.maxInFlightBytes >= 4);
    }
    void Log(LogLevel level, std::string_view text) {
        if (auto fn = d.GetDesc().logCallback) {
            fn(level, LogSource::RHI, text);
        }
    }
    void Trim() {
        cached.reset();
        d.TrimMemory();
    }
    void Open(const std::filesystem::path &path) {
        pending.reset();
        // Only content-addressed, self-contained GLBs are reusable. Sidecars can change.
        auto key = path.stem().string();
        bool immutable = path.extension() == ".glb" && key.size() == 64 &&
                         key.find_first_not_of("0123456789abcdef") == std::string::npos;
        if (immutable && cached && cached->path == path) {
            std::swap(active, cached);
        }
        if (immutable && active && active->path == path) {
            status = ImportStatus::Ready;
            return;
        }
        auto job = std::make_unique<Request>();
        job->model->path = immutable ? path : std::filesystem::path{};
        job->parse = workers.Submit(
            [path, limit = config.maxPreparedBytes, token = job->stop.get_token(),
             log = d.GetDesc().logCallback] { return Parse(path, limit, token, log); });
        pending = std::move(job);
        status = ImportStatus::Loading;
    }
    void Submit(CommandBufferPtr cmd, size_t bytes) {
        auto done = pending->completion;
        cmd->End();
        Need(cmd->GetState() == CommandBufferState::Executable);
        Need(cmd->OnComplete([done, total = outstanding, bytes](CompletionStatus result) {
            done->bytes -= bytes;
            *total -= bytes;
            if (result != CompletionStatus::Success) {
                done->failed = true;
            }
        }));
        done->bytes += bytes;
        *outstanding += bytes;
        Need(d.Submit(std::move(cmd)) == SubmitStatus::Success);
    }
    void Init() {
        if (white && flat && fallbackSampler) {
            return;
        }
        cameraLayout = Need(d.CreateDescriptorSetLayout(
            {{{0, DescriptorType::UniformBuffer, ShaderStage::Vertex}}}));
        DescriptorSetLayoutDesc m{{{0, DescriptorType::UniformBuffer, ShaderStage::Fragment}}};
        for (unsigned i = 1; i <= 5; ++i) {
            m.bindings.push_back({i, DescriptorType::CombinedImageSampler, ShaderStage::Fragment});
        }
        materialLayout = Need(d.CreateDescriptorSetLayout(m));
        layout = Need(d.CreatePipelineLayout({{cameraLayout, materialLayout}, 68}));
        gbuffer = Need(d.CreateShader({assets::model_gbuffer_frag, layout}));
        forward = Need(d.CreateShader({assets::model_forward_frag, layout}));
        auto cmd = Need(d.CreateCommandBuffer());
        cmd->Begin();
        auto fallback = [&](std::array<uint8_t, 4> color) {
            auto im = Need(d.CreateImage(
                {.extent = {1, 1, 1}, .usage = ImageUsage::Sampled | ImageUsage::TransferDst}));
            cmd->Transition(*im, ImageLayout::TransferDst);
            cmd->UploadImage(*im, std::as_bytes(std::span(color)), {.extent = {1, 1, 1}});
            cmd->Transition(*im, ImageStates::FragmentSampled);
            return Need(im->GetView());
        };
        auto w = fallback({255, 255, 255, 255}), f = fallback({128, 128, 255, 255});
        fallbackSampler = Need(d.CreateSampler({}));
        Submit(std::move(cmd), 8);
        white = w;
        flat = f;
    }
    void BufferUpload(std::vector<std::byte> &data, Ref<Buffer> &buffer, BufferUsage usage,
                      size_t limit) {
        auto &off = pending->offset;
        if (!buffer) {
            BufferDesc desc{data.size(), usage | BufferUsage::TransferDst, MemoryUsage::GpuOnly};
            buffer = d.CreateBuffer(desc);
            if (!buffer) {
                Trim();
                buffer = Need(d.CreateBuffer(desc));
            }
        }
        size_t n = std::min(limit, data.size() - off);
        auto cmd = Need(d.CreateCommandBuffer());
        cmd->Begin();
        cmd->UploadBuffer(*buffer, std::span(data).subspan(off, n), off);
        off += n;
        if (off == data.size()) {
            cmd->SetBufferBarrier(
                {buffer.Get(),
                 {PipelineStage::Transfer, Access::TransferWrite},
                 {PipelineStage::VertexInput,
                  usage == BufferUsage::Vertex ? Access::VertexRead : Access::IndexRead}});
            std::vector<std::byte>().swap(data);
            off = 0;
        }
        Submit(std::move(cmd), n);
    }
    void ImageUpload(Request &r, size_t limit) {
        auto &m = *r.model;
        Texture texture = m.scene.textures.at(m.images.size());
        auto &pixels = r.pixels;
        if (!pixels.data) {
            if (!r.decode.valid()) {
                r.decode = workers.Submit(
                    [src = r.data.source, texture, budget = config.maxPreparedBytes,
                     dim = d.GetLimits().maxImageDimension2D, token = r.stop.get_token()] {
                        return Decode(*src, texture, budget, dim, token);
                    });
                return;
            }
            if (!Ready(r.decode)) {
                return;
            }
            pixels = r.decode.get();
        }
        if (!r.image) {
            auto format = texture.srgb ? Format::RGBA8Srgb : Format::RGBA8Unorm;
            const auto &f = d.GetFormatProperties(format);
            auto levels = std::bit_width(std::max(pixels.width, pixels.height));
            auto usage = ImageUsage::Sampled | ImageUsage::TransferDst;
            ImageDesc desc{.format = format,
                           .extent = {pixels.width, pixels.height, 1},
                           .mipLevels = unsigned(levels),
                           .usage = usage | ImageUsage::TransferSrc};
            if (!f.blitSrc || !f.blitDst || !f.linearFiltering || !d.SupportsImage(desc)) {
                desc.mipLevels = 1;
                desc.usage = usage;
            }
            size_t bytes = 0;
            for (unsigned i = 0; i < desc.mipLevels; ++i) {
                bytes +=
                    size_t(std::max(1u, pixels.width >> i)) * std::max(1u, pixels.height >> i) * 4;
            }
            auto fits = [&] {
                auto stats = d.GetMemoryStats();
                if (config.maxTextureBytes &&
                    m.scene.stats.textureBytes + bytes > config.maxTextureBytes) {
                    return false;
                }
                return !stats.budgetBytes || stats.usedBytes + bytes <= *stats.budgetBytes;
            };
            if (fits()) {
                r.image = d.CreateImage(desc);
            }
            if (!r.image) {
                Trim();
                if (fits()) {
                    r.image = d.CreateImage(desc);
                }
            }
            if (!r.image) {
                Need((pixels.width > 1 || pixels.height > 1) &&
                     d.GetStatus() == DeviceStatus::Ready);
                Log(LogLevel::Warning, "Texture memory pressure, halving dimensions");
                r.decode = workers.Submit([p = std::exchange(pixels, {}), texture]() mutable {
                    return Reduce(std::move(p), texture.srgb);
                });
                return;
            }
            m.scene.stats.textureBytes += bytes;
        }
        size_t pixel = r.offset / 4;
        unsigned x = unsigned(pixel % pixels.width), y = unsigned(pixel / pixels.width);
        unsigned width = unsigned(std::min<size_t>(pixels.width - x, limit / 4));
        unsigned height = width == pixels.width
                              ? unsigned(std::min<size_t>(pixels.height - y, limit / 4 / width))
                              : 1;
        size_t n = size_t(width) * height * 4;
        auto cmd = Need(d.CreateCommandBuffer());
        cmd->Begin();
        if (!r.offset) {
            cmd->Transition(*r.image, ImageLayout::TransferDst);
        }
        cmd->UploadImage(*r.image, pixels.Bytes().subspan(r.offset, n),
                         {.x = x, .y = y, .extent = {width, height, 1}});
        r.offset += n;
        if (r.offset == pixels.Bytes().size()) {
            if (r.image->GetDesc().mipLevels > 1) {
                cmd->GenerateMipmaps(*r.image);
            }
            cmd->Transition(*r.image, ImageStates::FragmentSampled);
            m.images.push_back(Need(r.image->GetView()));
            r.image.Reset();
            pixels = {};
            r.offset = 0;
        }
        Submit(std::move(cmd), n);
    }
    void PrepareSlot(Model &m, Slot &slot) {
        if (slot.parameters) {
            return;
        }
        size_t alignment = d.GetLimits().uniformBufferOffsetAlignment;
        size_t stride = (assets::model_size + alignment - 1) / alignment * alignment;
        auto &materials = m.scene.materials;
        std::vector<std::byte> data(materials.size() * stride);
        for (size_t i = 0; i < materials.size(); ++i) {
            std::memcpy(data.data() + i * stride, materials[i].params.data(), assets::model_size);
        }
        Slot ready;
        ready.parameters = Need(d.CreateBuffer({data.size(), BufferUsage::Uniform}, data));
        for (size_t i = 0; i < materials.size(); ++i) {
            auto &mat = materials[i];
            auto set = Need(d.CreateDescriptorSet(materialLayout));
            Need(set->WriteBuffer(0, ready.parameters, i * stride, assets::model_size));
            for (unsigned j = 0; j < mat.images.size(); ++j) {
                int idx = mat.images[j];
                auto image = idx < 0 ? (j == 1 ? flat : white) : m.images.at(size_t(idx));
                auto sampler = idx < 0 ? fallbackSampler : Need(d.CreateSampler(mat.samplers[j]));
                Need(set->WriteImage(j + 1, image, sampler));
            }
            ready.materials.push_back(set);
        }
        slot = std::move(ready);
    }
    void Finish(Model &m) {
        auto &s = m.scene;
        for (const auto &inst : s.instances) {
            for (auto &g : s.meshes[inst.mesh]) {
                auto &shader = vertices.at(g.variant);
                if (!shader) {
                    shader = Need(d.CreateShader({assets::model_variants[g.variant], layout}));
                }
                auto center = inst.matrix * glm::vec4((g.lo + g.hi) * 0.5f, 1);
                auto &items = s.materials[g.material].blend ? m.transparent : m.opaque;
                items.push_back({&g, &inst, center.z});
            }
        }
        std::stable_sort(m.transparent.begin(), m.transparent.end(),
                         [](auto &a, auto &b) { return a.depth < b.depth; });
        m.slots.resize(d.GetDesc().framesInFlight);
        PrepareSlot(m, m.slots[0]);
        if (config.enableModelCache && active && !active->path.empty()) {
            cached = std::move(active);
        }
        active = std::move(pending->model);
        pending.reset();
        status = ImportStatus::Ready;
    }
    void Advance() {
        if (!pending) {
            return;
        }
        auto &r = *pending;
        Need(!r.completion->failed);
        if (r.parse.valid()) {
            if (!Ready(r.parse)) {
                return;
            }
            r.data = r.parse.get();
            r.model->scene = std::move(r.data.scene);
            Init();
            return;
        }
        if (*outstanding >= config.maxInFlightBytes) {
            return;
        }
        size_t limit =
            std::min(config.maxUploadBytesPerFrame, config.maxInFlightBytes - *outstanding) &
            ~size_t(3);
        if (!limit) {
            return;
        }
        auto &m = *r.model;
        if (!r.data.vertices.empty()) {
            BufferUpload(r.data.vertices, m.vertices, BufferUsage::Vertex, limit);
        } else if (!r.data.indices.empty()) {
            BufferUpload(r.data.indices, m.indices, BufferUsage::Index, limit);
        } else if (m.images.size() < m.scene.textures.size()) {
            ImageUpload(r, limit);
        } else if (!r.completion->bytes) {
            Finish(m);
        }
    }
    void Draw(CommandBuffer &cmd, Extent2D extent, bool prepass) {
        auto &m = *active;
        if (prepass) {
            if (!m.camera || extent.width != m.viewport.width ||
                extent.height != m.viewport.height) {
                auto camera = Fit(m.scene, extent);
                auto buffer = Need(d.CreateBuffer({sizeof(camera), BufferUsage::Uniform},
                                                  std::as_bytes(std::span(&camera, 1))));
                auto set = Need(d.CreateDescriptorSet(cameraLayout));
                Need(set->WriteBuffer(0, buffer));
                m.camera = set;
                m.viewport = extent;
            }
            m.slot = (m.slot + 1) % m.slots.size();
            PrepareSlot(m, m.slots[m.slot]);
        }
        auto draw = [&](const DrawItem &item) {
            const auto &g = *item.geometry;
            auto &mat = m.scene.materials[g.material];
            auto &inst = *item.instance;
            cmd.BindShaders({vertices[g.variant], prepass ? gbuffer : forward});
            cmd.BindDescriptorSet(0, m.camera);
            cmd.BindDescriptorSet(1, m.slots[m.slot].materials[g.material]);
            cmd.SetVertexInput({{&g.binding, 1}, g.attributes});
            cmd.BindVertexBuffer(0, m.vertices, g.vertexOffset);
            RenderingState rs;
            rs.cullMode = mat.doubleSided ? CullMode::None : CullMode::Back;
            if (inst.mirrored) {
                rs.frontFace = FrontFace::Clockwise;
            }
            rs.depthTest = true;
            rs.depthCompare = prepass || mat.blend ? CompareOp::GreaterOrEqual : CompareOp::Equal;
            rs.depthWrite = prepass;
            if (mat.blend) {
                rs.blend = true;
                rs.srcColor = BlendFactor::SrcAlpha;
                rs.dstColor = rs.dstAlpha = BlendFactor::OneMinusSrcAlpha;
            }
            cmd.SetRenderingState(rs);
            struct Object {
                glm::mat4 model;
                uint32_t id;
            };
            static_assert(sizeof(Object) == 68);
            cmd.SetPushConstants(Object{inst.matrix, uint32_t(inst.node + 1)});
            if (g.indexCount) {
                cmd.BindIndexBuffer(m.indices, g.indexType, g.indexOffset);
                cmd.DrawIndexed(g.indexCount);
            } else {
                cmd.Draw(g.vertexCount);
            }
        };
        for (auto &item : m.opaque) {
            draw(item);
        }
        if (!prepass) {
            for (auto &item : m.transparent) {
                draw(item);
            }
        }
    }
};
Models::Models(Device &d, ImportConfig c) : state(std::make_unique<State>(d, c)) {}
Models::~Models() = default;
void Models::Open(const std::filesystem::path &p) { state->Open(p); }
void Models::Cancel() {
    if (state->pending) {
        state->pending.reset();
        state->status = ImportStatus::Cancelled;
    }
}
void Models::Trim() { state->Trim(); }
ImportStatus Models::Poll() {
    try {
        state->Advance();
    } catch (const std::exception &e) {
        state->Log(LogLevel::Error, e.what());
        state->pending.reset();
        state->status = ImportStatus::Failed;
    }
    return state->status;
}
ModelStats Models::Stats() const { return Active() ? state->active->scene.stats : ModelStats{}; }
bool Models::Active() const { return bool(state->active); }
void Models::Draw(CommandBuffer &cmd, Extent2D extent, bool prepass) {
    state->Draw(cmd, extent, prepass);
}
} // namespace pocketscene::rendering::model
