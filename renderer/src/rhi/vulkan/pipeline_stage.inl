struct Key {
    const Stage *vertex{}, *fragment{};
    VkPipelineLayout layout{};
    RenderingState state{};
    Input input{};
    std::array<VkFormat, 9> formats{};
    VkSampleCountFlagBits samples{};
    unsigned count{}, resolves{};
    bool operator==(const Key &other) const {
        if (vertex != other.vertex || layout != other.layout || fragment != other.fragment ||
            state != other.state || formats != other.formats || samples != other.samples ||
            count != other.count || resolves != other.resolves ||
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

struct KeyHash {
    size_t operator()(const Key &k) const noexcept {
        size_t h = 0;
        auto mix = [&](auto x) {
            h ^= std::hash<decltype(x)>{}(x) + 0x9e3779b9u + (h << 6) + (h >> 2);
        };
        mix(k.vertex);
        mix(k.fragment);
        mix(k.layout);
        mix(k.count);
        mix(k.samples);
        mix(k.resolves);
        for (auto f : k.formats) {
            mix(f);
        }
        const auto &s = k.state;
        mix(s.cullMode);
        mix(s.frontFace);
        mix(s.polygonMode);
        mix(s.lineWidth);
        mix(s.topology);
        mix(s.depthBias);
        mix(s.depthBiasConstant);
        mix(s.depthBiasSlope);
        mix(s.depthTest);
        mix(s.depthWrite);
        mix(s.depthCompare);
        mix(s.stencilTest);
        mix(s.stencilFail);
        mix(s.stencilPass);
        mix(s.stencilDepthFail);
        mix(s.stencilCompare);
        mix(s.stencilReadMask);
        mix(s.stencilWriteMask);
        mix(s.stencilReference);
        mix(s.blend);
        mix(s.srcColor);
        mix(s.dstColor);
        mix(s.colorOp);
        mix(s.srcAlpha);
        mix(s.dstAlpha);
        mix(s.alphaOp);
        mix(s.colorWriteMask);
        mix(s.alphaToCoverage);
        mix(s.sampleMask);
        for (unsigned i = 0; i < k.input.bindingCount; ++i) {
            auto b = k.input.bindings[i];
            mix(b.slot);
            mix(b.stride);
            mix(b.instanced);
        }
        for (unsigned i = 0; i < k.input.attributeCount; ++i) {
            auto a = k.input.attributes[i];
            mix(a.location);
            mix(a.slot);
            mix(a.format);
            mix(a.offset);
        }
        return h;
    }
};
void Normalize(RenderingState &s, bool dynamic) {
    RenderingState defaults{};
    if (!s.blend) {
        s.srcColor = defaults.srcColor;
        s.dstColor = defaults.dstColor;
        s.colorOp = defaults.colorOp;
        s.srcAlpha = defaults.srcAlpha;
        s.dstAlpha = defaults.dstAlpha;
        s.alphaOp = defaults.alphaOp;
    }
    if (!s.depthBias) {
        s.depthBiasConstant = s.depthBiasSlope = 0;
    }
    if (!s.stencilTest) {
        s.stencilReadMask = s.stencilWriteMask = 0xff;
        s.stencilReference = 0;
    }
    if (dynamic || !s.stencilTest) {
        s.stencilTest = false;
        s.stencilFail = s.stencilPass = s.stencilDepthFail = StencilOp::Keep;
        s.stencilCompare = CompareOp::Always;
    }
    if (dynamic || !s.depthTest) {
        s.depthTest = s.depthWrite = false;
        s.depthCompare = defaults.depthCompare;
    }
    if (dynamic) {
        s.frontFace = defaults.frontFace;
        s.cullMode = defaults.cullMode;
    }
}
template <class T, auto Destroy> struct Object {
    VkDevice device;
    T handle{};
    explicit Object(VkDevice d) : device(d) {}
    ~Object() {
        if (handle) {
            Destroy(device, handle, nullptr);
        }
    }
};
struct PipelineObject {
    VkDevice device;
    VkPipeline handle{};
    // Keep both libraries until the linked pipeline is destroyed. In particular,
    // trimming between recording and submit must not invalidate a fast link.
    std::array<std::shared_ptr<PipelineObject>, 2> libraries;
    explicit PipelineObject(VkDevice d) : device(d) {}
    ~PipelineObject() {
        if (handle) {
            vkDestroyPipeline(device, handle, nullptr);
        }
    }
};
using PassObject = Object<VkRenderPass, vkDestroyRenderPass>;
using FrameObject = Object<VkFramebuffer, vkDestroyFramebuffer>;
using Compiled = std::shared_ptr<PipelineObject>;
using Variants = std::unordered_map<Key, Compiled, KeyHash>;
struct Caches {
    vk::VulkanContext &ctx;
    VkDevice device;
    Variants graphics, preRaster, fragmentOutput;
    std::unordered_map<const Stage *, Compiled> compute;
    std::map<std::vector<uint32_t>, std::shared_ptr<PassObject>> passes;
    std::map<std::vector<uint32_t>, std::shared_ptr<FrameObject>> frames;
#define STATE(name) PFN_vkCmdSet##name##EXT name = nullptr
    STATE(CullMode);
    STATE(FrontFace);
    STATE(DepthTestEnable);
    STATE(DepthWriteEnable);
    STATE(DepthCompareOp);
    STATE(StencilTestEnable);
    STATE(StencilOp);
#undef STATE
    explicit Caches(vk::VulkanContext &c) : ctx(c), device(c.device) {
        if (ctx.extendedState) {
#define LOAD_STATE(name)                                                                           \
    name = reinterpret_cast<decltype(name)>(vkGetDeviceProcAddr(device, "vkCmdSet" #name "EXT"))
            LOAD_STATE(CullMode);
            LOAD_STATE(FrontFace);
            LOAD_STATE(DepthTestEnable);
            LOAD_STATE(DepthWriteEnable);
            LOAD_STATE(DepthCompareOp);
            LOAD_STATE(StencilTestEnable);
            LOAD_STATE(StencilOp);
#undef LOAD_STATE
            ctx.extendedState = CullMode && FrontFace && DepthTestEnable && DepthWriteEnable &&
                                DepthCompareOp && StencilTestEnable && StencilOp;
        }
    }
    void Drop(const Stage *shader) noexcept {
        compute.erase(shader);
        for (auto *table : {&graphics, &preRaster, &fragmentOutput}) {
            std::erase_if(*table, [&](auto &e) {
                return e.first.vertex == shader || e.first.fragment == shader;
            });
        }
    }
    void Trim() noexcept {
        auto unused = [](auto &e) { return e.second.use_count() == 1; };
        std::erase_if(graphics, unused);
        std::erase_if(compute, unused);
        std::erase_if(preRaster, unused);
        std::erase_if(fragmentOutput, unused);
        std::erase_if(frames, unused);
        std::erase_if(passes, unused);
    }
    template <class Info, class Create> Compiled Compile(Info info, Create create) {
        PS_PROFILE_SCOPE("Vulkan pipeline creation");
        auto out = std::make_shared<PipelineObject>(device);
        VkPipelineCreationFeedbackEXT feedback{};
        VkPipelineCreationFeedbackCreateInfoEXT details{};
        details.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO_EXT;
        details.pPipelineCreationFeedback = &feedback;
        details.pNext = info.pNext;
        info.pNext = &details;
        const auto flags = info.flags;
        info.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT_EXT;
        auto attempt = [&] {
            VkPipeline result{};
            auto status = create(device, ctx.cache, 1, &info, nullptr, &result);
            if (status == VK_SUCCESS) {
                out->handle = result;
            }
            return status;
        };
        auto status = attempt();
        const bool retry = status == VK_PIPELINE_COMPILE_REQUIRED_EXT;
        if (retry) {
            info.flags = flags;
            feedback = {};
            status = attempt();
        }
        CheckVk(status, "Create pipeline");
#ifdef TRACY_ENABLE
        TracyPlot("Pipeline compilation required", int64_t(retry));
        if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT_EXT) {
            TracyPlot("Pipeline creation ms", double(feedback.duration) / 1e6);
            TracyPlot(
                "Application pipeline cache hit",
                int64_t((feedback.flags &
                         VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT_EXT) !=
                        0));
        }
#endif
        return out;
    }
    Compiled Compute(Stage &shader) {
        if (auto it = compute.find(&shader); it != compute.end()) {
            return it->second;
        }
        VkComputePipelineCreateInfo i{};
        i.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        i.stage = shader.Describe();
        i.layout = shader.native->pipeline;
        return compute.emplace(&shader, Compile(i, vkCreateComputePipelines)).first->second;
    }
    Compiled Graphics(Key key, VkRenderPass pass) {
        Normalize(key.state, ctx.extendedState);
        if (auto it = graphics.find(key); it != graphics.end()) {
            return it->second;
        }
        auto &s = key.state;
        auto &input = key.input;
        VkPipelineShaderStageCreateInfo stages[2] = {key.vertex->Describe(), {}};
        if (key.fragment) {
            stages[1] = key.fragment->Describe();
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
        VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                    VK_DYNAMIC_STATE_SCISSOR,
                                    VK_DYNAMIC_STATE_CULL_MODE_EXT,
                                    VK_DYNAMIC_STATE_FRONT_FACE_EXT,
                                    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT,
                                    VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT,
                                    VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT,
                                    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT,
                                    VK_DYNAMIC_STATE_STENCIL_OP_EXT};
        VkPipelineDynamicStateCreateInfo dy{};
        dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dy.dynamicStateCount = ctx.extendedState ? unsigned(std::size(dynamic)) : 2;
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
        g.layout = key.layout;
        g.renderPass = pass;
        g.stageCount = 2;
        g.pStages = stages;
        g.pVertexInputState = &vi;
        g.pInputAssemblyState = &ia;
        g.pViewportState = &vp;
        g.pRasterizationState = &rs;
        g.pMultisampleState = &ms;
        g.pDepthStencilState = &ds;
        g.pColorBlendState = &cb;
        g.pDynamicState = &dy;

        Compiled result;
        if (ctx.fastLink) {
            // Share vertex input + pre-raster state across materials and fragment + output across
            // meshes.
            auto library = [&](bool vertex) {
                auto libKey = key;
                auto part = g;
                VkGraphicsPipelineLibraryCreateInfoEXT subset{};
                subset.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
                part.pNext = &subset;
                part.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
                part.stageCount = 1;
                auto &table = vertex ? preRaster : fragmentOutput;
                if (vertex) {
                    subset.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT |
                                   VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;
                    libKey.fragment = nullptr;
                    auto &state = libKey.state;
                    state = RenderingState{};
                    state.topology = s.topology;
                    state.cullMode = s.cullMode;
                    state.frontFace = s.frontFace;
                    state.polygonMode = s.polygonMode;
                    state.depthBias = s.depthBias;
                    state.depthBiasConstant = s.depthBiasConstant;
                    state.depthBiasSlope = s.depthBiasSlope;
                    part.pDepthStencilState = nullptr;
                    part.pColorBlendState = nullptr;
                    part.pMultisampleState = nullptr;
                } else {
                    subset.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT |
                                   VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
                    libKey.vertex = nullptr;
                    libKey.input = {};
                    auto &state = libKey.state;
                    state.topology = PrimitiveTopology::TriangleList;
                    state.cullMode = CullMode::None;
                    state.frontFace = FrontFace::Clockwise;
                    state.polygonMode = PolygonMode::Fill;
                    state.depthBias = false;
                    state.depthBiasConstant = state.depthBiasSlope = 0;
                    part.pStages = stages + 1;
                    part.pVertexInputState = nullptr;
                    part.pInputAssemblyState = nullptr;
                    part.pViewportState = nullptr;
                    part.pRasterizationState = nullptr;
                }
                if (auto it = table.find(libKey); it != table.end()) {
                    return it->second;
                }
                return table.emplace(libKey, Compile(part, vkCreateGraphicsPipelines))
                    .first->second;
            };
            std::array parts{library(true), library(false)};
            VkPipeline libs[] = {parts[0]->handle, parts[1]->handle};
            VkPipelineLibraryCreateInfoKHR link{};
            link.sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR;
            link.libraryCount = 2;
            link.pLibraries = libs;
            VkGraphicsPipelineCreateInfo linked{};
            linked.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            linked.layout = g.layout;
            linked.renderPass = g.renderPass;
            linked.pNext = &link;
            result = Compile(linked, vkCreateGraphicsPipelines);
            result->libraries = std::move(parts);
        } else {
            result = Compile(g, vkCreateGraphicsPipelines);
        }
        return graphics.emplace(key, result).first->second;
    }
};
void Stage::DestroyNative() noexcept {
    if (auto owner = caches.lock()) {
        owner->Drop(this);
    }
    if (module) {
        vkDestroyShaderModule(device, module, nullptr);
    }
}
