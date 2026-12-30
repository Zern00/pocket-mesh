#include "debug.hpp"

#include <algorithm>

namespace pocketscene::rhi::detail::gles3 {
namespace {

template <typename Proc>
Proc LoadProc(bool core, bool extension, const char *coreName, const char *extensionName) {
    if (core) {
        if (const auto proc = eglGetProcAddress(coreName)) {
            return reinterpret_cast<Proc>(proc);
        }
    }
    if (extension) {
        return reinterpret_cast<Proc>(eglGetProcAddress(extensionName));
    }
    return nullptr;
}

GLsizei DebugLength(std::string_view text, GLint capacity) {
    return static_cast<GLsizei>(
        std::min(text.size(), static_cast<std::size_t>(std::max(0, capacity - 1))));
}

} // namespace

GlDebug::GlDebug(const EglContext &context, LogCallback callback)
    : context_(context), callback_(callback) {}
GlDebug::~GlDebug() {
    if (setCallback_ && context_.IsCurrent()) {
        setCallback_(nullptr, nullptr);
    }
}

bool GlDebug::Configure(bool coreDebug, bool khrDebug) {
    if (!coreDebug && !khrDebug) {
        return false;
    }
    setCallback_ = LoadProc<PFNGLDEBUGMESSAGECALLBACKKHRPROC>(
        coreDebug, khrDebug, "glDebugMessageCallback", "glDebugMessageCallbackKHR");
    const auto control = LoadProc<PFNGLDEBUGMESSAGECONTROLKHRPROC>(
        coreDebug, khrDebug, "glDebugMessageControl", "glDebugMessageControlKHR");
    push_ = LoadProc<PFNGLPUSHDEBUGGROUPKHRPROC>(coreDebug, khrDebug, "glPushDebugGroup",
                                                 "glPushDebugGroupKHR");
    pop_ = LoadProc<PFNGLPOPDEBUGGROUPKHRPROC>(coreDebug, khrDebug, "glPopDebugGroup",
                                               "glPopDebugGroupKHR");
    label_ =
        LoadProc<PFNGLOBJECTLABELKHRPROC>(coreDebug, khrDebug, "glObjectLabel", "glObjectLabelKHR");
    if (label_) {
        glGetIntegerv(GL_MAX_LABEL_LENGTH_KHR, &maxLabelLength_);
    }
    if (push_ && pop_) {
        glGetIntegerv(GL_MAX_DEBUG_GROUP_STACK_DEPTH_KHR, &maxGroups_);
        glGetIntegerv(GL_MAX_DEBUG_MESSAGE_LENGTH_KHR, &maxMessageLength_);
    }
    if (setCallback_) {
        glEnable(GL_DEBUG_OUTPUT_KHR);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR);
        setCallback_(&Report, this);
        if (control) {
            control(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, GL_TRUE);
        }
    }
    return setCallback_ || maxLabelLength_ > 1 || (maxGroups_ > 1 && maxMessageLength_ > 1);
}

bool GlDebug::Push(std::string_view label) noexcept {
    if (!push_ || !pop_ || maxGroups_ <= 1 || maxMessageLength_ <= 1 ||
        groupDepth_ >= maxGroups_ - 1 || label.empty() || !context_.IsCurrent()) {
        return false;
    }
    push_(GL_DEBUG_SOURCE_APPLICATION_KHR, 0, DebugLength(label, maxMessageLength_), label.data());
    ++groupDepth_;
    return true;
}

void GlDebug::Pop() noexcept {
    if (pop_ && groupDepth_ > 0 && context_.IsCurrent()) {
        pop_();
        --groupDepth_;
    }
}

void GlDebug::Label(GLenum kind, GLuint name, std::string_view label) const noexcept {
    if (label_ && name && maxLabelLength_ > 1 && !label.empty()) {
        label_(kind, name, DebugLength(label, maxLabelLength_), label.data());
    }
}

void GL_APIENTRY GlDebug::Report(GLenum, GLenum, GLuint, GLenum severity, GLsizei length,
                                 const GLchar *message, const void *user) {
    if (!message || length <= 0) {
        return;
    }
    const auto &self = *static_cast<const GlDebug *>(user);
    const auto level = severity == GL_DEBUG_SEVERITY_HIGH_KHR     ? LogLevel::Error
                       : severity == GL_DEBUG_SEVERITY_MEDIUM_KHR ? LogLevel::Warning
                                                                  : LogLevel::Info;
    Log(self.callback_, level, LogSource::OpenGLES, {message, static_cast<std::size_t>(length)});
}
} // namespace pocketscene::rhi::detail::gles3
