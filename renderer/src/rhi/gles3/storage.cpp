#include "../execution.hpp"
#include "debug.hpp"

namespace pocketscene::rhi::detail::gles3 {
namespace {
struct FormatInfo {
    GLenum native;
    std::uint32_t bytes, block = 1;
};
FormatInfo Describe(rhi::Format format) {
    using F = rhi::Format;
    switch (format) {
    case F::R8Unorm:
        return {GL_R8, 1};
    case F::RG8Unorm:
        return {GL_RG8, 2};
    case F::RGBA8Unorm:
        return {GL_RGBA8, 4};
    case F::RGBA8Srgb:
        return {GL_SRGB8_ALPHA8, 4};
    case F::R16Float:
        return {GL_R16F, 2};
    case F::RG16Float:
        return {GL_RG16F, 4};
    case F::RGBA16Float:
        return {GL_RGBA16F, 8};
    case F::R32Float:
        return {GL_R32F, 4};
    case F::RG32Float:
        return {GL_RG32F, 8};
    case F::RGBA32Float:
        return {GL_RGBA32F, 16};
    case F::R32Uint:
        return {GL_R32UI, 4};
    case F::Depth16:
        return {GL_DEPTH_COMPONENT16, 2};
    case F::Depth24:
        return {GL_DEPTH_COMPONENT24, 4};
    case F::Depth32Float:
        return {GL_DEPTH_COMPONENT32F, 4};
    case F::Depth24Stencil8:
        return {GL_DEPTH24_STENCIL8, 4};
    case F::ETC2_RGB8:
        return {GL_COMPRESSED_RGB8_ETC2, 8, 4};
    case F::ETC2_RGBA8:
        return {GL_COMPRESSED_RGBA8_ETC2_EAC, 16, 4};
    case F::ASTC_4x4:
        return {GL_COMPRESSED_RGBA_ASTC_4x4_KHR, 16, 4};
    case F::ASTC_6x6:
        return {GL_COMPRESSED_RGBA_ASTC_6x6_KHR, 16, 6};
    default:
        throw std::invalid_argument("Unsupported GLES storage format");
    }
}
} // namespace
GLenum StorageFormat(rhi::Format format) { return Describe(format).native; }
std::uint64_t Estimate(const rhi::ImageDesc &d) {
    const auto f = Describe(d.format);
    auto [w, h, z] = d.extent;
    std::uint64_t bytes = 0;
    for (std::uint32_t i = 0; i < d.mipLevels; ++i) {
        const std::uint64_t blocksX = (w + f.block - 1) / f.block,
                            blocksY = (h + f.block - 1) / f.block;
        bytes += blocksX * blocksY * z * f.bytes;
        w = std::max(w >> 1, 1u);
        h = std::max(h >> 1, 1u);
        z = std::max(z >> 1, 1u);
    }
    return bytes * (d.type == rhi::ImageType::Cube ? 6U : d.arrayLayers) *
           static_cast<unsigned>(d.samples);
}
} // namespace pocketscene::rhi::detail::gles3

namespace pocketscene::rhi::detail {
namespace {
namespace gl = gles3;
class GlStorage final : public Storage {
  public:
    explicit GlStorage(const DeviceDesc &desc)
        : Storage(desc.logCallback), context_(std::in_place, desc.debug != DebugMode::Disabled),
          debug_(std::in_place, *context_, desc.logCallback) {
        maxRenderbufferSize_ = gl::ReadHardware(hardware_, *debug_, desc.debug, textureView);
    }
    std::unique_ptr<Driver> OpenDriver() override { return OpenGL(*this, *context_, *debug_); }
    bool SupportsImage(const ImageDesc &d) const noexcept override {
        const auto &l = Hardware().limits;
        const auto [w, h, z] = d.extent;
        if (d.samples != SampleCount::X1) {
            const auto attachment = IsDepth(d.format) ? ImageUsage::DepthStencilAttachment
                                                      : ImageUsage::ColorAttachment;
            return d.type == ImageType::Image2D && w <= maxRenderbufferSize_ &&
                   h <= maxRenderbufferSize_ && Contains(d.usage, attachment) &&
                   Contains(attachment | ImageUsage::TransientAttachment, d.usage);
        }
        if (d.type == ImageType::Image3D) {
            return !IsDepth(d.format) && d.format < Format::ETC2_RGB8 &&
                   std::max({w, h, z}) <= l.maxImageDimension3D;
        }
        if (d.type == ImageType::Cube) {
            return w <= l.maxCubeSize;
        }
        return w <= l.maxImageDimension2D && h <= l.maxImageDimension2D &&
               d.arrayLayers <= l.maxImageArrayLayers;
    }
    Ref<Buffer> NewBuffer(const BufferDesc &, std::span<const std::byte>) override;
    Ref<Image> NewImage(const ImageDesc &) override;
    Ref<ImageView> NewView(StoredImage &, const ImageViewDesc &, bool) override;
    Ref<Sampler> NewSampler(const SamplerDesc &) override;
    bool Current() const noexcept override { return context_ && context_->IsCurrent(); }
    void Shutdown() noexcept override {
        debug_.reset();
        context_.reset();
    }
    gl::GlDebug &Debug() { return *debug_; }

  private:
    std::optional<gl::EglContext> context_;
    std::optional<gl::GlDebug> debug_;
    std::uint32_t maxRenderbufferSize_;
    PFNGLTEXTUREVIEWEXTPROC textureView = gl::TextureViewProc();
};

template <class Base> class GlResource : public Base {
  public:
    using Base::Base;
    GLuint handle = 0;
    GLenum kind = 0;
    std::uint64_t bytes = 0;
    void Label(const std::string &name) noexcept override {
        if (kind) {
            static_cast<GlStorage &>(*this->storage).Debug().Label(kind, handle, name);
        }
    }
    void DestroyNative() noexcept override {
        if (bytes) {
            this->storage->Account(this->GetType(), bytes, false);
        }
        if (!handle || !this->storage->Ready()) {
            return;
        }
        switch (kind) {
        case GL_BUFFER_KHR:
            glDeleteBuffers(1, &handle);
            break;
        case GL_TEXTURE:
            glDeleteTextures(1, &handle);
            break;
        case GL_RENDERBUFFER:
            glDeleteRenderbuffers(1, &handle);
            break;
        case GL_SAMPLER_KHR:
            glDeleteSamplers(1, &handle);
            break;
        }
    }
};

class GlBuffer final : public GlResource<StoredBuffer> {
  public:
    using GlResource::GlResource;
    bool Ok() const noexcept {
        const auto error = glGetError();
        if (error == GL_CONTEXT_LOST_KHR) {
            storage->Lost();
        }
        return error == GL_NO_ERROR;
    }
    void *MapNative(std::uint64_t offset, std::uint64_t length, bool read) noexcept override {
        glBindBuffer(GL_COPY_WRITE_BUFFER, handle);
        const GLbitfield flags =
            read ? GL_MAP_READ_BIT : GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT;
        auto *p = glMapBufferRange(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset),
                                   static_cast<GLsizeiptr>(length), flags);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        return Ok() ? p : nullptr;
    }
    bool Sync(std::uint64_t offset, std::uint64_t length, bool read) noexcept override {
        if (read) {
            return true; // A read map already synchronizes the mapped range.
        }
        glBindBuffer(GL_COPY_WRITE_BUFFER, handle);
        glFlushMappedBufferRange(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset - start_),
                                 static_cast<GLsizeiptr>(length));
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        return Ok();
    }
    bool UnmapNative() noexcept override {
        glBindBuffer(GL_COPY_WRITE_BUFFER, handle);
        auto ok = glUnmapBuffer(GL_COPY_WRITE_BUFFER);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        return Ok() && ok == GL_TRUE;
    }
};
Ref<Buffer> GlStorage::NewBuffer(const BufferDesc &d, std::span<const std::byte> data) {
    auto buf = MakeRef<GlBuffer>(*this, d);
    buf->kind = GL_BUFFER_KHR;
    glGenBuffers(1, &buf->handle);
    glBindBuffer(GL_COPY_WRITE_BUFFER, buf->handle);
    const GLenum hint = d.memory == MemoryUsage::GpuToCpu   ? GL_STREAM_READ
                        : d.memory == MemoryUsage::CpuToGpu ? GL_DYNAMIC_DRAW
                                                            : GL_STATIC_DRAW;
    const bool whole = data.size() == d.size;
    glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(d.size),
                 whole ? data.data() : nullptr, hint);
    if (!whole && !data.empty()) {
        glBufferSubData(GL_COPY_WRITE_BUFFER, 0, static_cast<GLsizeiptr>(data.size()), data.data());
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    gl::CheckGl("Allocate GLES buffer");
    buf->bytes = d.size;
    Account(ResourceType::Buffer, d.size, true);
    return buf;
}

using GlImage = GlResource<StoredImage>;
Ref<Image> GlStorage::NewImage(const ImageDesc &d) {
    auto image = MakeRef<GlImage>(*this, d);
    const auto width = static_cast<GLsizei>(d.extent.width),
               height = static_cast<GLsizei>(d.extent.height);
    auto format = gl::StorageFormat(d.format);
    if (d.samples != SampleCount::X1) {
        image->kind = GL_RENDERBUFFER;
        glGenRenderbuffers(1, &image->handle);
        glBindRenderbuffer(GL_RENDERBUFFER, image->handle);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, static_cast<GLsizei>(d.samples), format,
                                         width, height);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
    } else {
        image->kind = GL_TEXTURE;
        const GLenum target = d.type == ImageType::Cube           ? GL_TEXTURE_CUBE_MAP
                              : d.type == ImageType::Image3D      ? GL_TEXTURE_3D
                              : d.type == ImageType::Image2DArray ? GL_TEXTURE_2D_ARRAY
                                                                  : GL_TEXTURE_2D;
        glGenTextures(1, &image->handle);
        glBindTexture(target, image->handle);
        const auto levels = static_cast<GLsizei>(d.mipLevels);
        glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, levels - 1);
        if (target == GL_TEXTURE_3D || target == GL_TEXTURE_2D_ARRAY) {
            const auto layers = d.type == ImageType::Image3D ? d.extent.depth : d.arrayLayers;
            glTexStorage3D(target, levels, format, width, height, static_cast<GLsizei>(layers));
        } else {
            glTexStorage2D(target, levels, format, width, height);
        }
        glBindTexture(target, 0);
    }
    gl::CheckGl("Allocate GLES image");
    image->bytes = gl::Estimate(d);
    Account(ResourceType::Image, image->bytes, true);
    return image;
}

class GlView final : public GlResource<StoredView> {
  public:
    using GlResource::GlResource;
    bool Sampleable() const noexcept override {
        if (desc_.range.aspect == ImageAspect::Stencil) {
            return false;
        }
        return full_ || handle ||
               (desc_.range.aspect == ImageAspect::Depth &&
                desc_.range.mipLevelCount == image_->GetDesc().mipLevels &&
                desc_.range.arrayLayerCount == image_->GetDesc().arrayLayers &&
                image_->GetDesc().type == ImageType::Image2D);
    }
};
Ref<ImageView> GlStorage::NewView(StoredImage &image, const ImageViewDesc &d, bool full) {
    auto view = MakeRef<GlView>(image, d, full);
    const auto &src = image.GetDesc();
    // Full views reuse the texture. FBO-only subranges need no new GL name.
    if (!full && textureView && Contains(src.usage, ImageUsage::Sampled) &&
        d.range.aspect != ImageAspect::Stencil) {
        const GLenum target = d.type == ImageViewType::Cube           ? GL_TEXTURE_CUBE_MAP
                              : d.type == ImageViewType::Image3D      ? GL_TEXTURE_3D
                              : d.type == ImageViewType::Image2DArray ? GL_TEXTURE_2D_ARRAY
                                                                      : GL_TEXTURE_2D;
        view->kind = GL_TEXTURE;
        glGenTextures(1, &view->handle);
        const auto &r = d.range;
        textureView(view->handle, target, static_cast<GlImage &>(image).handle,
                    gl::StorageFormat(d.format), r.baseMipLevel, r.mipLevelCount, r.baseArrayLayer,
                    r.arrayLayerCount);
        gl::CheckGl("Create GLES texture view");
    }
    return view;
}
using GlSampler = GlResource<StoredSampler>;
Ref<Sampler> GlStorage::NewSampler(const SamplerDesc &d) {
    auto sampler = MakeRef<GlSampler>(*this, d);
    sampler->kind = GL_SAMPLER_KHR;
    glGenSamplers(1, &sampler->handle);
    auto handle = sampler->handle;
    const auto wrap = [](Wrap w) {
        return w == Wrap::Repeat           ? GL_REPEAT
               : w == Wrap::MirroredRepeat ? GL_MIRRORED_REPEAT
                                           : GL_CLAMP_TO_EDGE;
    };
    auto min =
        d.minFilter == Filter::Nearest
            ? (d.mipFilter == Filter::Nearest ? GL_NEAREST_MIPMAP_NEAREST
                                              : GL_NEAREST_MIPMAP_LINEAR)
            : (d.mipFilter == Filter::Nearest ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR);
    glSamplerParameteri(handle, GL_TEXTURE_MIN_FILTER, min);
    glSamplerParameteri(handle, GL_TEXTURE_MAG_FILTER,
                        d.magFilter == Filter::Nearest ? GL_NEAREST : GL_LINEAR);
    glSamplerParameteri(handle, GL_TEXTURE_WRAP_S, wrap(d.wrapU));
    glSamplerParameteri(handle, GL_TEXTURE_WRAP_T, wrap(d.wrapV));
    glSamplerParameteri(handle, GL_TEXTURE_WRAP_R, wrap(d.wrapW));
    if (d.anisotropy > 1) {
        glSamplerParameterf(handle, GL_TEXTURE_MAX_ANISOTROPY_EXT, d.anisotropy);
    }
    gl::CheckGl("Create GLES sampler");
    return sampler;
}
} // namespace
GLuint GLHandle(Buffer &b) { return static_cast<GlBuffer &>(b).handle; }
Ref<Image> GLWindowImage(Storage &s, const ImageDesc &desc) { return MakeRef<GlImage>(s, desc); }
GLuint GLHandle(Image &im) { return static_cast<GlImage &>(im).handle; }
GLuint GLHandle(Sampler &s) { return static_cast<GlSampler &>(s).handle; }
GLuint GLView(ImageView &v) { return static_cast<GlView &>(v).handle; }
Ref<Storage> OpenGlStorage(const DeviceDesc &desc) { return MakeRef<GlStorage>(desc); }
} // namespace pocketscene::rhi::detail
