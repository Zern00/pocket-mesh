#include "../storage.hpp"

namespace pocketscene::rhi::detail {
Ref<Storage> OpenGlStorage(const DeviceDesc &) {
    throw std::runtime_error("GLES backend was not enabled in this build");
}
} // namespace pocketscene::rhi::detail
