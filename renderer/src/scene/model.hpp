#pragma once
#include "pocketscene/rendering/preview.hpp"
#include <cfloat>
#include <glm/glm.hpp>
#include <stop_token>

namespace pocketscene::rendering::model {
using namespace rhi;
struct Primitive {
    size_t vertexOffset{}, indexOffset{}, material{}, sourcePrimitive{};
    unsigned vertexCount{}, indexCount{}, variant{};
    IndexType indexType{};
    VertexBinding binding{};
    std::vector<VertexAttribute> attributes;
    glm::vec3 lo{FLT_MAX}, hi{-FLT_MAX};
    // Empty for identity mapping, otherwise original triangle for each surviving face.
    std::vector<unsigned> sourceTriangles;
};
struct Instance {
    size_t mesh, node;
    glm::mat4 matrix;
    bool mirrored;
};
struct Texture {
    size_t image;
    bool srgb;
};
struct Material {
    std::vector<std::byte> params;
    std::array<int, 5> images{-1, -1, -1, -1, -1};
    std::array<SamplerDesc, 5> samplers{};
    bool blend{}, doubleSided{};
    int normalUV = -1;
    Material();
    void Set(std::string_view name, glm::vec4 v);
};
struct Scene {
    std::vector<std::vector<Primitive>> meshes;
    std::vector<Instance> instances;
    std::vector<Material> materials;
    std::vector<Texture> textures;
    glm::vec3 lo{FLT_MAX}, hi{-FLT_MAX};
    ModelStats stats;
};
struct Source;
struct Prepared {
    std::shared_ptr<Source> source;
    Scene scene;
    std::vector<std::byte> vertices, indices;
};
struct Pixels {
    unsigned width{}, height{};
    struct Free {
        void operator()(unsigned char *ptr) const noexcept;
    };
    std::unique_ptr<unsigned char, Free> data;
    std::span<const std::byte> Bytes() const {
        return std::as_bytes(std::span(data.get(), size_t(width) * height * 4));
    }
};
Prepared Parse(const std::filesystem::path &, size_t, std::stop_token, LogCallback);
Pixels Decode(const Source &, Texture, size_t, unsigned, std::stop_token);
Pixels Reduce(Pixels, bool);
class Models {
  public:
    Models(Device &, ImportConfig);
    ~Models();
    void Open(const std::filesystem::path &);
    void Cancel();
    void Trim();
    ImportStatus Poll();
    ModelStats Stats() const;
    bool Active() const;
    void Draw(CommandBuffer &, Extent2D, bool prepass);

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace pocketscene::rendering::model
