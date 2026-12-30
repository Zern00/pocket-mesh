#include "allocation_failure.hpp"

#include <cstdlib>
#include <new>

namespace pocketscene::test {
thread_local std::ptrdiff_t allocationBudget = -1;
}

// Test executable only. Keep replacement allocation functions in their own TU,
// so optimizers cannot treat an inlined free() as a mismatched client delete.
void *operator new(std::size_t size) {
    auto &budget = pocketscene::test::allocationBudget;
    if (budget == 0) {
        budget = -1;
        throw std::bad_alloc{};
    }
    if (budget > 0) {
        --budget;
    }
    if (auto *memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    throw std::bad_alloc{};
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void *memory) noexcept { std::free(memory); }
void operator delete[](void *memory, std::size_t) noexcept { std::free(memory); }
