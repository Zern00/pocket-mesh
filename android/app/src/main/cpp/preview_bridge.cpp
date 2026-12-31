#include "pocketscene/core/profiling.hpp"
#include "pocketscene/rendering/preview.hpp"
#include <android/log.h>
#include <android/native_window_jni.h>
#include <chrono>
#include <jni.h>

namespace {
using namespace pocketscene::rhi;
using namespace pocketscene::rendering;
void Log(LogLevel level, LogSource, std::string_view text) {
    if (level >= LogLevel::Warning) {
        __android_log_print(level == LogLevel::Error ? ANDROID_LOG_ERROR : ANDROID_LOG_WARN,
                            "PocketScene", "%.*s", int(text.size()), text.data());
    }
}
struct Session {
    std::vector<std::byte> initialCache;
    Preview scene;
    std::unique_ptr<Device> device;
    std::unique_ptr<Swapchain> chain;
    std::unique_ptr<ANativeWindow, decltype(&ANativeWindow_release)> window{nullptr,
                                                                            ANativeWindow_release};
    Extent2D size{};
    bool logged = false;
    ~Session() {
        Detach();
        Reset();
    }
    void Detach() {
        chain.reset();
        window.reset();
        size = {};
        logged = false;
        if (device) {
            device->CollectCompleted();
        }
    }
    void Reset() {
        logged = false;
        chain.reset();
        scene.Release();
        device.reset();
    }
    bool Open(Backend api) {
        if (!device) {
            DeviceDesc desc{.backend = api, .logCallback = Log};
#ifndef NDEBUG
            desc.debug = DebugMode::Validation;
#endif
            desc.pipelineCacheData = initialCache;
            device = CreateDevice(desc);
            std::vector<std::byte>().swap(initialCache);
            if (!device || !scene.Restore(*device)) {
                return false;
            }
        }
        chain = device->CreateSwapchain({.window = {window.get()}, .extent = size});
        return bool(chain);
    }
    bool Lost() const { return device && device->GetStatus() == DeviceStatus::Lost; }
    bool Attach() {
        if (Lost()) {
            Reset();
        }
        if (Open(Backend::Auto)) {
            return true;
        }
        bool fallback = device && device->GetInfo().backend == Backend::Vulkan;
        Reset();
        if (fallback && Open(Backend::OpenGLES)) {
            return true;
        }
        Reset();
        return false;
    }
    int Recover(SwapchainStatus status) {
        if (status == SwapchainStatus::Unavailable) {
            return 0;
        }
        if (status == SwapchainStatus::SurfaceLost) {
            Detach();
            return -1;
        }
        if (status == SwapchainStatus::DeviceLost || Lost()) {
            Reset();
            return Attach() ? 0 : -1;
        }
        if (status == SwapchainStatus::OutOfDate || status == SwapchainStatus::Suboptimal) {
            auto resized = chain->Resize(size);
            if (resized == SwapchainStatus::Success) {
                return 0;
            }
            chain.reset();
            return Attach() ? 0 : -1;
        }
        return -1;
    }
    int Draw(float angle, int output, int count, bool preferHDR) {
        if (!chain || !device) {
            return -1;
        }
        device->CollectCompleted();
        if (Lost()) {
            return Recover(SwapchainStatus::DeviceLost);
        }
        SwapchainFrame frame;
        const auto a = chain->Acquire(frame);
        if (a != SwapchainStatus::Success && a != SwapchainStatus::Suboptimal) {
            return Recover(a);
        }
        auto cmd = device->CreateCommandBuffer();
        if (!cmd) {
            return Recover(SwapchainStatus::Error);
        }
        cmd->Begin();
        if (!scene.Record(*cmd, frame.GetColorView(),
                          {Output(output), angle, unsigned(count), preferHDR})) {
            cmd.reset();
            return Recover(SwapchainStatus::Error);
        }
        cmd->End();
        auto result = device->Submit(std::move(cmd), frame);
        if (result != SubmitStatus::Success) {
            chain->Discard(std::move(frame));
            return Recover(result == SubmitStatus::DeviceLost ? SwapchainStatus::DeviceLost
                                                              : SwapchainStatus::Error);
        }
        auto p = chain->Present(std::move(frame));
        if (p != SwapchainStatus::Success) {
            return Recover(p);
        }
        if (a == SwapchainStatus::Suboptimal) {
            return Recover(a);
        }
        PS_PROFILE_FRAME();
        if (!logged) {
            const auto extent = chain->GetExtent();
            __android_log_print(ANDROID_LOG_INFO, "PocketScene", "Presented %ux%u on %s (%s)",
                                extent.width, extent.height, device->GetInfo().apiVersion.c_str(),
                                scene.UsesHDR() ? "HDR" : "LDR");
            logged = true;
        }
        return (device->GetInfo().backend == Backend::Vulkan ? 2 : 1) + (scene.UsesHDR() ? 4 : 0);
    }
};
Session *Get(jlong handle) { return reinterpret_cast<Session *>(handle); }
} // namespace
extern "C" JNIEXPORT jlong JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_create(JNIEnv *env, jclass, jbyteArray cache) {
    try {
        auto session = std::make_unique<Session>();
        if (cache) {
            auto size = env->GetArrayLength(cache);
            session->initialCache.resize(static_cast<size_t>(size));
            if (size) {
                env->GetByteArrayRegion(cache, 0, size,
                                        reinterpret_cast<jbyte *>(session->initialCache.data()));
            }
            if (env->ExceptionCheck()) {
                return 0;
            }
        }
        return reinterpret_cast<jlong>(session.release());
    } catch (...) {
        return 0;
    }
}
extern "C" JNIEXPORT jbyteArray JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_pipelineCache(JNIEnv *env, jclass, jlong handle,
                                                                jint limit) {
    auto *session = Get(handle);
    std::vector<std::byte> data;
    if (!session || !session->device || !session->device->GetPipelineCacheData(data) ||
        data.empty() || limit <= 0 || data.size() > static_cast<size_t>(limit)) {
        return nullptr;
    }
    auto size = static_cast<jsize>(data.size());
    auto result = env->NewByteArray(size);
    if (result) {
        env->SetByteArrayRegion(result, 0, size, reinterpret_cast<const jbyte *>(data.data()));
    }
    return result;
}
extern "C" JNIEXPORT void JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_destroy(JNIEnv *, jclass, jlong handle) {
    delete Get(handle);
}
extern "C" JNIEXPORT jboolean JNICALL Java_dev_pocketscene_app_rendering_NativeRenderer_surface(
    JNIEnv *env, jclass, jlong handle, jobject surface, jint width, jint height) {
    auto *s = Get(handle);
    if (!s) {
        return JNI_FALSE;
    }
    try {
        if (!surface || width <= 0 || height <= 0) {
            s->Detach();
            return JNI_TRUE;
        }
        Extent2D size{unsigned(width), unsigned(height)};
        if (s->chain) {
            s->size = size;
            s->logged = false;
            if (s->chain->Resize(size) == SwapchainStatus::Success) {
                return JNI_TRUE;
            }
        }
        s->Detach();
        s->size = size;
        s->window.reset(ANativeWindow_fromSurface(env, surface));
        return s->window && s->Attach() ? JNI_TRUE : JNI_FALSE;
    } catch (...) {
        s->Detach();
        return JNI_FALSE;
    }
}
extern "C" JNIEXPORT jint JNICALL Java_dev_pocketscene_app_rendering_NativeRenderer_render(
    JNIEnv *, jclass, jlong handle, jfloat angle, jint output, jint count, jboolean preferHDR) {
    try {
        return handle ? Get(handle)->Draw(angle, output, count, preferHDR == JNI_TRUE) : -1;
    } catch (...) {
        return -1;
    }
}
extern "C" JNIEXPORT void JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_collect(JNIEnv *, jclass, jlong handle) {
    auto *s = Get(handle);
    if (s && s->device) {
        s->device->CollectCompleted();
    }
}
extern "C" JNIEXPORT jboolean JNICALL Java_dev_pocketscene_app_rendering_NativeRenderer_openModel(
    JNIEnv *env, jclass, jlong handle, jstring path) {
    auto *s = Get(handle);
    if (!s || !path) {
        return JNI_FALSE;
    }
    auto *chars = env->GetStringUTFChars(path, nullptr);
    if (!chars) {
        return JNI_FALSE;
    }
    jboolean started = JNI_FALSE;
    try {
        s->scene.OpenModel(chars);
        started = JNI_TRUE;
    } catch (...) {
        Log(LogLevel::Error, LogSource::RHI, "Failed to open model");
    }
    env->ReleaseStringUTFChars(path, chars);
    return started;
}
extern "C" JNIEXPORT void JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_cancelImport(JNIEnv *, jclass, jlong handle) {
    if (auto *s = Get(handle)) {
        s->scene.CancelImport();
    }
}
extern "C" JNIEXPORT void JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_closeModel(JNIEnv *, jclass, jlong handle) {
    if (auto *s = Get(handle)) {
        s->scene.CloseModel();
    }
}
extern "C" JNIEXPORT jlongArray JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_modelStats(JNIEnv *env, jclass, jlong handle) {
    auto *s = Get(handle);
    if (!s) {
        return nullptr;
    }
    const auto stats = s->scene.GetModelStats();
    const jlong values[]{jlong(stats.meshes),      jlong(stats.primitives), jlong(stats.instances),
                         jlong(stats.triangles),   jlong(stats.materials),  jlong(stats.textures),
                         jlong(stats.textureBytes)};
    auto result = env->NewLongArray(std::size(values));
    if (result) {
        env->SetLongArrayRegion(result, 0, std::size(values), values);
    }
    return result;
}
extern "C" JNIEXPORT jint JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_pollModel(JNIEnv *, jclass, jlong handle) {
    auto *s = Get(handle);
    if (!s || !s->device) {
        return 0;
    }
    s->device->CollectCompleted();
    const auto status = s->scene.PollImport();
    if (status == ImportStatus::Loading) {
        return 1;
    }
    if (status == ImportStatus::Failed || status == ImportStatus::Cancelled) {
        return -1;
    }
    if (status == ImportStatus::Ready) {
        return 2;
    }
    return 0;
}
extern "C" JNIEXPORT void JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_trimMemory(JNIEnv *, jclass, jlong handle) {
    if (auto *s = Get(handle)) {
        s->scene.TrimMemory();
    }
}
