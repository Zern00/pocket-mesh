#pragma once
#include <atomic>
#include <concepts>
#include <cstddef>
#include <utility>
namespace pocketscene {
class RefCounted {
  public:
    void AddRef() const noexcept { count_.fetch_add(1, std::memory_order_relaxed); }
    void Release() const noexcept {
        if (count_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            OnLastRef();
        }
    }
    std::size_t GetRefCount() const noexcept { return count_.load(std::memory_order_relaxed); }

  protected:
    virtual void OnLastRef() const noexcept { delete this; }
    RefCounted() = default;
    virtual ~RefCounted() = default;

  private:
    template <class> friend class Ref;
    mutable std::atomic_size_t count_{0};
};
template <class T> class Ref {
  public:
    Ref() noexcept = default;
    explicit Ref(T *p) noexcept : ptr_(p) {
        if (ptr_) {
            ptr_->AddRef();
        }
    }
    // The caller must keep the object's storage alive during lookup.
    static Ref TryRetain(T *p) noexcept {
        Ref result;
        if (!p) {
            return result;
        }
        auto count = p->count_.load(std::memory_order_relaxed);
        while (count != 0) {
            if (p->count_.compare_exchange_weak(count, count + 1, std::memory_order_relaxed)) {
                result.ptr_ = p;
                break;
            }
        }
        return result;
    }
    Ref(const Ref &r) noexcept : Ref(r.ptr_) {}
    template <class U>
        requires std::convertible_to<U *, T *>
    Ref(const Ref<U> &r) noexcept : Ref(r.Get()) {}
    Ref(Ref &&r) noexcept : ptr_(std::exchange(r.ptr_, nullptr)) {}
    ~Ref() { Reset(); }
    Ref &operator=(Ref r) noexcept {
        std::swap(ptr_, r.ptr_);
        return *this;
    }
    void Reset() noexcept {
        if (auto *p = std::exchange(ptr_, nullptr)) {
            p->Release();
        }
    }
    T *Get() const noexcept { return ptr_; }
    T *operator->() const noexcept { return ptr_; }
    T &operator*() const noexcept { return *ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }
    bool operator==(const Ref &) const noexcept = default;

  private:
    T *ptr_ = nullptr;
};
template <class T, class... Args> Ref<T> MakeRef(Args &&...args) {
    return Ref<T>(new T(std::forward<Args>(args)...));
}
} // namespace pocketscene
