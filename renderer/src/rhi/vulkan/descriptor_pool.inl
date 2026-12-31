// A layout owns its pages. A lease keeps a page alive until the last recorded use.
struct DescriptorPage {
    VkDevice device{};
    VkDescriptorPool pool{};
    std::vector<VkDescriptorSet> free;
    unsigned capacity{}, allocated{};
    ~DescriptorPage() {
        if (pool) {
            vkDestroyDescriptorPool(device, pool, nullptr);
        }
    }
};
struct Lease {
    std::shared_ptr<DescriptorPage> page;
    VkDescriptorSet set{};
    std::vector<std::pair<ImageView *, VkImageLayout>> depthViews;
    ~Lease() {
        if (set) {
            page->free.push_back(set);
        }
    }
};
struct DescriptorAllocator {
    using Pages = std::vector<std::shared_ptr<DescriptorPage>>;
    std::vector<std::weak_ptr<Pages>> layouts;
    void Trim() noexcept {
        std::erase_if(layouts, [](auto &weak) {
            auto pages = weak.lock();
            if (!pages) {
                return true;
            }
            std::erase_if(*pages, [](auto &page) { return page.use_count() == 1; });
            return false;
        });
    }
    std::shared_ptr<Lease> Allocate(VkDevice device, StoredLayout &layout,
                                    VkDescriptorSetLayout native) {
        auto pages = std::static_pointer_cast<Pages>(layout.allocator);
        if (!pages) {
            pages = std::make_shared<Pages>();
            layouts.push_back(pages);
            layout.allocator = pages;
        }
        auto lease = std::make_shared<Lease>();
        for (auto &page : *pages) {
            if (!page->free.empty()) {
                lease->page = page;
                lease->set = page->free.back();
                page->free.pop_back();
                return lease;
            }
            if (page->allocated < page->capacity) {
                lease->page = page;
            }
        }
        if (!lease->page) {
            auto p = std::make_shared<DescriptorPage>();
            p->device = device;
            p->capacity = pages->empty() ? 8u : std::min(256u, pages->back()->capacity * 2);
            p->free.reserve(p->capacity);
            std::vector<VkDescriptorPoolSize> sizes;
            for (auto &binding : layout.GetDesc().bindings) {
                auto type = Descriptor(binding.type);
                auto it = std::ranges::find(sizes, type, &VkDescriptorPoolSize::type);
                if (it == sizes.end()) {
                    sizes.push_back({type, 0});
                    it = std::prev(sizes.end());
                }
                Require(binding.count <= (UINT32_MAX - it->descriptorCount) / p->capacity,
                        "Descriptor pool size overflow");
                it->descriptorCount += binding.count * p->capacity;
            }
            VkDescriptorPoolCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            info.maxSets = p->capacity;
            info.poolSizeCount = unsigned(sizes.size());
            info.pPoolSizes = sizes.data();
            CheckVk(vkCreateDescriptorPool(device, &info, nullptr, &p->pool),
                    "Create descriptor pool");
            pages->push_back(p);
            lease->page = p;
        }
        VkDescriptorSetAllocateInfo a{};
        a.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        a.descriptorPool = lease->page->pool;
        a.pSetLayouts = &native;
        a.descriptorSetCount = 1;
        CheckVk(vkAllocateDescriptorSets(device, &a, &lease->set), "Allocate descriptor set");
        ++lease->page->allocated;
        return lease;
    }
};
