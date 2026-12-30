#pragma once

#include "../backend.hpp"

#include <EGL/egl.h>
#include <thread>

namespace pocketscene::rhi::detail::gles3 {

class EglContext final {
  public:
    explicit EglContext(bool validation);
    ~EglContext();
    EglContext(const EglContext &) = delete;
    EglContext &operator=(const EglContext &) = delete;
    [[nodiscard]] bool IsCurrent() const noexcept;
    EGLDisplay Display() const { return display_; }
    EGLConfig config{};
    bool Bind(EGLSurface surface) const {
        auto target = surface ? surface : surface_;
        return eglMakeCurrent(display_, target, target, context_) == EGL_TRUE;
    }

  private:
    void Reset() noexcept;
    std::thread::id thread_ = std::this_thread::get_id();
    EGLenum previousApi_ = EGL_OPENGL_ES_API;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
    bool apiBound_ = false;
};

} // namespace pocketscene::rhi::detail::gles3
