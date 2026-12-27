#include "kspch.h"
#include <cstring>
#include "ModelImporter.h"
#include <meshoptimizer.h>
#include <assimp/version.h>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Asset/Product/MeshProduct.h"
#include "Kans3D/Asset/Product/ModelProduct.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "ImportedModelData.h"
#include "TextureSource.h"
#include <assimp/material.h>
#include "Kans3D/Asset/Product/ContentDigest.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>

namespace Kans
{
    thread_local size_t ModelDiscoveryCount = 0;
    namespace
    {
        std::string ObjectKey(const char* type, const std::string& name)
        {
            // Length prefix prevents delimiter characters in names from aliasing.
            return std::string(type) + ":" + std::to_string(name.size()) + ":" + name;
        }

        using LayerRole = MaterialTextureSemantic;
        MaterialAlphaMode ClassifyCoverage(const std::vector<std::byte>& product)
        {
            auto  pixels = DecodeTextureProduct(product.data(), product.size());
            auto* image  = std::get_if<TextureData>(&pixels);
            if (image && IsBlockCompressed(image->Format))
            {
                pixels = DecodeTextureBlocks(*image, 1);
                image  = std::get_if<TextureData>(&pixels);
            }
            if (!image || image->Mips.empty())
                return MaterialAlphaMode::Opaque;
            const bool wide = image->Format == TexturePixelFormat::RGBA32Float;
            if (!wide && image->Format != TexturePixelFormat::RGBA8)
                return MaterialAlphaMode::Opaque;

            // Tolerate block quantization near either endpoint and up to
            // ten percent intermediate coverage along antialiased edges.
            const auto&  bytes       = image->Mips.front().Pixels;
            size_t       transparent = 0, intermediate = 0;
            const size_t channel = wide ? sizeof(float) : 1;
            for (size_t j = 3 * channel; j < bytes.size(); j += 4 * channel)
            {
                float alpha;
                if (wide)
                    std::memcpy(&alpha, bytes.data() + j, sizeof(alpha));
                else
                    alpha = unsigned(bytes[j]) / 255.f;
                transparent += alpha < 16.f / 255;
                intermediate += alpha >= 16.f / 255 && alpha < 240.f / 255;
            }
            if (!transparent && !intermediate)
                return MaterialAlphaMode::Opaque;
            return intermediate * 10 <= bytes.size() / (4 * channel) ? MaterialAlphaMode::Mask :
                                                                       MaterialAlphaMode::Blend;
        }

        bool PackedLayer(const ImportedTextureReference& texture)
        {
            return texture.Slot < 2 && (texture.Semantic == uint32_t(LayerRole::Clearcoat) ||
                                        texture.Semantic == uint32_t(LayerRole::Sheen));
        }

        // glTF allows separate images and either factor can have no image at all.
        std::variant<TextureData, AssetError> PackLayer(const std::array<std::filesystem::path, 2>& paths, bool sheen, const ImportedModelData& model)
        {
            TextureData images[2], packed;
            packed.Usage      = sheen ? TextureUsage::Color : TextureUsage::Data;
            packed.ColorSpace = sheen ? TextureColorSpace::SRGB : TextureColorSpace::Linear;
            for (size_t j = 0; j < paths.size(); ++j)
            {
                if (paths[j].empty())
                    continue;
                TextureImportSettings settings;
                settings.Usage        = TextureUsage::Data;
                settings.GenerateMips = false;
                settings.Compression  = TextureCompression::None;
                auto found = model.Images.find(paths[j].u8string());
                auto decoded = found == model.Images.end() ? ParseTextureSource(paths[j], settings) :
                    ParseTextureBytes("image." + found->second.Format, found->second.Bytes, settings);
                if (auto* error = std::get_if<AssetError>(&decoded))
                    return *error;
                images[j] = std::get<TextureData>(std::move(decoded));
                if (images[j].Format != TexturePixelFormat::RGBA8)
                    return AssetError {AssetErrorCode::InvalidData, "Expected RGBA8 glTF layer image"};
                packed.Width  = std::max(packed.Width, images[j].Width);
                packed.Height = std::max(packed.Height, images[j].Height);
            }
            auto& pixels = packed.Mips.emplace_back().Pixels;
            pixels.resize(size_t(packed.Width) * packed.Height * 4, std::byte {255});
            for (uint32_t y = 0; y < packed.Height; ++y)
                for (uint32_t x = 0; x < packed.Width; ++x)
                    for (unsigned c = 0; c <= (sheen ? 3u : 1u); ++c)
                    {
                        const auto& image = images[c == (sheen ? 3u : 1u)];
                        if (image.Mips.empty())
                            continue;
                        size_t u = size_t(x) * image.Width / packed.Width, v = size_t(y) * image.Height / packed.Height;
                        pixels[(size_t(y) * packed.Width + x) * 4 + c] =
                            image.Mips.front().Pixels[(v * image.Width + u) * 4 + c];
                    }
            // Alpha is independent roughness data. Filter it without weighting the colour channels.
            packed.AlphaMode = TextureAlphaMode::Opaque;
            return GenerateTextureMips(packed);
        }

        struct StagedProduct
        {
            ProductDescriptor      Descriptor;
            std::vector<std::byte> Bytes;
        };

        // KMSH encodes every imported stream and the section layout in a fixed order.
        // The material slot table is the only per-binding payload in that encoding.
        using MeshGeometryBytes = std::array<std::string_view, 2>;
        MeshGeometryBytes MeshGeometry(const std::vector<std::byte>& bytes, MeshProductMaterialRange materials)
        {
            const auto* data = reinterpret_cast<const char*>(bytes.data());
            return {std::string_view(data, materials.Begin),
                    std::string_view(data + materials.End, bytes.size() - materials.End)};
        }

        struct StagingCleanup
        {
            const std::vector<std::filesystem::path>& Paths;
            size_t                                    Attempted = 0;
            bool                                      Complete  = false;
            ~StagingCleanup()
            {
                if (Complete)
                    return;
                for (size_t i = 0; i < Attempted; ++i)
                {
                    std::error_code ignored;
                    std::filesystem::remove(Paths[i], ignored);
                }
            }
        };

        // Makes repeated keys unique without using array position where possible:
        // a repeated key first gets its discriminator (for meshes, the referencing
        // node path), then an occurrence number if it is still not unique.
        void MakeUnique(std::vector<std::string>& keys, const std::vector<std::string>& discriminators)
        {
            std::map<std::string, size_t> counts;
            for (const auto& key : keys)
                ++counts[key];
            for (size_t i = 0; i < keys.size(); ++i)
                if (counts[keys[i]] > 1 && !discriminators[i].empty())
                    keys[i] += ":" + std::to_string(discriminators[i].size()) + ":" + discriminators[i];
            std::map<std::string, size_t> seen;
            for (auto& key : keys)
                if (const size_t occurrence = seen[key]++; occurrence > 0)
                    key += "#" + std::to_string(occurrence);
        }

        void AddUnique(std::vector<AssetID>& values, AssetID id)
        {
            if (id.IsValid() && std::find(values.begin(), values.end(), id) == values.end())
                values.push_back(id);
        }
    } // namespace

    namespace
    {
        // Settings: "scale" (positive number, default 1) multiplies the model size.
        enum class SmoothNormalMode
        {
            Off,
            Weld,
            Source
        };
        struct MeshLodOptions
        {
            bool                                Enabled = true;
            uint32_t                            Count   = MeshLodLimit;
            std::array<float, MeshLodLimit - 1> ScreenSizes {};
        };

        void GenerateMeshLods(MeshData& mesh, const MeshLodOptions& options)
        {
            if (!options.Enabled || options.Count <= 1 || !mesh.MorphTargets.empty())
                return;

            struct SectionSource
            {
                const MeshVertexData*      Vertices;
                size_t                     VertexCount;
                uint32_t                   FirstVertex;
                std::vector<uint32_t>      Indices;
                std::vector<float>         Attributes;
                std::vector<unsigned char> Locks;
                float                      Scale;
            };
            std::vector<SectionSource> sections;
            sections.reserve(mesh.Sections.size());
            constexpr size_t attributeCount          = 5;
            constexpr float  weights[attributeCount] = {.25f, .25f, .25f, .5f, .5f};
            for (const auto& section : mesh.Sections)
            {
                const auto begin = mesh.Indices.begin() + section.FirstIndex;
                const auto end   = begin + section.IndexCount;
                if (begin == end)
                    return;
                const auto [first, last] = std::minmax_element(begin, end);
                const auto    count      = size_t(*last) - *first + 1;
                const auto*   vertices   = mesh.Vertices.data() + *first;
                SectionSource source {vertices,
                                      count,
                                      *first,
                                      {},
                                      {},
                                      {},
                                      meshopt_simplifyScale(vertices->Position.data(), count, sizeof(MeshVertexData))};
                source.Indices.reserve(section.IndexCount);
                for (auto it = begin; it != end; ++it)
                    source.Indices.push_back(*it - source.FirstVertex);
                source.Attributes.reserve(count * attributeCount);
                for (size_t i = 0; i < count; ++i)
                {
                    source.Attributes.insert(
                        source.Attributes.end(), vertices[i].Normal.begin(), vertices[i].Normal.end());
                    source.Attributes.insert(source.Attributes.end(), vertices[i].UV.begin(), vertices[i].UV.end());
                }
                std::vector<uint32_t> positions(count);
                meshopt_generatePositionRemap(
                    positions.data(), vertices->Position.data(), count, sizeof(MeshVertexData));
                source.Locks.resize(count);
                for (size_t i = 0; i < count; ++i)
                    if (positions[i] != i && (vertices[i].UV != vertices[positions[i]].UV ||
                                              vertices[i].Normal != vertices[positions[i]].Normal))
                        source.Locks[positions[i]] = meshopt_SimplifyVertex_Lock;
                for (size_t i = 0; i < count; ++i)
                    source.Locks[i] = source.Locks[positions[i]];
                sections.push_back(std::move(source));
            }

            constexpr float targetError = .035f;
            const float     diameter    = glm::length(mesh.LocalBounds.Max - mesh.LocalBounds.Min);
            for (uint32_t level = 1; level < options.Count; ++level)
            {
                MeshLod     lod;
                const auto* previous       = mesh.Lods.empty() ? nullptr : &mesh.Lods.back();
                bool        limited        = false;
                size_t      previousOffset = 0;
                for (size_t i = 0; i < sections.size(); ++i)
                {
                    const auto&           source = sections[i];
                    const auto            target = (std::max)(size_t(1), (source.Indices.size() / 3) >> level) * 3;
                    std::vector<uint32_t> simplified(source.Indices.size());
                    float                 error = 0;
                    auto                  count = meshopt_simplifyWithAttributes(simplified.data(),
                                                                                 source.Indices.data(),
                                                                                 source.Indices.size(),
                                                                                 source.Vertices->Position.data(),
                                                                                 source.VertexCount,
                                                                                 sizeof(MeshVertexData),
                                                                                 source.Attributes.data(),
                                                                                 attributeCount * sizeof(float),
                                                                                 weights,
                                                                                 attributeCount,
                                                                                 source.Locks.data(),
                                                                                 target,
                                                                                 targetError,
                                                                                 meshopt_SimplifyLockBorder,
                                                                                 &error);
                    const auto            previousCount = previous ? previous->SectionCounts[i] : source.Indices.size();
                    if (!count || count >= previousCount)
                    {
                        const auto& indices = previous ? previous->Indices : mesh.Indices;
                        const auto  offset  = previous ? previousOffset : mesh.Sections[i].FirstIndex;
                        lod.Indices.insert(
                            lod.Indices.end(), indices.begin() + offset, indices.begin() + offset + previousCount);
                        count = previousCount;
                    }
                    else
                    {
                        meshopt_optimizeVertexCache(simplified.data(), simplified.data(), count, source.VertexCount);
                        for (size_t j = 0; j < count; ++j)
                            lod.Indices.push_back(source.FirstVertex + simplified[j]);
                        lod.Error = (std::max)(lod.Error, diameter > 0 ? error * source.Scale / diameter : 0.f);
                        limited |= error >= .95f * targetError && count > target;
                    }
                    lod.SectionCounts.push_back(uint32_t(count));
                    previousOffset += previousCount;
                }
                const size_t previousCount = previous ? previous->Indices.size() : mesh.Indices.size();
                if (uint64_t(lod.Indices.size()) * 100 >= uint64_t(previousCount) * 85)
                    break;
                lod.Error                 = (std::max)(lod.Error, previous ? previous->Error : 0.f);
                const auto  baseThreshold = .8f / float(1u << level);
                const float ceiling       = previous ? previous->ScreenSize * .95f : 1.f;
                const auto  custom        = options.ScreenSizes[level - 1];
                lod.ScreenSize =
                    custom > 0 ? custom : (std::min)({ceiling, baseThreshold, .002f / (std::max)(lod.Error, .0001f)});
                mesh.Lods.push_back(std::move(lod));
                if (limited)
                    break;
            }
        }

        struct ModelSettings
        {
            uint32_t MeshletVertices = 64, MeshletTriangles = 124;
            AnimationNameMapping           Mapping;
            float                          Scale = 1;
            int                            ClothColorSet = -1, ClothColorChannel = 0;
            float                          ClothColorScale = 1;
            SmoothNormalMode               SmoothNormals = SmoothNormalMode::Off;
            std::optional<bool>            RecomputeMorphNormals;
            std::map<std::string, AssetID> Materials;
            bool Meshes = true, Animations = true, ImportMaterials = true, ImportSkeleton = true, MorphTargets = true;
            bool DeduplicateMeshes = true;
            bool  Lights = false, Cameras = false;
            bool  PackedOrm = false, PackedOcclusion = true, DirectXNormals = false;
            float Emission = 1;
            std::optional<MaterialAlphaMode>      Alpha;
            bool                                  DetectAlpha = false;
            std::map<std::string, MeshLodOptions> MeshLods;
            std::map<std::string, bool> MeshIncludes, ClipIncludes;
            bool                        IncludeMesh(const std::string& name) const
            {
                auto i = MeshIncludes.find(name);
                return Meshes && (i == MeshIncludes.end() || i->second);
            }
            bool IncludeClip(const std::string& name) const
            {
                auto i = ClipIncludes.find(name);
                return Animations && (i == ClipIncludes.end() || i->second);
            }
        };

        const char* UnsupportedImage(const std::filesystem::path& path)
        {
            auto extension = path.extension().u8string();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
                return char(std::tolower(c));
            });
            if (extension == ".ktx2" || extension == ".basis")
                return "KTX2/BasisU";
            return extension == ".webp" ? "WebP" : nullptr;
        }

        using TextureHints = std::map<std::string, std::string>;
        TextureHints TextureHint(const ImportedMaterialData&     material,
                                 const ImportedTextureReference& texture,
                                 const ModelSettings&            settings)
        {
            // Suggested import settings: non-color textures must not be decoded as
            // sRGB, and an opaque material's color texture uses its alpha as data,
            // not coverage. A texture referenced with different needs gets none.
            using S                                     = MaterialTextureSemantic;
            const auto                         semantic = static_cast<S>(texture.Semantic);
            std::map<std::string, std::string> hint;
            if (PackedLayer(texture))
            {
                if (semantic == S::Clearcoat || texture.Slot == 1)
                    hint = {{"usage", "data"}};
            }
            else if (semantic == S::Height || semantic == S::Displacement)
            {
                const bool separate =
                    std::any_of(material.Textures.begin(), material.Textures.end(), [](const auto& slot) {
                        return slot.UVChannel == 0 &&
                               (slot.Semantic == uint32_t(S::Normal) || slot.Semantic == uint32_t(S::NormalCamera));
                    });
                hint = {{"usage", separate ? "data" : "normal"}};
            }
            else if (semantic == S::Normal || semantic == S::NormalCamera || semantic == S::Clearcoat)
                hint = {{"usage", "normal"}};
            else if ((semantic == S::Specular && settings.PackedOrm) || semantic == S::MetallicRoughness ||
                     semantic == S::Metalness || semantic == S::DiffuseRoughness || semantic == S::AmbientOcclusion ||
                     semantic == S::Unknown || semantic == S::Lightmap)
                hint = {{"usage", "data"}};
            else if ((semantic == S::BaseColor || semantic == S::Diffuse) && material.Opaque)
                hint = {{"alpha_mode", "opaque"}};
            if (settings.DirectXNormals && hint.count("usage") && hint.at("usage") == "normal")
                hint["normal_flip_y"] = "true";
            return hint;
        }

        void ApplyExtraction(ImportedModelData& model, const ImportContext& context)
        {
            for (auto& material : model.Materials)
                for (auto& texture : material.Textures)
                {
                    auto found = context.Settings.find("texture.extract." + texture.Source);
                    if (found != context.Settings.end() && model.Images.count(texture.Source))
                        texture.Source = found->second;
                }
        }

        std::variant<ModelSettings, AssetError> ParseModelSettings(const std::map<std::string, std::string>& settings)
        {
            auto compression = ParseAnimationCompressionSettings(settings);
            if (auto* error = std::get_if<AssetError>(&compression))
                return *error;
            ModelSettings parsed;
            for (const auto& [key, value] : settings)
            {
                if (key.rfind("texture.extract.*", 0) == 0 && !value.empty() &&
                    std::filesystem::u8path(value).filename() == std::filesystem::u8path(value))
                    continue;
                if (key == "meshlet.vertices" || key == "meshlet.triangles")
                {
                    const bool vertices = key == "meshlet.vertices";
                    char* end = nullptr;
                    const long limit = std::strtol(value.c_str(), &end, 10);
                    if (end != value.data() + value.size() || limit < (vertices ? 3 : 1) || limit > (vertices ? 256 : 512))
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid meshlet limit: " + key};
                    (vertices ? parsed.MeshletVertices : parsed.MeshletTriangles) = uint32_t(limit);
                    continue;
                }
                if (key.compare(0, 9, "mesh.lod.") == 0)
                {
                    const auto separator = key.find('.', 9);
                    if (separator == std::string::npos)
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid mesh LOD setting: " + key};
                    auto&      lod   = parsed.MeshLods[key.substr(separator + 1)];
                    const auto field = key.substr(9, separator - 9);
                    char*      end   = nullptr;
                    if (field == "enabled" && (value == "true" || value == "false"))
                        lod.Enabled = value == "true";
                    else if (field == "count")
                    {
                        const long count = std::strtol(value.c_str(), &end, 10);
                        if (*end || count < 1 || count > MeshLodLimit)
                            return AssetError {AssetErrorCode::InvalidArgument, "Mesh LOD count must be 1 to 4"};
                        lod.Count = uint32_t(count);
                    }
                    else if (field == "screen1" || field == "screen2" || field == "screen3")
                    {
                        const float threshold = std::strtof(value.c_str(), &end);
                        if (value.empty() || *end || !std::isfinite(threshold) || threshold < 0.f || threshold > 1.f)
                            return AssetError {AssetErrorCode::InvalidArgument, "Mesh LOD screen size must be 0 to 1"};
                        lod.ScreenSizes[field.back() - '1'] = threshold;
                    }
                    else
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid mesh LOD setting: " + key};
                    continue;
                }
                if (key == "import_lights" || key == "import_cameras")
                {
                    if (value != "true" && value != "false")
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid boolean: " + key};
                    (key == "import_lights" ? parsed.Lights : parsed.Cameras) = value == "true";
                    continue;
                }
                if (key == "packed_texture" && (value == "none" || value == "orm" || value == "rm"))
                {
                    parsed.PackedOrm       = value != "none";
                    parsed.PackedOcclusion = value == "orm";
                    continue;
                }
                if (key == "normal_convention" && (value == "opengl" || value == "directx"))
                {
                    parsed.DirectXNormals = value == "directx";
                    continue;
                }
                if (key == "emission_intensity")
                {
                    char* end       = nullptr;
                    parsed.Emission = std::strtof(value.c_str(), &end);
                    if (value.empty() || *end || !std::isfinite(parsed.Emission) || parsed.Emission < 0)
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid emission intensity"};
                    continue;
                }
                if (key == "alpha_mode")
                {
                    if (value == "opaque")
                        parsed.Alpha = MaterialAlphaMode::Opaque;
                    else if (value == "masked")
                        parsed.Alpha = MaterialAlphaMode::Mask;
                    else if (value == "blend")
                        parsed.Alpha = MaterialAlphaMode::Blend;
                    else if (value == "detect" || value == "auto") // Legacy model metadata used "auto".
                        parsed.DetectAlpha = true;
                    else if (value != "from_material")
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid alpha mode"};
                    continue;
                }
                if (key == "mesh.deduplicate")
                {
                    if (value != "true" && value != "false")
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid mesh.deduplicate boolean"};
                    parsed.DeduplicateMeshes = value == "true";
                    continue;
                }
                if (key.compare(0, 8, "include.") == 0)
                {
                    if (value != "true" && value != "false")
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid model include boolean: " + key};
                    bool enabled = value == "true";
                    if (key == "include.meshes")
                        parsed.Meshes = enabled;
                    else if (key == "include.animations")
                        parsed.Animations = enabled;
                    else if (key == "include.materials")
                        parsed.ImportMaterials = enabled;
                    else if (key == "include.skeleton")
                        parsed.ImportSkeleton = enabled;
                    else if (key == "include.morph_targets")
                        parsed.MorphTargets = enabled;
                    else if (key.compare(0, 13, "include.mesh.") == 0 && key.size() > 13)
                        parsed.MeshIncludes[key.substr(13)] = enabled;
                    else if (key.compare(0, 13, "include.clip.") == 0 && key.size() > 13)
                        parsed.ClipIncludes[key.substr(13)] = enabled;
                    else
                        return AssetError {AssetErrorCode::InvalidArgument, "Unknown model include key: " + key};
                    continue;
                }
                if (key.compare(0, 9, "material.") == 0 && key.compare(9, 9, "material:") == 0)
                {
                    if (key.size() <= 18)
                        return AssetError {AssetErrorCode::InvalidArgument, "Empty material slot key"};
                    if (value.empty())
                        continue;
                    const auto id = AssetID::FromString(value);
                    if (!id.IsValid() || id.ToString() != value)
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid material remap AssetID: " + value};
                    parsed.Materials.emplace(key.substr(9), id);
                    continue;
                }
                if (key == "animation.compression" || key.compare(0, 22, "animation.compression.") == 0 ||
                    key == "animation.error.position" || key.compare(0, 25, "animation.error.position.") == 0 ||
                    key == "animation.error.shell" || key.compare(0, 22, "animation.error.shell.") == 0 ||
                    key == "animation.error.morph" || key.compare(0, 22, "animation.error.morph.") == 0)
                    continue;
                if (key == "animation.strip_prefix")
                {
                    parsed.Mapping.StripPrefix = value;
                    continue;
                }
                if (key.compare(0, 14, "animation.map.") == 0)
                {
                    if (key.size() == 14)
                        return AssetError {AssetErrorCode::InvalidArgument, "Empty animation mapping name"};
                    if (!value.empty())
                        parsed.Mapping.Names[key.substr(14)] = value;
                    continue;
                }
                if (key == "cloth.max_distance.color_set")
                {
                    char*      end = nullptr;
                    const auto n   = std::strtol(value.c_str(), &end, 10);
                    if (value.empty() || *end || n < -1 || n > 7)
                        return AssetError {AssetErrorCode::InvalidArgument,
                                           "Cloth colour set must be -1 (off) or 0..7"};
                    parsed.ClothColorSet = int(n);
                    continue;
                }
                if (key == "cloth.max_distance.channel")
                {
                    const auto channel = std::string("RGBA").find(value);
                    if (value.size() != 1 || channel == std::string::npos)
                        return AssetError {AssetErrorCode::InvalidArgument, "Cloth colour channel must be R/G/B/A"};
                    parsed.ClothColorChannel = int(channel);
                    continue;
                }
                if (key == "cloth.max_distance.scale")
                {
                    char*       end = nullptr;
                    const float n   = std::strtof(value.c_str(), &end);
                    if (value.empty() || *end || !std::isfinite(n) || n < 0)
                        return AssetError {AssetErrorCode::InvalidArgument, "Invalid cloth distance scale"};
                    parsed.ClothColorScale = n;
                    continue;
                }
                if (key == "mesh.smooth_normals")
                {
                    if (value != "true" && value != "false" && value != "weld" && value != "source")
                        return AssetError {AssetErrorCode::InvalidArgument,
                                           "mesh.smooth_normals must be false, weld, source, or true"};
                    parsed.SmoothNormals = value == "source" ? SmoothNormalMode::Source :
                                           value == "false"  ? SmoothNormalMode::Off :
                                                               SmoothNormalMode::Weld;
                    continue;
                }
                if (key == "morph.recompute_normals")
                {
                    if (value == "auto")
                        continue;
                    if (value != "true" && value != "false")
                        return AssetError {AssetErrorCode::InvalidArgument,
                                           "morph.recompute_normals must be auto, true or false"};
                    parsed.RecomputeMorphNormals = value == "true";
                    continue;
                }
                if (key != "scale")
                    return AssetError {AssetErrorCode::InvalidArgument, "Unknown model import setting: " + key};
                char* end = nullptr;
                parsed.Scale = std::strtof(value.c_str(), &end);
                if (value.empty() || *end || !std::isfinite(parsed.Scale) || parsed.Scale <= 0.0f)
                    return AssetError {AssetErrorCode::InvalidArgument, "Model scale must be a positive number"};
            }
            return parsed;
        }
    } // namespace

    std::string ModelImporter::GetEnvironmentFingerprint() const
    {
        // Mesh streams can vary between Assimp builds. Do not reuse products
        // built by a different revision or ABI in a shared derived cache.
        return GetEngineShaderDigest() + (TextureCompressionEnabled() ? "" : ";texture-compression=0") +
               ";assimp=" + std::to_string(aiGetVersionMajor()) + "." + std::to_string(aiGetVersionMinor()) + "." +
               std::to_string(aiGetVersionPatch()) + "." + std::to_string(aiGetVersionRevision()) + "." +
               std::to_string(aiGetCompileFlags());
    }

    std::variant<std::monostate, AssetError>
    ModelImporter::ValidateSettings(const std::map<std::string, std::string>& settings) const
    {
        auto parsed = ParseModelSettings(settings);
        if (auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        return std::monostate {};
    }

    std::variant<SourceInventory, AssetError> ModelImporter::Inspect(const ImportContext& context) const
    {
        if (!context.SourceFile.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Inspection requires an absolute source path"};
        auto settings = ParseModelSettings(context.Settings);
        if (auto* error = std::get_if<AssetError>(&settings))
            return *error;
        auto parsed = InspectModelCpu(context.SourceFile);
        if (auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        auto& model = std::get<ImportedModelData>(parsed);
        ApplyExtraction(model, context);
        SourceInventory inventory;
        inventory.Warnings = model.Warnings;
        std::vector<std::string> slots;
        for (const auto& m : model.Materials)
            slots.push_back(ObjectKey("material", m.Name));
        MakeUnique(slots, std::vector<std::string>(slots.size()));
        for (size_t i = 0; i < model.Materials.size(); ++i)
        {
            InspectedMaterialSlot slot {slots[i], model.Materials[i].Name, {}};
            const auto&           remaps = std::get<ModelSettings>(settings).Materials;
            if (auto found = remaps.find(slot.Key); found != remaps.end())
                slot.SuggestedMaterial = found->second;
            inventory.Materials.push_back(slot);
            for (const auto& t : model.Materials[i].Textures)
            {
                // Assimp may expose one image as both diffuse and base color.
                // Inventory lists each source reference once per material slot.
                if (std::any_of(inventory.Textures.begin(), inventory.Textures.end(), [&](const auto& texture) {
                        return texture.MaterialSlot == slot.Key && texture.Reference == t.Source;
                    }))
                    continue;
                InspectedTextureReference texture;
                texture.MaterialSlot = slot.Key;
                texture.Reference    = t.Source;
                texture.Embedded     = !t.Source.empty() && t.Source[0] == '*';
                auto hint            = TextureHint(model.Materials[i], t, std::get<ModelSettings>(settings));
                texture.Usage        = hint.count("usage") ? hint.at("usage") : "color";
                if (texture.Embedded && model.Images.count(t.Source))
                {
                    const auto& image = model.Images.at(t.Source);
                    texture.ByteSize  = image.Bytes.size();
                    texture.Format    = image.Format;
                    texture.Found     = texture.ByteSize != 0;
                }
                if (!texture.Embedded)
                {
                    auto path = ResolveModelTexture(context.SourceFile, t.Source);
                    if (auto* found = std::get_if<std::filesystem::path>(&path))
                    {
                        texture.ResolvedPath = *found;
                        texture.Found        = true;
                    }
                    else
                    {
                        std::string normalized = t.Source;
                        std::replace(normalized.begin(), normalized.end(), '\\', '/');
                        auto referenced      = std::filesystem::u8path(normalized);
                        texture.ResolvedPath = (context.SourceFile.parent_path() /
                                                (referenced.is_absolute() ? referenced.filename() : referenced))
                                                   .lexically_normal();
                    }
                }
                inventory.Textures.push_back(std::move(texture));
            }
        }
        std::vector<std::string> meshKeys, paths(model.Meshes.size()), nodePaths(model.Nodes.size());
        for (size_t i = 0; i < model.Nodes.size(); ++i)
        {
            const auto& node = model.Nodes[i];
            nodePaths[i]     = (node.Parent >= 0 ? nodePaths.at(node.Parent) : "") + "/" + node.Name;
            for (auto m : node.Meshes)
                if (paths.at(m).empty())
                    paths[m] = nodePaths[i];
        }
        for (const auto& mesh : model.Meshes)
            meshKeys.push_back(ObjectKey("mesh", mesh.Name) + ":" + slots.at(mesh.MaterialIndex));
        MakeUnique(meshKeys, paths);
        for (size_t i = 0; i < model.Meshes.size(); ++i)
        {
            const auto&   mesh = model.Meshes[i];
            InspectedMesh item;
            item.Name             = mesh.Name;
            item.ObjectKey        = meshKeys[i];
            item.VertexCount      = mesh.Vertices.size();
            item.TriangleCount    = mesh.Indices.size() / 3;
            item.Skinned          = !mesh.Skin.empty();
            item.MorphTargetCount = uint32_t(mesh.MorphTargets.size());
            item.MaterialSlots.push_back(slots.at(mesh.MaterialIndex));
            for (const auto& target : mesh.MorphTargets)
            {
                item.MorphTargets.push_back(target.Name);
                if (std::find(inventory.MorphTargets.begin(), inventory.MorphTargets.end(), target.Name) ==
                    inventory.MorphTargets.end())
                    inventory.MorphTargets.push_back(target.Name);
            }
            inventory.Meshes.push_back(std::move(item));
        }
        if (model.Skeleton)
        {
            InspectedSkeleton skeleton;
            skeleton.JointCount = uint32_t(model.Skeleton->Joints.size());
            for (const auto& joint : model.Skeleton->Joints)
                if (joint.Parent < 0)
                {
                    skeleton.RootName = joint.Name;
                    break;
                }
            inventory.Skeleton = std::move(skeleton);
        }
        std::vector<std::string> clipKeys;
        for (const auto& clip : model.Clips)
            clipKeys.push_back(ObjectKey("clip", clip.Name));
        MakeUnique(clipKeys, std::vector<std::string>(clipKeys.size()));
        for (size_t i = 0; i < model.Clips.size(); ++i)
        {
            const auto&   clip = model.Clips[i];
            InspectedClip item {clip.Name, clipKeys[i], clip.Duration, clip.FrameRate, 0};
            for (const auto& track : clip.Tracks)
                item.KeyCount += track.Translation.KeyCount() + track.Rotation.KeyCount() + track.Scale.KeyCount();
            for (const auto& track : clip.MorphTracks)
                item.KeyCount += track.Weight.KeyCount();
            inventory.Clips.push_back(std::move(item));
        }
        return inventory;
    }

    std::variant<ImportInputs, AssetError> ModelImporter::DiscoverInputs(const ImportContext& context) const
    {
        ++ModelDiscoveryCount;
        if (!context.SourceFile.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid model import context"};
        auto settings = ParseModelSettings(context.Settings);
        if (const auto* error = std::get_if<AssetError>(&settings))
            return *error;
        auto parsed = DiscoverModelCpuInputs(context.SourceFile);
        if (const auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        auto& model = std::get<ImportedModelData>(parsed);
        ApplyExtraction(model, context);
        ImportInputs inputs;
        inputs.Warnings = model.Warnings;
        std::vector<std::string> slots;
        for (const auto& material : model.Materials)
            slots.push_back(ObjectKey("material", material.Name));
        MakeUnique(slots, std::vector<std::string>(slots.size()));
        for (const auto& [slot, id] : std::get<ModelSettings>(settings).Materials)
        {
            if (std::find(slots.begin(), slots.end(), slot) == slots.end())
                inputs.Warnings.push_back("Unknown material remap slot: " + slot);
            else
                inputs.OptionalProducts.emplace(id, AssetType::Material);
        }
        std::set<std::filesystem::path> conflicted; // referenced with differing settings
        for (const auto& file : model.SourceFiles)
            if (file != context.SourceFile.lexically_normal())
                inputs.SourceFiles.push_back(file);
        if (std::get<ModelSettings>(settings).ImportMaterials)
            for (const auto& material : model.Materials)
                for (const auto& texture : material.Textures)
                {
                    if (!texture.Source.empty() && texture.Source[0] == '*')
                    {
                        if (!model.Images.count(texture.Source))
                            inputs.Warnings.push_back(material.Name + " missing embedded image " + texture.Source);
                        continue;
                    }
                    if (auto format = UnsupportedImage(std::filesystem::u8path(texture.Source)))
                    {
                        inputs.Warnings.push_back(material.Name + " " +
                                                  aiTextureTypeToString(static_cast<aiTextureType>(texture.Semantic)) +
                                                  " unsupported " + format + " " + texture.Source);
                        continue;
                    }
                    // A missing texture leaves the material slot empty instead of failing the model.
                    auto resolved = ResolveModelTexture(context.SourceFile, texture.Source);
                    if (const auto* error = std::get_if<AssetError>(&resolved))
                    {
                        inputs.Warnings.push_back(error->Message);
                        continue;
                    }
                    auto path = std::get<std::filesystem::path>(std::move(resolved));
                    if (PackedLayer(texture))
                    {
                        if (std::find(inputs.SourceFiles.begin(), inputs.SourceFiles.end(), path) ==
                            inputs.SourceFiles.end())
                            inputs.SourceFiles.push_back(path);
                        continue;
                    }
                    auto hint = TextureHint(material, texture, std::get<ModelSettings>(settings));
                    const bool first = std::find(inputs.ProductSources.begin(), inputs.ProductSources.end(), path) ==
                                       inputs.ProductSources.end();
                    if (first)
                    {
                        if (!hint.empty())
                            inputs.ProductSourceSettings[path] = hint;
                        else
                            conflicted.insert(path);
                    }
                    else if (!conflicted.count(path) && (hint.empty() || inputs.ProductSourceSettings[path] != hint))
                    {
                        inputs.ProductSourceSettings.erase(path);
                        conflicted.insert(path);
                    }
                    if (first)
                    {
                        inputs.OptionalProductSources.insert(path);
                        inputs.ProductSources.push_back(std::move(path));
                    }
                }
        return inputs;
    }

    std::variant<ImportResult, AssetError> ModelImporter::Import(const ImportContext& context) const
    {
        if (!context.SourceID.IsValid() || !context.SourceFile.is_absolute() || !context.StagingDirectory.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid model import context"};
        auto scale = ParseModelSettings(context.Settings);
        if (const auto* error = std::get_if<AssetError>(&scale))
            return *error;
        std::vector<std::filesystem::path> allowedFiles {context.SourceFile};
        for (const auto& input : context.SourceInputs)
            allowedFiles.push_back(input.first);
        auto parsed = ParseModelCpu(context.SourceFile,
                                    allowedFiles,
                                    std::get<ModelSettings>(scale).RecomputeMorphNormals,
                                    std::get<ModelSettings>(scale).SmoothNormals == SmoothNormalMode::Source);
        if (const auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        auto& source = std::get<ImportedModelData>(parsed);
        ApplyExtraction(source, context);
        if (std::get<ModelSettings>(scale).Scale != 1.0f)
            ScaleModel(source, std::get<ModelSettings>(scale).Scale);
        std::vector<std::string> materialKeys;
        std::vector<std::string> meshKeys;
        for (const auto& material : source.Materials)
            materialKeys.push_back(ObjectKey("material", material.Name));
        MakeUnique(materialKeys, std::vector<std::string>(materialKeys.size()));

        // Hierarchy path of the first node referencing each mesh.
        std::vector<std::string> nodePaths(source.Nodes.size()), meshPaths(source.Meshes.size());
        for (size_t i = 0; i < source.Nodes.size(); ++i)
        {
            const auto& node = source.Nodes[i];
            nodePaths[i] = (node.Parent >= 0 && static_cast<size_t>(node.Parent) < i ? nodePaths[node.Parent] : "") +
                           "/" + node.Name;
            for (uint32_t mesh : node.Meshes)
                if (mesh < meshPaths.size() && meshPaths[mesh].empty())
                    meshPaths[mesh] = nodePaths[i];
        }
        for (const auto& mesh : source.Meshes)
        {
            // Assimp can split one named source object by material. Preserve that
            // distinction without using a traversal index as persistent identity.
            meshKeys.push_back(ObjectKey("mesh", mesh.Name) + ":" + materialKeys.at(mesh.MaterialIndex));
        }
        MakeUnique(meshKeys, meshPaths);
        // An ordered node mesh tuple is a logical geometry object. Repeated tuples
        // are instances of the same object; different tuples retain independent
        // geometry even if they share individual aiMeshes. Never sort the tuple:
        // its order is the previous per-aiMesh submission order.
        std::vector<std::vector<uint32_t>> groups;
        std::vector<size_t>                nodeGroups(source.Nodes.size(), size_t(-1));
        std::vector<std::string>           groupPaths;
        std::vector<bool>                  used(source.Meshes.size(), false);
        for (size_t i = 0; i < source.Nodes.size(); ++i)
        {
            const auto& tuple = source.Nodes[i].Meshes;
            if (tuple.empty())
                continue;
            auto found    = std::find(groups.begin(), groups.end(), tuple);
            nodeGroups[i] = static_cast<size_t>(std::distance(groups.begin(), found));
            if (found == groups.end())
            {
                groups.push_back(tuple);
                groupPaths.push_back(nodePaths[i]);
            }
            for (auto mesh : tuple)
                used.at(mesh) = true;
        }
        // Keep an identity mapping even for source geometry without a node instance.
        for (uint32_t i = 0; i < source.Meshes.size(); ++i)
            if (!used[i])
            {
                groups.push_back({i});
                groupPaths.push_back("");
            }
        std::vector<std::string> groupKeys;
        for (const auto& group : groups)
            groupKeys.push_back(ObjectKey("mesh-object", source.Meshes.at(group.front()).Name));
        MakeUnique(groupKeys, groupPaths);
        std::vector<std::string> keys {"model:root"};
        keys.insert(keys.end(), materialKeys.begin(), materialKeys.end());
        for (size_t i = 0; i < source.Materials.size(); ++i)
        {
            std::set<uint32_t> roles;
            for (const auto& texture : source.Materials[i].Textures)
                if (PackedLayer(texture) && roles.insert(texture.Semantic).second)
                    keys.push_back("layer:" + std::to_string(texture.Semantic) + ":" + materialKeys[i]);
        }
        keys.insert(keys.end(), meshKeys.begin(), meshKeys.end());
        keys.insert(keys.end(), groupKeys.begin(), groupKeys.end());
        std::vector<std::string> clipKeys;
        for (const auto& clip : source.Clips)
            clipKeys.push_back(ObjectKey("clip", clip.Name));
        MakeUnique(clipKeys, std::vector<std::string>(clipKeys.size()));
        keys.insert(keys.end(), clipKeys.begin(), clipKeys.end());
        if (source.Skeleton)
            keys.push_back("skeleton:root");
        std::map<std::string, TextureHints> hints;
        std::map<std::string, std::string>  slotsByImage;
        if (std::get<ModelSettings>(scale).ImportMaterials)
            for (const auto& material : source.Materials)
                for (const auto& texture : material.Textures)
                {
                    if (!source.Images.count(texture.Source))
                        continue;
                    auto hint           = TextureHint(material, texture, std::get<ModelSettings>(scale));
                    auto [entry, first] = hints.emplace(texture.Source, hint);
                    if (!first && entry->second != hint)
                        entry->second.clear();
                    auto& slots = slotsByImage[texture.Source];
                    if (!slots.empty())
                        slots += ", ";
                    slots += material.Name + " ";
                    slots += texture.Semantic == uint32_t(LayerRole::MetallicRoughness) ?
                                 "MetallicRoughness" :
                                 aiTextureTypeToString(static_cast<aiTextureType>(texture.Semantic));
                }
        // Seed the manifest with content-derived IDs so a fresh cache gives the same
        // image IDs even when unrelated products have been added or removed.
        auto               previous = context.PreviousLocalIDs;
        std::set<uint64_t> reserved;
        for (const auto& entry : previous)
            reserved.insert(entry.second);
        for (const auto& [ref, hint] : hints)
        {
            const auto& key = source.Images.at(ref).Key;
            if (previous.count(key))
                continue;
            const auto  identity = context.SourceID.ToString() + ":" + key;
            const auto* begin    = reinterpret_cast<const std::byte*>(identity.data());
            auto        digest   = ComputeContentDigest({begin, begin + identity.size()});
            uint64_t    local    = std::stoull(digest.substr(0, 15), nullptr, 16);
            while (!local || reserved.count(local))
                ++local;
            reserved.insert(local);
            previous.emplace(key, local);
        }
        auto allocated = AllocateLocalIDs(previous, keys);
        if (const auto* error = std::get_if<AssetError>(&allocated))
            return *error;
        ImportResult result;
        result.LocalIDs = std::get<LocalIDMap>(std::move(allocated));
        result.Warnings = source.Warnings;
        std::vector<StagedProduct> staged;
        const auto idFor = [&](const std::string& key) { return AssetID(context.SourceID, result.LocalIDs.at(key)); };
        std::map<std::string, AssetID> embedded;
        for (const auto& [ref, hint] : hints)
        {
            const auto& image    = source.Images.at(ref);
            auto        config   = std::get<TextureImportSettings>(ParseTextureImportSettings(hint));
            int         channels = 0;
            auto        parsedImage =
                ParseTextureBytes("image." + image.Format, image.Bytes, config, &result.Warnings, &channels);
            auto bytes = BuildTextureBytes(std::move(parsedImage), config, channels);
            if (auto* error = std::get_if<AssetError>(&bytes))
            {
                auto format = image.Format == "ktx2" || image.Format == "basis" ? "KTX2/BasisU" :
                              image.Format == "webp" ? "WebP" :
                              image.Format == "dds"  ? "DDS" :
                                                       image.Format;
                result.Warnings.push_back(slotsByImage.at(ref) + " embedded " + format + " " + ref + ": " +
                                          error->Message);
                continue;
            }
            auto id = idFor(image.Key);
            embedded.emplace(ref, id);
            ProductDescriptor product {
                id.GetLocalID(), AssetType::Texture, std::to_string(id.GetLocalID()) + ".ktex", {}};
            staged.push_back({std::move(product), std::get<std::vector<std::byte>>(std::move(bytes))});
        }

        for (size_t i = 0; i < source.Materials.size(); ++i)
        {
            if (!std::get<ModelSettings>(scale).ImportMaterials)
                continue;
            auto&             input            = source.Materials[i];
            const auto&       materialSettings = std::get<ModelSettings>(scale);
            MaterialData      data {input.Name, input.BaseColor, input.Metallic, input.Roughness, {}};
            data.Render = input.Render;
            ProductDescriptor descriptor {result.LocalIDs.at(materialKeys[i]), AssetType::Material, {}, {}};
            descriptor.StagedFile = std::to_string(descriptor.LocalID) + ".kmaterial";
            AssetID coatNormal;
            std::map<uint32_t, std::array<std::filesystem::path, 2>> layers;
            for (const auto& texture : input.Textures)
            {
                AssetID textureID;
                if (source.Images.count(texture.Source))
                {
                    if (!embedded.count(texture.Source))
                        continue;
                    if (PackedLayer(texture))
                    {
                        if (!texture.UVChannel)
                            layers[texture.Semantic][texture.Slot] = texture.Source;
                        continue;
                    }
                    textureID = embedded.at(texture.Source);
                }
                else
                {
                    if (UnsupportedImage(std::filesystem::u8path(texture.Source)))
                        continue;
                    auto resolved = ResolveModelTexture(context.SourceFile, texture.Source);
                    if (std::holds_alternative<AssetError>(resolved))
                        continue; // Reported as a warning by DiscoverInputs.
                    const auto& path = std::get<std::filesystem::path>(resolved);
                    if (PackedLayer(texture))
                    {
                        if (texture.UVChannel == 0)
                            layers[texture.Semantic][texture.Slot] = path;
                        continue;
                    }
                    const auto found = context.ProductsBySource.find(path);
                    if (found == context.ProductsBySource.end())
                        return AssetError {AssetErrorCode::NotFound,
                                           "Unresolved model texture Product: " + path.u8string()};
                    if (!found->second.IsValid())
                        continue; // Optional texture build failure; the coordinator warned.
                    textureID = found->second;
                }
                if (materialSettings.PackedOrm && texture.Semantic == uint32_t(LayerRole::Specular))
                {
                    if (materialSettings.PackedOcclusion)
                        data.Textures.push_back(
                            {uint32_t(LayerRole::AmbientOcclusion), texture.UVChannel, textureID});
                    data.Textures.push_back({uint32_t(LayerRole::MetallicRoughness), texture.UVChannel, textureID});
                    data.Metallic = data.Roughness = 1;
                }
                else if (texture.Semantic == uint32_t(LayerRole::Clearcoat))
                    coatNormal = textureID;
                else
                    data.Textures.push_back({texture.Semantic, texture.UVChannel, textureID});
                AddUnique(descriptor.Dependencies, textureID);
            }
            for (const auto& [role, paths] : layers)
            {
                auto packed = PackLayer(paths, role == uint32_t(LayerRole::Sheen), source);
                if (auto* error = std::get_if<AssetError>(&packed))
                    return *error;
                auto bytes = EncodeTextureProduct(std::get<TextureData>(packed));
                if (auto* error = std::get_if<AssetError>(&bytes))
                    return *error;
                auto              key = "layer:" + std::to_string(role) + ":" + materialKeys[i];
                ProductDescriptor layer {result.LocalIDs.at(key), AssetType::Texture, {}, {}};
                layer.StagedFile = std::to_string(layer.LocalID) + ".ktexture";
                staged.push_back({std::move(layer), std::get<std::vector<std::byte>>(std::move(bytes))});
                data.Textures.push_back({role, 0, idFor(key)});
                AddUnique(descriptor.Dependencies, idFor(key));
            }
            if (materialSettings.Alpha)
                data.Render.AlphaMode = *materialSettings.Alpha;
            else if (materialSettings.DetectAlpha && input.Opaque &&
                     (context.SourceFile.extension() == ".fbx" || context.SourceFile.extension() == ".FBX"))
                for (const auto& binding : data.Textures)
                {
                    if (binding.Semantic != uint32_t(LayerRole::Diffuse) &&
                        binding.Semantic != uint32_t(LayerRole::BaseColor))
                        continue;
                    const auto found = context.ProductBytes.find(binding.Texture);
                    if (found == context.ProductBytes.end())
                    {
                        auto image = std::find_if(staged.begin(), staged.end(), [&](const auto& item) {
                            return item.Descriptor.LocalID == binding.Texture.GetLocalID() &&
                                   binding.Texture.GetSourceID() == context.SourceID;
                        });
                        if (image == staged.end())
                            continue;
                        data.Render.AlphaMode = ClassifyCoverage(image->Bytes);
                        break;
                    }
                    data.Render.AlphaMode = ClassifyCoverage(found->second);
                    break;
                }
            input.EmissionIntensity = materialSettings.Emission;
            auto standard = ResolveImportedStandard(data, input, coatNormal);
            if (auto* error = std::get_if<AssetError>(&standard))
                return *error;
            data         = std::get<MaterialData>(std::move(standard));
            auto encoded = EncodeMaterialProduct(data);
            if (const auto* error = std::get_if<AssetError>(&encoded))
                return *error;
            staged.push_back({std::move(descriptor), std::get<std::vector<std::byte>>(std::move(encoded))});
        }

        if (!std::get<ModelSettings>(scale).MorphTargets && source.Skeleton)
            source.Skeleton->ShapeKeys.clear();
        std::set<std::string> warnedRemaps;
        ModelData             model;
        if (source.Skeleton && std::get<ModelSettings>(scale).ImportSkeleton)
        {
            model.Skeleton = idFor("skeleton:root");
            // Node identities use the same disambiguation as the prefab, including duplicate names.
            std::vector<std::string> jointKeys;
            for (const auto& node : source.Nodes)
                jointKeys.push_back(ObjectKey("node", node.Name));
            MakeUnique(jointKeys, nodePaths);
            for (size_t i = 0; i < jointKeys.size(); ++i)
                source.Skeleton->Joints[i].NodeKey = jointKeys[i];
            auto encoded = EncodeSkeletonProduct(*source.Skeleton);
            if (auto* error = std::get_if<AssetError>(&encoded))
                return *error;
            staged.push_back({{model.Skeleton.GetLocalID(),
                               AssetType::Skeleton,
                               std::to_string(model.Skeleton.GetLocalID()) + ".kskeleton",
                               {}},
                              std::get<std::vector<std::byte>>(std::move(encoded))});
        }
        // The runtime names may be remapped; the compression metric still evaluates the
        // original import hierarchy and rest transforms, with those same names applied.
        auto compressionSkeleton = source.Skeleton;
        if (compressionSkeleton)
            for (auto& joint : compressionSkeleton->Joints)
            {
                joint.Name = std::get<ModelSettings>(scale).Mapping.Map(joint.Name);
                joint.Path = std::get<ModelSettings>(scale).Mapping.Map(joint.Path);
            }
        for (size_t i = 0; i < source.Clips.size(); ++i)
        {
            auto& clip = source.Clips[i];
            if (!std::get<ModelSettings>(scale).IncludeClip(clip.Name))
                continue;
            if (!std::get<ModelSettings>(scale).MorphTargets)
                clip.MorphTracks.clear();
            // Assimp may split FBX pivots into named translation/rotation nodes.
            // Keep unrelated animated props in the same take when cameras are off.
            if (!std::get<ModelSettings>(scale).Cameras && !source.Components.empty())
            {
                auto cameraTrack = [&](const JointAnimationTrack& track) {
                    const auto suffix = track.Joint.find("_$AssimpFbx$_");
                    const auto found = source.Components.find(track.Joint.substr(0, suffix));
                    return found != source.Components.end() && found->second.Type == ModelComponent::Kind::Camera;
                };
                clip.Tracks.erase(std::remove_if(clip.Tracks.begin(), clip.Tracks.end(), cameraTrack),
                                  clip.Tracks.end());
            }
            if (clip.Tracks.empty() && clip.MorphTracks.empty())
                continue;
            for (auto& track : clip.Tracks)
                track.Joint = std::get<ModelSettings>(scale).Mapping.Map(track.Joint);
            for (auto& track : clip.MorphTracks)
                track.ShapeKey = std::get<ModelSettings>(scale).Mapping.Map(track.ShapeKey);
            const auto id = idFor(clipKeys[i]);
            model.AnimationClips.push_back(id);
            auto compression = ParseAnimationCompressionSettings(context.Settings, clipKeys[i]);
            if (auto* error = std::get_if<AssetError>(&compression))
                return *error;
            const auto& options = std::get<AnimationCompressionSettings>(compression);
            auto encoded = options.Mode == AnimationCompressionMode::Off ?
                               EncodeAnimationClipProduct(clip) :
                           compressionSkeleton ?
                               EncodeAnimationClipProduct(clip, *compressionSkeleton, options) :
                               AnimationProductBytes(AssetError {AssetErrorCode::InvalidData,
                                                                 "Compressed clip requires its import skeleton"});
            if (auto* error = std::get_if<AssetError>(&encoded))
                return *error;
            staged.push_back(
                {{id.GetLocalID(), AssetType::AnimationClip, std::to_string(id.GetLocalID()) + ".kanim", {}},
                 std::get<std::vector<std::byte>>(std::move(encoded))});
        }
        std::set<size_t> includedGroups;
        const auto&      options = std::get<ModelSettings>(scale);
        struct MeshCandidate
        {
            size_t                        StagedIndex;
            MeshProductMaterialRange      MaterialRange;
            std::vector<MeshMaterialSlot> Slots;
        };
        std::vector<MeshCandidate> candidates;
        for (size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex)
        {
            if (std::none_of(groups[groupIndex].begin(), groups[groupIndex].end(), [&](auto i) {
                    return options.IncludeMesh(source.Meshes[i].Name);
                }))
                continue;
            includedGroups.insert(groupIndex);
            MeshData          data;
            const auto        meshID = idFor(groupKeys[groupIndex]);
            ProductDescriptor descriptor {meshID.GetLocalID(), AssetType::StaticMesh, {}, {}};
            descriptor.StagedFile = std::to_string(descriptor.LocalID) + ".kmesh";
            bool skinned          = false;
            size_t vertexCount = 0, indexCount = 0;
            for (auto index : groups[groupIndex])
            {
                const auto& part = source.Meshes[index];
                if (!options.IncludeMesh(part.Name))
                    continue;
                vertexCount += part.Vertices.size();
                indexCount += part.Indices.size();
            }
            if (vertexCount > UINT32_MAX || indexCount > UINT32_MAX)
                return AssetError {AssetErrorCode::InvalidData, "Merged model mesh exceeds index limits"};
            data.Vertices.reserve(vertexCount);
            data.Indices.reserve(indexCount);
            for (auto index : groups[groupIndex])
                skinned |= options.ImportSkeleton && options.IncludeMesh(source.Meshes[index].Name) &&
                           !source.Meshes[index].Skin.empty();
            if (skinned)
            {
                data.VertexFormat = MeshVertexFormat::Skinned;
                data.Skeleton     = model.Skeleton;
                data.JointBounds.resize(source.Skeleton->Joints.size());
                AddUnique(descriptor.Dependencies, model.Skeleton);
            }
            for (uint32_t inputIndex : groups[groupIndex])
            {
                const auto& input    = source.Meshes.at(inputIndex);
                if (!options.IncludeMesh(input.Name))
                    continue;
                const auto& slotKey  = materialKeys.at(input.MaterialIndex);
                const auto  material = options.ImportMaterials ? idFor(slotKey) : AssetID {};
                AssetID     bound    = material;
                const auto  remap    = std::get<ModelSettings>(scale).Materials.find(slotKey);
                if (remap != std::get<ModelSettings>(scale).Materials.end())
                {
                    const auto bytes = context.ProductBytes.find(remap->second);
                    if (bytes != context.ProductBytes.end())
                    {
                        if (std::holds_alternative<MaterialData>(
                                DecodeMaterialProduct(bytes->second.data(), bytes->second.size())))
                            bound = remap->second;
                        else if (warnedRemaps.insert(remap->first).second)
                            result.Warnings.push_back("Material remap for slot " + remap->first + " (" +
                                                      remap->second.ToString() +
                                                      ") is not a valid Material; using embedded material");
                    }
                }
                auto slot = std::find_if(data.MaterialSlots.begin(), data.MaterialSlots.end(), [&](const auto& item) {
                    return item.ObjectKey == slotKey;
                });
                const auto slotIndex = static_cast<uint32_t>(std::distance(data.MaterialSlots.begin(), slot));
                if (slot == data.MaterialSlots.end())
                    data.MaterialSlots.push_back(
                        {source.Materials.at(input.MaterialIndex).Name, slotKey, bound, material});
                const uint64_t baseVertex = data.Vertices.size(), firstIndex = data.Indices.size();
                if (baseVertex + input.Vertices.size() > UINT32_MAX || firstIndex + input.Indices.size() > UINT32_MAX)
                    return AssetError {AssetErrorCode::InvalidData, "Merged model mesh exceeds index limits"};
                const auto* vertices = &input.Vertices;
                if (skinned)
                {
                    if (data.Vertices.empty())
                        data.SkinBindTransform = input.BindToModel;
                    else if (data.SkinBindTransform != input.BindToModel)
                        return AssetError {AssetErrorCode::InvalidData,
                                           "Merged skin sections disagree about mesh bind space"};
                }
                Bounds bounds;
                for (const auto& vertex : *vertices)
                    bounds.Expand(glm::vec3(vertex.Position[0], vertex.Position[1], vertex.Position[2]));
                if (options.MorphTargets)
                    for (const auto& sourceTarget : input.MorphTargets)
                    {
                        auto found = std::find_if(data.MorphTargets.begin(),
                                                  data.MorphTargets.end(),
                                                  [&](const auto& t) { return t.Name == sourceTarget.Name; });
                        if (found == data.MorphTargets.end())
                        {
                            data.MorphTargets.push_back({sourceTarget.Name, sourceTarget.DefaultWeight, {}, {}});
                            found = data.MorphTargets.end() - 1;
                        }
                        for (auto d : sourceTarget.Deltas)
                        {
                            d.Vertex += uint32_t(baseVertex);
                            found->Deltas.push_back(d);
                        }
                        BuildMorphBounds(*found);
                    }
                if (options.ClothColorSet >= 0)
                {
                    if (size_t(options.ClothColorSet) >= input.ColorSets.size() ||
                        input.ColorSets[options.ClothColorSet].size() != vertices->size())
                        return AssetError {AssetErrorCode::InvalidData,
                                           "Cloth Max Distance colour set is missing on mesh " + input.Name};
                    for (const auto& color : input.ColorSets[options.ClothColorSet])
                    {
                        const float distance = color[options.ClothColorChannel] * options.ClothColorScale;
                        if (!std::isfinite(distance) || distance < 0)
                            return AssetError {AssetErrorCode::InvalidData, "Invalid imported cloth Max Distance"};
                        data.ImportedClothMaxDistance.push_back(distance);
                    }
                }
                data.Vertices.insert(data.Vertices.end(), vertices->begin(), vertices->end());
                if (std::get<ModelSettings>(scale).SmoothNormals == SmoothNormalMode::Source)
                    data.SmoothNormals.insert(
                        data.SmoothNormals.end(), input.SmoothNormals.begin(), input.SmoothNormals.end());
                if (skinned)
                {
                    if (input.Skin.empty())
                    {
                        if (input.Node < 0)
                            return AssetError {AssetErrorCode::InvalidData, "Rigid skin section has no source node"};
                        MeshSkinVertex rigid;
                        rigid.Joints[0]  = uint32_t(input.Node);
                        rigid.Weights[0] = 1;
                        data.Skin.insert(data.Skin.end(), vertices->size(), rigid);
                    }
                    else
                        data.Skin.insert(data.Skin.end(), input.Skin.begin(), input.Skin.end());
                    for (size_t v = 0; v < vertices->size(); ++v)
                    {
                        const auto& p    = (*vertices)[v].Position;
                        const auto& skin = data.Skin[baseVertex + v];
                        for (size_t k = 0; k < 4; ++k)
                            if (skin.Weights[k] > 0)
                                data.JointBounds[skin.Joints[k]].Expand(
                                    glm::vec3(input.BindToModel * glm::vec4(p[0], p[1], p[2], 1)));
                    }
                }
                for (uint32_t index : input.Indices)
                    data.Indices.push_back(static_cast<uint32_t>(baseVertex + index));
                model.SectionIdentities.push_back({meshKeys[inputIndex],
                                                   idFor(meshKeys[inputIndex]),
                                                   meshID,
                                                   static_cast<uint32_t>(data.Sections.size())});
                data.Sections.push_back({static_cast<uint32_t>(firstIndex),
                                         static_cast<uint32_t>(input.Indices.size()),
                                         slotIndex,
                                         bounds});
                data.LocalBounds.Expand(bounds);
                AddUnique(descriptor.Dependencies, bound);
                AddUnique(descriptor.Dependencies, material);
            }
            data.Material         = data.MaterialSlots.front().DefaultMaterial;
            data.AuthoredMaterial = data.MaterialSlots.front().AuthoredMaterial;
            if (std::get<ModelSettings>(scale).SmoothNormals == SmoothNormalMode::Weld ||
                (std::get<ModelSettings>(scale).SmoothNormals == SmoothNormalMode::Source &&
                 data.SmoothNormals.size() != data.Vertices.size()))
                GenerateSmoothNormals(data);
            const auto lodOptions = options.MeshLods.find(source.Meshes.at(groups[groupIndex].front()).Name);
            GenerateMeshLods(data, lodOptions == options.MeshLods.end() ? MeshLodOptions {} : lodOptions->second);
            data.UvDensity = ComputeMeshUvDensity(data);
            data.Meshlets = BuildMeshlets(data, options.MeshletVertices, options.MeshletTriangles);
            MeshProductMaterialRange materialRange;
            auto                     encoded = EncodeMeshProduct(data, &materialRange);
            if (const auto* error = std::get_if<AssetError>(&encoded))
                return *error;
            // Skins can depend on their source node and skeleton binding even when streams match.
            if (options.DeduplicateMeshes && !skinned)
                candidates.push_back({staged.size(), materialRange, std::move(data.MaterialSlots)});
            staged.push_back({std::move(descriptor), std::get<std::vector<std::byte>>(std::move(encoded))});
        }

        // Existing LocalIDs survive reordering or adding nodes. The lowest one owns the geometry.
        std::sort(candidates.begin(), candidates.end(), [&](const auto& a, const auto& b) {
            return staged[a.StagedIndex].Descriptor.LocalID < staged[b.StagedIndex].Descriptor.LocalID;
        });
        std::unordered_map<size_t, std::vector<std::pair<MeshGeometryBytes, AssetID>>> geometryBuckets;
        for (const auto& candidate : candidates)
        {
            auto&                             product  = staged[candidate.StagedIndex];
            const auto                        geometry = MeshGeometry(product.Bytes, candidate.MaterialRange);
            const std::hash<std::string_view> hash;
            auto&                             bucket = geometryBuckets[hash(geometry[0]) ^ (hash(geometry[1]) << 1)];
            const auto                        matching =
                std::find_if(bucket.begin(), bucket.end(), [&](const auto& entry) { return entry.first == geometry; });
            auto& descriptor = product.Descriptor;
            if (matching == bucket.end())
                bucket.emplace_back(geometry, AssetID(context.SourceID, descriptor.LocalID));
            else
            {
                descriptor.StagedFile = std::to_string(descriptor.LocalID) + ".kmeshref";
                descriptor.Dependencies.insert(descriptor.Dependencies.begin(), matching->second);
                product.Bytes = EncodeMeshProductAlias(matching->second, candidate.Slots);
            }
        }

        ProductDescriptor descriptor {result.LocalIDs.at("model:root"), AssetType::Model, {}, {}};
        descriptor.StagedFile = std::to_string(descriptor.LocalID) + ".kmodel";
        if (model.Skeleton.IsValid())
            AddUnique(descriptor.Dependencies, model.Skeleton);
        for (auto clip : model.AnimationClips)
            AddUnique(descriptor.Dependencies, clip);
        for (auto index : includedGroups)
            AddUnique(descriptor.Dependencies, idFor(groupKeys[index]));
        std::vector<std::string> nodeKeys;
        for (const auto& node : source.Nodes)
            nodeKeys.push_back(ObjectKey("node", node.Name));
        MakeUnique(nodeKeys, nodePaths);
        for (size_t i = 0; i < source.Nodes.size(); ++i)
        {
            const auto&   input = source.Nodes[i];
            ModelNodeData node {input.Name, input.Parent, input.LocalTransform, {}, nodeKeys[i]};
            if (includedGroups.count(nodeGroups[i]))
            {
                const auto id = idFor(groupKeys.at(nodeGroups[i]));
                node.Meshes.push_back(id);
                AddUnique(descriptor.Dependencies, id);
            }
            model.Nodes.push_back(std::move(node));
        }
        if (options.Lights || options.Cameras)
        {
            model.Entities   = BuildPrefabEntities(model);
            const auto count = model.Entities.size();
            for (size_t index = 0; index < count; ++index)
            {
                const auto& parent = model.Entities[index];
                auto        found  = source.Components.find(parent.Name);
                if (found == source.Components.end())
                    continue;
                auto       component = found->second;
                const bool camera    = component.Type == ModelComponent::Kind::Camera;
                if (camera ? !options.Cameras : !options.Lights)
                    continue;
                PrefabNodeData child;
                child.Name   = parent.Name + (camera ? " Camera" : " Light");
                child.Key    = parent.Key + (camera ? "/camera" : "/light");
                child.Parent = int64_t(index);
                component.NearClip *= options.Scale;
                component.FarClip *= options.Scale;
                child.Component = component;
                // FBX cameras face +X and spots face -Y. Engine cameras and spots face -Z.
                child.LocalTransform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                if (camera)
                    child.LocalTransform = {0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1};
                if (component.Type == ModelComponent::Kind::Spot)
                    child.LocalTransform = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1};
                model.Entities.push_back(std::move(child));
            }
        }
        auto encoded = EncodeModelProduct(model);
        if (const auto* error = std::get_if<AssetError>(&encoded))
            return *error;
        staged.push_back({std::move(descriptor), std::get<std::vector<std::byte>>(std::move(encoded))});

        // All parsing, identity resolution and encoding finish before any writes.
        // The coordinator owns this exclusive directory; never overwrite an
        // existing set or write to the source tree through a staging symlink.
        std::error_code error;
        const auto      status = std::filesystem::symlink_status(context.StagingDirectory, error);
        if (error || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
            !std::filesystem::is_empty(context.StagingDirectory, error) || error)
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Model staging directory must be an empty exclusive directory"};
        std::vector<std::filesystem::path> paths;
        paths.reserve(staged.size());
        result.Products.reserve(staged.size());
        for (const auto& product : staged)
        {
            paths.push_back(context.StagingDirectory / product.Descriptor.StagedFile);
            result.Products.push_back(product.Descriptor);
        }
        StagingCleanup cleanup {paths};
        for (size_t i = 0; i < staged.size(); ++i)
        {
            const auto& product = staged[i];
            const auto& path    = paths[i];
            ++cleanup.Attempted;
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            if (!output)
                return AssetError {AssetErrorCode::IoError, "Cannot open staged model Product: " + path.u8string()};
            output.write(reinterpret_cast<const char*>(product.Bytes.data()),
                         static_cast<std::streamsize>(product.Bytes.size()));
            output.flush();
            output.close();
            if (!output)
                return AssetError {AssetErrorCode::IoError, "Cannot write staged model Product: " + path.u8string()};
        }
        cleanup.Complete = true;
        return result;
    }
} // namespace Kans
