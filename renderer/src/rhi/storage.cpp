#include "storage.hpp"
#include <cstring>
#include <stdexcept>

namespace pocketscene::rhi::detail {
Node::Node(Storage &s) noexcept : storage(&s), next_(s.live_) {
    if (next_) {
        next_->prev_ = this;
    }
    s.live_ = this;
}
Node::~Node() {
    if (storage->Closed()) {
        return;
    }
    if (prev_) {
        prev_->next_ = next_;
    } else {
        storage->live_ = next_;
    }
    if (next_) {
        next_->prev_ = prev_;
    }
}
void Storage::Error(std::string_view message) const noexcept {
    if (!Closed()) {
        Log(log_, LogLevel::Error, LogSource::RHI, message);
    }
}
void Storage::Account(ResourceType type, std::uint64_t bytes, bool add) noexcept {
    auto &bucket = type == ResourceType::Buffer ? stats_.bufferBytes : stats_.imageBytes;
    if (add) {
        bucket += bytes;
    } else {
        bucket -= bytes;
    }
    stats_.allocatedBytes = stats_.usedBytes = stats_.bufferBytes + stats_.imageBytes;
}
void Storage::Retire(Node *node) noexcept {
    if (!IsOwner()) {
        std::unique_lock lock(mutex_);
        if (!closed_) {
            node->pending_ = pending_;
            pending_ = node;
            return;
        }
    }
    if (!closed_) {
        node->DestroyNative();
    }
    delete node;
}
void Storage::Collect() noexcept {
    Node *list;
    {
        std::lock_guard lock(mutex_);
        list = std::exchange(pending_, nullptr);
    }
    while (list) {
        auto *item = list;
        list = item->pending_;
        Retire(item);
    }
}
void Storage::Close() noexcept {
    // Reverse creation order: every view precedes the image it retains.
    // Workers can only enqueue while we walk the live list.
    for (auto *n = live_; n; n = n->next_) {
        n->DestroyNative();
    }
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
        live_ = nullptr;
    }
    Collect();
    Shutdown();
}

namespace {
bool Range(std::uint64_t offset, std::uint64_t &size, std::uint64_t limit) {
    if (offset >= limit) {
        return false;
    }
    if (size == WholeSize) {
        size = limit - offset;
    }
    return size && size <= limit - offset;
}
} // namespace
void *StoredBuffer::Map(std::uint64_t offset, std::uint64_t size) noexcept {
    if (!storage->Ready() || uses || length_ || desc_.memory == MemoryUsage::GpuOnly ||
        !Range(offset, size, desc_.size)) {
        storage->Error("Invalid buffer mapping, range or memory usage");
        return nullptr;
    }
    const bool read = desc_.memory == MemoryUsage::GpuToCpu;
    void *data = MapNative(offset, size, read);
    if (!data) {
        storage->Error("Buffer map failed");
        return nullptr;
    }
    start_ = offset;
    length_ = size;
    if (read && !Sync(offset, size, true)) {
        Finish();
        storage->Error("Readback invalidation failed");
        return nullptr;
    }
    return data;
}
bool StoredBuffer::Finish() noexcept {
    bool ok = desc_.memory == MemoryUsage::GpuToCpu || Sync(start_, length_, false);
    ok = UnmapNative() && ok;
    length_ = 0;
    if (!ok) {
        storage->Error("Buffer unmap or flush failed");
    }
    return ok;
}
void StoredBuffer::Unmap() noexcept {
    if (!storage->Ready() || !length_) {
        storage->Error("Buffer is not mapped");
        return;
    }
    Finish();
}
void StoredBuffer::SyncMapped(std::uint64_t offset, std::uint64_t size, bool read) noexcept {
    if (!offset && size == WholeSize) {
        offset = start_;
    }
    if (!storage->Ready() || !length_ || read != (desc_.memory == MemoryUsage::GpuToCpu) ||
        offset < start_ || !Range(offset, size, start_ + length_) || !Sync(offset, size, read)) {
        storage->Error("Invalid mapped buffer range or synchronization failure");
    }
}
void StoredBuffer::Flush(std::uint64_t offset, std::uint64_t size) noexcept {
    SyncMapped(offset, size, false);
}
void StoredBuffer::Invalidate(std::uint64_t offset, std::uint64_t size) noexcept {
    SyncMapped(offset, size, true);
}
bool StoredBuffer::Write(std::span<const std::byte> data, std::uint64_t offset) noexcept {
    if (desc_.memory == MemoryUsage::GpuToCpu) {
        storage->Error("Readback buffer is read-only");
        return false;
    }
    auto *dst = Map(offset, data.size());
    if (!dst) {
        return false;
    }
    std::memcpy(dst, data.data(), data.size());
    return Finish();
}

namespace {
bool Normalize(const ImageDesc &image, ImageViewDesc &view, bool &full) {
    using T = ImageViewType;
    using A = ImageAspect;
    if (!Contains(image.usage, ImageUsage::Sampled) &&
        !Contains(image.usage, ImageUsage::Storage) &&
        !Contains(image.usage, ImageUsage::ColorAttachment) &&
        !Contains(image.usage, ImageUsage::DepthStencilAttachment)) {
        return false;
    }
    if (view.format == Format::Undefined) {
        view.format = image.format;
    }
    if (view.format != image.format) {
        return false;
    }
    auto &r = view.range;
    const auto layers = image.type == ImageType::Cube ? 6U : image.arrayLayers;
    if (r.baseMipLevel >= image.mipLevels || r.baseArrayLayer >= layers) {
        return false;
    }
    if (r.mipLevelCount == RemainingMipLevels) {
        r.mipLevelCount = image.mipLevels - r.baseMipLevel;
    }
    if (r.arrayLayerCount == RemainingArrayLayers) {
        r.arrayLayerCount = layers - r.baseArrayLayer;
    }
    if (!r.mipLevelCount || !r.arrayLayerCount ||
        r.mipLevelCount > image.mipLevels - r.baseMipLevel ||
        r.arrayLayerCount > layers - r.baseArrayLayer) {
        return false;
    }
    const auto aspect = image.format == Format::Depth24Stencil8 ? A::DepthStencil
                        : IsDepth(image.format)                 ? A::Depth
                                                                : A::Color;
    if (r.aspect == A::Auto) {
        r.aspect = aspect;
    }
    if (r.aspect != aspect &&
        !(aspect == A::DepthStencil && (r.aspect == A::Depth || r.aspect == A::Stencil))) {
        return false;
    }
    const auto type = image.type == ImageType::Cube           ? T::Cube
                      : image.type == ImageType::Image3D      ? T::Image3D
                      : image.type == ImageType::Image2DArray ? T::Image2DArray
                                                              : T::Image2D;
    if (view.type == T::Auto) {
        view.type = type;
    }
    if (view.type != type &&
        !((type == T::Cube || type == T::Image2DArray) && view.type == T::Image2D) &&
        !(type == T::Cube && view.type == T::Image2DArray)) {
        return false;
    }
    if ((view.type == T::Cube && r.arrayLayerCount != 6) ||
        (view.type == T::Image2D && r.arrayLayerCount != 1)) {
        return false;
    }
    full = view.type == type && r.aspect == aspect && r.mipLevelCount == image.mipLevels &&
           r.arrayLayerCount == layers;
    return true;
}
} // namespace
Ref<ImageView> StoredImage::GetView(const ImageViewDesc &request) noexcept {
    if (presentation) {
        return {};
    }
    if (!storage->Ready()) {
        return {};
    }
    auto d = request;
    bool full = false;
    if (!Normalize(desc_, d, full)) {
        storage->Error("Incompatible image view");
        return {};
    }
    for (auto *v = full ? full_ : others_; v; v = v->nextView_) {
        if (v->desc_ == d) {
            if (auto existing = Ref<ImageView>::TryRetain(v)) {
                return existing;
            }
        }
    }
    return storage->Create([&] { return storage->NewView(*this, d, full); });
}
StoredView::StoredView(StoredImage &image, ImageViewDesc desc, bool full)
    : Managed(*image.storage), image_(&image), desc_(desc), full_(full) {
    if (full) {
        image.full_ = this;
    } else {
        nextView_ = std::exchange(image.others_, this);
    }
}
StoredView::~StoredView() {
    if (storage->Closed()) {
        return;
    }
    auto **entry = full_ ? &image_->full_ : &image_->others_;
    while (*entry && *entry != this) {
        entry = &(*entry)->nextView_;
    }
    if (*entry) {
        *entry = nextView_;
    }
}
Extent3D StoredView::GetExtent() const noexcept {
    const auto [w, h, d] = image_->GetDesc().extent;
    const auto level = desc_.range.baseMipLevel;
    return {std::max(1U, w >> level), std::max(1U, h >> level), std::max(1U, d >> level)};
}
} // namespace pocketscene::rhi::detail
