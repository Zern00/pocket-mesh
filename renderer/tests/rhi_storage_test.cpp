#include "pocketscene/rhi/device.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace pocketscene::rhi;
std::atomic_int driverErrors = 0, validationErrors = 0;
void Sink(LogLevel level, LogSource source, std::string_view text) {
    if (level != LogLevel::Error) {
        return;
    }
    if (source == LogSource::RHI) {
        ++validationErrors;
    } else {
        ++driverErrors;
        std::cerr << text << '\n';
    }
}
void Check(bool ok, const char *message) {
    if (!ok) {
        throw std::runtime_error(message);
    }
}
void Buffers(Device &device) {
    const std::array<std::byte, 8> payload{std::byte{17}, std::byte{31}, std::byte{43},
                                           std::byte{87}};
    const BufferDesc upload{64, BufferUsage::Uniform | BufferUsage::TransferSrc,
                            MemoryUsage::CpuToGpu};
    Check(!device.CreateBuffer({}) && !device.CreateBuffer({4, BufferUsage::Index}, payload),
          "invalid buffer");
    auto buf = device.CreateBuffer(upload, payload);
    Check(buf && buf->Write(payload, 56), "partial upload");
    buf->SetDebugName("scene constants");
    Check(buf->GetDebugName() == "scene constants", "debug label");
    Check(!buf->Write(payload, 57) && !buf->Map(64) && !buf->Map(1, WholeSize - 1),
          "buffer bounds");
    auto *p = buf->Map(11, 20);
    Check(p && !buf->Map() && !buf->Write(payload), "active mapping");
    std::memset(p, 1, 20);
    const int before = validationErrors;
    buf->Flush(12, 8);
    buf->Flush();
    buf->Unmap();
    Check(before == validationErrors, "valid flush rejected");
    auto read = device.CreateBuffer({64, BufferUsage::TransferDst, MemoryUsage::GpuToCpu}, payload);
    Check(read && !read->Write(payload), "writable readback");
    p = read->Map(1, 3);
    Check(p && std::memcmp(p, payload.data() + 1, 3) == 0, "initial bytes at mapped offset");
    read->Invalidate();
    read->Unmap();
    auto gpu = device.CreateBuffer({64, BufferUsage::Vertex, MemoryUsage::GpuOnly}, payload);
    Check(gpu && !gpu->Map(), "GPU buffer policy");
    auto stats = device.GetMemoryStats();
    Check(stats.bufferBytes >= 192 && stats.usedBytes >= stats.bufferBytes &&
              stats.allocatedBytes >= stats.usedBytes,
          "buffer statistics");
    std::thread worker([b = std::move(gpu)]() mutable { b.Reset(); });
    worker.join();
    Check(device.GetMemoryStats().bufferBytes == stats.bufferBytes, "worker accessed driver");
    device.CollectCompleted();
    Check(device.GetMemoryStats().bufferBytes < stats.bufferBytes, "uncollected worker buffer");
    Check(buf->Map(4) != nullptr, "map until destruction");
}
void ManyBuffers(Device &device) {
    ResourceDependencies group;
    for (int i = 0; i < 1000; ++i) {
        Check(group.Add(device.CreateBuffer({64, BufferUsage::Uniform})), "many small allocations");
    }
    auto stats = device.GetMemoryStats();
    Check(stats.bufferBytes >= 64000 && stats.allocatedBytes >= stats.usedBytes,
          "bulk allocation accounting");
    group.Clear();
    Check(device.GetMemoryStats().usedBytes == 0, "bulk resource release");
}
void Images(Device &device) {
    Check(!device.CreateImage({.extent = {0, 1, 1}}), "zero-sized image");
    auto transfer = device.CreateImage({.usage = ImageUsage::TransferDst});
    Check(transfer && !transfer->GetView(), "transfer-only view");
    transfer.Reset();
    auto cube = device.CreateImage({.type = ImageType::Cube,
                                    .extent = {16, 16, 1},
                                    .mipLevels = 5,
                                    .usage = ImageUsage::ColorAttachment | ImageUsage::Sampled});
    Check(cube && cube->GetLayout() == ImageLayout::Undefined, "cube allocation");
    cube->SetDebugName("probes");
    const auto stats = device.GetMemoryStats();
    Check(stats.imageBytes >= 6 * 4 * (256 + 64 + 16 + 4 + 1) && !stats.bufferBytes,
          "mip or face accounting");
    auto full = cube->GetView();
    Check(full && full->GetDesc().type == ImageViewType::Cube &&
              full ==
                  cube->GetView(
                      {ImageViewType::Cube, Format::RGBA8Unorm, {ImageAspect::Color, 0, 5, 0, 6}}),
          "normalized default view");
    ImageViewDesc d{ImageViewType::Image2D, Format::Undefined, {ImageAspect::Auto, 2, 1, 3, 1}};
    auto face = cube->GetView(d);
    Check(face && face != full && face == cube->GetView(d) && face->GetExtent().width == 4 &&
              &face->GetImage() == cube.Get(),
          "cube face view");
    Check(!cube->GetView({.range = {.baseMipLevel = 5}}) &&
              !cube->GetView({.range = {.aspect = ImageAspect::Depth}}) &&
              !cube->GetView({.format = Format::R8Unorm}) &&
              !cube->GetView({.range = {.baseArrayLayer = 1}}),
          "invalid view accepted");
    Check(stats.imageBytes == device.GetMemoryStats().imageBytes, "views duplicated image storage");
    auto *expired = face.Get();
    std::thread worker([v = std::move(face)]() mutable { v.Reset(); });
    worker.join();
    face = cube->GetView(d);
    Check(face && face.Get() != expired, "resurrected pending view");
    device.CollectCompleted();
    Check(face == cube->GetView(d), "stale cache eviction");
    full.Reset();
    cube.Reset();
    Check(device.GetMemoryStats().imageBytes == stats.imageBytes, "view did not retain image");
    face.Reset();
    Check(!device.GetMemoryStats().imageBytes, "view ownership cycle");

    auto array = device.CreateImage(
        {.type = ImageType::Image2DArray, .extent = {8, 8, 1}, .arrayLayers = 3});
    auto volume =
        device.CreateImage({.type = ImageType::Image3D, .extent = {8, 8, 8}, .mipLevels = 3});
    Check(array && array->GetView({.type = ImageViewType::Image2D, .range = {.baseArrayLayer = 2}}),
          "array slice");
    auto level = volume ? volume->GetView({.range = {.baseMipLevel = 1}}) : Ref<ImageView>{};
    Check(level && level->GetExtent().depth == 4, "3D mip view");
    auto depth = device.CreateImage(
        {.format = Format::Depth24Stencil8, .usage = ImageUsage::DepthStencilAttachment});
    Check(depth && depth->GetView({.range = {.aspect = ImageAspect::Depth}}) &&
              depth->GetView({.range = {.aspect = ImageAspect::Stencil}}),
          "depth/stencil aspects");

    ImageDesc msaa{.extent = {16, 16, 1},
                   .samples = SampleCount::X4,
                   .usage = ImageUsage::ColorAttachment | ImageUsage::TransientAttachment};
    if (device.SupportsImage(msaa)) {
        auto attachment = device.CreateImage(msaa);
        Check(attachment && attachment->GetView(), "multisample attachment");
    }
    ImageDesc compressed{.format = Format::ETC2_RGB8, .extent = {7, 5, 1}, .mipLevels = 3};
    if (device.SupportsImage(compressed)) {
        auto image = device.CreateImage(compressed);
        Check(image && image->GetView(), "ETC2 image");
    }
}
void Descriptors(Device &device, Ref<Buffer> foreign) {
    Check(!device.CreateSampler({.anisotropy = 0}), "invalid anisotropy");
    auto sampler = device.CreateSampler({});
    auto image = device.CreateImage({});
    auto buf = device.CreateBuffer({256, BufferUsage::Uniform});
    Check(sampler && image && buf, "descriptor resources");
    sampler->SetDebugName("linear");
    BindingDesc ubo{0, DescriptorType::UniformBuffer, ShaderStage::All};
    Check(!device.CreateDescriptorSetLayout({{ubo, ubo}}), "duplicate binding");
    auto layout = device.CreateDescriptorSetLayout(
        {{ubo, {1, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 2}}});
    auto pipeline = device.CreatePipelineLayout({{layout}, 128});
    auto set = device.CreateDescriptorSet(layout);
    Check(layout && pipeline && set && !device.CreatePipelineLayout({{layout}, 129}),
          "layout creation");
    Check(set->WriteBuffer(0, buf, 0, 16) && !set->WriteBuffer(0, foreign, 0, 16) &&
              !set->WriteBuffer(0, buf, 256, 1),
          "descriptor ownership or bounds");
    Check(set->WriteImage(1, image->GetView(), sampler, 1) &&
              !set->WriteImage(1, image->GetView(), sampler, 2),
          "descriptor array");
    auto mips = device.CreateImage({.extent = {4, 4, 1}, .mipLevels = 2});
    Check(bool(mips), "sampled mip image");
    auto part = mips->GetView({.range = {.baseMipLevel = 1}});
    Check(part && set->WriteImage(1, part, sampler, 0) ==
                      device.SupportsExtension(Extension::TextureView),
          "sampled subrange capability");
    part.Reset();
    mips.Reset();
    image.Reset();
    buf.Reset();
    sampler.Reset();
    layout.Reset();
    device.TrimMemory();
    Check(device.GetMemoryStats().imageBytes && device.GetMemoryStats().bufferBytes,
          "lost descriptor dependency");
    set.Reset();
    Check(!device.GetMemoryStats().usedBytes, "descriptor dependency leaked");
}
int Run(Backend api) {
    const DeviceDesc desc{.backend = api, .debug = DebugMode::Validation, .logCallback = Sink};
    auto device = CreateDevice(desc);
    if (!device) {
        return 77;
    }
    Buffers(*device);
    ManyBuffers(*device);
    Images(*device);
    device->TrimMemory();
    Check(!device->GetMemoryStats().allocatedBytes, "idle allocator retained blocks");
    Check(device->GetMemoryStats().budgetBytes.has_value() ==
              device->SupportsExtension(Extension::MemoryBudget),
          "memory budget availability");
    auto old = device->CreateBuffer({256, BufferUsage::Uniform});
    auto image = device->CreateImage({});
    Check(old && image, "allocation after trim");
    auto view = image->GetView();
    Check(view && old->Map(), "keep mapped buffer and view across shutdown");
    device.reset();
    Check(!old->Map() && !image->GetView() && &view->GetImage() == image.Get(),
          "closed device access");
    device = CreateDevice(desc);
    Check(bool(device), "new device generation");
    Descriptors(*device, old);
    std::thread worker(
        [buffer = std::move(old), image = std::move(image), view = std::move(view)]() mutable {
            buffer.Reset();
            image.Reset();
            view.Reset();
        });
    worker.join();
    device.reset();
    Check(validationErrors > 0 && !driverErrors, "missing validation or unexpected driver error");
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    try {
        return Run(argc == 2 && std::string_view(argv[1]) == "vk" ? Backend::Vulkan
                                                                  : Backend::OpenGLES);
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
