#pragma once
#include "pocketscene/rhi/resources.hpp"
namespace pocketscene::rhi {
enum class CullMode { None, Front, Back, FrontAndBack };
enum class FrontFace { Clockwise, CounterClockwise };
enum class PolygonMode { Fill, Line, Point };
enum class PrimitiveTopology {
    PointList,
    LineList,
    LineStrip,
    TriangleList,
    TriangleStrip,
    TriangleFan
};
enum class CompareOp { Never, Less, Equal, LessOrEqual, Greater, NotEqual, GreaterOrEqual, Always };
enum class StencilOp {
    Keep,
    Zero,
    Replace,
    IncrementClamp,
    DecrementClamp,
    Invert,
    IncrementWrap,
    DecrementWrap
};
enum class BlendFactor {
    Zero,
    One,
    SrcColor,
    OneMinusSrcColor,
    DstColor,
    OneMinusDstColor,
    SrcAlpha,
    OneMinusSrcAlpha,
    DstAlpha,
    OneMinusDstAlpha
};
enum class BlendOp { Add, Subtract, ReverseSubtract, Min, Max };
enum class IndexType { UInt16, UInt32 };
enum class VertexFormat { Float2, Float3, Float4 };
struct VertexBinding {
    std::uint32_t slot, stride;
    bool instanced = false;
};
struct VertexAttribute {
    std::uint32_t location, slot, offset;
    VertexFormat format;
};
struct VertexInput {
    std::span<const VertexBinding> bindings;
    std::span<const VertexAttribute> attributes;
};
// The attachment format selects the corresponding component type.
union ClearColor {
    std::array<float, 4> floats{};
    std::array<std::int32_t, 4> ints;
    std::array<std::uint32_t, 4> uints;
};
struct RenderingState {
    CullMode cullMode = CullMode::Back;
    FrontFace frontFace = FrontFace::CounterClockwise;
    PolygonMode polygonMode = PolygonMode::Fill;
    float lineWidth = 1.0f;
    bool depthBias = false;
    float depthBiasConstant = 0.0f;
    float depthBiasSlope = 0.0f;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;

    bool depthTest = false;
    bool depthWrite = false;
    CompareOp depthCompare = CompareOp::GreaterOrEqual;

    bool stencilTest = false;
    StencilOp stencilFail = StencilOp::Keep;
    StencilOp stencilPass = StencilOp::Keep;
    StencilOp stencilDepthFail = StencilOp::Keep;
    CompareOp stencilCompare = CompareOp::Always;
    std::uint32_t stencilReadMask = 0xff;
    std::uint32_t stencilWriteMask = 0xff;
    std::uint32_t stencilReference = 0;

    bool blend = false;
    BlendFactor srcColor = BlendFactor::One;
    BlendFactor dstColor = BlendFactor::Zero;
    BlendOp colorOp = BlendOp::Add;
    BlendFactor srcAlpha = BlendFactor::One;
    BlendFactor dstAlpha = BlendFactor::Zero;
    BlendOp alphaOp = BlendOp::Add;
    ColorWriteMask colorWriteMask = ColorWriteMask::RGBA;

    bool alphaToCoverage = false;
    std::uint32_t sampleMask = 0xffffffff;
    bool operator==(const RenderingState &) const = default;
};

enum class LoadOp { Load, Clear, Discard };
enum class StoreOp { Store, Discard };

struct ColorAttachment {
    Ref<ImageView> view;
    Ref<ImageView> resolveView;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    ClearColor clearColor{};
};
struct DepthAttachment {
    Ref<ImageView> view;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    float clearDepth = 0.0f;
    bool readOnly = false;
};
struct StencilAttachment {
    Ref<ImageView> view;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    std::uint32_t clearStencil = 0;
};
struct RenderingInfo {
    std::span<const ColorAttachment> colors;
    std::optional<DepthAttachment> depth;
    std::optional<StencilAttachment> stencil;
    Rect2D renderArea;
};

} // namespace pocketscene::rhi
