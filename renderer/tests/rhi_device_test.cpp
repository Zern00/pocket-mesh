#include "pocketscene/rhi/device.hpp"
#include <iostream>
#include <stdexcept>
#include <type_traits>

using namespace pocketscene::rhi;
static_assert(std::is_abstract_v<Device> && std::is_abstract_v<CommandBuffer>);
static_assert(std::is_abstract_v<ImageView> && std::is_abstract_v<DescriptorSetLayout>);
static_assert(!std::is_copy_constructible_v<SwapchainFrame>);
static_assert(std::is_nothrow_move_constructible_v<SwapchainFrame>);
static_assert(noexcept(CreateDevice()));
static_assert(sizeof(Ref<Image>) == sizeof(void *));
static_assert(RenderingState{}.depthCompare == CompareOp::GreaterOrEqual);
static_assert(Contains(ImageUsage::Sampled | ImageUsage::TransferDst, ImageUsage::Sampled));
namespace {
void Require(bool ok, const char *message) {
    if (!ok) {
        throw std::runtime_error(message);
    }
}
class TestSampler final : public Sampler {
  public:
    explicit TestSampler(int &released) : released_(released) {}
    ~TestSampler() override { ++released_; }
    const SamplerDesc &GetDesc() const noexcept override { return desc_; }
    std::string_view GetDebugName() const noexcept override { return {}; }
    void SetDebugName(std::string_view) noexcept override {}

  private:
    int &released_;
    SamplerDesc desc_;
};

int messages = 0;
void ThrowingSink(LogLevel, LogSource, std::string_view) {
    ++messages;
    throw 42;
}
void Contracts() {
    int released = 0;
    auto a = MakeRef<TestSampler>(released);
    auto b = MakeRef<TestSampler>(released);
    ResourceDependencies model, commands;
    Require(model.Add(a) && model.Add(a) && model.Add(b) && commands.Add(a), "Add failed");
    Require(model.Size() == 2 && a->GetRefCount() == 3, "duplicate dependency");
    auto *raw = b.Get();
    b.Reset();
    model.RemoveIf([raw](const Resource &r) { return &r == raw; });
    Require(released == 1 && model.Contains(*a), "selective release");
    a.Reset();
    model.Clear();
    Require(released == 1 && model.Empty(), "model cleared a recorded dependency");
    commands.Clear();
    Require(released == 2, "missing final release");
    Require(DepthAttachment{}.clearDepth == 0, "Reverse-Z clear");
    for (auto count : {0U, 1U, 4U}) {
        Require(!CreateDevice({.framesInFlight = count, .logCallback = ThrowingSink}),
                "invalid frame count");
    }
    Require(!CreateDevice({.backend = static_cast<Backend>(99), .logCallback = ThrowingSink}),
            "invalid backend");
    Require(messages == 4, "missing error callback");
}
int errors = 0;
bool expectVulkanFailure = false;
int vulkanDiagnostics = 0;
void Sink(LogLevel level, LogSource source, std::string_view message) {
    if (expectVulkanFailure && source == LogSource::Vulkan && level >= LogLevel::Warning) {
        ++vulkanDiagnostics;
        return;
    }
    if (level == LogLevel::Error) {
        ++errors;
    }
    if (level >= LogLevel::Warning) {
        std::cerr << message << '\n';
    }
}
int Probe(std::string_view mode) {
    const auto requested = mode == "vk"   ? Backend::Vulkan
                           : mode == "gl" ? Backend::OpenGLES
                                          : Backend::Auto;
    if (mode == "off") {
        for (auto backend : {Backend::Vulkan, Backend::OpenGLES, Backend::Auto}) {
            Require(!CreateDevice({.backend = backend, .logCallback = ThrowingSink}),
                    "disabled backend started");
        }
        return 0;
    }
    if (mode == "fallback") {
        Require(!CreateDevice({.backend = Backend::Vulkan, .logCallback = ThrowingSink}),
                "explicit Vulkan silently fell back");
    }
    expectVulkanFailure = mode == "fallback";
    auto device = CreateDevice({.backend = requested,
                                .framesInFlight = 3,
                                .debug = DebugMode::Validation,
                                .logCallback = Sink});
    if (!device) {
        if (mode == "fallback") {
            Require(!CreateDevice({.backend = Backend::OpenGLES}),
                    "Auto failed despite GLES support");
        }
        return 77;
    }
    Require(device->GetStatus() == DeviceStatus::Ready, "new device is not ready");
    const auto &info = device->GetInfo();
    std::cout << info.deviceName << " / " << info.apiVersion
              << " validation=" << info.validationLayer << '\n';
    Require(!info.deviceName.empty() && !info.apiVersion.empty() &&
                device->GetDesc().framesInFlight == 3,
            "missing metadata");
    if (mode == "fallback") {
        Require(info.backend == Backend::OpenGLES, "failed to use GLES");
        Require(vulkanDiagnostics > 0, "missing fallback diagnostic");
    } else {
        Require(info.backend == requested, "unexpected API");
    }
    if (requested == Backend::Vulkan) {
        Require(info.apiVersion == "Vulkan 1.1", "unexpected Vulkan target");
#ifdef POCKETSCENE_TEST_SHADER_OBJECTS
        constexpr bool objects = true;
#else
        constexpr bool objects = false;
#endif
        Require(device->SupportsExtension(Extension::ShaderObject) == objects &&
                    device->SupportsExtension(Extension::DynamicRendering) == objects,
                "incorrect Vulkan path");
    }
    Require(!device->SupportsExtension(Extension::Count), "extension bounds");
    Require(device->GetLimits().maxUniformBufferRange >= 16 &&
                device->GetLimits().maxImageDimension2D > 0,
            "limits missing");
    Require(device->SupportsImage({.extent = {32, 32, 1},
                                   .usage = ImageUsage::ColorAttachment | ImageUsage::Sampled}),
            "RGBA8 attachment");
    Require(!device->SupportsImage({.format = Format::Count}), "invalid format");
    Require(!device->SupportsImage({.type = ImageType::Cube, .extent = {16, 8, 1}}),
            "rectangular cube");
    Require(!device->SupportsImage({.extent = {0, 1, 1}}), "zero extent");
    Require(!device->SupportsImage({.mipLevels = 2}), "invalid mip chain");
    Require(
        !device->SupportsImage({.usage = ImageUsage::TransientAttachment | ImageUsage::Sampled}),
        "invalid transient usage");
    Require(!device->SupportsImage({.usage = ImageUsage::DepthStencilAttachment}),
            "color as depth");
    auto buffer = device->CreateBuffer({.size = 16, .usage = BufferUsage::Uniform});
    Require(buffer && buffer->GetDesc().size == 16, "Android probe failed");
    std::vector<std::byte> snapshot;
    Require(device->GetPipelineCacheData(snapshot) == (requested == Backend::Vulkan),
            "unexpected pipeline cache support");
    if (requested == Backend::Vulkan) {
        Require(snapshot.size() >= 32, "incomplete Vulkan cache header");
    }
    device.reset();
    buffer.Reset();
    Require(errors == 0, "unexpected validation error");
    device = CreateDevice({.backend = requested,
                           .debug = DebugMode::Disabled,
                           .logCallback = Sink,
                           .pipelineCacheData = snapshot});
    Require(device && !device->SupportsExtension(Extension::DebugUtils) &&
                !device->GetInfo().validationLayer,
            "debug still enabled");
    Require(device->GetDesc().pipelineCacheData.empty(), "device retained borrowed cache data");
    device.reset();
    if (requested == Backend::Vulkan) {
        const auto original = snapshot[16];
        snapshot[16] ^= std::byte{1};
        for (auto size : {snapshot.size(), std::size_t{8}}) {
            auto fresh = CreateDevice({.backend = requested,
                                       .debug = DebugMode::Validation,
                                       .logCallback = Sink,
                                       .pipelineCacheData = std::span(snapshot).first(size)});
            std::vector<std::byte> replacement;
            Require(fresh && fresh->GetPipelineCacheData(replacement) && replacement.size() >= 32 &&
                        replacement[16] == original,
                    "foreign or incomplete cache prevented startup");
        }
        Require(errors == 0, "pipeline cache validation error");
    }
    if (mode != "fallback") {
        auto automatic = CreateDevice({.debug = DebugMode::Debug, .logCallback = Sink});
        Require(automatic && !automatic->GetInfo().validationLayer,
                "Debug requested validation layer");
        if (requested == Backend::Vulkan) {
            Require(automatic->GetInfo().backend == Backend::Vulkan, "Auto didn't prefer Vulkan");
        }
    }
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    try {
        Contracts();
        return argc == 2 ? Probe(argv[1]) : 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
