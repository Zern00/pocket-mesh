VkShaderModule module{};
VkPipeline compute{};
inline static std::atomic_uint64_t nextId{};
const uint64_t id = ++nextId;
struct Key {
    uint64_t fragment{};
    RenderingState state{};
    Input input{};
    std::array<VkFormat, 9> formats{};
    VkSampleCountFlagBits samples{};
    unsigned count{}, resolves{};
    bool operator==(const Key &other) const {
        if (fragment != other.fragment || state != other.state || formats != other.formats ||
            samples != other.samples || count != other.count || resolves != other.resolves ||
            input.bindingCount != other.input.bindingCount ||
            input.attributeCount != other.input.attributeCount) {
            return false;
        }
        for (unsigned i = 0; i < input.bindingCount; ++i) {
            auto a = input.bindings[i], b = other.input.bindings[i];
            if (a.slot != b.slot || a.stride != b.stride || a.instanced != b.instanced) {
                return false;
            }
        }
        for (unsigned i = 0; i < input.attributeCount; ++i) {
            auto a = input.attributes[i], b = other.input.attributes[i];
            if (a.location != b.location || a.slot != b.slot || a.offset != b.offset ||
                a.format != b.format) {
                return false;
            }
        }
        return true;
    }
};
struct Variant {
    Key key;
    VkPipeline handle{};
};
std::vector<Variant> graphics;
void DestroyNative() noexcept override {
    for (auto &v : graphics) {
        vkDestroyPipeline(device, v.handle, nullptr);
    }
    if (compute) {
        vkDestroyPipeline(device, compute, nullptr);
    }
    if (module) {
        vkDestroyShaderModule(device, module, nullptr);
    }
}
VkPipelineShaderStageCreateInfo Describe() const {
    VkPipelineShaderStageCreateInfo i{};
    i.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    i.stage = VkShaderStageFlagBits(ShaderFlags(stage));
    i.module = module;
    i.pName = "main";
    return i;
}
VkPipeline Compute() {
    if (!compute) {
        VkComputePipelineCreateInfo i{};
        i.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        i.stage = Describe();
        i.layout = native->pipeline;
        CheckVk(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &i, nullptr, &compute),
                "Create compute pipeline");
    }
    return compute;
}
VkPipeline Graphics(const Key &key, VkRenderPass pass, Stage *fragment) {
    for (auto &v : graphics) {
        if (v.key == key) {
            return v.handle;
        }
    }
    auto &s = key.state;
    auto &input = key.input;
    VkPipelineShaderStageCreateInfo stages[2] = {Describe(), {}};
    if (fragment) {
        stages[1] = fragment->Describe();
    }
    VkVertexInputBindingDescription binds[16]{};
    VkVertexInputAttributeDescription attrs[16]{};
    for (unsigned i = 0; i < input.bindingCount; ++i) {
        auto b = input.bindings[i];
        binds[i] = {b.slot, b.stride,
                    b.instanced ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    }
    for (unsigned i = 0; i < input.attributeCount; ++i) {
        auto a = input.attributes[i];
        attrs[i] = {a.location, a.slot,
                    a.format == VertexFormat::Float2   ? VK_FORMAT_R32G32_SFLOAT
                    : a.format == VertexFormat::Float3 ? VK_FORMAT_R32G32B32_SFLOAT
                                                       : VK_FORMAT_R32G32B32A32_SFLOAT,
                    a.offset};
    }
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = input.bindingCount;
    vi.pVertexBindingDescriptions = binds;
    vi.vertexAttributeDescriptionCount = input.attributeCount;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VkPrimitiveTopology(s.topology);
    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = vp.scissorCount = 1;
    VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{};
    dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamic;
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VkPolygonMode(s.polygonMode);
    rs.cullMode = unsigned(s.cullMode);
    rs.frontFace = s.frontFace == FrontFace::CounterClockwise ? VK_FRONT_FACE_CLOCKWISE
                                                              : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = s.depthBias;
    rs.depthBiasConstantFactor = s.depthBiasConstant;
    rs.depthBiasSlopeFactor = s.depthBiasSlope;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = key.samples;
    ms.pSampleMask = &s.sampleMask;
    ms.alphaToCoverageEnable = s.alphaToCoverage;
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = s.depthTest;
    ds.depthWriteEnable = s.depthWrite;
    ds.depthCompareOp = VkCompareOp(s.depthCompare);
    ds.stencilTestEnable = s.stencilTest;
    ds.front = ds.back = {VkStencilOp(s.stencilFail),
                          VkStencilOp(s.stencilPass),
                          VkStencilOp(s.stencilDepthFail),
                          VkCompareOp(s.stencilCompare),
                          s.stencilReadMask,
                          s.stencilWriteMask,
                          s.stencilReference};
    VkPipelineColorBlendAttachmentState colors[8]{};
    for (unsigned i = 0; i < key.count; ++i) {
        colors[i] = {s.blend,
                     VkBlendFactor(s.srcColor),
                     VkBlendFactor(s.dstColor),
                     VkBlendOp(s.colorOp),
                     VkBlendFactor(s.srcAlpha),
                     VkBlendFactor(s.dstAlpha),
                     VkBlendOp(s.alphaOp),
                     unsigned(s.colorWriteMask)};
    }
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = key.count;
    cb.pAttachments = colors;
    VkGraphicsPipelineCreateInfo g{};
    g.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    g.layout = native->pipeline;
    g.renderPass = pass;
    g.stageCount = fragment ? 2 : 1;
    g.pStages = stages;
    g.pVertexInputState = &vi;
    g.pInputAssemblyState = &ia;
    g.pViewportState = &vp;
    g.pRasterizationState = &rs;
    g.pMultisampleState = &ms;
    g.pDepthStencilState = &ds;
    g.pColorBlendState = &cb;
    g.pDynamicState = &dy;
    graphics.push_back({key});
    auto result =
        vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &g, nullptr, &graphics.back().handle);
    if (result != VK_SUCCESS) {
        graphics.pop_back();
        CheckVk(result, "Create graphics pipeline");
    }
    return graphics.back().handle;
}
