#include "../execution.hpp"
#include "debug.hpp"
#include <map>
#ifdef __ANDROID__
#include <android/native_window.h>
#endif
namespace pocketscene::rhi::detail {
GLuint GLHandle(Buffer &);
GLuint GLHandle(Image &);
GLuint GLHandle(Sampler &);
GLuint GLView(ImageView &);
Ref<Image> GLWindowImage(Storage &, const ImageDesc &);
namespace {
namespace gl = gles3;
struct Stage final : ProgramStage {
    using ProgramStage::ProgramStage;
    GLuint name = 0;
    std::uint64_t id = 0;
    bool flat = false;
    void DestroyNative() noexcept override {
        if (name) {
            glDeleteShader(name);
        }
    }
};
#ifdef __ANDROID__
class EGLScreen final : public Screen {
    gl::EglContext &context;
    EGLSurface surface = EGL_NO_SURFACE;
    ANativeWindow *window;
    Ref<Image> CreateTarget(const ImageDesc &desc) override {
        return GLWindowImage(queue_->storage, desc);
    }
    SwapchainStatus SurfaceError() const {
        return eglGetError() == EGL_CONTEXT_LOST ? SwapchainStatus::DeviceLost
                                                 : SwapchainStatus::SurfaceLost;
    }
    SwapchainStatus Configure(Extent2D) override {
        if (surface) {
            if (!context.Bind(EGL_NO_SURFACE)) {
                return SwapchainStatus::DeviceLost;
            }
            eglDestroySurface(context.Display(), surface);
            surface = EGL_NO_SURFACE;
        }
        {
            surface = eglCreateWindowSurface(context.Display(), context.config, window, nullptr);
            if (!surface || !context.Bind(surface)) {
                return SurfaceError();
            }
            eglSwapInterval(context.Display(), 1);
        }
        EGLint w = 0, h = 0;
        if (!eglQuerySurface(context.Display(), surface, EGL_WIDTH, &w) ||
            !eglQuerySurface(context.Display(), surface, EGL_HEIGHT, &h)) {
            return SurfaceError();
        }
        if (w <= 0 || h <= 0) {
            return SwapchainStatus::Unavailable;
        }
        size_ = {unsigned(w), unsigned(h)};
        return SwapchainStatus::Success;
    }
    SwapchainStatus Next() override { return SwapchainStatus::Success; }
    void Release() override {}
    SwapchainStatus Show() override {
        if (eglSwapBuffers(context.Display(), surface) == EGL_TRUE) {
            EGLint w = 0, h = 0;
            if (!eglQuerySurface(context.Display(), surface, EGL_WIDTH, &w) ||
                !eglQuerySurface(context.Display(), surface, EGL_HEIGHT, &h)) {
                return SurfaceError();
            }
            return (unsigned(w) == size_.width && unsigned(h) == size_.height)
                       ? SwapchainStatus::Success
                       : SwapchainStatus::Suboptimal;
        }
        return SurfaceError();
    }
    void Close() noexcept override {
        context.Bind(EGL_NO_SURFACE);
        if (surface) {
            eglDestroySurface(context.Display(), surface);
        }
        ANativeWindow_release(window);
    }

  public:
    EGLScreen(Queue &q, const SwapchainDesc &d, gl::EglContext &c)
        : Screen(q, d), context(c), window(static_cast<ANativeWindow *>(d.window.window)) {
        ANativeWindow_acquire(window);
    }
    ~EGLScreen() override { Detach(); }
};
#endif
// Storage block and image binding points are baked into GLSL ES. Allocate
// each namespace once per layout, including bindings unused by this stage.
struct GLLayout final : NativePipeline {
    std::map<std::pair<unsigned, unsigned>, unsigned> slots;
    GLLayout(const PipelineLayoutDesc &layout, const HardwareInfo &hw) {
        unsigned buffers = 0, images = 0;
        for (unsigned set = 0; set < layout.sets.size(); ++set) {
            for (auto &b : layout.sets[set]->GetDesc().bindings) {
                bool buffer = b.type == DescriptorType::StorageBuffer;
                if (!buffer && b.type != DescriptorType::StorageImage) {
                    continue;
                }
                auto &next = buffer ? buffers : images;
                auto limit = buffer ? hw.glStorageBindings : hw.glImageUnits;
                Require(b.count <= limit - next, "PipelineLayout exceeds GLES storage bindings");
                slots.emplace(std::pair{set, b.binding}, next);
                next += b.count;
            }
        }
    }
};
struct GLDriver final : Driver {
    Storage &storage;
    gl::EglContext &context;
    gl::GlDebug &debug;
    std::uint64_t next = 1;
    std::map<std::pair<std::uint64_t, std::uint64_t>, GLuint> programs;
    GLDriver(Storage &s, gl::EglContext &c, gl::GlDebug &d) : storage(s), context(c), debug(d) {}
    ~GLDriver() override {
        glUseProgram(0);
        for (auto [key, value] : programs) {
            glDeleteProgram(value);
        }
    }
    Ref<Shader> Compile(const ShaderDesc &d) override {
        auto s = MakeRef<Stage>(storage, d);
        s->flat = !d.asset.flattenedES.empty() &&
                  storage.Hardware().device.apiVersion.find("SwiftShader 4.") != std::string::npos;
        auto source = s->flat ? d.asset.flattenedES : d.asset.glslES;
        auto &layout = static_cast<StoredPipeline &>(*d.layout);
        std::string specialized;
        for (auto &binding : s->bindings) {
            if (binding.desc.type != DescriptorType::StorageBuffer &&
                binding.desc.type != DescriptorType::StorageImage) {
                continue;
            }
            if (!layout.native) {
                layout.native = std::make_unique<GLLayout>(layout.GetDesc(), storage.Hardware());
            }
            const auto &slots = static_cast<GLLayout &>(*layout.native).slots;
            auto slot = slots.at({binding.set, binding.desc.binding});
            if (slot == binding.glSlot) {
                continue;
            }
            if (specialized.empty()) {
                specialized.assign(source);
            }
            auto key = "#define PS_BINDING_" + std::to_string(binding.set) + "_" +
                       std::to_string(binding.desc.binding) + " ";
            auto pos = specialized.find(key);
            Require(pos != std::string::npos, "Missing GLES storage binding definition");
            pos += key.size();
            specialized.replace(pos, specialized.find('\n', pos) - pos, std::to_string(slot));
            binding.glSlot = slot;
        }
        if (!specialized.empty()) {
            source = specialized;
        }
        Require(!source.empty() && source.size() <= INT32_MAX, "Missing GLES shader");
        const GLchar *text = source.data();
        auto size = GLint(source.size());
        s->id = next++;
        s->name = glCreateShader(s->stage == ShaderStage::Compute  ? GL_COMPUTE_SHADER
                                 : s->stage == ShaderStage::Vertex ? GL_VERTEX_SHADER
                                                                   : GL_FRAGMENT_SHADER);
        gl::CheckGl("Create GLES shader");
        Require(s->name, "glCreateShader failed");
        glShaderSource(s->name, 1, &text, &size);
        glCompileShader(s->name);
        GLint ok = 0;
        glGetShaderiv(s->name, GL_COMPILE_STATUS, &ok);
        gl::CheckGl("Compile GLES shader");
        if (!ok) {
            char log[2048]{};
            glGetShaderInfoLog(s->name, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        return s;
    }
    GLuint Link(Stages shaders) {
        auto *a = static_cast<Stage *>(shaders.vertex ? shaders.vertex : shaders.compute);
        auto *b = static_cast<Stage *>(shaders.fragment);
        const auto key = std::pair{a->id, b ? b->id : std::uint64_t(0)};
        if (programs.size() >= 64 && !programs.contains(key)) {
            glDeleteProgram(programs.begin()->second);
            programs.erase(programs.begin());
        }
        auto &program = programs[key];
        if (!program) {
            GLuint p = glCreateProgram();
            Require(p, "glCreateProgram failed");
            glAttachShader(p, a->name);
            if (b) {
                glAttachShader(p, b->name);
            }
            glLinkProgram(p);
            glDetachShader(p, a->name);
            if (b) {
                glDetachShader(p, b->name);
            }
            GLint ok = 0;
            glGetProgramiv(p, GL_LINK_STATUS, &ok);
            if (!ok) {
                char log[2048]{};
                glGetProgramInfoLog(p, sizeof(log), nullptr, log);
                glDeleteProgram(p);
                throw std::runtime_error(log);
            }
            program = p;
        }
        return program;
    }
    std::unique_ptr<Encoder> CreateEncoder() override;
#ifdef __ANDROID__
    std::unique_ptr<Swapchain> Window(Queue &q, const SwapchainDesc &d) override {
        auto s = std::make_unique<EGLScreen>(q, d, context);
        if (s->Resize(d.extent) != SwapchainStatus::Success) {
            return {};
        }
        return s;
    }
#endif
};

GLenum Target(ImageType t) {
    return t == ImageType::Cube           ? GL_TEXTURE_CUBE_MAP
           : t == ImageType::Image2DArray ? GL_TEXTURE_2D_ARRAY
           : t == ImageType::Image3D      ? GL_TEXTURE_3D
                                          : GL_TEXTURE_2D;
}
void Attach(GLenum point, Image &im, GLuint level, GLuint layer) {
    auto &d = im.GetDesc();
    if (d.samples != SampleCount::X1) {
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, point, GL_RENDERBUFFER, GLHandle(im));
    } else if (d.type == ImageType::Image2DArray || d.type == ImageType::Image3D) {
        glFramebufferTextureLayer(GL_FRAMEBUFFER, point, GLHandle(im), GLint(level), GLint(layer));
    } else {
        glFramebufferTexture2D(GL_FRAMEBUFFER, point,
                               d.type == ImageType::Cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer
                                                         : GL_TEXTURE_2D,
                               GLHandle(im), GLint(level));
    }
}
void Attach(GLenum point, ImageView *v) {
    if (!v) {
        return;
    }
    auto &r = v->GetDesc().range;
    Attach(point, v->GetImage(), r.baseMipLevel, r.baseArrayLayer);
}
void Toggle(GLenum flag, bool on) {
    if (on) {
        glEnable(flag);
    } else {
        glDisable(flag);
    }
}
void Apply(const RenderingState &s) {
    constexpr GLenum cmp[] = {GL_NEVER,   GL_LESS,     GL_EQUAL,  GL_LEQUAL,
                              GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    constexpr GLenum stencil[] = {GL_KEEP, GL_ZERO,   GL_REPLACE,   GL_INCR,
                                  GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
    constexpr GLenum factors[] = {GL_ZERO,      GL_ONE,
                                  GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                  GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                  GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                  GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    constexpr GLenum op[] = {GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN,
                             GL_MAX};
    glFrontFace(s.frontFace == FrontFace::Clockwise ? GL_CW : GL_CCW);
    Toggle(GL_CULL_FACE, s.cullMode != CullMode::None);
    glCullFace(s.cullMode == CullMode::Front  ? GL_FRONT
               : s.cullMode == CullMode::Back ? GL_BACK
                                              : GL_FRONT_AND_BACK);
    Toggle(GL_DEPTH_TEST, s.depthTest);
    glDepthMask(s.depthWrite);
    glDepthFunc(cmp[unsigned(s.depthCompare)]);
    Toggle(GL_POLYGON_OFFSET_FILL, s.depthBias);
    glPolygonOffset(s.depthBiasSlope, s.depthBiasConstant);
    Toggle(GL_STENCIL_TEST, s.stencilTest);
    glStencilFunc(cmp[unsigned(s.stencilCompare)], GLint(s.stencilReference), s.stencilReadMask);
    glStencilMask(s.stencilWriteMask);
    glStencilOp(stencil[unsigned(s.stencilFail)], stencil[unsigned(s.stencilDepthFail)],
                stencil[unsigned(s.stencilPass)]);
    Toggle(GL_BLEND, s.blend);
    glBlendFuncSeparate(factors[unsigned(s.srcColor)], factors[unsigned(s.dstColor)],
                        factors[unsigned(s.srcAlpha)], factors[unsigned(s.dstAlpha)]);
    glBlendEquationSeparate(op[unsigned(s.colorOp)], op[unsigned(s.alphaOp)]);
    unsigned m = unsigned(s.colorWriteMask);
    glColorMask(m & 1, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0);
    Toggle(GL_SAMPLE_ALPHA_TO_COVERAGE, s.alphaToCoverage);
}

struct GLEncoder final : Encoder {
    GLDriver &driver;
    GLsync sync = nullptr;
    GLint flatPush = -1;
    GLuint vao = 0, fb = 0, other = 0, push = 0, program = 0;
    Pass pass{};
    bool windowPass = false;
    Stages stages{};
    // Recording retains the referenced sets through GPU completion.
    std::array<StoredSet::Version *, 8> desiredSets{};
    std::bitset<8> dirtySets, sampledSets;
    Input input{};
    Vertex vertices[16]{};
    Index index{};
    GLenum mode = GL_TRIANGLES;
    std::vector<std::byte> stream;
    struct Header {
        Op op;
        std::uint32_t size;
    };
    static size_t Align(size_t n) { return (n + 7u) & ~size_t(7); }
    explicit GLEncoder(GLDriver &d) : driver(d) {}
    ~GLEncoder() override {
        if (sync) {
            glDeleteSync(sync);
        }
        if (vao) {
            glDeleteVertexArrays(1, &vao);
        }
        if (push) {
            glDeleteBuffers(1, &push);
        }
        if (fb) {
            glDeleteFramebuffers(1, &fb);
        }
        if (other) {
            glDeleteFramebuffers(1, &other);
        }
    }
    void Begin() override {
        stream.clear();
        started = false;
    }
    void Encode(Op op, std::span<const std::byte> data) override {
        Header h{op, std::uint32_t(data.size())};
        auto offset = stream.size();
        auto size = sizeof(h) + Align(data.size());
        if (size > stream.max_size() - offset) {
            throw std::bad_alloc();
        }
        stream.resize(offset + size);
        std::memcpy(stream.data() + offset, &h, sizeof(h));
        std::memcpy(stream.data() + offset + sizeof(h), data.data(), data.size());
    }
    void End() override {}
    void Submit(Screen *) override {
        started = true;
        try {
            if (!vao) {
                glGenVertexArrays(1, &vao);
            }
            glBindVertexArray(vao);
            glDisable(GL_DITHER);
            std::span<const std::byte> bytes = stream;
            while (!bytes.empty()) {
                Require(bytes.size() >= sizeof(Header), "Truncated command");
                auto h = Read<Header>(bytes.first(sizeof(Header)));
                bytes = bytes.subspan(sizeof(Header));
                Require(h.size && Align(h.size) <= bytes.size(), "Invalid stream length");
                Execute(h.op, bytes.first(h.size));
                gl::CheckGl("Execute command");
                bytes = bytes.subspan(Align(h.size));
            }
            glBindVertexArray(0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            // Cached encoders must not pin the previous scene's GL attachments.
            glDeleteVertexArrays(1, &vao);
            glDeleteFramebuffers(1, &fb);
            glDeleteFramebuffers(1, &other);
            vao = fb = other = 0;
            sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            gl::CheckGl("GL fence");
            Require(sync, "Missing GL fence");
        } catch (...) {
            glFinish();
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            throw;
        }
    }
    bool Complete(bool wait) override {
        for (;;) {
            auto result = glClientWaitSync(sync, 0, wait ? 10000000 : 0);
            if (result == GL_TIMEOUT_EXPIRED) {
                if (wait) {
                    continue;
                }
                return false;
            }
            Require(result != GL_WAIT_FAILED, "glClientWaitSync failed");
            glDeleteSync(sync);
            sync = nullptr;
            return true;
        }
    }
    void Fbo(GLuint &name) {
        if (name) {
            glDeleteFramebuffers(1, &name);
        }
        glGenFramebuffers(1, &name);
        glBindFramebuffer(GL_FRAMEBUFFER, name);
    }
    void BeginPass(Pass p) {
        pass = p;
        windowPass = p.count && static_cast<StoredView *>(p.colors[0].view)->screen;
        if (windowPass) {
            Require(p.count == 1 && !p.depth.view && !p.stencil.view && !p.colors[0].resolve,
                    "Window pass must have one color target");
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        } else {
            Fbo(fb);
            GLenum targets[8]{};
            for (unsigned i = 0; i < p.count; i++) {
                targets[i] = GL_COLOR_ATTACHMENT0 + i;
                Attach(targets[i], p.colors[i].view);
            }
            glDrawBuffers(GLsizei(p.count), targets);
            if (!p.count) {
                glReadBuffer(GL_NONE);
            }
            Attach(GL_DEPTH_ATTACHMENT, p.depth.view);
            Attach(GL_STENCIL_ATTACHMENT, p.stencil.view);
            Require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                    "Incomplete rendering FBO");
        }
        glEnable(GL_SCISSOR_TEST);
        ScissorRect(p.area);
        glColorMask(1, 1, 1, 1);
        glDepthMask(1);
        glStencilMask(~0u);
        for (unsigned i = 0; i < p.count; i++) {
            if (p.colors[i].load == LoadOp::Clear) {
                auto &c = p.colors[i];
                if (c.view->GetFormat() == Format::R32Uint) {
                    glClearBufferuiv(GL_COLOR, GLint(i), c.clear.uints.data());
                } else {
                    glClearBufferfv(GL_COLOR, GLint(i), c.clear.floats.data());
                }
            }
        }
        if (p.depth.view && p.depth.load == LoadOp::Clear) {
            glClearBufferfv(GL_DEPTH, 0, &p.clearDepth);
        }
        if (p.stencil.view && p.stencil.load == LoadOp::Clear) {
            GLint x = GLint(p.clearStencil);
            glClearBufferiv(GL_STENCIL, 0, &x);
        }
    }
    void EndPass() {

        glDisable(GL_SCISSOR_TEST);
        if (windowPass) {
            return;
        }
        auto &a = pass.area;
        for (unsigned i = 0; i < pass.count; i++) {
            if (auto *resolve = pass.colors[i].resolve) {
                Fbo(other);
                Attach(GL_COLOR_ATTACHMENT0, resolve);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
                glReadBuffer(GL_COLOR_ATTACHMENT0 + i);
                glBlitFramebuffer(GLint(a.x), GLint(a.y), GLint(a.x + a.width),
                                  GLint(a.y + a.height), GLint(a.x), GLint(a.y),
                                  GLint(a.x + a.width), GLint(a.y + a.height), GL_COLOR_BUFFER_BIT,
                                  GL_NEAREST);
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, fb);
        GLenum discard[10];
        GLsizei count = 0;
        for (unsigned i = 0; i < pass.count; i++) {
            if (pass.colors[i].store == StoreOp::Discard) {
                discard[count++] = GL_COLOR_ATTACHMENT0 + i;
            }
        }
        if (pass.depth.view && pass.depth.store == StoreOp::Discard) {
            discard[count++] = GL_DEPTH_ATTACHMENT;
        }
        if (pass.stencil.view && pass.stencil.store == StoreOp::Discard) {
            discard[count++] = GL_STENCIL_ATTACHMENT;
        }
        if (count) {
            glInvalidateFramebuffer(GL_FRAMEBUFFER, count, discard);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    void ScissorRect(Rect2D r) {
        glScissor(GLint(r.x), GLint(r.y), GLsizei(r.width), GLsizei(r.height));
    }

    void ApplyPendingSets() {
        if (dirtySets.none()) {
            return;
        }
        for (unsigned i = 0; i < desiredSets.size(); ++i) {
            if (dirtySets[i]) {
                ApplySet({i, desiredSets[i]});
            }
        }
        dirtySets.reset();
    }
    void ApplySet(Descriptors d) {
        unsigned unit = 0, block = 1;
        for (auto *s : {stages.vertex, stages.fragment, stages.compute}) {
            if (s) {
                for (auto &b : s->bindings) {
                    const auto type = b.desc.type;
                    for (unsigned element = 0; element < b.desc.count; ++element) {
                        auto textureUnit = unit;
                        auto blockIndex = block;
                        if (type == DescriptorType::CombinedImageSampler) {
                            ++unit;
                        }
                        if (type == DescriptorType::UniformBuffer) {
                            ++block;
                        }
                        if (d.index != b.set) {
                            continue;
                        }
                        auto &slots = d.set->slots_;
                        auto it = std::ranges::find_if(slots, [&](const auto &a) {
                            return a.binding == b.desc.binding && a.element == element;
                        });
                        Require(it != slots.end(), "Missing GLES descriptor");
                        auto name = b.name;
                        if (b.desc.count > 1) {
                            name += "[" + std::to_string(element) + "]";
                        }
                        if (type == DescriptorType::UniformBuffer ||
                            type == DescriptorType::StorageBuffer) {
                            bool uniform = type == DescriptorType::UniformBuffer;
                            if (uniform && static_cast<Stage *>(s)->flat) {
                                auto location = glGetUniformLocation(program, name.c_str());
                                if (location < 0) {
                                    continue;
                                }
                                glBindBuffer(GL_UNIFORM_BUFFER,
                                             GLHandle(static_cast<Buffer &>(*it->resource)));
                                auto *values = static_cast<const GLfloat *>(
                                    glMapBufferRange(GL_UNIFORM_BUFFER, GLintptr(it->offset),
                                                     GLsizeiptr(b.blockSize), GL_MAP_READ_BIT));
                                Require(values, "Reading flattened uniform buffer failed");
                                glUniform4fv(location, GLsizei(b.blockSize / 16), values);
                                glUnmapBuffer(GL_UNIFORM_BUFFER);
                                continue;
                            }
                            if (uniform) {
                                auto idx = glGetUniformBlockIndex(program, name.c_str());
                                if (idx == GL_INVALID_INDEX) {
                                    continue;
                                }
                                glUniformBlockBinding(program, idx, blockIndex);
                            }
                            glBindBufferRange(uniform ? GL_UNIFORM_BUFFER
                                                      : GL_SHADER_STORAGE_BUFFER,
                                              uniform ? blockIndex : b.glSlot + element,
                                              GLHandle(static_cast<Buffer &>(*it->resource)),
                                              GLintptr(it->offset), GLsizeiptr(it->size));
                        } else {
                            auto &view = static_cast<ImageView &>(*it->resource);
                            auto &r = view.GetDesc().range;
                            auto texture = GLView(view);
                            if (type == DescriptorType::StorageImage) {
                                glBindImageTexture(
                                    b.glSlot + element,
                                    texture ? texture : GLHandle(view.GetImage()),
                                    texture ? 0 : GLint(r.baseMipLevel), r.arrayLayerCount > 1,
                                    texture ? 0 : GLint(r.baseArrayLayer), GL_READ_WRITE,
                                    gl::StorageFormat(view.GetFormat()));
                            } else {
                                sampledSets.set(d.index);
                                glActiveTexture(GL_TEXTURE0 + textureUnit);
                                auto t = view.GetDesc().type;
                                GLenum target = t == ImageViewType::Image2D   ? GL_TEXTURE_2D
                                                : t == ImageViewType::Cube    ? GL_TEXTURE_CUBE_MAP
                                                : t == ImageViewType::Image3D ? GL_TEXTURE_3D
                                                                              : GL_TEXTURE_2D_ARRAY;
                                glBindTexture(target,
                                              texture ? texture : GLHandle(view.GetImage()));
                                glBindSampler(textureUnit, GLHandle(*it->sampler));
                                glUniform1i(glGetUniformLocation(program, name.c_str()),
                                            GLint(textureUnit));
                            }
                        }
                    }
                }
            }
        }
    }
    void DrawVertices(DrawArgs args, bool indexed) {
        for (unsigned i = 0; i < 16; i++) {
            glDisableVertexAttribArray(i);
        }
        for (unsigned i = 0; i < input.attributeCount; i++) {
            auto a = input.attributes[i];
            auto &v = vertices[a.slot];
            auto b = std::find_if(input.bindings, input.bindings + input.bindingCount,
                                  [&](auto &x) { return x.slot == a.slot; });
            auto off = std::int64_t(v.offset) + a.offset +
                       (b->instanced ? 0 : std::int64_t(args.offset) * b->stride);
            Require(off >= 0, "Invalid GLES base vertex");
            glBindBuffer(GL_ARRAY_BUFFER, GLHandle(*v.buffer));
            glVertexAttribPointer(a.location, 2 + GLint(a.format), GL_FLOAT, GL_FALSE,
                                  GLsizei(b->stride), reinterpret_cast<void *>(off));
            glVertexAttribDivisor(a.location, b->instanced ? 1 : 0);
            glEnableVertexAttribArray(a.location);
        }
        if (indexed) {
            bool shortIndex = index.type == IndexType::UInt16;
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, GLHandle(*index.buffer));
            auto off = index.offset + args.first * (shortIndex ? 2ull : 4ull);
            glDrawElementsInstanced(mode, GLsizei(args.count),
                                    shortIndex ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                                    reinterpret_cast<void *>(off), GLsizei(args.instances));
        } else {
            glDrawArraysInstanced(mode, GLint(args.first), GLsizei(args.count),
                                  GLsizei(args.instances));
        }
    }
    void PixelTransfer(Transfer t, bool upload) {
        auto &r = t.region;
        auto &im = *t.image;
        auto &d = im.GetDesc();
        auto pitch = GLint(r.rowPitch / PixelBytes(d.format));
        GLenum format = GL_RGBA, type = GL_UNSIGNED_BYTE;
        switch (d.format) {
        case Format::R32Uint:
            format = GL_RED_INTEGER;
            type = GL_UNSIGNED_INT;
            break;
        case Format::R8Unorm:
            format = GL_RED;
            break;
        case Format::RG8Unorm:
            format = GL_RG;
            break;
        case Format::R16Float:
            format = GL_RED;
            type = GL_HALF_FLOAT;
            break;
        case Format::RG16Float:
            format = GL_RG;
            type = GL_HALF_FLOAT;
            break;
        case Format::RGBA16Float:
            type = GL_HALF_FLOAT;
            break;
        case Format::R32Float:
            format = GL_RED;
            type = GL_FLOAT;
            break;
        case Format::RG32Float:
            format = GL_RG;
            type = GL_FLOAT;
            break;
        case Format::RGBA32Float:
            type = GL_FLOAT;
            break;
        case Format::Depth16:
            format = GL_DEPTH_COMPONENT;
            type = GL_UNSIGNED_SHORT;
            break;
        case Format::Depth24:
            format = GL_DEPTH_COMPONENT;
            type = GL_UNSIGNED_INT;
            break;
        case Format::Depth32Float:
            format = GL_DEPTH_COMPONENT;
            type = GL_FLOAT;
            break;
        default:
            break;
        }
        GLenum bind = upload ? GL_PIXEL_UNPACK_BUFFER : GL_PIXEL_PACK_BUFFER;
        GLenum row = upload ? GL_UNPACK_ROW_LENGTH : GL_PACK_ROW_LENGTH;
        GLenum align = upload ? GL_UNPACK_ALIGNMENT : GL_PACK_ALIGNMENT;
        auto w = GLsizei(r.extent.width), h = GLsizei(r.extent.height);
        auto target = Target(d.type);
        auto x = GLint(r.x), y = GLint(r.y), level = GLint(r.mipLevel);
        glBindBuffer(bind, GLHandle(*t.buffer));
        glPixelStorei(row, pitch);
        glPixelStorei(align, 1);
        auto *ptr = reinterpret_cast<void *>(r.bufferOffset);
        if (upload) {
            glBindTexture(target, GLHandle(im));
            if (target == GL_TEXTURE_2D_ARRAY || target == GL_TEXTURE_3D) {
                glTexSubImage3D(target, level, x, y, GLint(r.layer + r.z), w, h,
                                GLsizei(r.extent.depth), format, type, ptr);
            } else {
                glTexSubImage2D(target == GL_TEXTURE_CUBE_MAP
                                    ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + r.layer
                                    : target,
                                level, x, y, w, h, format, type, ptr);
            }
        } else {
            for (unsigned z = 0; z < r.extent.depth; z++) {
                Fbo(fb);
                Attach(IsDepth(d.format) ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, im,
                       r.mipLevel, r.layer + r.z + z);
                glReadPixels(
                    x, y, w, h, format, type,
                    reinterpret_cast<void *>(r.bufferOffset + r.rowPitch * r.extent.height * z));
            }
        }
        glPixelStorei(row, 0);
        glPixelStorei(align, 4);
        glBindBuffer(bind, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    void BlitRegion(Blit b) {
        auto &a = b.from;
        auto &z = b.to;
        Require(a.extent.depth == z.extent.depth, "Unsupported 3D scaling");
        bool depth = IsDepth(b.src->GetDesc().format);
        GLenum point = depth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0;
        glDisable(GL_SCISSOR_TEST);
        for (unsigned layer = 0; layer < a.extent.depth; ++layer) {
            Fbo(fb);
            Attach(point, *b.src, a.mipLevel, a.layer + a.z + layer);
            Fbo(other);
            Attach(point, *b.dst, z.mipLevel, z.layer + z.z + layer);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
            glBlitFramebuffer(GLint(a.x), GLint(a.y), GLint(a.x + a.extent.width),
                              GLint(a.y + a.extent.height), GLint(z.x), GLint(z.y),
                              GLint(z.x + z.extent.width), GLint(z.y + z.extent.height),
                              depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT,
                              b.filter == Filter::Linear ? GL_LINEAR : GL_NEAREST);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    void Execute(Op op, std::span<const std::byte> data) {
        switch (op) {
        case Op::BeginPass:
            BeginPass(Read<Pass>(data));
            break;
        case Op::EndPass:
            EndPass();
            break;
        case Op::State: {
            auto s = Read<RenderingState>(data);
            Apply(s);
            constexpr GLenum modes[] = {GL_POINTS,    GL_LINES,          GL_LINE_STRIP,
                                        GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN};
            mode = modes[unsigned(s.topology)];
            if (driver.storage.Hardware().Supports(Extension::ComputeShader)) {
                Toggle(GL_SAMPLE_MASK, s.sampleMask != ~0u);
                glSampleMaski(0, s.sampleMask);
            } else {
                Require(s.sampleMask == ~0u, "Sample masks require GLES 3.1");
            }
            break;
        }
        case Op::Viewport: {
            auto v = Read<Viewport>(data);
            glViewport(GLint(v.x), GLint(v.y), GLsizei(v.width), GLsizei(v.height));
            glDepthRangef(v.minDepth, v.maxDepth);
            break;
        }
        case Op::Scissor:
            ScissorRect(Read<Rect2D>(data));
            break;
        case Op::Input:
            input = Read<Input>(data);
            break;
        case Op::Shaders: {
            stages = Read<Stages>(data);
            desiredSets.fill(nullptr);
            dirtySets.reset();
            sampledSets.reset();
            program = driver.Link(stages);
            glUseProgram(program);
            flatPush = -1;
            for (auto *s : {stages.vertex, stages.fragment, stages.compute}) {
                if (s && !s->pushBlock.empty()) {
                    if (static_cast<Stage *>(s)->flat) {
                        flatPush = glGetUniformLocation(program, s->pushBlock.c_str());
                        continue;
                    }
                    auto i = glGetUniformBlockIndex(program, s->pushBlock.c_str());
                    if (i != GL_INVALID_INDEX) {
                        glUniformBlockBinding(program, i, 0);
                    }
                }
            }
            break;
        }
        case Op::Descriptors: {
            auto d = Read<Descriptors>(data);
            if (desiredSets[d.index] != d.set) {
                desiredSets[d.index] = d.set;
                dirtySets.set(d.index);
            }
            break;
        }
        case Op::Vertex: {
            auto b = Read<Vertex>(data);
            vertices[b.index] = b;
            break;
        }
        case Op::Index:
            index = Read<Index>(data);
            break;
        case Op::Push: {
            auto p = Read<Push>(data);
            if (flatPush != -1) {
                GLfloat values[32];
                std::memcpy(values, p.data, sizeof(values));
                glUniform4fv(flatPush, GLsizei(p.size / 16), values);
                break;
            }
            if (!push) {
                glGenBuffers(1, &push);
            }
            glBindBuffer(GL_UNIFORM_BUFFER, push);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(p.data), p.data, GL_STREAM_DRAW);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, push);
            break;
        }
        case Op::Draw:
        case Op::DrawIndexed:
            ApplyPendingSets();
            DrawVertices(Read<DrawArgs>(data), op == Op::DrawIndexed);
            break;
        case Op::Dispatch: {
            auto d = Read<DispatchArgs>(data);
            ApplyPendingSets();
            glDispatchCompute(d.x, d.y, d.z);
            break;
        }
        case Op::BufferBarrier:
        case Op::ImageBarrier: {
            auto before = op == Op::BufferBarrier ? Read<BufferBarrier>(data).before.access
                                                  : Read<ImageBarrier>(data).before.access;
            if (Contains(before, Access::ShaderWrite)) {
                glMemoryBarrier(GL_ALL_BARRIER_BITS);
            }
            break;
        }
        case Op::CopyBuffer: {
            auto b = Read<Copy>(data);
            glBindBuffer(GL_COPY_READ_BUFFER, GLHandle(*b.src));
            glBindBuffer(GL_COPY_WRITE_BUFFER, GLHandle(*b.dst));
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, GLintptr(b.from),
                                GLintptr(b.to), GLsizeiptr(b.size));
            break;
        }
        case Op::Upload:
        case Op::Read:
            PixelTransfer(Read<Transfer>(data), op == Op::Upload);
            if (op == Op::Upload) {
                dirtySets |= sampledSets;
            }
            break;
        case Op::Blit:
            BlitRegion(Read<Blit>(data));
            break;
        case Op::Mips: {
            auto *im = Read<Image *>(data);
            auto target = Target(im->GetDesc().type);
            glBindTexture(target, GLHandle(*im));
            glGenerateMipmap(target);
            dirtySets |= sampledSets;
            break;
        }
        case Op::Debug:
            (void)driver.debug.Push(Read<Label>(data).text);
            break;
        case Op::EndDebug:
            driver.debug.Pop();
            break;
        case Op::Output: {
            Require(windowPass, "Expected a window pass");
            break;
        }
        default:
            throw std::runtime_error("Unknown GLES opcode");
        }
    }
};
std::unique_ptr<Encoder> GLDriver::CreateEncoder() { return std::make_unique<GLEncoder>(*this); }
} // namespace
std::unique_ptr<Driver> OpenGL(Storage &s, gl::EglContext &c, gl::GlDebug &d) {
    return std::make_unique<GLDriver>(s, c, d);
}
} // namespace pocketscene::rhi::detail
