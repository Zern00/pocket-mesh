// Owned by this recording until the pool can safely be reset.
struct Targets {
    VkDevice device{};
    VkRenderPass pass{};
    VkFramebuffer framebuffer{};
    ~Targets() {
        if (framebuffer) {
            vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
        if (pass) {
            vkDestroyRenderPass(device, pass, nullptr);
        }
    }
};
std::vector<std::unique_ptr<Targets>> passes;
Stage *fragment = nullptr;
Stage::Key key{};
VkPipeline bound{};
void BeginPass(Pass p) {
    key = {};
    bound = VK_NULL_HANDLE;
    key.count = p.count;
    key.samples = VkSampleCountFlagBits(p.samples);
    VkAttachmentDescription desc[17]{};
    VkImageView views[17]{};
    VkClearValue clears[17]{};
    VkAttachmentReference colors[8]{}, resolves[8]{}, depth{};
    unsigned n = 0;
    auto add = [&](ImageView &view, VkSampleCountFlagBits samples, VkImageLayout layout,
                   LoadOp load, StoreOp store) {
        auto &a = desc[n];
        a.format = vk::NativeFormat(view.GetFormat());
        a.samples = samples;
        a.initialLayout = a.finalLayout = layout;
        a.loadOp = VkAttachmentLoadOp(load);
        a.storeOp = VkAttachmentStoreOp(store);
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        views[n] = VKHandle(view);
        return VkAttachmentReference{n++, layout};
    };
    constexpr auto color = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    for (unsigned i = 0; i < p.count; ++i) {
        const auto &a = p.colors[i];
        colors[i] = add(*a.view, key.samples, color, a.load, a.store);
        key.formats[i] = desc[colors[i].attachment].format;
        std::memcpy(&clears[colors[i].attachment].color, &a.clear, sizeof(a.clear));
        resolves[i].attachment = VK_ATTACHMENT_UNUSED;
        if (a.resolve) {
            key.resolves |= 1u << i;
            resolves[i] =
                add(*a.resolve, VK_SAMPLE_COUNT_1_BIT, color, LoadOp::Discard, StoreOp::Store);
        }
    }
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = p.count;
    sub.pColorAttachments = colors;
    sub.pResolveAttachments = key.resolves ? resolves : nullptr;
    if (auto *view = p.depth.view ? p.depth.view : p.stencil.view) {
        depth = add(*view, key.samples,
                    p.readOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                               : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                    p.depth.view ? p.depth.load : LoadOp::Discard,
                    p.depth.view ? p.depth.store : StoreOp::Discard);
        auto &a = desc[depth.attachment];
        key.formats.back() = a.format;
        if (p.stencil.view) {
            a.stencilLoadOp = VkAttachmentLoadOp(p.stencil.load);
            a.stencilStoreOp = VkAttachmentStoreOp(p.stencil.store);
        }
        clears[depth.attachment].depthStencil = {p.clearDepth, p.clearStencil};
        sub.pDepthStencilAttachment = &depth;
    }
    auto &target = *passes.emplace_back(std::make_unique<Targets>());
    target.device = device;
    VkRenderPassCreateInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rp.attachmentCount = n;
    rp.pAttachments = desc;
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
    CheckVk(vkCreateRenderPass(device, &rp, nullptr, &target.pass), "Create render pass");
    VkFramebufferCreateInfo fb{};
    fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb.renderPass = target.pass;
    fb.attachmentCount = n;
    fb.pAttachments = views;
    fb.width = p.area.x + p.area.width;
    fb.height = p.area.y + p.area.height;
    fb.layers = 1;
    CheckVk(vkCreateFramebuffer(device, &fb, nullptr, &target.framebuffer), "Create framebuffer");
    VkRenderPassBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = target.pass;
    begin.framebuffer = target.framebuffer;
    begin.renderArea = {{int(p.area.x), int(p.area.y)}, {p.area.width, p.area.height}};
    begin.clearValueCount = n;
    begin.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
}
void Apply(RenderingState s) { key.state = s; }
void SetInput(Input v) { key.input = v; }
void BindStages(Stages s) {
    stage = static_cast<Stage *>(s.compute ? s.compute : s.vertex);
    fragment = static_cast<Stage *>(s.fragment);
    if (s.compute) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, stage->Compute());
    }
}
void BindGraphics() {
    key.fragment = fragment ? fragment->id : 0;
    auto pipeline = stage->Graphics(key, passes.back()->pass, fragment);
    if (bound != pipeline) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        bound = pipeline;
    }
}
