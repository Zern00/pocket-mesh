#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace pocketscene::contracts {

// Source glTF indices within a single immutable version. The importer keeps the
// source triangle mapping even when GPU vertices are split or reordered.
struct SurfaceAnchor {
    std::int32_t nodeIndex, primitiveIndex, triangleIndex;
    std::array<double, 3> barycentric;

    [[nodiscard]] bool IsValid() const noexcept {
        if (nodeIndex < 0 || primitiveIndex < 0 || triangleIndex < 0) {
            return false;
        }
        double sum = 0;
        for (const auto weight : barycentric) {
            if (!std::isfinite(weight) || weight < 0 || weight > 1) {
                return false;
            }
            sum += weight;
        }
        return std::abs(sum - 1.0) <= 1e-5;
    }
};

} // namespace pocketscene::contracts
