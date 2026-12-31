#pragma once

#include "context.hpp"

#include <GLES3/gl31.h>

#include <GLES2/gl2ext.h>

namespace pocketscene::rhi::detail::gles3 {

void CheckGl(const char *operation);
GLenum StorageFormat(rhi::Format);
PFNGLTEXTUREVIEWEXTPROC TextureViewProc();
class GlDebug;
std::uint32_t ReadHardware(HardwareInfo &, GlDebug &, DebugMode, PFNGLTEXTUREVIEWEXTPROC);

class GlDebug final {
  public:
    GlDebug(const EglContext &context, LogCallback callback);
    ~GlDebug();
    GlDebug(const GlDebug &) = delete;
    GlDebug &operator=(const GlDebug &) = delete;
    bool Configure(bool coreDebug, bool khrDebug);
    [[nodiscard]] bool Push(std::string_view label) noexcept;
    void Pop() noexcept;
    void Label(GLenum kind, GLuint name, std::string_view label) const noexcept;

  private:
    static void GL_APIENTRY Report(GLenum source, GLenum type, GLuint id, GLenum severity,
                                   GLsizei length, const GLchar *message, const void *user);
    const EglContext &context_;
    LogCallback callback_;
    PFNGLDEBUGMESSAGECALLBACKKHRPROC setCallback_ = nullptr;
    PFNGLPUSHDEBUGGROUPKHRPROC push_ = nullptr;
    PFNGLPOPDEBUGGROUPKHRPROC pop_ = nullptr;
    PFNGLOBJECTLABELKHRPROC label_ = nullptr;
    GLint maxLabelLength_ = 0, maxMessageLength_ = 0, maxGroups_ = 0, groupDepth_ = 0;
};

} // namespace pocketscene::rhi::detail::gles3
