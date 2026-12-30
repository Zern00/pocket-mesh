#pragma once

#include <cstddef>

namespace pocketscene::test {
extern thread_local std::ptrdiff_t allocationBudget;

class FailAllocation {
  public:
    explicit FailAllocation(std::ptrdiff_t budget) : previous_(allocationBudget) {
        allocationBudget = budget;
    }
    ~FailAllocation() { allocationBudget = previous_; }
    FailAllocation(const FailAllocation &) = delete;
    FailAllocation &operator=(const FailAllocation &) = delete;

  private:
    std::ptrdiff_t previous_;
};
} // namespace pocketscene::test
