#include "pocketscene/rhi/device.hpp"
#include "scene_shaders.hpp"
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

using namespace pocketscene::rhi;
namespace {
std::atomic_int errors = 0;
void Log(LogLevel level, LogSource, std::string_view msg) {
    if (level >= LogLevel::Warning) {
        std::cerr << msg << '\n';
    }
    if (level == LogLevel::Error) {
        ++errors;
    }
}
} // namespace
int main(int argc, char **argv) {
    auto api =
        argc == 2 && std::string_view(argv[1]) == "vulkan" ? Backend::Vulkan : Backend::OpenGLES;
    auto device =
        CreateDevice({.backend = api, .debug = DebugMode::Validation, .logCallback = Log});
    if (!device || !device->SupportsExtension(Extension::ComputeShader)) {
        return 77;
    }
    std::array<std::uint32_t, 4> values{0, 1, 7, 42}, expected{1, 2, 8, 43};
    auto layout = device->CreateDescriptorSetLayout(
        {{{0, DescriptorType::StorageBuffer, ShaderStage::Compute}}});
    auto pipeline = device->CreatePipelineLayout({{layout}});
    auto shader = device->CreateShader({assets::increment_comp, pipeline});
    auto set = device->CreateDescriptorSet(layout);
    auto data = device->CreateBuffer(
        {16, BufferUsage::Storage | BufferUsage::TransferSrc | BufferUsage::TransferDst,
         MemoryUsage::GpuOnly});
    auto read = device->CreateBuffer({16, BufferUsage::TransferDst, MemoryUsage::GpuToCpu});
    auto cmd = device->CreateCommandBuffer();
    if (!cmd || !data || !read || !shader || !set || !set->WriteBuffer(0, data)) {
        return 1;
    }
    int callbacks = 0;
    bool pass = false;
    cmd->Begin();
    cmd->UploadBuffer(*data, std::as_bytes(std::span(values)));
    values.fill(0);
    cmd->SetBufferBarrier(
        {data.Get(),
         {PipelineStage::Transfer, Access::TransferWrite},
         {PipelineStage::ComputeShader, Access::ShaderRead | Access::ShaderWrite}});
    cmd->BindShaders({shader});
    // Exceed the first pool page while keeping all recorded versions alive.
    for (unsigned i = 0; i < 20; ++i) {
        auto tmp = device->CreateBuffer({16, BufferUsage::Storage, MemoryUsage::GpuOnly});
        if (!tmp || !set->WriteBuffer(0, tmp)) {
            return 1;
        }
        cmd->BindDescriptorSet(0, set);
    }
    if (!set->WriteBuffer(0, data)) {
        return 1;
    }
    cmd->BindDescriptorSet(0, set);
    // Dispatch must still increment data, even if the caller replaces its binding.
    if (!set->WriteBuffer(0,
                          device->CreateBuffer({16, BufferUsage::Storage, MemoryUsage::GpuOnly}))) {
        return 1;
    }
    cmd->Dispatch(1);
    cmd->SetBufferBarrier({data.Get(),
                           {PipelineStage::ComputeShader, Access::ShaderWrite},
                           {PipelineStage::Transfer, Access::TransferRead}});
    cmd->CopyBuffer(*data, *read, 16);
    cmd->SetBufferBarrier({read.Get(),
                           {PipelineStage::Transfer, Access::TransferWrite},
                           {PipelineStage::Host, Access::HostRead}});
    cmd->End();
    if (!cmd->OnComplete([&, read](CompletionStatus result) {
            ++callbacks;
            if (result != CompletionStatus::Success) {
                return;
            }
            if (auto *p = read->Map()) {
                std::memcpy(values.data(), p, 16);
                read->Unmap();
                pass = values == expected;
            }
        })) {
        return 1;
    }
    read.Reset();
    shader.Reset();
    set.Reset();
    data.Reset();
    device->TrimMemory();
    if (device->Submit(std::move(cmd)) != SubmitStatus::Success) {
        return 1;
    }
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!callbacks && std::chrono::steady_clock::now() < limit) {
        device->CollectCompleted();
        std::this_thread::yield();
    }
    device->TrimMemory();
    device.reset();
    for (auto x : values) {
        std::cout << x << ' ';
    }
    std::cout << '\n';
    return pass && callbacks == 1 && !errors ? 0 : 1;
}
