#include "pocketscene/rhi/device.hpp"

#include <android/log.h>
#include <array>
#include <jni.h>
#include <string>

namespace {
using namespace pocketscene::rhi;

void LogDriver(LogLevel level, LogSource source, std::string_view text) {
    const auto priority = level == LogLevel::Error     ? ANDROID_LOG_ERROR
                          : level == LogLevel::Warning ? ANDROID_LOG_WARN
                                                       : ANDROID_LOG_DEBUG;
    const char *tag = source == LogSource::Vulkan     ? "PocketScene.Vulkan"
                      : source == LogSource::OpenGLES ? "PocketScene.GLES"
                                                      : "PocketScene";
    __android_log_print(priority, tag, "%.*s", static_cast<int>(text.size()), text.data());
}

std::string Probe(Backend backend) {
    DeviceDesc desc;
    desc.backend = backend;
    desc.logCallback = LogDriver;
#ifndef NDEBUG
    desc.debug = DebugMode::Validation;
#endif
    const std::string name = backend == Backend::Vulkan ? "Vulkan" : "GLES";
    auto device = CreateDevice(desc);
    if (!device) {
        return name + " unavailable on this device.";
    }
    const std::array<std::byte, 16> constants{};
    auto buffer = device->CreateBuffer(
        {.size = constants.size(), .usage = BufferUsage::Uniform, .memory = MemoryUsage::CpuToGpu});
    if (!buffer || !buffer->Write(constants)) {
        return name + " uniform buffer probe failed.";
    }
    auto image = device->CreateImage({.extent = {4, 4, 1}});
    if (!image) {
        return name + " image allocation failed.";
    }
    auto view = image->GetView();
    if (!view || view != image->GetView()) {
        return name + " image view probe failed.";
    }
    auto sampler = device->CreateSampler({});
    if (!sampler) {
        return name + " sampler probe failed.";
    }
    const auto stats = device->GetMemoryStats();
    if (!stats.bufferBytes || !stats.imageBytes || stats.usedBytes > stats.allocatedBytes) {
        return name + " memory accounting failed.";
    }
    const auto &info = device->GetInfo();
    return info.apiVersion + "\n" + info.deviceName + "\n" + name + " resources ready.\n" +
           (device->SupportsExtension(Extension::DebugUtils) ? "Debug output: PocketScene." + name
                                                             : "Debug output unavailable");
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_dev_pocketscene_app_rendering_NativeRenderer_nativeStatus(JNIEnv *env, jclass) {
    try {
        auto status = Probe(Backend::OpenGLES);
        status += "\n\n" + Probe(Backend::Vulkan);
        return env->NewStringUTF(status.c_str());
    } catch (...) {
        return env->NewStringUTF("Resource probe failed. See PocketScene in Logcat.");
    }
}
