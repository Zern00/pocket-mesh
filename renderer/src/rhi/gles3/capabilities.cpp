#include "debug.hpp"
#include <algorithm>
#include <sstream>
#include <vector>

namespace pocketscene::rhi::detail::gles3 {
void CheckGl(const char *operation) {
    GLenum error = glGetError();
    if (error == GL_NO_ERROR) {
        return;
    }
    while (error != GL_CONTEXT_LOST_KHR) {
        const auto next = glGetError();
        if (next == GL_NO_ERROR) {
            break;
        }
        if (next == GL_CONTEXT_LOST_KHR) {
            error = next;
        }
    }
    std::ostringstream message;
    message << operation << " failed (GL 0x" << std::hex << error << ')';
    if (error == GL_CONTEXT_LOST_KHR) {
        throw DeviceLostError(message.str());
    }
    throw std::runtime_error(message.str());
}

namespace {

bool HasExtension(std::string_view name) {
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint index = 0; index < count; ++index) {
        const auto *extension = glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(index));
        if (extension && name == reinterpret_cast<const char *>(extension)) {
            return true;
        }
    }
    return false;
}

std::string ReadString(GLenum property) {
    const auto *value = glGetString(property);
    return value ? reinterpret_cast<const char *>(value) : "";
}

std::uint32_t ReadLimit(GLenum limit) {
    GLint value = 0;
    glGetIntegerv(limit, &value);
    return static_cast<std::uint32_t>(std::max(0, value));
}

} // namespace

std::uint32_t ReadHardware(HardwareInfo &hw, GlDebug &debug, DebugMode mode,
                           PFNGLTEXTUREVIEWEXTPROC textureView) {
    const auto major = ReadLimit(GL_MAJOR_VERSION);
    const auto minor = ReadLimit(GL_MINOR_VERSION);
    CheckGl("Query GLES version");
    if (major < 3) {
        throw std::runtime_error("OpenGL ES 3.0 or later is required");
    }
    const bool compute = major > 3 || minor >= 1;
    const bool es32 = major > 3 || minor >= 2;
    const bool halfFloat =
        HasExtension("GL_EXT_color_buffer_half_float") || HasExtension("GL_EXT_color_buffer_float");
    const auto maxRenderbufferSize = ReadLimit(GL_MAX_RENDERBUFFER_SIZE);
    using E = rhi::Extension;
    using F = rhi::Format;
    using U = rhi::ImageUsage;
    hw.device.backend = rhi::Backend::OpenGLES;
    hw.device.deviceName = ReadString(GL_RENDERER);
    hw.device.vendorName = ReadString(GL_VENDOR);
    hw.device.driverVersion = hw.device.apiVersion = ReadString(GL_VERSION);
    auto &limits = hw.limits;
    limits.maxImageDimension2D = ReadLimit(GL_MAX_TEXTURE_SIZE);
    limits.maxImageDimension3D = ReadLimit(GL_MAX_3D_TEXTURE_SIZE);
    limits.maxImageArrayLayers = ReadLimit(GL_MAX_ARRAY_TEXTURE_LAYERS);
    limits.maxCubeSize = ReadLimit(GL_MAX_CUBE_MAP_TEXTURE_SIZE);
    limits.maxColorAttachments =
        std::min(ReadLimit(GL_MAX_COLOR_ATTACHMENTS), ReadLimit(GL_MAX_DRAW_BUFFERS));
    limits.maxVertexAttributes = ReadLimit(GL_MAX_VERTEX_ATTRIBS);
    limits.uniformBufferOffsetAlignment =
        std::max(1U, ReadLimit(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT));
    limits.maxUniformBufferRange = ReadLimit(GL_MAX_UNIFORM_BLOCK_SIZE);
    if (compute) {
        hw.Enable(E::ComputeShader);
        hw.Enable(E::StorageBuffer);
        hw.Enable(E::StorageImage);
        hw.glStorageBindings = ReadLimit(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS);
        hw.glImageUnits = ReadLimit(GL_MAX_IMAGE_UNITS);
        hw.Enable(E::DrawIndirect);
        GLint64 size = 0;
        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &size);
        limits.maxStorageBufferRange = static_cast<std::uint64_t>(size);
        limits.storageBufferOffsetAlignment = ReadLimit(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT);
        limits.maxComputeWorkGroupInvocations = ReadLimit(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS);
        for (GLuint i = 0; i < 3; ++i) {
            GLint v = 0;
            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, i, &v);
            limits.maxComputeWorkGroupCount[i] = static_cast<std::uint32_t>(v);
            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, i, &v);
            limits.maxComputeWorkGroupSize[i] = static_cast<std::uint32_t>(v);
        }
    }
    if (HasExtension("GL_EXT_texture_filter_anisotropic")) {
        hw.Enable(E::SamplerAnisotropy);
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &limits.maxSamplerAnisotropy);
    }
    hw.Enable(E::IndependentBlend, es32 || HasExtension("GL_EXT_draw_buffers_indexed") ||
                                       HasExtension("GL_OES_draw_buffers_indexed"));
    hw.Enable(E::TextureView, textureView != nullptr);
    hw.Enable(E::TimestampQueries, HasExtension("GL_EXT_disjoint_timer_query"));
    hw.Enable(E::TextureCompressionETC2);
    const bool astc = es32 || HasExtension("GL_KHR_texture_compression_astc_ldr");
    hw.Enable(E::TextureCompressionASTC, astc);
    const bool floatTarget = HasExtension("GL_EXT_color_buffer_float");
    const bool floatLinear = HasExtension("GL_OES_texture_float_linear");
    const bool floatBlend = HasExtension("GL_EXT_float_blend");
    auto add = [&](F fmt, bool renderable, bool linear, bool blend, bool storage = false) {
        const auto native = StorageFormat(fmt);
        auto &props = hw.formats[static_cast<std::size_t>(fmt)];
        props.supportedSamples = rhi::SampleCount::X1;
        props.supportedUsage = U::Sampled | U::TransferDst;
        props.linearFiltering = linear;
        if (storage && compute) {
            props.supportedUsage = props.supportedUsage | U::Storage;
        }
        if (!renderable) {
            return;
        }
        props.blending = blend;
        props.blitSrc = props.blitDst = true;
        props.supportedUsage = props.supportedUsage | U::TransferSrc | U::TransientAttachment |
                               (rhi::IsDepth(fmt) ? U::DepthStencilAttachment : U::ColorAttachment);
        GLint count = 0;
        glGetInternalformativ(GL_RENDERBUFFER, native, GL_NUM_SAMPLE_COUNTS, 1, &count);
        if (count <= 0) {
            return;
        }
        std::vector<GLint> samples(static_cast<std::size_t>(count));
        glGetInternalformativ(GL_RENDERBUFFER, native, GL_SAMPLES, count, samples.data());
        for (auto sample : samples) {
            if (sample == 2 || sample == 4 || sample == 8) {
                props.supportedSamples =
                    props.supportedSamples | static_cast<rhi::SampleCount>(sample);
            }
        }
    };
    add(F::R8Unorm, true, true, true);
    add(F::RG8Unorm, true, true, true);
    add(F::RGBA8Unorm, true, true, true, true);
    add(F::RGBA8Srgb, true, true, true);
    add(F::R16Float, halfFloat, true, halfFloat);
    add(F::RG16Float, halfFloat, true, halfFloat);
    add(F::RGBA16Float, halfFloat, true, halfFloat, true);
    add(F::R32Float, floatTarget, floatLinear, floatBlend, true);
    add(F::RG32Float, floatTarget, floatLinear, floatBlend);
    add(F::RGBA32Float, floatTarget, floatLinear, floatBlend, true);
    add(F::R32Uint, true, false, false, true);
    add(F::Depth16, true, false, false);
    add(F::Depth24, true, false, false);
    add(F::Depth32Float, true, false, false);
    add(F::Depth24Stencil8, true, false, false);
    add(F::ETC2_RGB8, false, true, false);
    add(F::ETC2_RGBA8, false, true, false);
    if (astc) {
        add(F::ASTC_4x4, false, true, false);
        add(F::ASTC_6x6, false, true, false);
    }
    CheckGl("Query GLES hardware properties");
    if (mode != DebugMode::Disabled) {
        hw.Enable(E::DebugUtils, debug.Configure(es32, HasExtension("GL_KHR_debug")));
        CheckGl("Configure GLES diagnostics");
    }
    return maxRenderbufferSize;
}

PFNGLTEXTUREVIEWEXTPROC TextureViewProc() {
    if (HasExtension("GL_EXT_texture_view")) {
        return reinterpret_cast<PFNGLTEXTUREVIEWEXTPROC>(eglGetProcAddress("glTextureViewEXT"));
    }
    if (HasExtension("GL_OES_texture_view")) {
        return reinterpret_cast<PFNGLTEXTUREVIEWEXTPROC>(eglGetProcAddress("glTextureViewOES"));
    }
    return nullptr;
}

} // namespace pocketscene::rhi::detail::gles3
