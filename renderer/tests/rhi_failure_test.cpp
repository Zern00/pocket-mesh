#include "allocation_failure.hpp"
#include "rhi/execution.hpp"
#include <stdexcept>

namespace {
using namespace pocketscene::rhi;
void Check(bool ok, const char *message) {
    if (!ok) {
        throw std::runtime_error(message);
    }
}
namespace impl = pocketscene::rhi::detail;
enum class Fault { None, Reject, Partial, Lost, Fence };

struct Encoder final : impl::Encoder {
    Fault &fault;
    explicit Encoder(Fault &f) : fault(f) {}
    void Begin() override { started = false; }
    void Encode(impl::Op, std::span<const std::byte>) override {}
    void End() override {}
    void Submit(impl::Screen *) override {
        if (fault == Fault::Reject) {
            throw std::runtime_error("submit rejected");
        }
        started = true;
        if (fault == Fault::Partial) {
            throw std::runtime_error("stream failed");
        }
        if (fault == Fault::Lost) {
            throw impl::DeviceLostError("lost during submit");
        }
    }
    bool Complete(bool wait) override {
        if (fault == Fault::Fence) {
            throw std::runtime_error("fence failed");
        }
        return wait;
    }
};
struct Driver final : impl::Driver {
    Fault &fault;
    explicit Driver(Fault &f) : fault(f) {}
    Ref<Shader> Compile(const ShaderDesc &) override { return {}; }
    std::unique_ptr<impl::Encoder> CreateEncoder() override {
        return std::make_unique<Encoder>(fault);
    }
};
struct Store final : impl::Storage {
    Store() : Storage(nullptr) {
        hardware_.limits.maxColorAttachments = 4;
        hardware_.limits.maxVertexAttributes = 8;
    }
    bool SupportsImage(const ImageDesc &) const noexcept override { return true; }
    Fault fault = Fault::None;
    std::unique_ptr<impl::Driver> OpenDriver() override { return std::make_unique<Driver>(fault); }
    Ref<Image> NewImage(const ImageDesc &d) override {
        return MakeRef<impl::StoredImage>(*this, d);
    }
    Ref<Buffer> NewBuffer(const BufferDesc &, std::span<const std::byte>) override { return {}; }
    Ref<ImageView> NewView(impl::StoredImage &im, const ImageViewDesc &d, bool full) override {
        return MakeRef<impl::StoredView>(im, d, full);
    }
    Ref<Sampler> NewSampler(const SamplerDesc &) override { return {}; }
};
struct Screen final : impl::Screen {
    using impl::Screen::Screen;
    SwapchainStatus status = SwapchainStatus::Success;
    SwapchainStatus Configure(Extent2D e) override {
        size_ = e;
        return SwapchainStatus::Success;
    }
    SwapchainStatus Next() override { return status; }
    SwapchainStatus Show() override { return status; }
    unsigned releases = 0;
    void Release() override { ++releases; }
    void Close() noexcept override {}
    ~Screen() override { Detach(); }
};
void SurfaceErrors() {
    auto storage = MakeRef<Store>();
    impl::Queue queue(*storage, 2);
    Screen screen(queue, {.window = {storage.Get()}, .extent = {4, 4}});
    Check(screen.Resize({4, 4}) == SwapchainStatus::Success, "configure");
    SwapchainFrame frame;
    for (auto error :
         {SwapchainStatus::Unavailable, SwapchainStatus::OutOfDate, SwapchainStatus::SurfaceLost}) {
        screen.status = error;
        Check(screen.Acquire(frame) == error && !frame, "failed acquire created a frame");
    }
    screen.status = SwapchainStatus::Suboptimal;
    Check(screen.Acquire(frame) == screen.status && frame, "suboptimal acquisition");
    Ref<ImageView> view(&frame.GetColorView());
    Check(view->IsSwapchain() && !view->GetImage().GetView(), "re-wrapped presentation view");
    screen.Discard(std::move(frame));
    Check(screen.releases == 1 && !frame, "explicit discard");
    {
        SwapchainFrame next, moved;
        Check(screen.Acquire(next) == screen.status, "acquire suboptimal frame");
        moved = std::move(next);
        Check(!next && moved && screen.releases == 1, "move consumed acquisition");
        moved = {};
        Check(!moved && screen.releases == 2, "overwrite must discard once");
        Check(screen.Acquire(next) == screen.status, "reacquire after overwrite");
    }
    Check(screen.releases == 3 && screen.Resize({4, 4}) == SwapchainStatus::Success,
          "automatic suboptimal discard");
    auto cmd = queue.Create();
    cmd->Begin();
    ColorAttachment a{};
    a.view = view;
    cmd->BeginRendering(
        {.colors = {&a, 1}, .depth = {}, .stencil = {}, .renderArea = {0, 0, 4, 4}});
    Check(cmd->GetState() == CommandBufferState::Invalid, "reused stale presentation view");
    Check(screen.Acquire(frame) == screen.status, "acquire before detach");
    queue.Close();
    frame = {};
    Check(screen.releases == 3, "release on detached screen");
    storage->Close();
}
void DetachDuringDiscard() {
    auto storage = MakeRef<Store>();
    impl::Queue queue(*storage, 2);
    auto screen =
        std::make_unique<Screen>(queue, SwapchainDesc{.window = {storage.Get()}, .extent = {4, 4}});
    SwapchainFrame frame;
    Check(screen->Resize({4, 4}) == SwapchainStatus::Success &&
              screen->Acquire(frame) == SwapchainStatus::Success,
          "acquire before callback");
    auto cmd = queue.Create();
    cmd->Begin();
    cmd->End();
    Check(cmd->OnComplete([&](CompletionStatus) { screen.reset(); }) &&
              queue.Submit(std::move(cmd), nullptr) == SubmitStatus::Success,
          "submit before discard");
    frame = {};
    Check(!screen && !queue.screen, "completion did not close surface during discard");
    queue.Close();
    storage->Close();
}
void ResourceLoss() {
    auto storage = MakeRef<Store>();
    impl::Queue queue(*storage, 2);
    auto cmd = queue.Create();
    cmd->Begin();
    cmd->End();
    int lost = 0;
    auto notify = [&](CompletionStatus status) {
        if (status == CompletionStatus::DeviceLost) {
            ++lost;
        }
    };
    Check(cmd->OnComplete(notify) && queue.Submit(std::move(cmd), nullptr) == SubmitStatus::Success,
          "pending work");
    auto recording = queue.Create();
    Check(recording->OnComplete(notify), "unsubmitted work");
    auto make = [&]() -> Ref<Image> { throw impl::DeviceLostError("lost creating image"); };
    Check(queue.Status() == DeviceStatus::Ready && !storage->Create(make) &&
              queue.Status() == DeviceStatus::Lost && !queue.Create(),
          "loss during resource creation");
    recording.reset();
    queue.Collect();
    Check(lost == 2, "resource loss did not notify pending and cancelled recordings");
    queue.Close();
    Check(queue.Status() == DeviceStatus::ShuttingDown && lost == 2, "shutdown after loss");
    storage->Close();
}
void RecordingRegressions() {
    auto storage = MakeRef<Store>();
    impl::Queue queue(*storage, 2);
    const ImageDesc desc{.extent = {8, 8, 1}, .usage = ImageUsage::ColorAttachment};
    auto image = storage->NewImage(desc);
    ColorAttachment target{};
    target.view = image->GetView();
    const RenderingInfo pass{
        .colors = {&target, 1}, .depth = {}, .stencil = {}, .renderArea = {0, 0, 8, 8}};
    auto invalid = [&](auto record) {
        auto cmd = queue.Create();
        cmd->Begin();
        cmd->Transition(*image, ImageStates::ColorAttachment);
        cmd->BeginRendering(pass);
        Check(cmd->GetState() == CommandBufferState::Recording, "pass setup");
        record(*cmd);
        Check(cmd->GetState() == CommandBufferState::Invalid, "invalid command accepted");
        Check(queue.Submit(std::move(cmd), nullptr) == SubmitStatus::InvalidCommandBuffer &&
                  image->GetLayout() == ImageLayout::Undefined,
              "invalid recording did not roll back");
    };
    invalid([](CommandBuffer &cmd) {
        const VertexBinding binding{0, 12};
        const VertexAttribute bad{0, 0, 4, VertexFormat::Float3};
        cmd.SetVertexInput({{&binding, 1}, {&bad, 1}});
    });
    invalid([](CommandBuffer &cmd) {
        const VertexBinding bindings[] = {{0, 12}, {0, 12}};
        cmd.SetVertexInput({bindings, {}});
    });
    invalid([](CommandBuffer &cmd) { cmd.SetRenderingState({.depthTest = true}); });
    invalid([](CommandBuffer &cmd) { cmd.SetScissor({UINT32_MAX, 0, 2, 8}); });
    invalid([&](CommandBuffer &cmd) { cmd.BeginRendering(pass); });
    invalid([](CommandBuffer &cmd) { cmd.End(); });
    // Sweep every allocation made by the recording, including the rollback
    // entry and attachment pins. Submission has preallocated queue slots.
    bool submitted = false;
    for (int budget = 0; budget < 32 && !submitted; ++budget) {
        auto cmd = queue.Create();
        cmd->Begin();
        {
            pocketscene::test::FailAllocation fail(budget);
            cmd->Transition(*image, ImageStates::ColorAttachment);
            cmd->BeginRendering(pass);
            cmd->EndRendering();
            cmd->End();
        }
        auto status = queue.Submit(std::move(cmd), nullptr);
        submitted = status == SubmitStatus::Success;
        if (!submitted) {
            Check(status == SubmitStatus::OutOfMemory &&
                      image->GetLayout() == ImageLayout::Undefined &&
                      target.view->GetRefCount() == 1,
                  "failed recording leaked state or references");
        }
    }
    Check(submitted && target.view->GetRefCount() == 2, "accepted submission lost its attachment");
    queue.Collect(true);
    Check(target.view->GetRefCount() == 1, "completed submission retained its attachment");
    queue.Close();
    storage->Close();
}
void Test(Fault loss) {
    auto storage = MakeRef<Store>();
    impl::Queue queue(*storage, 2);
    auto image = storage->NewImage(
        {.extent = {1, 1, 1}, .usage = ImageUsage::Sampled | ImageUsage::ColorAttachment});
    int successes = 0, errors = 0, lost = 0;
    auto submit = [&](Fault fault, ImageState next) {
        storage->fault = fault;
        auto cmd = queue.Create();
        Check(bool(cmd), "create");
        cmd->Begin();
        cmd->Transition(*image, next);
        cmd->End();
        Check(cmd->OnComplete([&](CompletionStatus status) {
            if (status == CompletionStatus::Success) {
                ++successes;
            }
            if (status == CompletionStatus::Error) {
                ++errors;
            }
            if (status == CompletionStatus::DeviceLost) {
                ++lost;
            }
        }),
              "callback");
        return queue.Submit(std::move(cmd), nullptr);
    };
    Check(submit(Fault::None, ImageStates::ColorAttachment) == SubmitStatus::Success,
          "first submit");
    queue.Collect();
    Check(!successes, "premature completion");
    queue.Collect(true);
    Check(successes == 1, "completion");
    Check(submit(Fault::Reject, ImageStates::FragmentSampled) == SubmitStatus::Error &&
              image->GetState() == ImageStates::ColorAttachment && errors == 1,
          "failed submit rollback");
    Check(submit(Fault::Partial, ImageStates::FragmentSampled) == SubmitStatus::Error &&
              image->GetLayout() == ImageLayout::Undefined && errors == 2,
          "partial execution invalidation");
    Check(submit(Fault::None, ImageStates::ColorAttachment) == SubmitStatus::Success, "recovery");
    auto status = submit(loss, ImageStates::FragmentSampled);
    Check(status == (loss == Fault::Lost ? SubmitStatus::DeviceLost : SubmitStatus::Success),
          "loss status");
    queue.Collect();
    Check(lost == 2 && !queue.Create(), "loss notification");
    queue.Close();
    storage->Close();
    Check(successes == 1 && errors == 2 && lost == 2, "repeated callbacks");
}
} // namespace
int main() {
    RecordingRegressions();
    SurfaceErrors();
    ResourceLoss();
    DetachDuringDiscard();
    Test(Fault::Lost);
    Test(Fault::Fence);
}
