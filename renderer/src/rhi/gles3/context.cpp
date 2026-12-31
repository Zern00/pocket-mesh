#include "context.hpp"

#include <EGL/eglext.h>
#include <array>
#include <mutex>
#include <sstream>

namespace pocketscene::rhi::detail::gles3 {
namespace {

// PocketScene contexts share the default EGL display initialization, not GL objects.
struct DisplayState {
    std::mutex mutex;
    std::size_t refs = 0;
    EGLint major = 0, minor = 0;
};

DisplayState displayState;

[[noreturn]] void ThrowEgl(const char *operation, EGLint error) {
    std::ostringstream message;
    message << operation << " failed (EGL 0x" << std::hex << error << ')';
    if (error == EGL_CONTEXT_LOST) {
        throw DeviceLostError(message.str());
    }
    throw std::runtime_error(message.str());
}

bool HasExtension(const char *extensions, std::string_view target) {
    std::string_view remaining = extensions ? extensions : "";
    while (!remaining.empty()) {
        const auto end = remaining.find(' ');
        if (remaining.substr(0, end) == target) {
            return true;
        }
        if (end == std::string_view::npos) {
            break;
        }
        remaining.remove_prefix(end + 1);
    }
    return false;
}

bool AcquireDisplay(EGLDisplay display) {
    const std::lock_guard lock{displayState.mutex};
    if (displayState.refs == 0 &&
        eglInitialize(display, &displayState.major, &displayState.minor) != EGL_TRUE) {
        ThrowEgl("eglInitialize", eglGetError());
    }
    ++displayState.refs;
    return displayState.major > 1 || (displayState.major == 1 && displayState.minor >= 5);
}

void ReleaseDisplay(EGLDisplay display) noexcept {
    const std::lock_guard lock{displayState.mutex};
    if (--displayState.refs == 0) {
        eglTerminate(display);
    }
}

EGLContext CreateHeadlessContext(EGLDisplay display, EGLConfig config, bool egl15,
                                 bool validation) {
    const bool versioned =
        egl15 || HasExtension(eglQueryString(display, EGL_EXTENSIONS), "EGL_KHR_create_context");
    EGLint lastError = EGL_SUCCESS;
    if (versioned) {
        for (const EGLint minor : {2, 1, 0}) {
            for (const bool debug : {validation, false}) {
                std::array<EGLint, 7> attributes{EGL_CONTEXT_MAJOR_VERSION_KHR,
                                                 3,
                                                 EGL_CONTEXT_MINOR_VERSION_KHR,
                                                 minor,
                                                 EGL_NONE,
                                                 EGL_NONE,
                                                 EGL_NONE};
                if (debug) {
                    attributes[4] = egl15 ? EGL_CONTEXT_OPENGL_DEBUG : EGL_CONTEXT_FLAGS_KHR;
                    attributes[5] = egl15 ? EGL_TRUE : EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR;
                }
                const auto context =
                    eglCreateContext(display, config, EGL_NO_CONTEXT, attributes.data());
                if (context != EGL_NO_CONTEXT) {
                    return context;
                }
                lastError = eglGetError();
                if (lastError == EGL_CONTEXT_LOST || lastError == EGL_BAD_ALLOC) {
                    ThrowEgl("eglCreateContext", lastError);
                }
                if (!debug) {
                    break;
                }
            }
        }
    }
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const auto context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    if (context == EGL_NO_CONTEXT) {
        lastError = eglGetError();
        ThrowEgl("eglCreateContext (GLES 3)", lastError);
    }
    return context;
}

} // namespace

EglContext::EglContext(bool validation) {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
        throw std::runtime_error{"GLES device needs a thread without a current EGL context"};
    }
    previousApi_ = eglQueryAPI();
    try {
        const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY) {
            ThrowEgl("eglGetDisplay", eglGetError());
        }
        const bool egl15 = AcquireDisplay(display);
        display_ = display;
        if (eglBindAPI(EGL_OPENGL_ES_API) != EGL_TRUE) {
            ThrowEgl("eglBindAPI", eglGetError());
        }
        apiBound_ = true;
        const EGLint configAttributes[] = {EGL_RENDERABLE_TYPE,
                                           EGL_OPENGL_ES3_BIT_KHR,
                                           EGL_SURFACE_TYPE,
#ifdef __ANDROID__
                                           EGL_PBUFFER_BIT | EGL_WINDOW_BIT,
#else
                                           EGL_PBUFFER_BIT,
#endif
                                           EGL_RED_SIZE,
                                           8,
                                           EGL_GREEN_SIZE,
                                           8,
                                           EGL_BLUE_SIZE,
                                           8,
                                           EGL_ALPHA_SIZE,
                                           8,
                                           EGL_NONE};
        config = nullptr;
        EGLint count = 0;
        if (eglChooseConfig(display_, configAttributes, &config, 1, &count) != EGL_TRUE) {
            ThrowEgl("eglChooseConfig", eglGetError());
        }
        if (count == 0) {
            throw std::runtime_error{"No EGL config for a GLES 3 pbuffer"};
        }
        context_ = CreateHeadlessContext(display_, config, egl15, validation);
        const EGLint pbufferAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        surface_ = eglCreatePbufferSurface(display_, config, pbufferAttributes);
        if (surface_ == EGL_NO_SURFACE) {
            ThrowEgl("eglCreatePbufferSurface", eglGetError());
        }
        if (eglMakeCurrent(display_, surface_, surface_, context_) != EGL_TRUE) {
            ThrowEgl("eglMakeCurrent", eglGetError());
        }
    } catch (...) {
        Reset();
        throw;
    }
}

EglContext::~EglContext() { Reset(); }

bool EglContext::IsCurrent() const noexcept {
    return thread_ == std::this_thread::get_id() && context_ != EGL_NO_CONTEXT &&
           eglGetCurrentContext() == context_;
}

void EglContext::Reset() noexcept {
    if (thread_ != std::this_thread::get_id()) {
        std::terminate();
    }
    if (IsCurrent()) {
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (context_ != EGL_NO_CONTEXT) {
        eglDestroyContext(display_, context_);
    }
    if (surface_ != EGL_NO_SURFACE) {
        eglDestroySurface(display_, surface_);
    }
    if (display_ != EGL_NO_DISPLAY) {
        ReleaseDisplay(display_);
    }
    if (apiBound_ && eglGetCurrentContext() == EGL_NO_CONTEXT) {
        eglBindAPI(previousApi_);
    }
}

} // namespace pocketscene::rhi::detail::gles3
