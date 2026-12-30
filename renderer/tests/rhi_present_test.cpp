#include "pocketscene/rhi/device.hpp"
#include "rhi/vulkan/context.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pocketscene::rhi;
std::atomic_int errors = 0;
void Log(LogLevel level, LogSource source, std::string_view msg) {
    if (level >= LogLevel::Warning) {
        std::cerr << msg << '\n';
    }
    if (level == LogLevel::Error && source != LogSource::RHI) {
        ++errors;
    }
}
void Check(bool ok, const char *msg) {
    if (!ok) {
        throw std::runtime_error(msg);
    }
}
bool Ok(SwapchainStatus s) {
    return s == SwapchainStatus::Success || s == SwapchainStatus::Suboptimal;
}
void Frame(Device &d, Swapchain &chain, int i) {
    SwapchainFrame f;
    auto status = chain.Acquire(f);
    for (int retry = 0; status == SwapchainStatus::Unavailable && retry < 40; ++retry) {
        status = chain.Acquire(f);
    }
    Check(Ok(status) && f, "acquire");
    SwapchainFrame duplicate;
    Check(chain.Acquire(duplicate) == SwapchainStatus::Error, "duplicate acquisition");
    if (i == 0) {
        SwapchainFrame moved(std::move(f));
        Check(!f && moved, "move acquisition");
        return; // automatic discard before submit
    }
    if (i == 1) {
        chain.Discard(std::move(f));
        Check(!f, "unsubmitted discard");
        return;
    }
    auto cmd = d.CreateCommandBuffer();
    cmd->Begin();
    ColorAttachment color{};
    color.view = Ref<ImageView>(&f.GetColorView());
    color.clearColor.floats = {0, .5f, .75f, 1};
    auto e = f.GetExtent();
    cmd->BeginRendering({.colors = {&color, 1},
                         .depth = {},
                         .stencil = {},
                         .renderArea = {0, 0, e.width, e.height}});
    cmd->EndRendering();
    cmd->End();
    if (i == 3) {
        chain.Discard(std::move(f));
        Check(d.Submit(std::move(cmd), f) == SubmitStatus::InvalidCommandBuffer,
              "stale frame accepted");
        return;
    }
    Check(d.Submit(std::move(cmd), f) == SubmitStatus::Success, "submit frame");
    if (i == 4) {
        return; // automatic discard after submit
    }
    if (i == 5) {
        chain.Discard(std::move(f));
    } else {
        Check(Ok(chain.Present(std::move(f))), "present");
    }
    Check(!f, "frame reuse");
    d.CollectCompleted();
}
int Test() {
    auto d = CreateDevice(
        {.backend = Backend::Vulkan, .debug = DebugMode::Validation, .logCallback = Log});
    if (!d) {
        return 77;
    }
    bool maintenance = d->SupportsExtension(Extension::SwapchainMaintenance);
    if (std::getenv("POCKETSCENE_TEST_NO_MAINTENANCE")) {
        Check(!maintenance, "maintenance should be disabled");
    }
    std::cout << "maintenance=" << maintenance << '\n';
    int window = 0;
    for (int repeat = 0; repeat < 2; ++repeat) {
        auto chain = d->CreateSwapchain({.window = {&window}, .extent = {64, 64}});
        if (!chain && !repeat && !errors) {
            return 77;
        }
        Check(chain && chain->GetImageCount() >= 2, "swapchain");
        Check(chain->Resize({}) == SwapchainStatus::Unavailable, "pause");
        SwapchainFrame empty;
        Check(chain->Acquire(empty) == SwapchainStatus::Unavailable && !empty, "paused acquire");
        Check(Ok(chain->Resize({64, 64})), "resume");
        for (int i = 0; i < 16; ++i) {
            if (i >= 7 && i < 11) {
                Check(Ok(chain->Resize({64u + unsigned(i), 48})), "resize");
            }
            Frame(*d, *chain, i);
        }
        SwapchainFrame abandoned;
        Check(Ok(chain->Acquire(abandoned)), "detach while acquired");
        chain.reset();
    }
    d.reset();
    Check(!errors, "WSI validation failed");
    return 0;
}
} // namespace
int main() {
    try {
        return Test();
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
