#include "pocketscene/rendering/preview.hpp"
#include "model.hpp"
#include "pocketscene/core/profiling.hpp"
#include "scene_shaders.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <numbers>
#include <stdexcept>

namespace pocketscene::rendering {
using namespace rhi;
namespace {
struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv;
};
struct Object {
    glm::mat4 rotation;
    glm::vec4 tint, params, clipScale, clipOffset;
};
static_assert(sizeof(Object) == 128 && sizeof(Vertex) == 32);
template <class T> auto Need(T value) {
    if (!value) {
        throw std::runtime_error("Preview resource unavailable");
    }
    return value;
}
struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    // A closed trefoil with a round cross section. Repeated seam vertices keep UVs continuous.
    Mesh(unsigned rings, unsigned sides) {
        auto center = [](float t) {
            float r = .52f + .21f * std::cos(3 * t);
            return glm::vec3{r * std::cos(2 * t), r * std::sin(2 * t), .23f * std::sin(3 * t)};
        };
        for (unsigned i = 0; i <= rings; i++) {
            float u = float(i) / float(rings), t = u * 2 * std::numbers::pi_v<float>;
            auto tangent = glm::normalize(center(t + .001f) - center(t - .001f));
            auto x = glm::normalize(glm::cross(tangent, glm::vec3(0, 0, 1)));
            auto y = glm::cross(tangent, x);
            for (unsigned j = 0; j <= sides; j++) {
                float v = float(j) / float(sides), a = v * 2 * std::numbers::pi_v<float>;
                auto n = x * std::cos(a) + y * std::sin(a);
                vertices.push_back({center(t) + .116f * n, n, {u * 10, v}});
                if (i && j) {
                    auto k = i * (sides + 1) + j;
                    for (auto index : {k - sides - 2, k - 1, k, k - sides - 2, k, k - sides - 1}) {
                        indices.push_back(std::uint16_t(index));
                    }
                }
            }
        }
    }
};
struct Geometry {
    Ref<Buffer> vertices, indices;
    unsigned count{};
    void Create(Device &dev, const Mesh &m) {
        auto v = std::as_bytes(std::span(m.vertices)), i = std::as_bytes(std::span(m.indices));
        vertices = Need(dev.CreateBuffer({v.size(), BufferUsage::Vertex, MemoryUsage::GpuOnly}, v));
        indices = Need(dev.CreateBuffer({i.size(), BufferUsage::Index, MemoryUsage::GpuOnly}, i));
        count = unsigned(m.indices.size());
    }
};
struct Targets {
    Ref<ImageView> color, normal, id, depth;
    Ref<DescriptorSet> post;
    Extent2D size{};
    bool hdr = false;
};
} // namespace
struct Preview::Cache {
    ImportConfig config;
    std::filesystem::path current, requested;
    ImportStatus status = ImportStatus::Idle;
    Mesh detail{144, 18}, small{24, 5};
    std::array<std::uint8_t, 64> texels{};
    Cache() {
        for (unsigned i = 0; i < 16; ++i) {
            std::uint8_t c = (i % 4 + i / 4) % 2 ? 255 : 194;
            texels[4 * i] = texels[4 * i + 1] = texels[4 * i + 2] = c;
            texels[4 * i + 3] = 255;
        }
    }
};
struct Preview::Resources {
    Device &device;
    std::unique_ptr<model::Models> models;
    Geometry detail, small;
    Ref<Shader> vertex, gbuffer, forward, fullscreen, post;
    Ref<DescriptorSet> frame, material;
    Ref<DescriptorSetLayout> postLayout;
    Ref<Sampler> nearest;
    Targets targets;
    explicit Resources(Device &dev) : device(dev) {}
    void Create(const Cache &cache) {
        detail.Create(device, cache.detail);
        small.Create(device, cache.small);
        auto light = Need(device.CreateDescriptorSetLayout(
            {{{0, DescriptorType::UniformBuffer, ShaderStage::Fragment}}}));
        auto texture = Need(device.CreateDescriptorSetLayout(
            {{{0, DescriptorType::CombinedImageSampler, ShaderStage::Fragment}}}));
        auto scene = Need(device.CreatePipelineLayout({{light, texture}, sizeof(Object)}));
        vertex = Need(device.CreateShader({assets::scene_vert, scene}));
        gbuffer = Need(device.CreateShader({assets::gbuffer_frag, scene}));
        forward = Need(device.CreateShader({assets::forward_frag, scene}));
        DescriptorSetLayoutDesc outputs;
        for (unsigned i = 0; i < 4; i++) {
            outputs.bindings.push_back(
                {i, DescriptorType::CombinedImageSampler, ShaderStage::Fragment});
        }
        postLayout = Need(device.CreateDescriptorSetLayout(outputs));
        auto screen = Need(device.CreatePipelineLayout({{postLayout}, 16}));
        fullscreen = Need(device.CreateShader({assets::fullscreen_vert, screen}));
        post = Need(device.CreateShader({assets::post_frag, screen}));
        frame = Need(device.CreateDescriptorSet(light));
        material = Need(device.CreateDescriptorSet(texture));
        glm::vec4 direction{-.35f, .55f, .9f, 1};
        Need(frame->WriteBuffer(0, device.CreateBuffer({16, BufferUsage::Uniform},
                                                       std::as_bytes(std::span(&direction, 1)))));
        nearest = Need(device.CreateSampler({Filter::Nearest, Filter::Nearest, Filter::Nearest}));
        auto pattern = Need(device.CreateImage(
            {.extent = {4, 4, 1},
             .mipLevels = 3,
             .usage = ImageUsage::Sampled | ImageUsage::TransferSrc | ImageUsage::TransferDst}));
        auto upload = Need(device.CreateCommandBuffer());
        upload->Begin();
        upload->Transition(*pattern, ImageLayout::TransferDst);
        upload->UploadImage(*pattern, std::as_bytes(std::span(cache.texels)),
                            {.extent = {4, 4, 1}});
        upload->GenerateMipmaps(*pattern);
        upload->Transition(*pattern, ImageStates::FragmentSampled);
        upload->End();
        Need(material->WriteImage(0, pattern->GetView(), device.CreateSampler({})));
        Need(device.Submit(std::move(upload)) == SubmitStatus::Success);
    }
    void Ensure(Extent2D size, bool preferHDR) {
        auto desc = [&](Format f) {
            return ImageDesc{.format = f,
                             .extent = {size.width, size.height, 1},
                             .usage = ImageUsage::Sampled |
                                      (IsDepth(f) ? ImageUsage::DepthStencilAttachment
                                                  : ImageUsage::ColorAttachment)};
        };
        bool hdr = preferHDR && device.SupportsImage(desc(Format::RGBA16Float)) &&
                   device.GetFormatProperties(Format::RGBA16Float).blending;
        if (size.width == targets.size.width && size.height == targets.size.height &&
            hdr == targets.hdr) {
            return;
        }
        auto create = [&](Format f) { return Need(Need(device.CreateImage(desc(f)))->GetView()); };
        Targets t;
        t.size = size;
        t.hdr = hdr;
        const bool swift = device.GetInfo().apiVersion.find("SwiftShader 4.") != std::string::npos;
        t.depth =
            create(!swift && device.SupportsImage(desc(Format::Depth32Float)) ? Format::Depth32Float
                                                                              : Format::Depth16);
        t.normal = create(Format::RGBA8Unorm);
        t.id = create(Format::R32Uint);
        if (hdr) {
            if (auto color = device.CreateImage(desc(Format::RGBA16Float))) {
                t.color = color->GetView();
            }
            t.hdr = bool(t.color);
        }
        if (!t.color) {
            t.color = create(Format::RGBA8Unorm);
        }
        t.post = Need(device.CreateDescriptorSet(postLayout));
        unsigned i = 0;
        for (auto &v : {t.color, t.normal, t.id, t.depth}) {
            Need(t.post->WriteImage(i++, v, nearest));
        }
        targets = std::move(t);
    }
    void Objects(CommandBuffer &cmd, PreviewOptions options, bool prepass) {
        auto &mesh = options.placements == 1 ? detail : small;
        if (models && models->Active()) {
            models->Draw(cmd, targets.size, prepass);
            return;
        }
        cmd.BindShaders({vertex, prepass ? gbuffer : forward});
        cmd.BindDescriptorSet(0, frame);
        cmd.BindDescriptorSet(1, material);
        VertexBinding binding{0, sizeof(Vertex)};
        VertexAttribute attrs[] = {{0, 0, 0, VertexFormat::Float3},
                                   {1, 0, 12, VertexFormat::Float3},
                                   {2, 0, 24, VertexFormat::Float2}};
        cmd.SetVertexInput({{&binding, 1}, attrs});
        cmd.BindVertexBuffer(0, mesh.vertices);
        cmd.BindIndexBuffer(mesh.indices, IndexType::UInt16);
        RenderingState state;
        state.cullMode = CullMode::None;
        state.depthTest = true;
        state.depthWrite = prepass;
        state.depthCompare = prepass ? CompareOp::GreaterOrEqual : CompareOp::Equal;
        cmd.SetRenderingState(state);
        auto n = unsigned(std::ceil(std::sqrt(float(options.placements))));
        auto aspect = float(targets.size.width) / float(targets.size.height);
        glm::vec3 scale{std::min(1.f, 1 / aspect), std::min(1.f, aspect), .6f};
        auto turn = glm::rotate(glm::mat4(1), .55f, glm::vec3(1, 0, 0));
        turn = glm::rotate(turn, options.angle, glm::vec3(0, 0, 1));
        for (unsigned i = 0; i < options.placements; i++) {
            glm::vec3 center{(float(i % n) * 2 + 1) / float(n) - 1,
                             (float(i / n) * 2 + 1) / float(n) - 1, .5f};
            cmd.SetPushConstants(Object{turn,
                                        {.055f, .49f, .95f, 1},
                                        {float(i + 1), .5f, 0, 0},
                                        {scale / float(n), 1},
                                        {center, 0}});
            cmd.DrawIndexed(mesh.count);
        }
    }
    void Record(CommandBuffer &cmd, ImageView &out, PreviewOptions o) {
        RequireCount(o.placements);
        auto e = out.GetExtent();
        Ensure({e.width, e.height}, o.preferHDR);
        Rect2D area{0, 0, e.width, e.height};
        auto &t = targets;
        cmd.BeginDebugGroup("G-buffer");
        cmd.Transition(t.depth->GetImage(), ImageStates::DepthAttachment);
        cmd.Transition(t.normal->GetImage(), ImageStates::ColorAttachment);
        cmd.Transition(t.id->GetImage(), ImageStates::ColorAttachment);
        ColorAttachment g[2]{};
        g[0].view = t.normal;
        g[1].view = t.id;
        g[1].clearColor.uints = {0, 0, 0, 0};
        cmd.BeginRendering({.colors = g,
                            .depth = DepthAttachment{.view = t.depth},
                            .stencil = {},
                            .renderArea = area});
        Objects(cmd, o, true);
        cmd.EndRendering();
        cmd.EndDebugGroup();
        cmd.BeginDebugGroup("Forward");
        cmd.Transition(t.depth->GetImage(), ImageStates::DepthReadOnly);
        cmd.Transition(t.color->GetImage(), ImageStates::ColorAttachment);
        ColorAttachment c{};
        c.view = t.color;
        c.clearColor.floats = {.004f, .008f, .018f, 1};
        cmd.BeginRendering(
            {.colors = {&c, 1},
             .depth = DepthAttachment{.view = t.depth, .loadOp = LoadOp::Load, .readOnly = true},
             .stencil = {},
             .renderArea = area});
        Objects(cmd, o, false);
        cmd.EndRendering();
        cmd.EndDebugGroup();
        cmd.BeginDebugGroup("Output");
        for (auto &v : {t.color, t.normal, t.id, t.depth}) {
            cmd.Transition(v->GetImage(), ImageStates::FragmentSampled);
        }
        if (!out.IsSwapchain()) {
            cmd.Transition(out.GetImage(), ImageStates::ColorAttachment);
        }
        ColorAttachment final{};
        final.view = Ref<ImageView>(&out);
        cmd.BeginRendering({.colors = {&final, 1}, .depth = {}, .stencil = {}, .renderArea = area});
        cmd.BindShaders({fullscreen, post});
        cmd.BindDescriptorSet(0, t.post);
        cmd.SetVertexInput({});
        RenderingState state;
        state.cullMode = CullMode::None;
        cmd.SetRenderingState(state);
        bool srgb = out.GetFormat() == Format::RGBA8Srgb || out.GetFormat() == Format::BGRA8Srgb;
        cmd.SetPushConstants(
            glm::vec4(float(o.output), float(t.hdr), float(srgb),
                      float(out.IsSwapchain() && device.GetInfo().backend == Backend::Vulkan)));
        cmd.Draw(3);
        cmd.EndRendering();
        cmd.EndDebugGroup();
    }
    static void RequireCount(unsigned n) { Need(n > 0 && n <= 1000); }
};
Preview::Preview(ImportConfig config) : cache_(std::make_unique<Cache>()) {
    cache_->config = config;
}
void Preview::OpenModel(const std::filesystem::path &path) noexcept {
    try {
        cache_->requested = path;
        cache_->status = ImportStatus::Loading;
        if (gpu_) {
            if (!gpu_->models) {
                gpu_->models = std::make_unique<model::Models>(gpu_->device, cache_->config);
            }
            gpu_->models->Open(path);
        }
    } catch (...) {
        cache_->status = ImportStatus::Failed;
    }
}
void Preview::CancelImport() noexcept {
    if (gpu_ && gpu_->models) {
        gpu_->models->Cancel();
    }
    if (cache_->status == ImportStatus::Loading) {
        cache_->status = ImportStatus::Cancelled;
    }
}
void Preview::CloseModel() noexcept {
    if (gpu_) {
        gpu_->models.reset();
    }
    cache_->current.clear();
    cache_->requested.clear();
    cache_->status = ImportStatus::Idle;
}
ImportStatus Preview::PollImport() noexcept {
    if (gpu_ && gpu_->models && cache_->status == ImportStatus::Loading) {
        cache_->status = gpu_->models->Poll();
        if (cache_->status == ImportStatus::Ready) {
            cache_->current = std::move(cache_->requested);
        }
    }
    return cache_->status;
}
ModelStats Preview::GetModelStats() const noexcept {
    return gpu_ && gpu_->models ? gpu_->models->Stats() : ModelStats{};
}
void Preview::TrimMemory() noexcept {
    if (gpu_ && gpu_->models) {
        gpu_->models->Trim();
    } else if (gpu_) {
        gpu_->device.TrimMemory();
    }
}
Preview::~Preview() = default;
bool Preview::Restore(Device &d) noexcept {
    try {
        auto next = std::make_unique<Resources>(d);
        next->Create(*cache_);
        gpu_ = std::move(next);
        if (cache_->status == ImportStatus::Loading) {
            OpenModel(cache_->requested);
        } else if (!cache_->current.empty()) {
            OpenModel(cache_->current);
        }
        return true;
    } catch (...) {
        return false;
    }
}
void Preview::Release() noexcept { gpu_.reset(); }
bool Preview::Record(CommandBuffer &cmd, ImageView &output, PreviewOptions o) noexcept {
    PS_PROFILE_SCOPE("Record preview");
    if (!gpu_) {
        return false;
    }
    try {
        gpu_->Record(cmd, output, o);
        return cmd.GetState() == CommandBufferState::Recording;
    } catch (...) {
        return false;
    }
}
bool Preview::UsesHDR() const noexcept { return gpu_ && gpu_->targets.hdr; }
} // namespace pocketscene::rendering
