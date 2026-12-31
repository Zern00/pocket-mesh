Caches & caches;
std::vector<std::shared_ptr<void>> retained;
Stage *fragment = nullptr;
Key key{};
VkPipeline bound{};
VkRenderPass pass{};
void BeginPass(Pass p) {
    key = {};
    bound = VK_NULL_HANDLE;
    key.count = p.count;
    key.samples = VkSampleCountFlagBits(p.samples);
    VkAttachmentDescription desc[17]{};
    VkFramebufferAttachmentImageInfoKHR attachments[17]{};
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
        auto &meta = attachments[n];
        auto &im = view.GetImage().GetDesc();
        auto extent = view.GetExtent();
        meta.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO_KHR;
        if (im.type == ImageType::Cube) {
            meta.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        }
        meta.usage = vk::NativeUsage(im.usage);
        meta.width = extent.width;
        meta.height = extent.height;
        meta.layerCount = 1;
        meta.viewFormatCount = 1;
        meta.pViewFormats = &a.format;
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
    // The subpass references are determined by color count, resolve mask and depth format.
    std::vector<uint32_t> signature{key.count, key.resolves, unsigned(key.samples)};
    for (auto f : key.formats) {
        signature.push_back(unsigned(f));
    }
    auto rpKey = signature;
    for (unsigned i = 0; i < n; ++i) {
        auto &a = desc[i];
        rpKey.insert(rpKey.end(),
                     {unsigned(a.loadOp), unsigned(a.storeOp), unsigned(a.stencilLoadOp),
                      unsigned(a.stencilStoreOp), unsigned(a.initialLayout)});
    }
    auto it = caches.passes.find(rpKey);
    if (it == caches.passes.end()) {
        auto fresh = std::make_shared<PassObject>(device);
        VkRenderPassCreateInfo rp{};
        rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rp.attachmentCount = n;
        rp.pAttachments = desc;
        rp.subpassCount = 1;
        rp.pSubpasses = &sub;
        CheckVk(vkCreateRenderPass(device, &rp, nullptr, &fresh->handle), "Create render pass");
        it = caches.passes.emplace(std::move(rpKey), fresh).first;
    }
    pass = it->second->handle;
    retained.push_back(it->second);
    // Use the common extent so different render areas reuse the same framebuffer.
    uint32_t width = UINT32_MAX, height = UINT32_MAX;
    for (unsigned i = 0; i < n; ++i) {
        const auto &a = attachments[i];
        width = std::min(width, a.width);
        height = std::min(height, a.height);
        signature.insert(signature.end(), {a.flags, a.usage, a.width, a.height});
    }
    auto frame = caches.frames.find(signature);
    if (frame == caches.frames.end()) {
        auto fresh = std::make_shared<FrameObject>(device);
        VkFramebufferAttachmentsCreateInfoKHR meta{};
        meta.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO_KHR;
        meta.attachmentImageInfoCount = n;
        meta.pAttachmentImageInfos = attachments;
        VkFramebufferCreateInfo fb{};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT_KHR;
        fb.pNext = &meta;
        fb.renderPass = pass;
        fb.attachmentCount = n;
        fb.width = width;
        fb.height = height;
        fb.layers = 1;
        CheckVk(vkCreateFramebuffer(device, &fb, nullptr, &fresh->handle),
                "Create imageless framebuffer");
        frame = caches.frames.emplace(std::move(signature), fresh).first;
    }
    retained.push_back(frame->second);
    VkRenderPassAttachmentBeginInfoKHR actual{};
    actual.sType = VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO_KHR;
    actual.attachmentCount = n;
    actual.pAttachments = views;
    VkRenderPassBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.pNext = &actual;
    begin.renderPass = pass;
    begin.framebuffer = frame->second->handle;
    begin.renderArea = {{int(p.area.x), int(p.area.y)}, {p.area.width, p.area.height}};
    begin.clearValueCount = n;
    begin.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
}
void Apply(RenderingState s) {
    key.state = s;
    if (ctx.extendedState) {
        caches.CullMode(cmd, unsigned(s.cullMode));
        caches.FrontFace(cmd, s.frontFace == FrontFace::CounterClockwise
                                  ? VK_FRONT_FACE_CLOCKWISE
                                  : VK_FRONT_FACE_COUNTER_CLOCKWISE);
        caches.DepthTestEnable(cmd, s.depthTest);
        caches.DepthWriteEnable(cmd, s.depthWrite);
        caches.DepthCompareOp(cmd, VkCompareOp(s.depthCompare));
        caches.StencilTestEnable(cmd, s.stencilTest);
        caches.StencilOp(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VkStencilOp(s.stencilFail),
                         VkStencilOp(s.stencilPass), VkStencilOp(s.stencilDepthFail),
                         VkCompareOp(s.stencilCompare));
    }
}
void SetInput(Input v) { key.input = v; }
void BindStages(Stages s) {
    stage = static_cast<Stage *>(s.compute ? s.compute : s.vertex);
    fragment = static_cast<Stage *>(s.fragment);
    if (s.compute) {
        auto pipeline = caches.Compute(*stage);
        retained.push_back(pipeline);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    }
}
void BindGraphics() {
    key.vertex = stage;
    key.fragment = fragment;
    key.layout = stage->native->pipeline;
    auto ready = caches.Graphics(key, pass);
    auto pipeline = ready->handle;
    if (bound != pipeline) {
        retained.push_back(ready);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        bound = pipeline;
    }
}
