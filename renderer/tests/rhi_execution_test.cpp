#include "pocketscene/rendering/preview.hpp"
#include "scene_shaders.hpp"
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace pocketscene::rhi;
using namespace pocketscene::rendering;
using Clock = std::chrono::steady_clock;
std::atomic_int errors = 0;
void Log(LogLevel level, LogSource source, std::string_view msg) {
    if (level == LogLevel::Error && source != LogSource::RHI) {
        ++errors;
    }
    if (level >= LogLevel::Warning) {
        std::cerr << msg << '\n';
    }
}
void Check(bool ok, const char *reason) {
    if (!ok) {
        throw std::runtime_error(reason);
    }
}
void Finish(Device &d, CommandBufferPtr cmd) {
    cmd->End();
    int calls = 0;
    CompletionStatus result = CompletionStatus::Cancelled;
    Check(cmd->OnComplete([&](auto s) {
        ++calls;
        result = s;
        d.CollectCompleted();
    }),
          "callback registration");
    Check(d.Submit(std::move(cmd)) == SubmitStatus::Success, "submit");
    auto limit = Clock::now() + std::chrono::seconds(15);
    while (!calls && Clock::now() < limit) {
        d.CollectCompleted();
        std::this_thread::yield();
    }
    Check(calls == 1 && result == CompletionStatus::Success, "completion");
}
void Recording(Device &d) {
    auto im = d.CreateImage(
        {.extent = {16, 16, 1}, .usage = ImageUsage::ColorAttachment | ImageUsage::Sampled});
    auto cmd = d.CreateCommandBuffer();
    Check(im && cmd, "create recording");
    cmd->Begin();
    cmd->Transition(*im, ImageStates::ColorAttachment);
    cmd->Transition(*im, ImageStates::FragmentSampled);
    Check(im->GetState() == ImageStates::FragmentSampled, "speculative state");
    auto conflict = d.CreateCommandBuffer();
    conflict->Begin();
    conflict->Transition(*im, ImageStates::ColorAttachment);
    Check(conflict->GetState() == CommandBufferState::Invalid, "missed conflict");
    Check(d.Submit(std::move(conflict)) == SubmitStatus::InvalidCommandBuffer,
          "invalid submission");
    int called = 0;
    Check(cmd->OnComplete([](auto) { throw 1; }) && cmd->OnComplete([&](auto s) {
        if (s == CompletionStatus::Cancelled && im->GetLayout() == ImageLayout::Undefined) {
            ++called;
        }
    }),
          "cancel callback");
    cmd.reset();
    Check(called == 1, "rollback before cancel callback");
    auto bad = d.CreateCommandBuffer();
    bad->Begin();
    Check(bad->OnComplete([&](auto s) {
        if (s == CompletionStatus::Error) {
            ++called;
        }
    }),
          "registration");
    bad->Transition(*im, ImageStates::ColorAttachment);
    bad->Draw(3);
    Check(d.Submit(std::move(bad)) == SubmitStatus::InvalidCommandBuffer && called == 2 &&
              im->GetLayout() == ImageLayout::Undefined,
          "invalid rollback");
    auto l = d.CreatePipelineLayout({});
    Check(!d.CreateShader({assets::scene_vert, l}) && !d.CreateShader({assets::forward_frag, l}),
          "reflection mismatch");
    auto shortLayout = d.CreatePipelineLayout({{}, 64});
    Check(!d.CreateShader({assets::scene_vert, shortLayout}), "push range");
    int completed = 0;
    for (int i = 0; i < 8; i++) {
        auto c = d.CreateCommandBuffer();
        c->Begin();
        c->Transition(*im, ImageStates::ColorAttachment);
        c->Transition(*im, ImageStates::FragmentSampled);
        c->End();
        Check(c->OnComplete([&](auto s) {
            if (s == CompletionStatus::Success) {
                ++completed;
            }
        }),
              "frame callback registration");
        Check(d.Submit(std::move(c)) == SubmitStatus::Success, "frames in flight");
    }
    auto last = d.CreateCommandBuffer();
    last->Begin();
    Finish(d, std::move(last));
    Check(completed == 8, "lost callback");
}
constexpr unsigned W = 160, H = 128, Pitch = W * 4 + 16;
void Readback(CommandBuffer &cmd, Image &im, Buffer &out) {
    cmd.Transition(im, ImageLayout::TransferSrc);
    cmd.CopyImageToBuffer(im, out, {.extent = {W, H, 1}, .rowPitch = Pitch});
    cmd.SetBufferBarrier({&out,
                          {PipelineStage::Transfer, Access::TransferWrite},
                          {PipelineStage::Host, Access::HostRead}});
}
void SharedReads(Device &d) {
    auto image = d.CreateImage(
        {.extent = {W, H, 1}, .usage = ImageUsage::ColorAttachment | ImageUsage::TransferSrc});
    auto first = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    auto second = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    auto init = d.CreateCommandBuffer();
    Check(image && first && second && init, "shared read targets");
    init->Begin();
    init->Transition(*image, ImageStates::ColorAttachment);
    ColorAttachment target{};
    target.view = image->GetView();
    target.clearColor.floats = {1, 0, 0, 1};
    init->BeginRendering(
        {.colors = {&target, 1}, .depth = {}, .stencil = {}, .renderArea = {0, 0, W, H}});
    init->EndRendering();
    init->Transition(*image, ImageLayout::TransferSrc);
    Finish(d, std::move(init));
    auto reader = [&](Buffer &out) {
        auto c = d.CreateCommandBuffer();
        c->Begin();
        c->CopyImageToBuffer(*image, out, {.extent = {W, H, 1}});
        Check(c->GetState() == CommandBufferState::Recording, "concurrent image read");
        return c;
    };
    auto a = reader(*first);
    auto b = reader(*second);
    // Even a barrier retaining the current layout is exclusive.
    auto writer = d.CreateCommandBuffer();
    writer->Begin();
    writer->Transition(*image, ImageLayout::TransferSrc);
    Check(writer->GetState() == CommandBufferState::Invalid, "barrier bypassed readers");
    writer.reset();
    b->Transition(*image, ImageStates::ColorAttachment);
    Check(b->GetState() == CommandBufferState::Invalid, "upgrade with another reader");
    b.reset();
    // Reading twice must not acquire two independent locks.
    a->CopyImageToBuffer(*image, *second, {.extent = {W, H, 1}});
    a->Transition(*image, ImageStates::ColorAttachment);
    Check(a->GetState() == CommandBufferState::Recording, "sole reader upgrade");
    a.reset();
    Check(image->GetLayout() == ImageLayout::TransferSrc, "reader upgrade rollback");
    a = reader(*first);
    a->End();
    b = reader(*second);
    b->End();
    Check(d.Submit(std::move(b)) == SubmitStatus::Success &&
              d.Submit(std::move(a)) == SubmitStatus::Success,
          "reverse read submission");
    writer = d.CreateCommandBuffer();
    writer->Begin();
    writer->Transition(*image, ImageStates::ColorAttachment);
    Finish(d, std::move(writer));
}
void StorageSlots(Device &d) {
    if (!d.SupportsExtension(Extension::StorageBuffer)) {
        return;
    }
    auto ls =
        d.CreateDescriptorSetLayout({{{0, DescriptorType::StorageBuffer, ShaderStage::Vertex},
                                      {1, DescriptorType::StorageBuffer, ShaderStage::Fragment}}});
    auto pl = d.CreatePipelineLayout({{ls}});
    auto vs = d.CreateShader({assets::slots_vert, pl}),
         fs = d.CreateShader({assets::slots_frag, pl});
    auto set = d.CreateDescriptorSet(ls);
    float first[4] = {1, 0, 0, 0}, second[4] = {0, 0, 0, 0};
    auto a = d.CreateBuffer({16, BufferUsage::Storage}, std::as_bytes(std::span(first)));
    auto b = d.CreateBuffer({16, BufferUsage::Storage}, std::as_bytes(std::span(second)));
    Check(vs && fs && set && set->WriteBuffer(0, a) && set->WriteBuffer(1, b), "slots");
    auto im = d.CreateImage(
        {.extent = {W, H, 1}, .usage = ImageUsage::ColorAttachment | ImageUsage::TransferSrc});
    auto read = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    auto c = d.CreateCommandBuffer();
    Check(im && read && c, "storage targets");
    c->Begin();
    c->Transition(*im, ImageLayout::ColorAttachment);
    ColorAttachment t{};
    t.view = im->GetView();
    c->BeginRendering({.colors = {&t, 1}, .depth = {}, .stencil = {}, .renderArea = {0, 0, W, H}});
    c->BindShaders({vs, fs});
    c->BindDescriptorSet(0, set);
    c->SetVertexInput({});
    RenderingState st;
    st.cullMode = CullMode::None;
    c->SetRenderingState(st);
    c->Draw(3);
    c->EndRendering();
    Readback(*c, *im, *read);
    Finish(d, std::move(c));
    auto p = static_cast<unsigned char *>(read->Map());
    Check(p && p[0] == 255 && !p[1] && !p[2], "SSBO collision between graphics stages");
    read->Unmap();
}
void ResizeLighting(Device &d, Preview &p) {
    auto shot = [&](unsigned width, Output mode) {
        auto im = d.CreateImage({.extent = {width, H, 1},
                                 .usage = ImageUsage::TransferSrc | ImageUsage::ColorAttachment});
        auto out = d.CreateBuffer({width * H * 4, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
        auto c = d.CreateCommandBuffer();
        Check(im && out && c, "resize targets");
        c->Begin();
        Check(p.Record(*c, *im->GetView(), {.output = mode, .preferHDR = false}), "record");
        c->Transition(*im, ImageLayout::TransferSrc);
        c->CopyImageToBuffer(*im, *out, {.extent = {width, H, 1}});
        c->SetBufferBarrier({out.Get(),
                             {PipelineStage::Transfer, Access::TransferWrite},
                             {PipelineStage::Host, Access::HostRead}});
        Finish(d, std::move(c));
        auto data = static_cast<unsigned char *>(out->Map());
        Check(data, "map");
        std::vector<unsigned char> cropped;
        for (unsigned y = 0; y < H; y++) {
            auto row = data + (y * width + (width - W) / 2) * 4;
            cropped.insert(cropped.end(), row, row + W * 4);
        }
        out->Unmap();
        return cropped;
    };
    for (auto mode : {Output::ObjectId, Output::Normals, Output::Shaded}) {
        auto a = shot(W, mode), b = shot(W * 2, mode);
        unsigned changed = 0;
        for (size_t i = 0; i < a.size(); i += 4) {
            for (unsigned channel = 0; channel < 3; ++channel) {
                if (std::abs(int(a[i + channel]) - int(b[i + channel])) > 1) {
                    ++changed;
                    break;
                }
            }
        }
        // Allow small differences at rasterization edges across drivers.
        Check(changed <= W * H / 100, "viewport aspect changed lighting or normals");
    }
}
void DepthAndBlend(Device &d) {
    const float triangle[] = {-1, -1, 0, 0, 0,  1, 0, 0, 3, -1, 0, 0,
                              0,  1,  0, 0, -1, 3, 0, 0, 0, 1,  0, 0};
    const float light[] = {0, 0, 1, 0};
    auto vertices =
        d.CreateBuffer({sizeof triangle, BufferUsage::Vertex}, std::as_bytes(std::span(triangle)));
    auto lighting = d.CreateBuffer({sizeof light, BufferUsage::Uniform, MemoryUsage::CpuToGpu},
                                   std::as_bytes(std::span(light)));
    auto read = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    auto color = d.CreateImage(
        {.extent = {W, H, 1}, .usage = ImageUsage::ColorAttachment | ImageUsage::TransferSrc});
    auto depth = d.CreateImage({.format = Format::Depth16,
                                .extent = {W, H, 1},
                                .usage = ImageUsage::DepthStencilAttachment});
    auto texture = d.CreateImage(
        {.extent = {1, 1, 1}, .usage = ImageUsage::Sampled | ImageUsage::TransferDst});
    Check(vertices && lighting && read && color && depth && texture, "triangle resources");
    auto a =
        d.CreateDescriptorSetLayout({{{0, DescriptorType::UniformBuffer, ShaderStage::Fragment}}});
    auto b = d.CreateDescriptorSetLayout(
        {{{0, DescriptorType::CombinedImageSampler, ShaderStage::Fragment}}});
    auto frame = d.CreateDescriptorSet(a), material = d.CreateDescriptorSet(b);
    Check(frame && material && frame->WriteBuffer(0, lighting) &&
              material->WriteImage(0, texture->GetView(), d.CreateSampler({})),
          "triangle sets");
    auto wrong = d.CreatePipelineLayout({{b, a}, 128});
    Check(wrong && !d.CreateShader({assets::forward_frag, wrong}), "reversed sets");
    auto layout = d.CreatePipelineLayout({{a, b}, 128});
    auto vs = d.CreateShader({assets::scene_vert, layout}),
         fs = d.CreateShader({assets::forward_frag, layout});
    auto cmd = d.CreateCommandBuffer();
    Check(vs && fs && cmd, "triangle stages");
    cmd->Begin();
    cmd->Transition(*texture, ImageLayout::TransferDst);
    std::uint32_t white = 0xffffffff;
    cmd->UploadImage(*texture, std::as_bytes(std::span(&white, 1)), {.extent = {1, 1, 1}});
    cmd->Transition(*texture, ImageStates::FragmentSampled);
    cmd->Transition(*color, ImageStates::ColorAttachment);
    cmd->Transition(*depth, ImageStates::DepthAttachment);
    ColorAttachment target{};
    target.view = color->GetView();
    const RenderingInfo pass{.colors = {&target, 1},
                             .depth = DepthAttachment{.view = depth->GetView()},
                             .stencil = {},
                             .renderArea = {0, 0, W, H}};
    cmd->BindShaders({vs, fs});
    cmd->BindDescriptorSet(0, frame);
    cmd->BindDescriptorSet(1, material);
    auto other = d.CreateImage(
        {.extent = {2, 2, 1},
         .mipLevels = 2,
         .usage = ImageUsage::Sampled | ImageUsage::TransferDst | ImageUsage::TransferSrc});
    Check(bool(other), "unrelated texture");
    auto upload = [&] {
        const std::array<unsigned char, 16> blue{0, 0, 255, 255, 0, 0, 255, 255,
                                                 0, 0, 255, 255, 0, 0, 255, 255};
        cmd->Transition(*other, ImageLayout::TransferDst);
        cmd->UploadImage(*other, std::as_bytes(std::span(blue)), {.extent = {2, 2, 1}});
        cmd->Transition(*other, ImageStates::FragmentSampled);
    };
    upload();
    cmd->BeginRendering(pass);
    VertexBinding binding{0, 32};
    VertexAttribute attrs[] = {{0, 0, 0, VertexFormat::Float3},
                               {1, 0, 12, VertexFormat::Float3},
                               {2, 0, 24, VertexFormat::Float2}};
    cmd->SetVertexInput({{&binding, 1}, attrs});
    cmd->BindVertexBuffer(0, vertices);
    RenderingState state;
    state.cullMode = CullMode::None;
    state.depthTest = state.depthWrite = true;
    cmd->SetRenderingState(state);
    auto draw = [&](float z, float red, float green, float blue, float alpha) {
        std::array<float, 32> p{};
        p[0] = p[5] = p[10] = p[15] = 1;
        p[24] = p[25] = p[26] = p[27] = 1;
        p[30] = z;
        p[16] = red;
        p[17] = green;
        p[18] = blue;
        p[19] = alpha;
        cmd->SetPushConstants(p);
        cmd->Draw(3);
    };
    // Exercise both a pending bind and an already applied bind.
    draw(.7f, 1, 0, 0, 1);
    cmd->EndRendering();
    auto before = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    Check(bool(before), "first material readback");
    Readback(*cmd, *color, *before);
    upload();
    cmd->Transition(*other, ImageLayout::TransferDst);
    cmd->GenerateMipmaps(*other);
    cmd->Transition(*other, ImageStates::FragmentSampled);
    cmd->Transition(*color, ImageStates::ColorAttachment);
    cmd->Transition(*depth, ImageStates::DepthAttachment);
    cmd->BeginRendering(pass);
    cmd->SetVertexInput({{&binding, 1}, attrs});
    cmd->SetRenderingState(state);
    draw(.7f, 1, 0, 0, 1);
    draw(.3f, 0, 1, 0, 1); // Farther fragment must fail Reverse-Z.
    state.depthWrite = false;
    state.blend = true;
    state.srcColor = BlendFactor::SrcAlpha;
    state.dstColor = state.dstAlpha = BlendFactor::OneMinusSrcAlpha;
    cmd->SetRenderingState(state);
    draw(.9f, 0, 0, 1, .5f);
    cmd->EndRendering();
    Readback(*cmd, *color, *read);
    const float backLight[] = {0, 0, -1, 0};
    auto replacement = d.CreateBuffer(lighting->GetDesc(), std::as_bytes(std::span(backLight)));
    Check(replacement && frame->WriteBuffer(0, replacement) && !lighting->Map() && !read->Map(),
          "replacing a descriptor must keep recorded buffers in use");
    d.TrimMemory();
    vertices.Reset();
    texture.Reset();
    material.Reset();
    Finish(d, std::move(cmd));
    Check(frame->WriteBuffer(0, lighting), "restore lighting after completion");
    auto *red = static_cast<unsigned char *>(before->Map());
    Check(red && red[0] == 255 && !red[1] && !red[2], "upload replaced material");
    before->Unmap();
    auto *p = static_cast<unsigned char *>(read->Map());
    Check(p && p[0] >= 126 && p[0] <= 129 && !p[1] && p[2] >= 126 && p[2] <= 129 && p[3] == 255,
          "depth/alpha pixel");
    read->Unmap();
}
void Resolve(Device &d) {
    ImageDesc desc{
        .extent = {W, H, 1}, .samples = SampleCount::X4, .usage = ImageUsage::ColorAttachment};
    if (!d.SupportsImage(desc)) {
        return;
    }
    auto a = d.CreateImage(desc);
    desc.samples = SampleCount::X1;
    desc.usage = desc.usage | ImageUsage::TransferSrc;
    auto b = d.CreateImage(desc);
    auto read = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    Check(a && b && read, "MSAA resources");
    auto cmd = d.CreateCommandBuffer();
    cmd->Begin();
    cmd->Transition(*a, ImageStates::ColorAttachment);
    cmd->Transition(*b, ImageStates::ColorAttachment);
    ColorAttachment c{};
    c.view = a->GetView();
    c.resolveView = b->GetView();
    c.clearColor.floats = {1, .25f, 0, 1};
    cmd->BeginRendering(
        {.colors = {&c, 1}, .depth = {}, .stencil = {}, .renderArea = {0, 0, W, H}});
    cmd->EndRendering();
    Readback(*cmd, *b, *read);
    Finish(d, std::move(cmd));
    auto *p = static_cast<unsigned char *>(read->Map());
    Check(p && p[Pitch] == 255 && p[Pitch + 1] >= 63 && p[Pitch + 1] <= 65,
          "MSAA resolve or pitch");
    read->Unmap();
}
void Render(Device &d, Preview &preview, PreviewOptions opts) {
    auto dst = d.CreateImage(
        {.extent = {W, H, 1}, .usage = ImageUsage::TransferSrc | ImageUsage::ColorAttachment});
    auto read = d.CreateBuffer({Pitch * H, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    Check(dst && read, "output resources");
    auto view = dst->GetView();
    auto start = Clock::now();
    auto cmd = d.CreateCommandBuffer();
    cmd->Begin();
    Check(view && preview.Record(*cmd, *view, opts), "preview recording");
    Readback(*cmd, *dst, *read);
    auto recorded = Clock::now();
    Finish(d, std::move(cmd));
    auto end = Clock::now();
    auto *p = static_cast<unsigned char *>(read->Map());
    Check(p, "read pixels");
    unsigned different = 0;
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            auto *px = p + Pitch * y + 4 * x;
            if (std::memcmp(px, p, 3)) {
                ++different;
            }
        }
    }
    std::cout << d.GetInfo().apiVersion << " placements=" << opts.placements
              << " hdr=" << preview.UsesHDR() << " mode=" << unsigned(opts.output)
              << " covered=" << different << " record_us="
              << std::chrono::duration_cast<std::chrono::microseconds>(recorded - start).count()
              << " total_us="
              << std::chrono::duration_cast<std::chrono::microseconds>(end - start).count()
              << " bytes=" << d.GetMemoryStats().usedBytes << '\n';
    if (opts.output == Output::Shaded && opts.placements == 1) {
        std::ofstream dump(d.GetInfo().backend == Backend::Vulkan ? "vk.ppm" : "gl.ppm",
                           std::ios::binary);
        dump << "P6\n" << W << ' ' << H << "\n255\n";
        for (unsigned y = 0; y < H; ++y) {
            for (unsigned x = 0; x < W; ++x) {
                dump.write(reinterpret_cast<char *>(p + Pitch * y + 4 * x), 3);
            }
        }
    }
    read->Unmap();
    Check(different > 100 && different < W * H, "no visible scene");
}
int Models(Backend api, int count, char **paths) {
    DeviceDesc desc{
        .backend = api, .framesInFlight = 3, .debug = DebugMode::Validation, .logCallback = Log};
    auto d = CreateDevice(desc);
    if (!d) {
        return 77;
    }
    Preview scene({.maxInFlightBytes = 131072, .maxUploadBytesPerFrame = 65536});
    Check(scene.Restore(*d), "model device");
    auto wait = [&](ImportStatus expected) {
        auto end = Clock::now() + std::chrono::seconds(30);
        ImportStatus status;
        do {
            d->CollectCompleted();
            status = scene.PollImport();
            std::this_thread::yield();
        } while (status == ImportStatus::Loading && Clock::now() < end);
        Check(status == expected, "model load status");
    };
    scene.OpenModel(paths[0]);
    scene.CancelImport();
    wait(ImportStatus::Cancelled);
    for (int i = 0; i < count; ++i) {
        scene.OpenModel("unavailable.glb");
        scene.OpenModel(paths[i]);
        wait(ImportStatus::Ready);
        auto stats = scene.GetModelStats();
        std::cout << paths[i] << " meshes=" << stats.meshes << " triangles=" << stats.triangles
                  << " textures=" << stats.textures << std::endl;
        std::string name = std::filesystem::path(paths[i]).stem().string();
        if (name == "triangle") {
            Check(stats.triangles == 1 && stats.instances == 1, "flat triangle");
        }
        if (name == "sample") {
            Check(stats.triangles == 4 && stats.textures == 2 && stats.instances == 2,
                  "shared meshes");
        }
        Render(*d, scene, {});
        Render(*d, scene, {.output = Output::ObjectId});
        scene.OpenModel("no-such-model.glb");
        wait(ImportStatus::Failed);
        Check(scene.GetModelStats().triangles == stats.triangles, "failed import lost scene");
        Render(*d, scene, {.output = Output::Normals});
    }
    scene.Release();
    Check(scene.Restore(*d), "model restore");
    wait(ImportStatus::Ready);
    Render(*d, scene, {.preferHDR = false});
    scene.Release();
    if (std::filesystem::path(paths[count - 1]).filename() == "sample.glb") {
        auto root = std::filesystem::path(paths[count - 1]).parent_path();
        Check(scene.Restore(*d), "negative cases device");
        wait(ImportStatus::Ready);
        for (auto name : {"required.gltf", "missing.gltf", "invalid.gltf"}) {
            scene.OpenModel(root / name);
            wait(ImportStatus::Failed);
            Check(scene.GetModelStats().triangles == 4, "rejected file replaced active model");
        }
        Render(*d, scene, {});
        scene.Release();
        Preview limited({.maxTextureBytes = 180000});
        Check(limited.Restore(*d), "budget test device");
        limited.OpenModel(paths[count - 1]);
        auto until = Clock::now() + std::chrono::seconds(10);
        while (limited.PollImport() == ImportStatus::Loading && Clock::now() < until) {
            d->CollectCompleted();
            std::this_thread::yield();
        }
        // Two independent 256x256 images must both fall back to 128x128.
        Check(limited.GetModelStats().textureBytes == 174760, "adaptive image dimensions");
        Render(*d, limited, {});
        limited.OpenModel(paths[0]);
        limited.CancelImport();
        Check(limited.GetModelStats().triangles == 4, "cancel kept previous scene");
        limited.CloseModel();
        Check(!limited.GetModelStats().triangles && limited.PollImport() == ImportStatus::Idle,
              "close retained model");
        limited.Release();
        Check(limited.Restore(*d) && limited.PollImport() == ImportStatus::Idle,
              "restore reopened closed model");
        limited.Release();
    }
    d->TrimMemory();
    Check(!d->GetMemoryStats().usedBytes, "retained model resources");
    d.reset();
    Check(!errors, "validation errors importing models");
    return 0;
}
int Run(Backend api) {
    DeviceDesc desc{
        .backend = api, .framesInFlight = 3, .debug = DebugMode::Validation, .logCallback = Log};
    auto d = CreateDevice(desc);
    if (!d) {
        return 77;
    }
    Recording(*d);
    SharedReads(*d);
    StorageSlots(*d);
    DepthAndBlend(*d);
    Resolve(*d);
    Preview scene;
    Check(scene.Restore(*d), "build preview");
    ResizeLighting(*d, scene);
    Render(*d, scene, {});
    for (auto mode : {Output::Normals, Output::ObjectId, Output::Depth}) {
        Render(*d, scene, {.output = mode});
    }
    Render(*d, scene, {.preferHDR = false});
    Render(*d, scene, {.preferHDR = false});
    Render(*d, scene, {.placements = 1000, .preferHDR = false});
    Check(!scene.UsesHDR(), "LDR fallback");
    int cancelled = 0;
    auto pending = d->CreateCommandBuffer();
    pending->Begin();
    Check(pending->OnComplete([&](auto s) {
        if (s == CompletionStatus::Cancelled) {
            ++cancelled;
        }
    }),
          "pending registration");
    d.reset();
    pending.reset();
    Check(cancelled == 1, "device shutdown");
    d = CreateDevice(desc);
    Check(d && scene.Restore(*d), "restore from CPU cache");
    Render(*d, scene, {.preferHDR = false});
    scene.Release();
    d->TrimMemory();
    Check(!d->GetMemoryStats().usedBytes, "retained allocations");
    d.reset();
    Check(!errors, "driver validation errors");
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    try {
        if (argc > 2) {
            return Models(std::string_view(argv[1]) == "vk" ? Backend::Vulkan : Backend::OpenGLES,
                          argc - 2, argv + 2);
        }
        return Run(argc > 1 && std::string_view(argv[1]) == "vk" ? Backend::Vulkan
                                                                 : Backend::OpenGLES);
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
