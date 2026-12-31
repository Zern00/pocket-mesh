#include "model.hpp"
#include "pocketscene/core/profiling.hpp"
#include "scene_shaders.hpp"
#include <cctype>
#include <climits>
#include <cstring>
#include <fastgltf/core.hpp>
#include <fastgltf/glm_element_traits.hpp>
#include <fastgltf/tools.hpp>
#include <fstream>
#include <map>
#include <mikktspace.h>
#include <numeric>
#include <stb_image.h>
#include <stb_image_resize2.h>

namespace pocketscene::rendering::model {
namespace fg = fastgltf;
namespace fs = std::filesystem;
using Bytes = std::vector<std::byte>;
struct Source {
    fs::path root;
    fg::Asset asset;
};
Material::Material() : params(assets::model_size) {
    for (const auto &p : assets::model_parameters) {
        std::memcpy(params.data() + p.offset, p.value.data(), 16);
    }
}
void Material::Set(std::string_view name, glm::vec4 v) {
    for (const auto &p : assets::model_parameters) {
        if (p.name == name) {
            std::memcpy(params.data() + p.offset, &v, 16);
            return;
        }
    }
    throw std::runtime_error("Unknown material parameter");
}
namespace {
void Require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
void Check(fg::Error err) {
    if (err != fg::Error::None) {
        throw std::runtime_error(std::string(fg::getErrorMessage(err)));
    }
}
void Check(std::stop_token t) { Require(!t.stop_requested(), "Cancelled"); }
Bytes Read(const fs::path &root, const fg::sources::URI &uri, size_t limit) {
    const auto &u = uri.uri;
    Require(u.isLocalPath() && u.scheme().empty() && u.host().empty() &&
                !u.fspath().is_absolute() && u.path().find('\0') == std::string_view::npos,
            "Only relative local resources are supported");
    const auto path = fs::canonical(root / u.fspath());
    auto rel = path.lexically_relative(root);
    Require(!rel.empty() && *rel.begin() != ".." && fs::is_regular_file(path),
            "Resource outside model directory");
    auto n = fs::file_size(path);
    Require(n && n <= limit && n <= INT_MAX, "External resource exceeds import budget");
    Bytes data(n);
    std::ifstream file(path, std::ios::binary);
    Require(bool(file.read(reinterpret_cast<char *>(data.data()), std::streamsize(n))),
            "Short resource read");
    return data;
}
std::span<const std::byte> BytesOf(const fg::DataSource &data) {
    if (auto *a = std::get_if<fg::sources::Array>(&data)) {
        return {a->bytes.data(), a->bytes.size()};
    }
    if (auto *a = std::get_if<fg::sources::Vector>(&data)) {
        return a->bytes;
    }
    if (auto *a = std::get_if<fg::sources::ByteView>(&data)) {
        return {a->bytes.data(), a->bytes.size()};
    }
    throw std::runtime_error("Unsupported glTF data source");
}
void Validate(fg::Asset &a, size_t budget) {
    for (const auto &v : a.bufferViews) {
        auto n = a.buffers.at(v.bufferIndex).byteLength;
        Require(v.byteOffset <= n && v.byteLength <= n - v.byteOffset, "Invalid buffer view");
    }
    for (const auto &acc : a.accessors) {
        const size_t width = fg::getElementByteSize(acc.type, acc.componentType);
        Require(width && acc.count && acc.count <= budget / width && acc.count <= INT_MAX,
                "Invalid accessor size");
        auto range = [&](size_t idx, size_t off, size_t count, size_t elem) {
            auto &view = a.bufferViews.at(idx);
            size_t stride = view.byteStride.value_or(elem);
            Require(stride >= elem && off <= view.byteLength && elem <= view.byteLength - off &&
                        count && count - 1 <= (view.byteLength - off - elem) / stride,
                    "Accessor out of bounds");
        };
        if (acc.bufferViewIndex) {
            range(*acc.bufferViewIndex, acc.byteOffset, acc.count, width);
        }
        if (auto &s = acc.sparse) {
            const size_t unit = fg::getComponentByteSize(s->indexComponentType);
            Require(s->count <= acc.count && (unit == 1 || unit == 2 || unit == 4),
                    "Invalid sparse accessor");
            range(s->indicesBufferView, s->indicesByteOffset, s->count, unit);
            range(s->valuesBufferView, s->valuesByteOffset, s->count, width);
            const auto data = fg::DefaultBufferDataAdapter{}(a, s->indicesBufferView);
            uint32_t prev = 0;
            for (size_t i = 0; i < s->count; ++i) {
                uint32_t index = 0;
                std::memcpy(&index, data.data() + s->indicesByteOffset + i * unit, unit);
                Require(index < acc.count && (!i || index > prev), "Sparse index out of bounds");
                prev = index;
            }
        }
    }
    Require(a.animations.empty() && a.skins.empty() && a.extensionsRequired.empty(),
            "Unsupported animation, skin or required extension");
    Check(fg::validate(a));
}
SamplerDesc SamplerFor(const fg::Sampler &s) {
    auto wrap = [](fg::Wrap w) {
        return w == fg::Wrap::ClampToEdge      ? Wrap::ClampToEdge
               : w == fg::Wrap::MirroredRepeat ? Wrap::MirroredRepeat
                                               : Wrap::Repeat;
    };
    using F = fg::Filter;
    auto f = s.minFilter.value_or(F::LinearMipMapLinear);
    return {f == F::Nearest || f == F::NearestMipMapLinear || f == F::NearestMipMapNearest
                ? Filter::Nearest
                : Filter::Linear,
            s.magFilter == F::Nearest ? Filter::Nearest : Filter::Linear,
            f == F::NearestMipMapNearest || f == F::LinearMipMapNearest ? Filter::Nearest
                                                                        : Filter::Linear,
            wrap(s.wrapS), wrap(s.wrapT)};
}
Material ReadMaterial(Scene &scene, const fg::Asset &a, const fg::Material &m, unsigned uvMask,
                      LogCallback log) {
    Material result;
    auto &p = m.pbrData;
    result.blend = m.alphaMode == fg::AlphaMode::Blend;
    result.doubleSided = m.doubleSided;
    unsigned mask = 0, second = 0;
    auto map = [&](unsigned slot, const auto &info, bool srgb) {
        if (!info) {
            return;
        }
        if (info->texCoordIndex > 1 || !(uvMask & (1u << info->texCoordIndex))) {
            if (log) {
                log(LogLevel::Warning, LogSource::RHI, "Missing UV channel, ignoring material map");
            }
            return;
        }
        auto &tex = a.textures.at(info->textureIndex);
        Require(tex.imageIndex.has_value(), "Texture has no supported fallback");
        if (tex.samplerIndex) {
            result.samplers[slot] = SamplerFor(a.samplers.at(*tex.samplerIndex));
        }
        Texture key{*tex.imageIndex, srgb};
        auto it = std::ranges::find_if(
            scene.textures, [&](Texture t) { return t.image == key.image && t.srgb == srgb; });
        result.images[slot] = int(it - scene.textures.begin());
        if (it == scene.textures.end()) {
            scene.textures.push_back(key);
        }
        mask |= 1u << slot;
        if (info->texCoordIndex) {
            second |= 1u << slot;
        }
        if (slot == 1) {
            result.normalUV = int(info->texCoordIndex);
        }
    };
    map(0, p.baseColorTexture, true);
    map(1, m.normalTexture, false);
    map(2, p.metallicRoughnessTexture, false);
    map(3, m.occlusionTexture, false);
    map(4, m.emissiveTexture, true);
    auto c = p.baseColorFactor;
    auto e = m.emissiveFactor;
    result.Set("baseColor", {c[0], c[1], c[2], c[3]});
    result.Set("surface",
               {p.metallicFactor, p.roughnessFactor, m.normalTexture ? m.normalTexture->scale : 1.f,
                m.occlusionTexture ? m.occlusionTexture->strength : 1.f});
    result.Set("emissiveCutoff", {e[0], e[1], e[2], m.alphaCutoff});
    result.Set("maps", {float(mask), float(second), float(m.alphaMode), float(m.doubleSided)});
    return result;
}
template <class T> void Append(Bytes &out, const T &value) {
    auto data = std::as_bytes(std::span(&value, 1));
    out.insert(out.end(), data.begin(), data.end());
}
struct Corners {
    std::vector<glm::vec3> positions, normals;
    std::vector<glm::vec2> uv;
    std::vector<glm::vec4> tangents;
    static Corners &Get(const SMikkTSpaceContext *c) {
        return *static_cast<Corners *>(c->m_pUserData);
    }
    static size_t At(int face, int corner) { return size_t(face) * 3 + size_t(corner); }
    void Generate() {
        tangents.resize(positions.size());
        SMikkTSpaceInterface api{};
        api.m_getNumFaces = [](auto c) { return int(Get(c).positions.size() / 3); };
        api.m_getNumVerticesOfFace = [](const SMikkTSpaceContext *, int) { return 3; };
        api.m_getPosition = [](const SMikkTSpaceContext *c, float *dst, int f, int i) {
            std::memcpy(dst, &Get(c).positions[At(f, i)], 12);
        };
        api.m_getNormal = [](const SMikkTSpaceContext *c, float *dst, int f, int i) {
            std::memcpy(dst, &Get(c).normals[At(f, i)], 12);
        };
        api.m_getTexCoord = [](const SMikkTSpaceContext *c, float *dst, int f, int i) {
            std::memcpy(dst, &Get(c).uv[At(f, i)], 8);
        };
        api.m_setTSpaceBasic = [](const SMikkTSpaceContext *c, const float *v, float sign, int f,
                                  int i) { Get(c).tangents[At(f, i)] = {v[0], v[1], v[2], sign}; };
        SMikkTSpaceContext ctx{&api, this};
        Require(genTangSpaceDefault(&ctx) != 0, "MikkTSpace failed");
    }
};
template <class T>
std::vector<T> Attribute(const fg::Asset &a, const fg::Primitive &p, std::string_view name,
                         fg::AccessorType type, size_t count = 0) {
    auto it = p.findAttribute(name);
    if (it == p.attributes.end()) {
        return {};
    }
    auto &acc = a.accessors.at(it->accessorIndex);
    Require(acc.type == type && (!count || count == acc.count), "Mismatched vertex attribute");
    std::vector<T> data(acc.count);
    fg::iterateAccessorWithIndex<T>(a, acc, [&](T value, size_t i) {
        for (int j = 0; j < value.length(); ++j) {
            Require(std::isfinite(value[j]), "Non-finite vertex");
        }
        data[i] = value;
    });
    return data;
}
Primitive Geometry(Prepared &out, const fg::Primitive &p, size_t mat, size_t budget,
                   std::stop_token stop) {
    const auto &a = out.source->asset;
    using A = fg::AccessorType;
    using C = fg::ComponentType;
    auto pos = Attribute<glm::vec3>(a, p, "POSITION", A::Vec3);
    auto n = pos.size();
    Require(n > 0 && n <= budget / 24, "Missing or oversized geometry");
    auto normals = Attribute<glm::vec3>(a, p, "NORMAL", A::Vec3, n);
    auto uv0 = Attribute<glm::vec2>(a, p, "TEXCOORD_0", A::Vec2, n);
    auto uv1 = Attribute<glm::vec2>(a, p, "TEXCOORD_1", A::Vec2, n);
    auto tangents = Attribute<glm::vec4>(a, p, "TANGENT", A::Vec4, n);
    if (normals.empty()) {
        tangents.clear();
    }
    std::vector<glm::vec4> colors;
    auto color = p.findAttribute("COLOR_0");
    if (color != p.attributes.end()) {
        if (a.accessors.at(color->accessorIndex).type == A::Vec3) {
            for (auto c : Attribute<glm::vec3>(a, p, "COLOR_0", A::Vec3, n)) {
                colors.emplace_back(c, 1.f);
            }
        } else {
            colors = Attribute<glm::vec4>(a, p, "COLOR_0", A::Vec4, n);
        }
    }
    std::vector<unsigned> ids;
    if (p.indicesAccessor) {
        auto &acc = a.accessors.at(*p.indicesAccessor);
        Require(acc.type == A::Scalar && !acc.normalized &&
                    (acc.componentType == C::UnsignedByte ||
                     acc.componentType == C::UnsignedShort ||
                     acc.componentType == C::UnsignedInt) &&
                    acc.count <= budget / 4,
                "Invalid indices");
        ids.resize(acc.count);
        fg::iterateAccessorWithIndex<unsigned>(a, acc, [&](unsigned value, size_t i) {
            Require(value < n, "Vertex index out of range");
            ids[i] = value;
        });
    } else {
        ids.resize(n);
        std::iota(ids.begin(), ids.end(), 0u);
    }
    Primitive g;
    g.material = mat;
    int uv = out.scene.materials[mat].normalUV;
    bool generate = uv >= 0 && tangents.empty();
    // Flat normals and MikkTSpace results belong to face corners.
    bool expand = generate || normals.empty() || !p.indicesAccessor;
    auto attr = [&](unsigned location, VertexFormat format, unsigned flag = 0) {
        g.attributes.push_back({location, 0, g.binding.stride, format});
        g.binding.stride += 8 + 4 * unsigned(format);
        g.variant |= flag;
    };
    attr(0, VertexFormat::Float3);
    attr(1, VertexFormat::Float3);
    if (!uv0.empty()) {
        attr(2, VertexFormat::Float2, assets::model_HAS_UV0);
    }
    if (generate || !tangents.empty()) {
        attr(3, VertexFormat::Float4, assets::model_HAS_TANGENT);
    }
    if (!colors.empty()) {
        attr(4, VertexFormat::Float4, assets::model_HAS_COLOR0);
    }
    if (!uv1.empty()) {
        attr(5, VertexFormat::Float2, assets::model_HAS_UV1);
    }
    Require(ids.size() % 3 == 0, "Incomplete triangle");
    size_t kept = 0;
    for (size_t i = 0; i < ids.size(); i += 3) {
        if ((i & 4095u) == 0) {
            Check(stop);
        }
        auto v = pos[ids[i]];
        auto cross = glm::cross(pos[ids[i + 1]] - v, pos[ids[i + 2]] - v);
        float len = glm::dot(cross, cross);
        if (!(len > 0) || !std::isfinite(len)) {
            continue;
        }
        g.sourceTriangles.push_back(unsigned(i / 3));
        for (size_t j = 0; j < 3; ++j) {
            unsigned idx = ids[i + j];
            ids[kept++] = idx;
            g.lo = glm::min(g.lo, pos[idx]);
            g.hi = glm::max(g.hi, pos[idx]);
        }
    }
    if (!kept) {
        return g;
    }
    if (kept == ids.size()) {
        std::vector<unsigned>().swap(g.sourceTriangles);
    }
    ids.resize(kept);
    g.vertexOffset = out.vertices.size();
    g.vertexCount = unsigned(expand ? kept : n);
    size_t vb = size_t(g.vertexCount) * g.binding.stride;
    g.indexType = n <= 65536 ? IndexType::UInt16 : IndexType::UInt32;
    size_t ib = expand ? 0 : (kept * (n <= 65536 ? 2 : 4) + 3) & ~size_t(3);
    Require(vb + ib + out.vertices.size() + out.indices.size() <= budget,
            "Geometry exceeds import budget");
    Corners corners;
    if (normals.empty() || generate) {
        for (size_t i = 0; i < kept; i += 3) {
            auto v = pos[ids[i]];
            auto normal = glm::normalize(glm::cross(pos[ids[i + 1]] - v, pos[ids[i + 2]] - v));
            for (size_t j = 0; j < 3; ++j) {
                auto idx = ids[i + j];
                corners.normals.push_back(normals.empty() ? normal : normals[idx]);
                if (generate) {
                    corners.positions.push_back(pos[idx]);
                    corners.uv.push_back((uv == 0 ? uv0 : uv1).at(idx));
                }
            }
        }
    }
    if (generate) {
        corners.Generate();
    }
    for (unsigned i = 0; i < g.vertexCount; ++i) {
        if ((i & 4095u) == 0) {
            Check(stop);
        }
        unsigned k = expand ? ids[i] : i;
        Append(out.vertices, pos[k]);
        Append(out.vertices, normals.empty() ? corners.normals[i] : normals[k]);
        if (!uv0.empty()) {
            Append(out.vertices, uv0[k]);
        }
        if (generate) {
            Append(out.vertices, corners.tangents[i]);
        } else if (!tangents.empty()) {
            Append(out.vertices, tangents[k]);
        }
        if (!colors.empty()) {
            Append(out.vertices, colors[k]);
        }
        if (!uv1.empty()) {
            Append(out.vertices, uv1[k]);
        }
    }
    if (!expand) {
        g.indexOffset = out.indices.size();
        g.indexCount = unsigned(kept);
        for (unsigned idx : ids) {
            if (n <= 65536) {
                Append(out.indices, uint16_t(idx));
            } else {
                Append(out.indices, idx);
            }
        }
        out.indices.resize(g.indexOffset + ib);
    }
    return g;
}
void Instances(Scene &scene, const fg::Asset &a) {
    struct Entry {
        size_t node;
        fg::math::fmat4x4 parent;
    };
    std::vector<Entry> todo;
    std::vector<bool> visited(a.nodes.size());
    if (a.scenes.empty()) {
        std::vector<bool> child(a.nodes.size());
        for (auto &n : a.nodes) {
            for (auto c : n.children) {
                child.at(c) = true;
            }
        }
        for (size_t i = 0; i < a.nodes.size(); ++i) {
            if (!child[i]) {
                todo.push_back({i, fg::math::fmat4x4()});
            }
        }
    } else {
        for (auto idx : a.scenes.at(a.defaultScene.value_or(0)).nodeIndices) {
            todo.push_back({idx, fg::math::fmat4x4()});
        }
    }
    while (!todo.empty()) {
        auto [index, parent] = todo.back();
        todo.pop_back();
        Require(!visited.at(index), "Duplicate or cyclic node");
        visited[index] = true;
        auto &node = a.nodes[index];
        auto world = fg::getTransformMatrix(node, parent);
        for (auto c : node.children) {
            todo.push_back({c, world});
        }
        if (!node.meshIndex) {
            continue;
        }
        glm::mat4 matrix(1);
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                matrix[i][j] = world[size_t(i)][size_t(j)];
            }
        }
        float det = glm::determinant(glm::mat3(matrix));
        Require(std::isfinite(det), "Invalid node transform");
        if (det == 0.f) {
            continue;
        }
        auto &mesh = scene.meshes.at(*node.meshIndex);
        if (mesh.empty()) {
            continue;
        }
        scene.instances.push_back({*node.meshIndex, index, matrix, det < 0});
        for (auto &g : mesh) {
            scene.stats.triangles += (g.indexCount ? g.indexCount : g.vertexCount) / 3;
            for (int i = 0; i < 8; ++i) {
                glm::vec3 v(i & 1 ? g.hi.x : g.lo.x, i & 2 ? g.hi.y : g.lo.y,
                            i & 4 ? g.hi.z : g.lo.z);
                glm::vec3 p = matrix * glm::vec4(v, 1);
                scene.lo = glm::min(scene.lo, p);
                scene.hi = glm::max(scene.hi, p);
            }
        }
    }
    auto radius = glm::length(scene.hi - scene.lo);
    Require(!scene.instances.empty() && radius > 0 && std::isfinite(radius),
            "No visible triangles in scene");
}
} // namespace
Prepared Parse(const fs::path &path, size_t budget, std::stop_token stop, LogCallback log) {
    PS_PROFILE_SCOPE("glTF import");
    Check(stop);
    Require(fs::is_regular_file(path) && fs::file_size(path) <= budget,
            "Invalid or oversized model");
    auto file = fg::GltfDataBuffer::FromPath(path);
    Check(file.error());
    fg::Parser parser;
    Prepared out;
    out.source = std::make_shared<Source>();
    auto &src = *out.source;
    src.root = fs::canonical(path).parent_path();
    auto parsed = parser.loadGltf(file.get(), src.root);
    Check(parsed.error());
    auto &a = src.asset;
    a = std::move(parsed.get());
    auto ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    bool external = ext == ".gltf";
    size_t remaining = budget;
    for (auto &b : a.buffers) {
        Require(b.byteLength <= remaining, "Model buffers exceed budget");
        remaining -= b.byteLength;
        if (auto *uri = std::get_if<fg::sources::URI>(&b.data)) {
            Require(external, "External GLB buffer");
            b.data = fg::sources::Vector{Read(src.root, *uri, b.byteLength), fg::MimeType::None};
        }
        Require(BytesOf(b.data).size() >= b.byteLength, "Short glTF buffer");
    }
    for (auto &image : a.images) {
        Require(external || !std::holds_alternative<fg::sources::URI>(image.data),
                "External GLB image");
    }
    Validate(a, budget);
    for (const auto &ext : a.extensionsUsed) {
        if (log) {
            log(LogLevel::Warning, LogSource::RHI,
                "Ignoring optional extension " + std::string(ext));
        }
    }
    auto &scene = out.scene;
    std::map<std::pair<size_t, unsigned>, size_t> materials;
    for (const auto &mesh : a.meshes) {
        auto &geometry = scene.meshes.emplace_back();
        size_t prim = 0;
        for (auto &p : mesh.primitives) {
            Check(stop);
            Require(p.targets.empty() && p.type == fg::PrimitiveType::Triangles,
                    "Only static triangle primitives supported");
            unsigned uv = (p.findAttribute("TEXCOORD_0") != p.attributes.end() ? 1u : 0u) |
                          (p.findAttribute("TEXCOORD_1") != p.attributes.end() ? 2u : 0u);
            auto [it, added] = materials.emplace(std::pair{p.materialIndex.value_or(SIZE_MAX), uv},
                                                 scene.materials.size());
            if (added) {
                if (p.materialIndex) {
                    scene.materials.push_back(
                        ReadMaterial(scene, a, a.materials.at(*p.materialIndex), uv, log));
                } else {
                    scene.materials.emplace_back();
                }
            }
            auto g = Geometry(out, p, it->second, budget, stop);
            g.sourcePrimitive = prim++;
            if (g.vertexCount) {
                geometry.push_back(std::move(g));
                ++scene.stats.primitives;
            }
        }
    }
    Instances(scene, a);
    scene.stats.instances = scene.instances.size();
    scene.stats.meshes = scene.meshes.size();
    scene.stats.materials = scene.materials.size();
    scene.stats.textures = scene.textures.size();
    return out;
}
void Pixels::Free::operator()(unsigned char *ptr) const noexcept { stbi_image_free(ptr); }
Pixels Reduce(Pixels pixels, bool srgb) {
    Pixels dst{std::max(1u, pixels.width / 2), std::max(1u, pixels.height / 2), {}};
    auto resize = srgb ? stbir_resize_uint8_srgb : stbir_resize_uint8_linear;
    // Both stb libraries use the default malloc/free pair.
    dst.data.reset(resize(pixels.data.get(), int(pixels.width), int(pixels.height), 0, nullptr,
                          int(dst.width), int(dst.height), 0, srgb ? STBIR_RGBA : STBIR_4CHANNEL));
    Require(bool(dst.data), "Texture resize failed");
    return dst;
}
Pixels Decode(const Source &source, Texture texture, size_t budget, unsigned maxDimension,
              std::stop_token stop) {
    PS_PROFILE_SCOPE("Decode texture");
    Check(stop);
    auto &a = source.asset;
    auto &data = a.images.at(texture.image).data;
    Bytes encoded;
    std::span<const std::byte> bytes;
    if (auto *uri = std::get_if<fg::sources::URI>(&data)) {
        encoded = Read(source.root, *uri, budget);
        bytes = encoded;
    } else if (auto *view = std::get_if<fg::sources::BufferView>(&data)) {
        auto s = fg::DefaultBufferDataAdapter{}(a, view->bufferViewIndex);
        bytes = {s.data(), s.size()};
    } else {
        bytes = BytesOf(data);
    }
    auto *ptr = reinterpret_cast<const stbi_uc *>(bytes.data());
    int w = 0, h = 0, channels = 0;
    Require(bytes.size() <= INT_MAX &&
                stbi_info_from_memory(ptr, int(bytes.size()), &w, &h, &channels) && w > 0 && h > 0,
            "Invalid PNG/JPEG");
    size_t size = size_t(w) * size_t(h) * 4;
    Require(size <= budget, "Full resolution decode exceeds CPU budget");
    Pixels result{unsigned(w), unsigned(h), {}};
    result.data.reset(stbi_load_from_memory(ptr, int(bytes.size()), &w, &h, &channels, 4));
    Require(result.data && result.width == unsigned(w) && result.height == unsigned(h),
            "Image decode failed");
    Check(stop);
    while (result.width > maxDimension || result.height > maxDimension) {
        result = Reduce(std::move(result), texture.srgb);
    }
    return result;
}
} // namespace pocketscene::rendering::model
