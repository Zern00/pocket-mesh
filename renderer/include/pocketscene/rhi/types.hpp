#pragma once
#include <array>
#include <bitset>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
namespace pocketscene::rhi {
enum class Backend { Auto, Vulkan, OpenGLES };
enum class DeviceStatus { Ready, Lost, ShuttingDown };
enum class DebugMode { Disabled, Debug, Validation };
enum class LogLevel { Trace, Info, Warning, Error };
enum class LogSource { RHI, Vulkan, OpenGLES, Validation };
// Text is borrowed for this call only. Do not reenter the driver.
using LogCallback = void (*)(LogLevel, LogSource, std::string_view);
struct DeviceDesc {
    Backend backend = Backend::Auto;
    std::uint32_t framesInFlight = 2;
    DebugMode debug = DebugMode::Disabled;
    LogCallback logCallback = nullptr;
    // Borrowed only during CreateDevice. Pass an intact, trusted driver snapshot.
    std::span<const std::byte> pipelineCacheData{};
};
struct DeviceInfo {
    Backend backend = Backend::Auto;
    std::string deviceName, vendorName, driverVersion, apiVersion;
    std::uint32_t vendorId = 0, deviceId = 0;
    bool validationLayer = false;
};
enum class Extension {
    ShaderObject,
    DynamicRendering,
    ComputeShader,
    StorageBuffer,
    StorageImage,
    NonSolidFill,
    SamplerAnisotropy,
    TextureView,
    TextureCompressionETC2,
    TextureCompressionASTC,
    MemoryBudget,
    DebugUtils,
    TimestampQueries,
    SwapchainMaintenance,
    Count
};
using ExtensionSet = std::bitset<static_cast<std::size_t>(Extension::Count)>;
struct DeviceLimits {
    std::uint32_t maxImageDimension2D = 0, maxImageDimension3D = 0, maxImageArrayLayers = 0,
                  maxCubeSize = 0;
    std::uint32_t maxColorAttachments = 0, maxVertexAttributes = 0;
    std::uint64_t maxUniformBufferRange = 0, maxStorageBufferRange = 0;
    std::uint64_t uniformBufferOffsetAlignment = 1, storageBufferOffsetAlignment = 1;
    std::uint32_t maxPushConstantsSize = 128;
    float maxSamplerAnisotropy = 1.0f;
    std::array<std::uint32_t, 3> maxComputeWorkGroupCount{}, maxComputeWorkGroupSize{};
    std::uint32_t maxComputeWorkGroupInvocations = 0;
};
enum class MemoryUsage { Auto, GpuOnly, CpuToGpu, GpuToCpu };
struct MemoryStats {
    std::uint64_t allocatedBytes = 0, usedBytes = 0, bufferBytes = 0, imageBytes = 0;
    std::optional<std::uint64_t> budgetBytes;
};
enum class Format {
    Undefined,
    R8Unorm,
    RG8Unorm,
    RGBA8Unorm,
    RGBA8Srgb,
    BGRA8Unorm,
    BGRA8Srgb,
    R16Float,
    RG16Float,
    RGBA16Float,
    R32Float,
    RG32Float,
    RGBA32Float,
    R32Uint,
    Depth16,
    Depth24,
    Depth32Float,
    Depth24Stencil8,
    ETC2_RGB8,
    ETC2_RGBA8,
    ASTC_4x4,
    ASTC_6x6,
    Count
};
constexpr bool IsDepth(Format f) noexcept {
    return f >= Format::Depth16 && f <= Format::Depth24Stencil8;
}
enum class BufferUsage : std::uint32_t {
    None = 0,
    Vertex = 1,
    Index = 2,
    Uniform = 4,
    TransferSrc = 8,
    TransferDst = 16,
    Storage = 32
};
enum class ImageUsage : std::uint32_t {
    None = 0,
    Sampled = 1,
    ColorAttachment = 2,
    DepthStencilAttachment = 4,
    TransferSrc = 8,
    TransferDst = 16,
    Storage = 32,
    TransientAttachment = 64
};
enum class SampleCount : std::uint32_t { None = 0, X1 = 1, X2 = 2, X4 = 4, X8 = 8 };
enum class ShaderStage : std::uint32_t { None = 0, Vertex = 1, Fragment = 2, Compute = 4, All = 7 };
enum class ColorWriteMask : std::uint32_t {
    None = 0,
    R = 1,
    G = 2,
    B = 4,
    A = 8,
    RGB = 7,
    RGBA = 15
};
enum class PipelineStage : std::uint32_t {
    None = 0,
    VertexInput = 1,
    VertexShader = 2,
    FragmentShader = 4,
    ComputeShader = 8,
    ColorAttachmentOutput = 16,
    DepthStencilTests = 32,
    Transfer = 64,
    Host = 128,
    AllCommands = 256
};
enum class Access : std::uint32_t {
    None = 0,
    VertexRead = 1,
    IndexRead = 2,
    UniformRead = 4,
    ShaderRead = 8,
    ShaderWrite = 16,
    ColorAttachmentRead = 32,
    ColorAttachmentWrite = 64,
    DepthRead = 128,
    DepthWrite = 256,
    TransferRead = 512,
    TransferWrite = 1024,
    HostRead = 2048,
    HostWrite = 4096
};
template <class T>
concept Flags =
    std::same_as<T, BufferUsage> || std::same_as<T, ImageUsage> || std::same_as<T, SampleCount> ||
    std::same_as<T, ShaderStage> || std::same_as<T, ColorWriteMask> ||
    std::same_as<T, PipelineStage> || std::same_as<T, Access>;
template <Flags T> constexpr T operator|(T a, T b) noexcept {
    return static_cast<T>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
template <Flags T> constexpr bool Contains(T all, T bits) noexcept { return (all | bits) == all; }
struct FormatProperties {
    ImageUsage supportedUsage = ImageUsage::None;
    SampleCount supportedSamples = SampleCount::None;
    bool linearFiltering = false, blending = false, blitSrc = false, blitDst = false;
};
struct Extent2D {
    std::uint32_t width = 0, height = 0;
};
struct Extent3D {
    std::uint32_t width = 1, height = 1, depth = 1;
};
struct Rect2D {
    std::uint32_t x = 0, y = 0, width = 0, height = 0;
};
struct Viewport {
    float x = 0, y = 0, width = 0, height = 0, minDepth = 0, maxDepth = 1;
};
using Scissor = Rect2D;
inline constexpr std::uint64_t WholeSize = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::uint32_t RemainingMipLevels = ~0U, RemainingArrayLayers = ~0U;
enum class ImageType { Image2D, Image2DArray, Image3D, Cube };
enum class ImageViewType { Auto, Image2D, Image2DArray, Image3D, Cube };
enum class ImageAspect { Auto, Color, Depth, Stencil, DepthStencil };
struct ImageSubresourceRange {
    bool operator==(const ImageSubresourceRange &) const = default;
    ImageAspect aspect = ImageAspect::Auto;
    std::uint32_t baseMipLevel = 0, mipLevelCount = RemainingMipLevels, baseArrayLayer = 0,
                  arrayLayerCount = RemainingArrayLayers;
};
struct ImageDesc {
    ImageType type = ImageType::Image2D;
    Format format = Format::RGBA8Unorm;
    Extent3D extent{};
    std::uint32_t mipLevels = 1, arrayLayers = 1;
    SampleCount samples = SampleCount::X1;
    ImageUsage usage = ImageUsage::Sampled;
};
enum class ImageLayout {
    Undefined,
    General,
    ColorAttachment,
    DepthAttachment,
    DepthReadOnly,
    ShaderReadOnly,
    TransferSrc,
    TransferDst,
    Present
};
struct ImageState {
    bool operator==(const ImageState &) const = default;
    ImageLayout layout{};
    PipelineStage stages{};
    Access access{};
};
struct BufferState {
    PipelineStage stages{};
    Access access{};
};
namespace ImageStates {
inline constexpr ImageState ColorAttachment{
    ImageLayout::ColorAttachment, PipelineStage::ColorAttachmentOutput,
    Access::ColorAttachmentRead | Access::ColorAttachmentWrite};
inline constexpr ImageState DepthAttachment{ImageLayout::DepthAttachment,
                                            PipelineStage::DepthStencilTests,
                                            Access::DepthRead | Access::DepthWrite};
inline constexpr ImageState DepthReadOnly{ImageLayout::DepthReadOnly,
                                          PipelineStage::DepthStencilTests, Access::DepthRead};
inline constexpr ImageState FragmentSampled{ImageLayout::ShaderReadOnly,
                                            PipelineStage::FragmentShader, Access::ShaderRead};
} // namespace ImageStates
} // namespace pocketscene::rhi
