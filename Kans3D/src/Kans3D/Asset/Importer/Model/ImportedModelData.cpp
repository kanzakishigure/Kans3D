#include "kspch.h"
#include "ImportedModelData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "FbxSkinWeights.h"
#include "EmbeddedImage.h"
#include "../../../../../vendor/json/single_include/nlohmann/json.hpp"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../../../vendor/GLFW/deps/stb_image_write.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <set>
#include <string_view>
#include <assimp/cfileio.h>
#include <assimp/cimport.h>
#include <assimp/config.h>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <yaml-cpp/yaml.h>

namespace Kans
{
    bool EncodeEmbeddedPng(EmbeddedImage& image, unsigned width, unsigned height, const void* rgba)
    {
        auto append = [](void* out, void* data, int length) {
            auto& bytes = *static_cast<std::vector<std::byte>*>(out);
            auto* start = static_cast<std::byte*>(data);
            bytes.insert(bytes.end(), start, start + length);
        };
        std::vector<std::byte> png;
        if (!stbi_write_png_to_func(append, &png, width, height, 4, rgba, width * 4))
            return false;
        image.Bytes = std::move(png);
        image.Format = "png";
        return true;
    }

    EmbeddedImage CopyEmbeddedImage(const aiTexture& image, const std::string& reference)
    {
        EmbeddedImage result;
        result.Key = "embedded:" + reference.substr(1) + ":invalid";
        if (!image.pcData || !image.mWidth)
            return result;
        if (image.mHeight)
        {
            if (image.mWidth > 16384 || image.mHeight > 16384 || uint64_t(image.mWidth) * image.mHeight > 67108864)
                return result;
            std::vector<unsigned char> rgba;
            rgba.reserve(size_t(image.mWidth) * image.mHeight * 4);
            for (size_t i = 0; i < image.mWidth * image.mHeight; ++i)
            {
                const auto& pixel = image.pcData[i];
                rgba.insert(rgba.end(), {pixel.r, pixel.g, pixel.b, pixel.a});
            }
            if (!EncodeEmbeddedPng(result, image.mWidth, image.mHeight, rgba.data()))
                return result;
        }
        else
        {
            if (image.mWidth > 256 * 1024 * 1024)
                return result;
            const auto* bytes = reinterpret_cast<const std::byte*>(image.pcData);
            result.Bytes.assign(bytes, bytes + image.mWidth);
            auto starts = [&](std::string_view magic) {
                return image.mWidth >= magic.size() && !memcmp(bytes, magic.data(), magic.size());
            };
            result.Format = std::string(image.achFormatHint, strnlen(image.achFormatHint, sizeof image.achFormatHint));
            if (starts("\x89PNG"))
                result.Format = "png";
            else if (starts("\xff\xd8"))
                result.Format = "jpg";
            else if (starts("DDS "))
                result.Format = "dds";
            else if (starts("\xabKTX 20"))
                result.Format = "ktx2";
            else if (starts("sB"))
                result.Format = "basis";
            else if (starts("RIFF"))
                result.Format = "webp";
            else if (starts("BM"))
                result.Format = "bmp";
            else if (starts("#?RADIANCE"))
                result.Format = "hdr";
            if (result.Format.empty() ||
                result.Format.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos)
                result.Format = "bin";
        }
        result.Key = "embedded:" + reference.substr(1) + ":" + ComputeContentDigest(result.Bytes);
        return result;
    }

    namespace
    {
        // Assimp prioritizes BasisU/WebP over a core fallback and ignores MSFT_texture_dds.
        // Present the selected image as a core source through the existing closed IO adapter.
        std::vector<char> PrepareGltf(std::string&                        json,
                                      std::istream&                       input,
                                      bool                                binary,
                                      std::vector<std::string>&           warnings,
                                      std::map<std::string, std::string>& originalNames)
        {
            auto doc = nlohmann::json::parse(json);
            // Assimp resolves the file's joint and animation indices before exposing
            // name-only bone and channel references. Make those names unique first.
            bool changed = false;
            if (doc.contains("nodes") && (doc.contains("skins") || doc.contains("animations")))
            {
                auto&                    nodes = doc.at("nodes");
                std::set<std::string>    reserved, referenced;
                std::vector<std::string> names;
                for (const auto& node : nodes)
                {
                    auto name = node.value("name", std::string());
                    if (name.empty())
                        name = "nodes[" + std::to_string(names.size()) + "]";
                    names.push_back(std::move(name));
                    reserved.insert(names.back());
                }
                std::vector<bool> joint(nodes.size());
                if (doc.contains("skins"))
                    for (const auto& skin : doc.at("skins"))
                        for (const auto& index : skin.at("joints"))
                        {
                            const auto i = index.get<size_t>();
                            joint.at(i)  = true;
                            referenced.insert(names[i]);
                        }
                if (doc.contains("animations"))
                    for (const auto& animation : doc.at("animations"))
                        for (const auto& channel : animation.at("channels"))
                            if (const auto& target = channel.at("target"); target.contains("node"))
                                referenced.insert(names.at(target.at("node").get<size_t>()));
                std::map<std::string, size_t> occurrences;
                for (bool jointsFirst : {true, false})
                    for (size_t i = 0; i < nodes.size(); ++i)
                    {
                        if (joint[i] != jointsFirst || !referenced.count(names[i]))
                            continue;
                        const auto& name  = names[i];
                        const auto  entry = occurrences.emplace(name, 1);
                        if (entry.second)
                            continue;
                        std::string unique;
                        do
                            unique = name + "_" + std::to_string(entry.first->second++);
                        while (!reserved.insert(unique).second);
                        nodes[i]["name"] = unique;
                        // Both the first occurrence and its aliases need path-based tracks.
                        originalNames.emplace(name, name);
                        originalNames.emplace(unique, name);
                        changed          = true;
                        warnings.push_back("Duplicate glTF node name '" + name + "' at index " + std::to_string(i) +
                                           " uses temporary binding '" + unique + "'");
                    }
            }
            if (changed)
                json = doc.dump();
            auto textures = doc.find("textures");
            if (textures != doc.end())
            {
                for (auto& texture : *textures)
                {
                    if (!texture.contains("extensions"))
                        continue;
                    auto& extensions = texture.at("extensions");
                    for (auto name : {"MSFT_texture_dds", "KHR_texture_basisu", "EXT_texture_webp"})
                        if (extensions.contains(name))
                        {
                            if (!texture.contains("source"))
                                texture["source"] = extensions.at(name).at("source");
                            extensions.erase(name);
                            changed = true;
                        }
                }
            }
            if (!changed)
                return {};
            auto text = doc.dump();
            if (!binary)
                return {text.begin(), text.end()};
            while (text.size() % 4)
                text += ' ';
            std::vector<char> bytes(20);
            bytes.insert(bytes.end(), text.begin(), text.end());
            bytes.insert(bytes.end(), std::istreambuf_iterator<char>(input), {});
            uint32_t header[] = {0x46546c67, 2, uint32_t(bytes.size()), uint32_t(text.size()), 0x4e4f534a};
            memcpy(bytes.data(), header, sizeof header);
            return bytes;
        }

        // Assimp 6 numbering for aiTextureType_GLTF_METALLIC_ROUGHNESS; absent before Assimp 6.
        constexpr uint32_t AssimpGltfMetallicRoughness = 27;

        // Maps an Assimp texture type to the engine semantic, or 0 to ignore it.
        uint32_t EngineTextureSemantic(uint32_t assimpType)
        {
            if (assimpType >= 1 && assimpType <= static_cast<uint32_t>(MaterialTextureSemantic::Transmission))
                return assimpType;
            if (assimpType == AssimpGltfMetallicRoughness)
                return static_cast<uint32_t>(MaterialTextureSemantic::MetallicRoughness);
            return 0;
        }

        struct ModelFile
        {
            aiFile        Handle {};
            std::ifstream Input;
            const std::vector<char>* Memory   = nullptr;
            size_t        Size     = 0;
            size_t        Position = 0;
        };

        struct ModelIO
        {
            std::vector<std::filesystem::path>        Files;
            std::vector<std::filesystem::path>        MissingMaterials;
            const std::vector<std::filesystem::path>* AllowedFiles = nullptr;
            std::vector<std::filesystem::path>        DeniedFiles;
            bool                                      Failed = false;
            std::filesystem::path                     PreparedPath;
            std::vector<char>                         Prepared;
        };

        ModelFile& File(aiFile* handle) { return *reinterpret_cast<ModelFile*>(handle->UserData); }

        size_t ReadModelFile(aiFile* handle, char* buffer, size_t size, size_t count)
        {
            auto& file = File(handle);
            if (!size || !count || count > size_t(std::numeric_limits<std::streamsize>::max()) / size)
                return 0;
            if (file.Position >= file.Size)
                return 0;
            const auto bytes = std::min(size * count, file.Size - file.Position);
            if (file.Memory)
            {
                std::memcpy(buffer, file.Memory->data() + file.Position, bytes);
                file.Position += bytes;
                return bytes / size;
            }
            file.Input.read(buffer, static_cast<std::streamsize>(bytes));
            const auto read = static_cast<size_t>(file.Input.gcount());
            file.Position += read;
            return read / size;
        }

        aiReturn SeekModelFile(aiFile* handle, size_t offset, aiOrigin origin)
        {
            auto&  file = File(handle);
            size_t next = offset;
            if (origin == aiOrigin_CUR || origin == aiOrigin_END)
            {
                const size_t base = origin == aiOrigin_CUR ? file.Position : file.Size;
                const size_t sign = size_t(1) << (sizeof(size_t) * 8 - 1);
                if (offset & sign)
                {
                    const auto distance = std::numeric_limits<size_t>::max() - offset + 1;
                    if (distance > base)
                        return aiReturn_FAILURE;
                    next = base - distance;
                }
                else
                {
                    if (offset > file.Size - base)
                        return aiReturn_FAILURE;
                    next = base + offset;
                }
            }
            else if (origin != aiOrigin_SET)
                return aiReturn_FAILURE;
            if (next > file.Size || next > size_t(std::numeric_limits<std::streamoff>::max()))
                return aiReturn_FAILURE;
            if (file.Memory)
            {
                file.Position = next;
                return aiReturn_SUCCESS;
            }
            file.Input.clear();
            file.Input.seekg(static_cast<std::streamoff>(next));
            if (!file.Input)
                return aiReturn_FAILURE;
            file.Position = next;
            return aiReturn_SUCCESS;
        }

        aiFile* OpenModelFile(aiFileIO* io, const char* path, const char* mode)
        {
            auto& context = *reinterpret_cast<ModelIO*>(io->UserData);
            try
            {
                if (!path || !mode || mode[0] != 'r' || std::strchr(mode, '+'))
                    return nullptr;
                const auto normalized = std::filesystem::absolute(std::filesystem::u8path(path)).lexically_normal();
                if (context.AllowedFiles &&
                    std::find(context.AllowedFiles->begin(), context.AllowedFiles->end(), normalized) ==
                        context.AllowedFiles->end())
                {
                    if (normalized.native().size() > 64 * 1024 || context.DeniedFiles.size() >= 1024)
                    {
                        context.Failed = true;
                        return nullptr;
                    }
                    if (std::find(context.DeniedFiles.begin(), context.DeniedFiles.end(), normalized) ==
                        context.DeniedFiles.end())
                        context.DeniedFiles.push_back(normalized);
                    return nullptr;
                }
                auto file = std::make_unique<ModelFile>();
                file->Input.open(normalized, std::ios::binary | std::ios::ate);
                if (!file->Input)
                {
                    auto extension = normalized.extension().u8string();
                    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    if (extension == ".mtl")
                        context.MissingMaterials.push_back(normalized);
                    return nullptr;
                }
                const auto length = file->Input.tellg();
                if (length < 0 || uint64_t(length) > std::numeric_limits<size_t>::max())
                    return nullptr;
                file->Size = static_cast<size_t>(length);
                file->Input.seekg(0);
                if (!file->Input)
                    return nullptr;
                if (normalized == context.PreparedPath && !context.Prepared.empty())
                {
                    file->Memory = &context.Prepared;
                    file->Size   = context.Prepared.size();
                }
                file->Handle.ReadProc     = ReadModelFile;
                file->Handle.WriteProc    = [](aiFile*, const char*, size_t, size_t) -> size_t { return 0; };
                file->Handle.TellProc     = [](aiFile* f) { return File(f).Position; };
                file->Handle.FileSizeProc = [](aiFile* f) { return File(f).Size; };
                file->Handle.SeekProc     = SeekModelFile;
                file->Handle.FlushProc    = [](aiFile*) {};
                file->Handle.UserData     = reinterpret_cast<char*>(file.get());
                if (std::find(context.Files.begin(), context.Files.end(), normalized) == context.Files.end())
                    context.Files.push_back(normalized);
                auto* handle = &file->Handle;
                file.release();
                return handle;
            }
            catch (const std::exception&)
            {
                // Never unwind a C++ exception through a third-party C callback.
                context.Failed = true;
                return nullptr;
            }
        }
        // The Windows Assimp build only imports JOINTS_0/WEIGHTS_0. For meshes with
        // additional sets, consume the original accessors before selecting the strongest four.
        class GltfSkinBuffers
        {
        public:
            GltfSkinBuffers(const std::filesystem::path&              path,
                            const YAML::Node&                         document,
                            std::streamoff                            binary,
                            const std::vector<std::filesystem::path>& inputs) :
                Path(path), Document(document), Binary(binary), Inputs(inputs)
            {}

            std::vector<uint32_t> Accessor(size_t      index,
                                           const char* type,
                                           size_t      components,
                                           size_t      count,
                                           uint32_t&   componentType,
                                           bool&       normalized)
            {
                const auto accessor = Document["accessors"][index];
                if (accessor["type"].as<std::string>() != type || accessor["count"].as<size_t>() != count ||
                    count > ByteBudget / sizeof(uint32_t) / components)
                    throw std::runtime_error("Invalid glTF skin accessor dimensions");
                componentType                        = accessor["componentType"].as<uint32_t>();
                normalized                           = accessor["normalized"].as<bool>(false);
                const size_t          componentBytes = ComponentBytes(componentType);
                const auto            element        = componentBytes * components;
                std::vector<uint32_t> values(count * components);
                const auto            read = [&](const View& view, size_t offset, size_t vertex) {
                    for (size_t i = 0; i < components; ++i)
                        values[vertex * components + i] =
                            Unsigned(view.Data + offset + i * componentBytes, componentBytes);
                };
                if (accessor["bufferView"])
                {
                    const auto view = ReadView(accessor, count, element);
                    for (size_t v = 0; v < count; ++v)
                        read(view, v * view.Stride, v);
                }
                if (const auto sparse = accessor["sparse"])
                {
                    const auto used      = sparse["count"].as<size_t>();
                    const auto indices   = sparse["indices"];
                    const auto indexType = indices["componentType"].as<uint32_t>();
                    if (used > count || indexType == 5126)
                        throw std::runtime_error("Invalid sparse glTF skin accessor");
                    const auto indexBytes = ComponentBytes(indexType);
                    const auto keys       = ReadView(indices, used, indexBytes);
                    const auto data       = ReadView(sparse["values"], used, element);
                    for (size_t i = 0; i < used; ++i)
                    {
                        const auto vertex = Unsigned(keys.Data + i * keys.Stride, indexBytes);
                        if (vertex >= count)
                            throw std::runtime_error("Invalid sparse glTF skin index");
                        read(data, i * data.Stride, vertex);
                    }
                }
                return values;
            }

        private:
            static constexpr size_t ByteBudget = 512 * 1024 * 1024;
            struct View
            {
                const uint8_t* Data;
                size_t         Stride;
            };
            static size_t ComponentBytes(uint32_t type)
            {
                switch (type)
                {
                    case 5121:
                        return 1;
                    case 5123:
                        return 2;
                    case 5125:
                    case 5126:
                        return 4;
                    default:
                        throw std::runtime_error("Invalid glTF skin accessor component type");
                }
            }
            static uint32_t Unsigned(const uint8_t* data, size_t bytes)
            {
                uint32_t value = 0;
                for (size_t i = 0; i < bytes; ++i)
                    value |= uint32_t(data[i]) << (8 * i);
                return value;
            }
            View ReadView(const YAML::Node& reference, size_t count, size_t element)
            {
                const auto  view   = Document["bufferViews"][reference["bufferView"].as<size_t>()];
                const auto& bytes  = Buffer(view["buffer"].as<size_t>());
                const auto  offset = view["byteOffset"].as<size_t>(0);
                const auto  length = view["byteLength"].as<size_t>();
                const auto  first  = reference["byteOffset"].as<size_t>(0);
                const auto  stride = view["byteStride"].as<size_t>(element);
                if (offset > bytes.size() || length > bytes.size() - offset || first > length || stride < element ||
                    (count && (element > length - first || count - 1 > (length - first - element) / stride)))
                    throw std::runtime_error("Invalid glTF skin buffer range");
                return {bytes.data() + offset + first, stride};
            }
            const std::vector<uint8_t>& Buffer(size_t index)
            {
                if (const auto found = Buffers.find(index); found != Buffers.end())
                    return found->second;
                const auto buffer = Document["buffers"][index];
                const auto length = buffer["byteLength"].as<size_t>();
                if (length > ByteBudget - LoadedBytes)
                    throw std::runtime_error("glTF skin buffers exceed input budget");
                auto&      bytes = Buffers[index];
                const auto uri   = buffer["uri"].as<std::string>("");
                if (uri.compare(0, 5, "data:") == 0)
                {
                    constexpr std::string_view alphabet =
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                    const auto comma = uri.find(',');
                    if (comma == std::string::npos || comma < 7 || uri.compare(comma - 7, 7, ";base64") != 0)
                        throw std::runtime_error("Unsupported glTF skin buffer data URI");
                    bytes.reserve(length);
                    uint32_t bits    = 0;
                    unsigned pending = 0;
                    for (size_t i = comma + 1; i < uri.size() && uri[i] != '='; ++i)
                    {
                        const auto digit = alphabet.find(uri[i]);
                        if (digit == std::string_view::npos || bytes.size() == length)
                            throw std::runtime_error("Invalid glTF skin buffer base64");
                        bits = (bits << 6) | uint32_t(digit);
                        pending += 6;
                        if (pending >= 8)
                        {
                            pending -= 8;
                            bytes.push_back(uint8_t(bits >> pending));
                        }
                    }
                }
                else
                {
                    auto file = Path;
                    if (!uri.empty())
                    {
                        std::string decoded;
                        for (size_t i = 0; i < uri.size(); ++i)
                        {
                            if (uri[i] != '%')
                                decoded += uri[i];
                            else
                            {
                                constexpr std::string_view digits = "0123456789abcdef";
                                if (uri.size() - i < 3)
                                    throw std::runtime_error("Invalid glTF skin buffer URI escape");
                                const auto hi = digits.find(char(std::tolower(static_cast<unsigned char>(uri[++i]))));
                                const auto lo = digits.find(char(std::tolower(static_cast<unsigned char>(uri[++i]))));
                                if (hi == std::string_view::npos || lo == std::string_view::npos ||
                                    (hi == 0 && lo == 0))
                                    throw std::runtime_error("Invalid glTF skin buffer URI escape");
                                decoded += char(hi * 16 + lo);
                            }
                        }
                        file = std::filesystem::absolute(Path.parent_path() / std::filesystem::u8path(decoded))
                                   .lexically_normal();
                        if (std::find(Inputs.begin(), Inputs.end(), file) == Inputs.end())
                            throw std::runtime_error("glTF skin buffer is outside the imported inputs");
                    }
                    std::ifstream input(file, std::ios::binary);
                    if (uri.empty())
                    {
                        if (Binary <= 0 || index != 0)
                            throw std::runtime_error("Missing GLB skin buffer");
                        input.seekg(Binary);
                        uint8_t chunk[8] {};
                        input.read(reinterpret_cast<char*>(chunk), sizeof(chunk));
                        if (!input || Unsigned(chunk + 4, 4) != 0x004e4942 || length > Unsigned(chunk, 4))
                            throw std::runtime_error("Invalid GLB skin buffer chunk");
                    }
                    bytes.resize(length);
                    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(length));
                    if (!input)
                        throw std::runtime_error("Cannot read glTF skin buffer");
                }
                if (bytes.size() != length)
                    throw std::runtime_error("Invalid glTF skin buffer size");
                LoadedBytes += length;
                return bytes;
            }

            const std::filesystem::path&              Path;
            const YAML::Node&                         Document;
            std::streamoff                            Binary;
            const std::vector<std::filesystem::path>& Inputs;
            std::map<size_t, std::vector<uint8_t>>    Buffers;
            size_t                                    LoadedBytes = 0;
        };

        template<class Bind, class Influence>
        void ReadGltfSkin(GltfSkinBuffers&    buffers,
                          const YAML::Node&   document,
                          size_t              sourceMesh,
                          const YAML::Node&   primitive,
                          const std::string&  meshNode,
                          const SkeletonData& skeleton,
                          size_t              count,
                          Bind                bind,
                          Influence           apply)
        {
            const auto nodes = document["nodes"];
            YAML::Node skin;
            for (size_t i = 0; i < nodes.size(); ++i)
            {
                const auto node = nodes[i];
                if (node["mesh"].as<size_t>(SIZE_MAX) == sourceMesh && node["skin"] &&
                    node["name"].as<std::string>("nodes[" + std::to_string(i) + "]") == meshNode)
                {
                    skin = document["skins"][node["skin"].as<size_t>()];
                    break;
                }
            }
            if (!skin["joints"])
                throw std::runtime_error("Cannot match glTF skin to imported mesh node");
            std::vector<uint32_t> joints;
            const auto            sourceJoints = skin["joints"];
            uint32_t              type         = 0;
            bool                  normalized   = false;
            std::vector<uint32_t> inverseBinds;
            if (const auto matrices = skin["inverseBindMatrices"])
            {
                inverseBinds =
                    buffers.Accessor(matrices.as<size_t>(), "MAT4", 16, sourceJoints.size(), type, normalized);
                if (type != 5126 || normalized)
                    throw std::runtime_error("Invalid glTF inverse bind accessor");
            }
            for (size_t i = 0; i < sourceJoints.size(); ++i)
            {
                const auto nodeIndex = sourceJoints[i].as<size_t>();
                const auto node      = nodes[nodeIndex];
                const auto name      = node["name"].as<std::string>("nodes[" + std::to_string(nodeIndex) + "]");
                const auto joint     = skeleton.FindJoint(name);
                if (joint < 0)
                    throw std::runtime_error("Missing or ambiguous glTF skin bone: " + name);
                glm::mat4 matrix(1);
                if (!inverseBinds.empty())
                {
                    std::array<float, 16> values;
                    std::memcpy(values.data(), inverseBinds.data() + i * 16, sizeof(values));
                    if (!std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); }))
                        throw std::runtime_error("Non-finite glTF inverse bind matrix");
                    matrix = glm::make_mat4(values.data());
                }
                bind(joint, matrix);
                joints.push_back(uint32_t(joint));
            }

            const auto attributes = primitive["attributes"];
            for (size_t set = 0; set < attributes.size(); ++set)
            {
                const auto suffix         = std::to_string(set);
                const auto jointAccessor  = attributes["JOINTS_" + suffix];
                const auto weightAccessor = attributes["WEIGHTS_" + suffix];
                if (!jointAccessor && !weightAccessor)
                    break;
                const auto indices = buffers.Accessor(jointAccessor.as<size_t>(), "VEC4", 4, count, type, normalized);
                if ((type != 5121 && type != 5123) || normalized)
                    throw std::runtime_error("Invalid glTF joint accessor");
                const auto weights = buffers.Accessor(weightAccessor.as<size_t>(), "VEC4", 4, count, type, normalized);
                if (type == 5126 ? normalized : (!normalized || (type != 5121 && type != 5123)))
                    throw std::runtime_error("Invalid glTF weight accessor");
                for (size_t i = 0; i < indices.size(); ++i)
                {
                    float weight = 0;
                    if (type == 5126)
                        std::memcpy(&weight, &weights[i], sizeof(weight));
                    else
                        weight = float(weights[i]) / (type == 5121 ? 255.f : 65535.f);
                    if (indices[i] >= joints.size())
                        throw std::runtime_error("Out-of-range glTF skin joint");
                    apply(uint32_t(i / 4), joints[indices[i]], weight);
                }
            }
        }

    } // namespace

    // All material sections of a Geometry contribute in original polygon order. Assimp's
    // triangulation order within a polygon is retained by the stable sort.
    static void GenerateSourceNormals(ImportedModelData& model, const std::vector<FbxSourceGeometry>& geometries)
    {
        struct Triangle
        {
            size_t                  Mesh, Index;
            uint32_t                Polygon;
            std::array<uint32_t, 3> Points;
        };
        for (size_t g = 0; g < geometries.size(); ++g)
        {
            const auto&                               polygons = geometries[g].Polygons;
            std::map<uint32_t, std::vector<uint32_t>> incident;
            for (uint32_t p = 0; p < polygons.size(); ++p)
                for (auto cp : polygons[p])
                    incident[cp].push_back(p);
            std::vector<Triangle>          triangles;
            std::vector<size_t>            used(polygons.size(), 0);
            std::map<uint32_t, glm::dvec3> sums;
            for (size_t m = 0; m < model.Meshes.size(); ++m)
            {
                const auto& mesh = model.Meshes[m];
                if (mesh.SourceGeometry != int32_t(g))
                    continue;
                for (size_t i = 0; i < mesh.Indices.size(); i += 3)
                {
                    std::array<uint32_t, 3> cp;
                    for (size_t c = 0; c < 3; ++c)
                        cp[c] = mesh.SourceControlPoints.at(mesh.Indices[i + c]);
                    uint32_t polygon = UINT32_MAX;
                    for (auto p : incident[cp[0]])
                    {
                        const auto& points = polygons[p];
                        if (used[p] < points.size() - 2 &&
                            std::find(points.begin(), points.end(), cp[1]) != points.end() &&
                            std::find(points.begin(), points.end(), cp[2]) != points.end())
                        {
                            polygon = p;
                            ++used[p];
                            break;
                        }
                    }
                    triangles.push_back({m, i, polygon, cp});
                    if (polygon == UINT32_MAX)
                    {
                        // Material splitting can visit later polygons first. If overlapping
                        // polygons share a triangle subset, repair an earlier ambiguous match
                        // with an augmenting path rather than rejecting valid source geometry.
                        std::vector<std::vector<size_t>> owners(polygons.size());
                        for (size_t t = 0; t + 1 < triangles.size(); ++t)
                            owners[triangles[t].Polygon].push_back(t);
                        std::vector<size_t> parent(triangles.size(), size_t(-1));
                        std::vector<size_t> queue {triangles.size() - 1};
                        std::vector<bool>   visited(polygons.size(), false);
                        parent.back() = triangles.size() - 1;
                        bool matched  = false;
                        for (size_t cursor = 0; cursor < queue.size() && !matched; ++cursor)
                        {
                            const auto  current = queue[cursor];
                            const auto& points  = triangles[current].Points;
                            for (auto p : incident[points[0]])
                            {
                                const auto& candidate = polygons[p];
                                if (visited[p] ||
                                    std::find(candidate.begin(), candidate.end(), points[1]) == candidate.end() ||
                                    std::find(candidate.begin(), candidate.end(), points[2]) == candidate.end())
                                    continue;
                                visited[p] = true;
                                if (owners[p].size() < candidate.size() - 2)
                                {
                                    ++used[p];
                                    for (auto t = current;; t = parent[t])
                                    {
                                        const auto previous  = triangles[t].Polygon;
                                        triangles[t].Polygon = p;
                                        if (previous == UINT32_MAX)
                                            break;
                                        p = previous;
                                    }
                                    matched = true;
                                    break;
                                }
                                for (auto t : owners[p])
                                    if (parent[t] == size_t(-1))
                                    {
                                        parent[t] = current;
                                        queue.push_back(t);
                                    }
                            }
                        }
                        if (!matched)
                            throw std::runtime_error("FBX source triangle has no source polygon");
                    }
                }
            }
            std::stable_sort(
                triangles.begin(), triangles.end(), [](const auto& a, const auto& b) { return a.Polygon < b.Polygon; });
            for (const auto& triangle : triangles)
            {
                const auto&               mesh = model.Meshes[triangle.Mesh];
                const auto                i    = triangle.Index;
                std::array<glm::dvec3, 3> p;
                for (size_t c = 0; c < 3; ++c)
                {
                    const auto& v = mesh.Vertices.at(mesh.Indices[i + c]).Position;
                    p[c]          = {v[0], v[1], v[2]};
                }
                const auto   cross  = glm::cross(p[1] - p[0], p[2] - p[0]);
                const double length = glm::length(cross);
                if (!(length > 0))
                    continue;
                const auto normal = cross / length;
                for (size_t c = 0; c < 3; ++c)
                {
                    const auto   a = p[(c + 1) % 3] - p[c], b = p[(c + 2) % 3] - p[c];
                    const double angle  = std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b));
                    const auto   cp     = mesh.SourceControlPoints[mesh.Indices[i + c]];
                    auto [at, inserted] = sums.emplace(cp, glm::dvec3(0));
                    at->second += normal * angle;
                }
            }
            for (auto& mesh : model.Meshes)
                if (mesh.SourceGeometry == int32_t(g))
                {
                    mesh.SmoothNormals.resize(mesh.Vertices.size());
                    for (size_t v = 0; v < mesh.Vertices.size(); ++v)
                    {
                        const auto at  = sums.find(mesh.SourceControlPoints[v]);
                        const auto sum = at == sums.end() ? glm::dvec3(0) : at->second;
                        if (glm::dot(sum, sum) <= 1e-20)
                            mesh.SmoothNormals[v] = mesh.Vertices[v].Normal;
                        else
                        {
                            const auto n          = glm::normalize(sum);
                            mesh.SmoothNormals[v] = {float(n.x), float(n.y), float(n.z)};
                        }
                    }
                }
        }
    }

    static std::variant<ImportedModelData, AssetError>
    ParseModelCpuImpl(const std::filesystem::path&              path,
                      const std::vector<std::filesystem::path>* allowedFiles,
                      std::optional<bool>                       recomputeMorphNormals,
                      bool                                      sourceNormals,
                      bool                                      singleRead = false,
                      bool                                      inputsOnly = false)
    {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error))
            return AssetError {
                (!error || error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) ?
                    AssetErrorCode::NotFound :
                    AssetErrorCode::IoError,
                "Model source is not a readable regular file: " + path.u8string()};

        std::vector<FbxSourceGeometry> sourceGeometries;
        ModelIO context;
        context.AllowedFiles = allowedFiles;
        const auto normalized    = std::filesystem::absolute(path).lexically_normal();
        auto       extensionText = path.extension().u8string();
        std::transform(extensionText.begin(), extensionText.end(), extensionText.begin(), [](unsigned char c) {
            return char(std::tolower(c));
        });
        if (extensionText == ".fbx" &&
            (!allowedFiles || std::find(allowedFiles->begin(), allowedFiles->end(), normalized) != allowedFiles->end()))
        {
            try
            {
                std::ifstream input(path, std::ios::binary | std::ios::ate);
                const auto    size = input.tellg();
                if (size >= 27)
                {
                    input.seekg(0);
                    char header[27] {};
                    input.read(header, 27);
                    if (std::memcmp(header, "Kaydara FBX Binary  \0\x1a\0", 23) == 0)
                    {
                        if (uint64_t(size) > 512ull * 1024 * 1024)
                            return AssetError {AssetErrorCode::InvalidData, "Binary FBX exceeds input budget"};
                        std::vector<char> bytes(size_t(size), 0);
                        input.seekg(0);
                        input.read(bytes.data(), size);
                        if (!input)
                            return AssetError {AssetErrorCode::IoError, "Cannot read binary FBX"};
                        context.Prepared     = PrepareBinaryFbx(bytes, sourceNormals ? &sourceGeometries : nullptr);
                        context.PreparedPath = normalized;
                    }
                }
            }
            catch (const std::exception& error)
            {
                return AssetError {AssetErrorCode::InvalidData, std::string("Binary FBX: ") + error.what()};
            }
        }
        ImportedModelData                  result;
        std::map<std::string, std::string> originalNames;
        const bool              gltfSource = extensionText == ".gltf" || extensionText == ".glb";
        YAML::Node              gltf;
        std::vector<YAML::Node> gltfMeshes, gltfPrimitives;
        std::vector<size_t>     gltfMeshIndices;
        std::vector<bool>       gltfExtraWeights;
        std::streamoff          glbBinary = 0;
        if (gltfSource &&
            (!allowedFiles || std::find(allowedFiles->begin(), allowedFiles->end(), normalized) != allowedFiles->end()))
        {
            try
            {
                std::ifstream input(path, std::ios::binary);
                std::string   json;
                if (extensionText == ".gltf")
                    json.assign(std::istreambuf_iterator<char>(input), {});
                else
                {
                    uint32_t header[5] {};
                    input.read(reinterpret_cast<char*>(header), sizeof(header));
                    if (!input || header[0] != 0x46546c67 || header[4] != 0x4e4f534a || header[3] > 64 * 1024 * 1024)
                        throw std::runtime_error("Invalid glTF JSON chunk");
                    json.resize(header[3]);
                    input.read(json.data(), json.size());
                    glbBinary = input.tellg();
                    if (!input)
                        throw std::runtime_error("Truncated glTF JSON chunk");
                }
                if (!input)
                    throw std::runtime_error("Cannot read glTF JSON");
                context.Prepared = PrepareGltf(json, input, extensionText == ".glb", result.Warnings, originalNames);
                if (!context.Prepared.empty())
                    context.PreparedPath = normalized;
                if (!inputsOnly)
                {
                    gltf             = YAML::Load(json);
                    size_t meshIndex = 0;
                    for (const auto& m : gltf["meshes"])
                    {
                        for (const auto& primitive : m["primitives"])
                        {
                            gltfMeshes.push_back(m);
                            gltfPrimitives.push_back(primitive);
                            gltfMeshIndices.push_back(meshIndex);
                            const auto attributes = primitive["attributes"];
                            const auto extensions = primitive["extensions"];
                            // Compressed geometry must keep using Assimp's decoder.
                            const bool compressed = extensions && extensions["KHR_draco_mesh_compression"];
                            gltfExtraWeights.push_back(!compressed && attributes &&
                                                       (attributes["JOINTS_1"] || attributes["WEIGHTS_1"]));
                        }
                        ++meshIndex;
                    }
                }
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidData, e.what()};
            }
        }
        const bool extraWeights =
            std::find(gltfExtraWeights.begin(), gltfExtraWeights.end(), true) != gltfExtraWeights.end();
        std::unique_ptr<aiPropertyStore, decltype(&aiReleasePropertyStore)> properties(aiCreatePropertyStore(),
                                                                                       aiReleasePropertyStore);
        if (!context.Prepared.empty())
            aiSetImportPropertyInteger(properties.get(), AI_CONFIG_IMPORT_FBX_READ_ALL_MATERIALS, 1);
        aiFileIO io {OpenModelFile, [](aiFileIO*, aiFile* f) { delete &File(f); }, reinterpret_cast<char*>(&context)};
        // C callbacks keep STL state on our side of the DLL boundary. Serialize
        // import/error retrieval because the C error string is process-global.
        static KANS_PROFILE_LOCKABLE(std::mutex, importMutex, "Model importer");
        const aiScene*    rawScene;
        std::string       parseError;
        {
            std::lock_guard             lock(importMutex);
            // Keep accessor vertex order for the explicit glTF skin-weight reader below.
            const unsigned flags = aiProcess_Triangulate | aiProcess_GenSmoothNormals | aiProcess_CalcTangentSpace |
                                   (extraWeights ? 0u : unsigned(aiProcess_JoinIdenticalVertices));
            rawScene = aiImportFileExWithProperties(path.u8string().c_str(),
                                                    flags | (singleRead ? 0 : aiProcess_ValidateDataStructure),
                                                    &io,
                                                    properties.get());
            if (!rawScene)
            {
                parseError = aiGetErrorString();
                // Assimp's validator rejects morph-only clips by requiring a node channel. Its C API
                // also double-releases on a failed aiApplyPostProcessing, so do not revalidate that way.
                // Retry only this specific error, require real morph channels, then use the geometry,
                // hierarchy, skeleton and clip validation below (including sparse target indices/weights).
                if (!singleRead && parseError.find("aiAnimation::mNumChannels is 0") != std::string::npos)
                {
                    rawScene = aiImportFileExWithProperties(path.u8string().c_str(), flags, &io, properties.get());
                    bool hasMorphOnly = false, invalid = false;
                    if (rawScene)
                    {
                        for (unsigned i = 0; i < rawScene->mNumAnimations; ++i)
                        {
                            const auto& animation = *rawScene->mAnimations[i];
                            if (!animation.mNumChannels)
                            {
                                hasMorphOnly |= animation.mNumMorphMeshChannels > 0;
                                invalid |= animation.mNumMorphMeshChannels == 0;
                            }
                        }
                        if (!hasMorphOnly || invalid)
                        {
                            aiReleaseImport(rawScene);
                            rawScene = nullptr;
                        }
                    }
                }
            }
        }
        std::unique_ptr<const aiScene, decltype(&aiReleaseImport)> owned(rawScene, aiReleaseImport);
        const auto*                                                scene = owned.get();
        if (context.Failed)
            return AssetError {AssetErrorCode::IoError, "Model source IO callback failed"};
        if (!context.DeniedFiles.empty())
            return AssetError {AssetErrorCode::NotFound,
                               "Model input is outside the declared input set: " +
                                   context.DeniedFiles.front().u8string()};
        if (!context.MissingMaterials.empty())
            return AssetError {AssetErrorCode::NotFound,
                               "Cannot read model material input: " + context.MissingMaterials.front().u8string()};
        if (!scene || !scene->mRootNode || (!scene->mNumMeshes && !scene->mNumAnimations))
            return AssetError {AssetErrorCode::InvalidData, "Model parse failed: " + parseError};
        // Unsupported content is skipped so the static geometry still imports.
        result.SourceFiles = context.Files;
        for (uint32_t i = 0; i < scene->mNumMaterials; ++i)
        {
            const auto*          material = scene->mMaterials[i];
            ImportedMaterialData data;
            data.Name = material->GetName().C_Str();
            aiColor4D color(1, 1, 1, 1);
            if (material->Get(AI_MATKEY_BASE_COLOR, color) != AI_SUCCESS)
                material->Get(AI_MATKEY_COLOR_DIFFUSE, color);
            data.BaseColor = {color.r, color.g, color.b, color.a};
            aiColor3D emissive(0, 0, 0);
            material->Get(AI_MATKEY_COLOR_EMISSIVE, emissive);
            data.EmissiveColor = {emissive.r, emissive.g, emissive.b};
            int shading    = 0;
            material->Get(AI_MATKEY_SHADING_MODEL, shading);
            if (shading == aiShadingMode_PBR_BRDF)
            {
                material->Get(AI_MATKEY_METALLIC_FACTOR, data.Metallic);
                material->Get(AI_MATKEY_ROUGHNESS_FACTOR, data.Roughness);
            }
            else
            {
                // Phong-style material: approximate roughness from the specular exponent.
                float shininess = 0;
                if (material->Get(AI_MATKEY_SHININESS, shininess) == AI_SUCCESS && shininess > 0)
                    data.Roughness = std::clamp(std::sqrt(2.0f / (shininess + 2.0f)), 0.04f, 1.0f);
            }
            if (gltfSource)
            {
                material->Get(AI_MATKEY_CLEARCOAT_FACTOR, data.ClearcoatStrength);
                material->Get(AI_MATKEY_CLEARCOAT_ROUGHNESS_FACTOR, data.ClearcoatRoughness);
                material->Get(AI_MATKEY_SHEEN_ROUGHNESS_FACTOR, data.SheenRoughness);
                aiColor3D sheen(0, 0, 0);
                material->Get(AI_MATKEY_SHEEN_COLOR_FACTOR, sheen);
                data.SheenColor = {sheen.r, sheen.g, sheen.b};
            }
            if (!gltfSource)
            {
                for (const char* key : {"$raw.SubsurfaceWeight", "$raw.subsurface", "$mat.subsurface"})
                {
                    float weight = 0;
                    if (material->Get(key, 0, 0, weight) == AI_SUCCESS && weight > 0 && weight <= 1)
                    {
                        data.SubsurfaceWeight = weight;
                        break;
                    }
                }
            }
            else if (!inputsOnly && gltf["materials"].IsSequence() && i < gltf["materials"].size())
            {
                const auto entry = gltf["materials"][i];
                const auto ext   = entry["extensions"];
                if (ext && ext.IsMap() && (!entry["name"] || entry["name"].as<std::string>("") == data.Name))
                {
                    const auto diffuse = ext["KHR_materials_diffuse_transmission"];
                    const auto volume  = ext["KHR_materials_volume"];
                    const auto scatter = ext["KHR_materials_volume_scatter"];
                    if (diffuse && diffuse.IsMap() && !diffuse["diffuseTransmissionTexture"] &&
                        !diffuse["diffuseTransmissionColorTexture"])
                    {
                        float factor = diffuse["diffuseTransmissionFactor"].as<float>(0);
                        auto  tint   = diffuse["diffuseTransmissionColorFactor"].as<std::array<float, 3>>(
                            std::array<float, 3> {1, 1, 1});
                        if (factor > 0 && factor <= 1 && !scatter &&
                            (!volume || volume["thicknessFactor"].as<float>(0) == 0))
                        {
                            data.DiffuseTransmission = factor;
                            for (size_t c = 0; c < 3; ++c)
                            {
                                data.TransmissionTint[c] = data.BaseColor[c] * tint[c];
                                data.BaseColor[c] *= 1 - factor;
                            }
                        }
                        else if (factor == 1 && scatter && scatter.IsMap() && volume && volume.IsMap() &&
                                 volume["thicknessFactor"].as<float>(0) > 0 && !volume["thicknessTexture"])
                        {
                            auto attenuation =
                                volume["attenuationColor"].as<std::array<float, 3>>(std::array<float, 3> {1, 1, 1});
                            float      distance  = volume["attenuationDistance"].as<float>(0);
                            const auto colorNode = scatter["multiscatterColor"] ? scatter["multiscatterColor"] :
                                                                                  scatter["multiScatterColor"];
                            auto       albedo    = colorNode.as<std::array<float, 3>>(std::array<float, 3> {});
                            float      scale     = 0;
                            std::array<float, 3> paths {};
                            for (size_t c = 0; c < 3; ++c)
                            {
                                if (!(attenuation[c] > 0 && attenuation[c] < 1))
                                    break;
                                paths[c] = -distance / std::log(attenuation[c]);
                                scale    = std::max(scale, paths[c]);
                            }
                            if (scale >= .0001f && scale <= 1 && paths[2] > 0 &&
                                (albedo[0] > 0 || albedo[1] > 0 || albedo[2] > 0))
                            {
                                data.SubsurfaceWeight = 1;
                                data.SubsurfaceScale  = scale;
                                for (size_t c = 0; c < 3; ++c)
                                {
                                    data.SubsurfaceRadius[c] = paths[c] / scale;
                                    data.BaseColor[c] *= tint[c] * albedo[c];
                                }
                            }
                        }
                    }
                }
            }
            float opacity = 1.0f;
            material->Get(AI_MATKEY_OPACITY, opacity);
            aiString   alphaMode; // glTF: OPAQUE, MASK or BLEND
            const bool gltfAlpha = material->Get("$mat.gltf.alphaMode", 0, 0, alphaMode) == AI_SUCCESS;
            if (gltfAlpha)
            {
                const std::string mode = alphaMode.C_Str();
                if (mode == "MASK")
                    data.Render.AlphaMode = MaterialAlphaMode::Mask;
                else if (mode == "BLEND")
                    data.Render.AlphaMode = MaterialAlphaMode::Blend;
                material->Get("$mat.gltf.alphaCutoff", 0, 0, data.Render.AlphaCutoff);
            }
            else
            {
                if (!std::isfinite(opacity) || opacity <= 0.0f)
                {
                    result.Warnings.push_back("material '" + data.Name +
                                              "' has unreliable non-glTF opacity; using opaque alpha 1");
                    opacity = 1.0f;
                }
                else if (opacity < 1.0f)
                    data.Render.AlphaMode = MaterialAlphaMode::Blend;
                // Assimp's legacy diffuse colour does not necessarily carry opacity.
                data.BaseColor[3] = opacity;
            }
            int doubleSided = 0;
            const bool hasSidedness = material->Get(AI_MATKEY_TWOSIDED, doubleSided) == AI_SUCCESS;
            // Legacy character formats have no reliable single-sided flag; preserve their visible inner surfaces.
            data.Render.DoubleSided = (!gltfSource && !hasSidedness) || doubleSided != 0;
            data.Opaque             = data.Render.AlphaMode == MaterialAlphaMode::Opaque;
            if (!std::all_of(data.BaseColor.begin(), data.BaseColor.end(), [](float v) { return std::isfinite(v); }) ||
                !std::isfinite(data.Metallic) || !std::isfinite(data.Roughness) || !std::isfinite(opacity) ||
                !IsValidMaterialRenderState(data.Render) ||
                !std::all_of(
                    data.EmissiveColor.begin(), data.EmissiveColor.end(), [](float v) { return std::isfinite(v); }))
                return AssetError {AssetErrorCode::InvalidData, "Model material contains non-finite data"};
            for (uint32_t type = 1; type <= static_cast<uint32_t>(AI_TEXTURE_TYPE_MAX); ++type)
            {
                const uint32_t engineSemantic = EngineTextureSemantic(type);
                if (!engineSemantic)
                    continue;
                const auto semantic = static_cast<aiTextureType>(type);
                const bool layer = semantic == aiTextureType_SHEEN || semantic == aiTextureType_CLEARCOAT;
                if (layer && !gltfSource)
                    continue;
                // Assimp indexes by role. A normal-only coat has slot 2 even when 0 and 1 are absent.
                const uint32_t count = layer ? (semantic == aiTextureType_SHEEN ? 2u : 3u) :
                                               material->GetTextureCount(semantic);
                for (uint32_t slot = 0; slot < count; ++slot)
                {
                    aiString     source;
                    unsigned int uv = 0;
                    if (material->GetTexture(semantic, slot, &source, nullptr, &uv) != AI_SUCCESS)
                    {
                        if (layer)
                            continue;
                        return AssetError {AssetErrorCode::InvalidData, "Cannot read model texture reference"};
                    }
                    auto reference = EmbeddedReference(*scene, source.C_Str());
                    if (reference.size() && reference.front() == '*' && !result.Images.count(reference))
                        if (auto* image = scene->GetEmbeddedTexture(reference.c_str()))
                            result.Images.emplace(reference, CopyEmbeddedImage(*image, reference));
                    data.Textures.push_back({engineSemantic, uv, reference, slot});
                }
            }
            result.Materials.push_back(std::move(data));
        }

        if (inputsOnly)
            return result;

        for (uint32_t i = 0; i < scene->mNumMeshes; ++i)
        {
            const auto* mesh = scene->mMeshes[i];
            const std::string name = mesh->mName.C_Str();
            // The carrier participates in Assimp joining/triangulation, but is consumed only
            // as import identity. It never becomes an authored color or changes UV/tangent data.
            int sourceChannel = -1, sourceGeometry = -1;
            if (sourceNormals && !sourceGeometries.empty())
                for (unsigned channel = 0; channel < mesh->GetNumColorChannels(); ++channel)
                {
                    const auto& encoded = mesh->mColors[channel][0];
                    if (encoded.a == FbxSourceColorMarker && std::isfinite(encoded.b) && encoded.b >= 0 &&
                        encoded.b < sourceGeometries.size() && encoded.b == std::floor(encoded.b) &&
                        !sourceGeometries[size_t(encoded.b)].Polygons.empty())
                    {
                        sourceChannel  = int(channel);
                        sourceGeometry = int(encoded.b);
                    }
                }
            const auto uvChannels    = mesh->GetNumUVChannels();
            const auto colorChannels = mesh->GetNumColorChannels() - (sourceChannel >= 0 ? 1 : 0);
            if (uvChannels > 1 || colorChannels > 1)
                result.Warnings.push_back("mesh '" + name + "' keeps only its first UV and color channel");

            if (!mesh->HasPositions() || !mesh->HasNormals() || mesh->mMaterialIndex >= result.Materials.size())
                return AssetError {AssetErrorCode::InvalidData, "Model mesh has invalid geometry or material"};
            ImportedMeshData data;
            data.SourceGeometry = sourceGeometry;
            data.UVChannels     = uvChannels;
            data.ColorChannels  = colorChannels;
            data.Name          = mesh->mName.C_Str();
            data.MaterialIndex = mesh->mMaterialIndex;
            data.ColorSets.resize(AI_MAX_NUMBER_OF_COLOR_SETS);
            for (unsigned set = 0; set < AI_MAX_NUMBER_OF_COLOR_SETS; ++set)
                if (mesh->HasVertexColors(set) && int(set) != sourceChannel)
                {
                    auto& colors = data.ColorSets[set];
                    colors.reserve(mesh->mNumVertices);
                    for (unsigned v = 0; v < mesh->mNumVertices; ++v)
                    {
                        const auto c = mesh->mColors[set][v];
                        colors.push_back({c.r, c.g, c.b, c.a});
                    }
                }
            data.Vertices.reserve(mesh->mNumVertices);
            for (uint32_t vertex = 0; vertex < mesh->mNumVertices; ++vertex)
            {
                ImportedVertex value;
                const auto&    p = mesh->mVertices[vertex];
                const auto&    n = mesh->mNormals[vertex];
                value.Position   = {p.x, p.y, p.z};
                value.Normal     = {n.x, n.y, n.z};
                if (sourceChannel >= 0)
                {
                    const auto&  encoded = mesh->mColors[sourceChannel][vertex];
                    const double low = encoded.r, high = encoded.g;
                    if (!std::isfinite(low) || !std::isfinite(high) || low < 0 || low > 65535 || high < 0 ||
                        high > 65535 || low != std::floor(low) || high != std::floor(high) ||
                        encoded.b != float(sourceGeometry) || encoded.a != FbxSourceColorMarker)
                        return AssetError {AssetErrorCode::InvalidData, "Invalid FBX source control point encoding"};
                    data.SourceControlPoints.push_back(uint32_t(low) | (uint32_t(high) << 16));
                }
                if (mesh->HasTextureCoords(0))
                    value.UV = {mesh->mTextureCoords[0][vertex].x, mesh->mTextureCoords[0][vertex].y};
                if (mesh->HasVertexColors(0) && sourceChannel != 0)
                {
                    const auto& c = mesh->mColors[0][vertex];
                    value.Color   = {c.r, c.g, c.b, c.a};
                }
                if (mesh->HasTangentsAndBitangents())
                {
                    const auto& t = mesh->mTangents[vertex];
                    const auto& b = mesh->mBitangents[vertex];
                    value.Tangent = {t.x, t.y, t.z, ((n ^ t) * b) < 0 ? -1.0f : 1.0f};
                }
                const auto finite = [](const auto& values) {
                    return std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); });
                };
                if (!finite(value.Position) || !finite(value.Normal) || !finite(value.UV) || !finite(value.Color) ||
                    !finite(value.Tangent))
                    return AssetError {AssetErrorCode::InvalidData, "Model vertex contains non-finite data"};
                data.Vertices.push_back(value);
            }
            data.Indices.reserve(size_t(mesh->mNumFaces) * 3);
            for (uint32_t face = 0; face < mesh->mNumFaces; ++face)
            {
                const auto& triangle = mesh->mFaces[face];
                if (triangle.mNumIndices != 3)
                    return AssetError {AssetErrorCode::InvalidData, "Model contains non-triangle geometry"};
                for (uint32_t corner = 0; corner < 3; ++corner)
                {
                    if (triangle.mIndices[corner] >= data.Vertices.size())
                        return AssetError {AssetErrorCode::InvalidData, "Model triangle index is out of range"};
                    data.Indices.push_back(triangle.mIndices[corner]);
                }
            }
            for (uint32_t t = 0; t < mesh->mNumAnimMeshes; ++t)
            {
                const auto& source = *mesh->mAnimMeshes[t];
                if (source.mNumVertices != mesh->mNumVertices)
                    return AssetError {AssetErrorCode::InvalidData, "Morph vertex count mismatch"};
                MeshMorphTarget target;
                target.Name = source.mName.length ? source.mName.C_Str() : "ShapeKey" + std::to_string(t);
                // Assimp FBX joins channel and shape names with a dot; Blender commonly repeats the
                // same name on both. Collapse "Smile.Smile" while preserving authored names such as "Blink.L".
                if (extensionText == ".fbx" && target.Name.size() % 2 == 1)
                {
                    const auto half = target.Name.size() / 2;
                    if (half && target.Name[half] == '.' &&
                        target.Name.compare(0, half, target.Name, half + 1, half) == 0)
                        target.Name.resize(half);
                }
                // FBX aiAnimMesh::mWeight describes the full blend-shape endpoint (usually 1),
                // rather than an initial expression. glTF authored defaults are restored below.
                target.DefaultWeight = extensionText == ".fbx" ? 0.f : source.mWeight;
                bool hasNormals      = source.mNormals != nullptr;
                if (gltfSource && i < gltfMeshes.size())
                {
                    const auto m      = gltfMeshes[i];
                    const auto extras = m["extras"];
                    const auto names  = extras ? extras["targetNames"] : YAML::Node();
                    if (names && t < names.size())
                        target.Name = names[t].as<std::string>();
                    const auto weights = m["weights"];
                    if (weights && t < weights.size())
                        target.DefaultWeight = weights[t].as<float>();
                    std::optional<float> nodeDefault;
                    for (const auto& node : gltf["nodes"])
                        if (node["mesh"] && node["mesh"].as<size_t>() == gltfMeshIndices[i])
                        {
                            const auto overrideWeights = node["weights"];
                            if (overrideWeights &&
                                (!overrideWeights.IsSequence() || overrideWeights.size() != mesh->mNumAnimMeshes))
                                return AssetError {AssetErrorCode::InvalidData, "Invalid glTF node morph weights"};
                            const float w = overrideWeights ? overrideWeights[t].as<float>() : target.DefaultWeight;
                            if (nodeDefault && std::abs(*nodeDefault - w) > 1e-6f)
                                return AssetError {AssetErrorCode::InvalidData,
                                                   "Conflicting instance defaults for shared shape key: " +
                                                       target.Name};
                            nodeDefault = w;
                        }
                    if (nodeDefault)
                        target.DefaultWeight = *nodeDefault;
                    const auto targets = gltfPrimitives[i]["targets"];
                    hasNormals         = targets && t < targets.size() && bool(targets[t]["NORMAL"]);
                }
                for (uint32_t v = 0; v < source.mNumVertices; ++v)
                {
                    MorphVertexDelta d;
                    d.Vertex = v;
                    if (source.mVertices)
                    {
                        const auto x = source.mVertices[v] - mesh->mVertices[v];
                        d.Position   = {x.x, x.y, x.z};
                    }
                    if (source.mNormals && hasNormals)
                    {
                        const auto x = source.mNormals[v] - mesh->mNormals[v];
                        d.Normal     = {x.x, x.y, x.z};
                    }
                    if (source.mTangents && mesh->mTangents)
                    {
                        const auto x = source.mTangents[v] - mesh->mTangents[v];
                        d.Tangent    = {x.x, x.y, x.z};
                    }
                    if (d.Position != std::array<float, 3> {} || d.Normal != std::array<float, 3> {} ||
                        d.Tangent != std::array<float, 3> {})
                        target.Deltas.push_back(d);
                }
                const bool unchangedNormals =
                    std::all_of(target.Deltas.begin(), target.Deltas.end(), [](const auto& d) {
                        return d.Normal == std::array<float, 3> {};
                    });
                // FBX/Assimp may fill absent target normals with the base normals, losing presence information.
                if ((!hasNormals || (!gltfSource && unchangedNormals)) && recomputeMorphNormals.value_or(!gltfSource))
                    RecomputeMorphNormals(data.Vertices, data.Indices, target);
                BuildMorphBounds(target);
                result.Warnings.push_back("mesh '" + data.Name + "' morph '" + target.Name +
                                          "': " + std::to_string(target.Deltas.size()) + "/" +
                                          std::to_string(data.Vertices.size()) + " sparse vertices, " +
                                          std::to_string(target.Deltas.size() * 40) + " delta bytes (dense " +
                                          std::to_string(data.Vertices.size() * 36) + ")");
                data.MorphTargets.push_back(std::move(target));
            }
            result.Meshes.push_back(std::move(data));
        }

        // Iterative traversal avoids consuming the call stack for deep hierarchies.
        std::vector<std::pair<const aiNode*, int64_t>> pending {{scene->mRootNode, -1}};
        while (!pending.empty())
        {
            const auto entry = pending.back();
            pending.pop_back();
            ImportedNodeData node;
            node.Name           = entry.first->mName.C_Str();
            node.Parent         = entry.second;
            const auto& m       = entry.first->mTransformation;
            node.LocalTransform = {
                m.a1, m.a2, m.a3, m.a4, m.b1, m.b2, m.b3, m.b4, m.c1, m.c2, m.c3, m.c4, m.d1, m.d2, m.d3, m.d4};
            for (float value : node.LocalTransform)
                if (!std::isfinite(value))
                    return AssetError {AssetErrorCode::InvalidData, "Model node transform is non-finite"};
            for (uint32_t i = 0; i < entry.first->mNumMeshes; ++i)
            {
                const auto mesh = entry.first->mMeshes[i];
                if (mesh >= result.Meshes.size())
                    return AssetError {AssetErrorCode::InvalidData, "Model node mesh reference is out of range"};
                node.Meshes.push_back(mesh);
            }
            const auto index = static_cast<int64_t>(result.Nodes.size());
            result.Nodes.push_back(std::move(node));
            for (uint32_t i = entry.first->mNumChildren; i > 0; --i)
                pending.emplace_back(entry.first->mChildren[i - 1], index);
        }
        if (extraWeights && gltfPrimitives.size() != scene->mNumMeshes)
            return AssetError {AssetErrorCode::InvalidData, "Cannot match glTF skin accessors to imported primitives"};
        bool animated = scene->HasAnimations() || extraWeights;
        for (uint32_t i = 0; i < scene->mNumMeshes; ++i)
            animated |= scene->mMeshes[i]->HasBones() || scene->mMeshes[i]->mNumAnimMeshes > 0;
        if (animated)
        {
            result.Skeleton.emplace();
            auto&                         skeleton = *result.Skeleton;
            for (const auto& m : result.Meshes)
                for (const auto& t : m.MorphTargets)
                {
                    const auto i = skeleton.FindShapeKey(t.Name);
                    if (i < 0)
                        skeleton.ShapeKeys.push_back({t.Name, t.DefaultWeight});
                    else if (std::abs(skeleton.ShapeKeys[i].DefaultWeight - t.DefaultWeight) > 1e-6f)
                        return AssetError {AssetErrorCode::InvalidData,
                                           "Conflicting defaults for shared shape key: " + t.Name};
                }
            std::vector<glm::mat4>        world(result.Nodes.size());
            std::map<std::string, size_t> paths;
            for (size_t i = 0; i < result.Nodes.size(); ++i)
            {
                const auto& node   = result.Nodes[i];
                const auto  matrix = glm::transpose(glm::make_mat4(node.LocalTransform.data()));
                world[i]           = node.Parent < 0 ? matrix : world[node.Parent] * matrix;
                SkeletonJoint joint;
                joint.Name            = node.Name.empty() ? "unnamed" : node.Name;
                const auto original   = originalNames.find(joint.Name);
                const auto& pathName  = original == originalNames.end() ? joint.Name : original->second;
                joint.Path            = (node.Parent < 0 ? std::string() : skeleton.Joints[node.Parent].Path) + "/" +
                                        std::to_string(pathName.size()) + ":" + pathName;
                const auto occurrence = paths[joint.Path]++;
                if (occurrence)
                    joint.Path += "#" + std::to_string(occurrence);
                joint.Parent = int32_t(node.Parent);
                try
                {
                    joint.RestLocal = joint.BindLocal = JointTransform::FromMatrix(matrix);
                }
                catch (const std::exception& e)
                {
                    return AssetError {AssetErrorCode::InvalidData, e.what()};
                }
                joint.InverseBind = glm::inverse(world[i]);
                skeleton.Joints.push_back(std::move(joint));
                for (auto mesh : node.Meshes)
                    if (result.Meshes[mesh].Node < 0)
                    {
                        result.Meshes[mesh].Node        = int32_t(i);
                        result.Meshes[mesh].BindToModel = world[i];
                    }
            }
            GltfSkinBuffers   gltfSkin(path, gltf, glbBinary, context.Files);
            std::vector<bool> bound(skeleton.Joints.size());
            auto              matrix = [](const aiMatrix4x4& m) {
                const float values[] = {
                    m.a1, m.a2, m.a3, m.a4, m.b1, m.b2, m.b3, m.b4, m.c1, m.c2, m.c3, m.c4, m.d1, m.d2, m.d3, m.d4};
                return glm::transpose(glm::make_mat4(values));
            };
            for (uint32_t i = 0; i < scene->mNumMeshes; ++i)
            {
                const auto* mesh = scene->mMeshes[i];
                auto&       data = result.Meshes[i];
                const bool  readSourceWeights = extraWeights && gltfExtraWeights[i];
                if (!mesh->HasBones() && !readSourceWeights)
                    continue;
                if (data.Node < 0)
                    return AssetError {AssetErrorCode::InvalidData, "Skinned mesh has no source node"};
                const auto inverseMeshWorld = glm::inverse(world[data.Node]);
                data.Skin.resize(data.Vertices.size());
                std::vector<uint32_t> counts(data.Vertices.size());
                const auto            bind = [&](int joint, const glm::mat4& sourceBind) {
                    const auto inverseBind = sourceBind * inverseMeshWorld;
                    if (!bound[joint])
                    {
                        skeleton.Joints[joint].InverseBind = inverseBind;
                        bound[joint]                       = true;
                        return;
                    }
                    float difference = 0;
                    for (int c = 0; c < 4; ++c)
                        for (int r = 0; r < 4; ++r)
                            difference = std::max(
                                difference, std::abs(inverseBind[c][r] - skeleton.Joints[joint].InverseBind[c][r]));
                    if (difference > 0.01f)
                        throw std::runtime_error("Meshes have incompatible bind poses for joint: " +
                                                 skeleton.Joints[joint].Name);
                };
                const auto influence = [&](uint32_t vertex, uint32_t joint, float weight) {
                    if (vertex >= data.Skin.size() || !std::isfinite(weight) || weight < 0)
                        throw std::runtime_error("Invalid source skin influence");
                    if (weight > 0)
                        ++counts[vertex];
                    InsertSkinInfluence(data.Skin[vertex], joint, weight);
                };
                try
                {
                    if (readSourceWeights)
                        ReadGltfSkin(gltfSkin,
                                     gltf,
                                     gltfMeshIndices[i],
                                     gltfPrimitives[i],
                                     result.Nodes[data.Node].Name,
                                     skeleton,
                                     data.Skin.size(),
                                     bind,
                                     influence);
                    else
                        for (uint32_t b = 0; b < mesh->mNumBones; ++b)
                        {
                            const auto* bone  = mesh->mBones[b];
                            const auto  joint = skeleton.FindJoint(bone->mName.C_Str());
                            if (joint < 0)
                                throw std::runtime_error("Missing or ambiguous skin bone: " +
                                                         std::string(bone->mName.C_Str()));
                            bind(joint, matrix(bone->mOffsetMatrix));
                            for (uint32_t w = 0; w < bone->mNumWeights; ++w)
                            {
                                const auto& weight = bone->mWeights[w];
                                influence(weight.mVertexId, uint32_t(joint), weight.mWeight);
                            }
                        }
                }
                catch (const std::exception& e)
                {
                    return AssetError {AssetErrorCode::InvalidData, e.what()};
                }
                size_t truncated = 0, unweighted = 0;
                for (size_t v = 0; v < data.Skin.size(); ++v)
                {
                    truncated += counts[v] > 4;
                    if (!NormalizeSkinWeights(data.Skin[v]))
                    {
                        ++unweighted;
                        data.Skin[v].Joints[0]  = uint32_t(data.Node);
                        data.Skin[v].Weights[0] = 1;
                    }
                }
                if (truncated)
                    result.Warnings.push_back("mesh '" + data.Name + "': " + std::to_string(truncated) +
                                              " vertices exceeded 4 influences; strongest 4 retained and renormalized");
                if (unweighted)
                    result.Warnings.push_back("mesh '" + data.Name + "': " + std::to_string(unweighted) +
                                              " unweighted vertices bound to mesh node");
            }
            // Derive bind locals from the canonical inverse binds, independently of source rest locals.
            for (size_t j = 0; j < skeleton.Joints.size(); ++j)
            {
                const auto parent = skeleton.Joints[j].Parent;
                const auto bind   = glm::inverse(skeleton.Joints[j].InverseBind);
                try
                {
                    skeleton.Joints[j].BindLocal =
                        JointTransform::FromMatrix(parent < 0 ? bind : skeleton.Joints[parent].InverseBind * bind);
                }
                catch (const std::exception& e)
                {
                    return AssetError {AssetErrorCode::InvalidData, e.what()};
                }
            }
            for (uint32_t a = 0; a < scene->mNumAnimations; ++a)
            {
                const auto&       animation = *scene->mAnimations[a];
                AnimationClipData clip;
                clip.Name       = animation.mName.length ? animation.mName.C_Str() : "Animation" + std::to_string(a);
                clip.SourceName = path.filename().u8string();
                clip.FrameRate  = animation.mTicksPerSecond > 0 ? animation.mTicksPerSecond : 30;
                clip.Duration   = animation.mDuration / clip.FrameRate;
                for (uint32_t t = 0; t < animation.mNumChannels; ++t)
                {
                    const auto&         channel = *animation.mChannels[t];
                    JointAnimationTrack track;
                    track.Joint = channel.mNodeName.C_Str();
                    for (uint32_t k = 0; k < channel.mNumPositionKeys; ++k)
                    {
                        const auto& v = channel.mPositionKeys[k];
                        track.Translation.Keys.push_back(
                            {v.mTime / clip.FrameRate, {v.mValue.x, v.mValue.y, v.mValue.z}});
                    }
                    for (uint32_t k = 0; k < channel.mNumRotationKeys; ++k)
                    {
                        const auto& v = channel.mRotationKeys[k];
                        track.Rotation.Keys.push_back(
                            {v.mTime / clip.FrameRate,
                             glm::normalize(glm::quat(v.mValue.w, v.mValue.x, v.mValue.y, v.mValue.z))});
                    }
                    for (uint32_t k = 0; k < channel.mNumScalingKeys; ++k)
                    {
                        const auto& v = channel.mScalingKeys[k];
                        track.Scale.Keys.push_back({v.mTime / clip.FrameRate, {v.mValue.x, v.mValue.y, v.mValue.z}});
                    }
                    clip.Tracks.push_back(std::move(track));
                }
                for (uint32_t c = 0; c < animation.mNumMorphMeshChannels; ++c)
                {
                    const auto&             channel     = *animation.mMorphMeshChannels[c];
                    const std::string       channelName = channel.mName.C_Str();
                    const ImportedMeshData* mesh        = nullptr;
                    // glTF weights address the node, including instances of a shared mesh.
                    // All primitives of that mesh share the same target order.
                    if (!gltfSource)
                        for (const auto& m : result.Meshes)
                            if (m.Name == channelName || (m.Node >= 0 && result.Nodes[m.Node].Name == channelName))
                            {
                                mesh = &m;
                                break;
                            }
                    if (!mesh)
                    {
                        // Assimp FBX names morph channels "node*primitiveIndex" for split material meshes.
                        auto       nodeName  = channelName;
                        size_t     primitive = 0;
                        const auto star      = channelName.find_last_of('*');
                        if (!gltfSource && star != std::string::npos && star + 1 < channelName.size())
                        {
                            char*      end  = nullptr;
                            const auto part = std::strtoul(channelName.c_str() + star + 1, &end, 10);
                            if (end && !*end)
                            {
                                nodeName  = channelName.substr(0, star);
                                primitive = size_t(part);
                            }
                        }
                        for (const auto& node : result.Nodes)
                            if (node.Name == nodeName && primitive < node.Meshes.size())
                            {
                                mesh = &result.Meshes[node.Meshes[primitive]];
                                break;
                            }
                    }
                    if (!mesh)
                        return AssetError {AssetErrorCode::InvalidData,
                                           "Unbound morph animation channel: " + channelName};
                    if (!channel.mNumKeys)
                        return AssetError {AssetErrorCode::InvalidData, "Empty morph animation channel"};
                    for (uint32_t k = 0; k < channel.mNumKeys; ++k)
                        for (uint32_t v = 0; v < channel.mKeys[k].mNumValuesAndWeights; ++v)
                            if (channel.mKeys[k].mValues[v] >= mesh->MorphTargets.size() ||
                                !std::isfinite(channel.mKeys[k].mWeights[v]))
                                return AssetError {AssetErrorCode::InvalidData,
                                                   "Invalid morph animation target or weight"};
                    for (uint32_t t = 0; t < mesh->MorphTargets.size(); ++t)
                    {
                        MorphAnimationTrack track;
                        track.ShapeKey = mesh->MorphTargets[t].Name;
                        for (uint32_t k = 0; k < channel.mNumKeys; ++k)
                        {
                            const auto& key   = channel.mKeys[k];
                            float       value = 0;
                            for (uint32_t v = 0; v < key.mNumValuesAndWeights; ++v)
                                if (key.mValues[v] == t)
                                    value = float(key.mWeights[v]);
                            track.Weight.Keys.push_back({key.mTime / clip.FrameRate, value});
                        }
                        auto found = std::find_if(clip.MorphTracks.begin(), clip.MorphTracks.end(), [&](const auto& v) {
                            return v.ShapeKey == track.ShapeKey;
                        });
                        if (found == clip.MorphTracks.end())
                            clip.MorphTracks.push_back(std::move(track));
                        else
                        {
                            if (found->Weight.KeyCount() != track.Weight.KeyCount())
                                return AssetError {AssetErrorCode::InvalidData, "Conflicting shared morph tracks"};
                            for (size_t k = 0; k < track.Weight.KeyCount(); ++k)
                                if (found->Weight.KeyTime(k) != track.Weight.KeyTime(k) ||
                                    std::abs(found->Weight.KeyValue(k) - track.Weight.KeyValue(k)) > 1e-6f)
                                    return AssetError {AssetErrorCode::InvalidData, "Conflicting shared morph tracks"};
                        }
                    }
                }
                // FBX takes can include preroll and keys outside the advertised span.
                // Preserve relative timing across channels by moving the whole take.
                if (extensionText == ".fbx")
                {
                    auto visit = [&](auto apply) {
                        for (auto& track : clip.Tracks)
                        {
                            for (auto& key : track.Translation.Keys)
                                apply(key.Time);
                            for (auto& key : track.Rotation.Keys)
                                apply(key.Time);
                            for (auto& key : track.Scale.Keys)
                                apply(key.Time);
                        }
                        for (auto& track : clip.MorphTracks)
                            for (auto& key : track.Weight.Keys)
                                apply(key.Time);
                    };
                    double start = 0;
                    visit([&](double time) { start = (std::min)(start, time); });
                    clip.Duration -= start;
                    visit([&](auto& time) {
                        time -= start;
                        clip.Duration = (std::max)(clip.Duration, double(time));
                    });
                }
                auto valid = ValidateAnimationClip(clip);
                if (auto* e = std::get_if<AssetError>(&valid))
                    return *e;
                result.Clips.push_back(std::move(clip));
            }
        }
        // Assimp's node-key representation drops glTF sampler interpolation. Restore the declared contract.
        if (gltfSource && !result.Clips.empty())
        {
            try
            {
                const auto& document   = gltf;
                const auto animations = document["animations"];
                for (size_t a = 0; a < result.Clips.size() && a < animations.size(); ++a)
                {
                    auto&      clip      = result.Clips[a];
                    const auto animation = animations[a];
                    for (const auto& channel : animation["channels"])
                    {
                        const auto node = channel["target"]["node"].as<size_t>();
                        const auto name =
                            document["nodes"][node]["name"].as<std::string>("nodes[" + std::to_string(node) + "]");
                        const auto sampler       = animation["samplers"][channel["sampler"].as<size_t>()];
                        const auto interpolation = sampler["interpolation"].as<std::string>("LINEAR");
                        const auto property      = channel["target"]["path"].as<std::string>();
                        if (property == "weights")
                        {
                            if (interpolation != "LINEAR" && interpolation != "STEP")
                                return AssetError {AssetErrorCode::InvalidData,
                                                   "Unsupported glTF morph interpolation: " + interpolation};
                            for (const auto& targetNode : result.Nodes)
                                if (targetNode.Name == name)
                                    for (auto meshIndex : targetNode.Meshes)
                                        for (const auto& key : result.Meshes[meshIndex].MorphTargets)
                                            for (auto& track : clip.MorphTracks)
                                                if (track.ShapeKey == key.Name)
                                                    track.Weight.Interpolation = interpolation == "STEP" ?
                                                                                     TrackInterpolation::Step :
                                                                                     TrackInterpolation::Linear;
                            continue;
                        }
                        if (interpolation != "LINEAR" && interpolation != "STEP")
                            return AssetError {AssetErrorCode::InvalidData,
                                               "Unsupported glTF animation interpolation: " + interpolation};
                        for (auto& track : clip.Tracks)
                            if (track.Joint == name)
                            {
                                const auto mode =
                                    interpolation == "STEP" ? TrackInterpolation::Step : TrackInterpolation::Linear;
                                if (property == "translation")
                                    track.Translation.Interpolation = mode;
                                else if (property == "scale")
                                    track.Scale.Interpolation = mode;
                                else if (property == "rotation")
                                    track.Rotation.Interpolation =
                                        mode == TrackInterpolation::Step ? mode : TrackInterpolation::Spherical;
                            }
                    }
                    double interval = std::numeric_limits<double>::max();
                    auto   rate     = [&](const auto& track) {
                        for (size_t k = 1; k < track.KeyCount(); ++k)
                            interval = std::min(interval, track.KeyTime(k) - track.KeyTime(k - 1));
                    };
                    for (const auto& track : clip.Tracks)
                    {
                        rate(track.Translation);
                        rate(track.Rotation);
                        rate(track.Scale);
                    }
                    clip.FrameRate = interval > 0 && interval < std::numeric_limits<double>::max() ? 1 / interval : 30;
                }
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidData,
                                   "Cannot read glTF animation metadata: " + std::string(e.what())};
            }
        }
        // Assimp names were needed through skin binding and interpolation recovery.
        // Persist original names and use the existing unambiguous path syntax for duplicate tracks.
        if (!originalNames.empty())
        {
            std::map<std::string, std::string> trackPaths;
            for (size_t i = 0; i < result.Nodes.size(); ++i)
            {
                auto& name = result.Nodes[i].Name;
                const auto found = originalNames.find(name);
                if (found == originalNames.end())
                    continue;
                if (result.Skeleton)
                {
                    auto& joint = result.Skeleton->Joints[i];
                    trackPaths.emplace(name, joint.Path);
                    joint.Name = found->second;
                }
                name = found->second;
            }
            for (auto& clip : result.Clips)
                for (auto& track : clip.Tracks)
                    if (const auto found = trackPaths.find(track.Joint); found != trackPaths.end())
                        track.Joint = found->second;
        }
        // The engine works in meters. FBX records its unit as centimeters per unit.
        double unit = 0;
        if (scene->mMetaData)
        {
            float single = 0;
            if (!scene->mMetaData->Get("UnitScaleFactor", unit) && scene->mMetaData->Get("UnitScaleFactor", single))
                unit = single;
        }
        if (std::isfinite(unit) && unit > 0 && unit != 100 && !result.Nodes.empty())
            ScaleModel(result, static_cast<float>(unit / 100.0));
        if (extensionText == ".fbx")
        {
            // Assimp folds the FBX percentage into color. Treat 100% white as
            // one candela for punctual sources or one lux for directional.
            for (unsigned index = 0; index < scene->mNumLights; ++index)
            {
                const auto&    light = *scene->mLights[index];
                ModelComponent item;
                switch (light.mType)
                {
                    case aiLightSource_POINT:
                        item.Type = ModelComponent::Kind::Point;
                        break;
                    case aiLightSource_DIRECTIONAL:
                        item.Type = ModelComponent::Kind::Directional;
                        break;
                    case aiLightSource_SPOT:
                        item.Type         = ModelComponent::Kind::Spot;
                        item.OuterDegrees = std::clamp(glm::degrees(light.mAngleOuterCone) * .5f, .1f, 89.f);
                        item.InnerDegrees =
                            std::clamp(glm::degrees(light.mAngleInnerCone) * .5f, 0.f, item.OuterDegrees);
                        break;
                    default:
                        continue;
                }
                const auto rgb = light.mColorDiffuse;
                item.Radiance  = {rgb.r, rgb.g, rgb.b};
                result.Components.emplace(light.mName.C_Str(), item);
            }
            const float meters = unit > 0 ? float(unit * .01) : 1.f;
            for (unsigned index = 0; index < scene->mNumCameras; ++index)
            {
                const auto&    camera = *scene->mCameras[index];
                ModelComponent item;
                item.Type            = ModelComponent::Kind::Camera;
                const float aspect   = camera.mAspect > 0 ? camera.mAspect : 1.f;
                item.VerticalDegrees = glm::degrees(2.f * std::atan(std::tan(camera.mHorizontalFOV) / aspect));
                if (camera.mClipPlaneNear > 0 && camera.mClipPlaneFar > camera.mClipPlaneNear)
                {
                    item.NearClip = camera.mClipPlaneNear * meters;
                    item.FarClip  = camera.mClipPlaneFar * meters;
                }
                result.Components.emplace(camera.mName.C_Str(), item);
            }
        }
        if (sourceNormals)
        {
            if (sourceGeometries.empty() || std::any_of(result.Meshes.begin(),
                                                        result.Meshes.end(),
                                                        [](const auto& mesh) { return mesh.SourceGeometry < 0; }))
                result.Warnings.push_back("mesh.smooth_normals: source identity unavailable; using weld smoothing");
            try
            {
                GenerateSourceNormals(result, sourceGeometries);
            }
            catch (const std::exception& error)
            {
                return AssetError {AssetErrorCode::InvalidData, error.what()};
            }
        }
        return result;
    }

    void ScaleModel(ImportedModelData& model, float scale)
    {
        // Scaling the root node scales the whole hierarchy (row-major: scale rows 0-2).
        for (auto& node : model.Nodes)
            if (node.Parent < 0)
                for (size_t i = 0; i < 12; ++i)
                    node.LocalTransform[i] *= scale;
        if (model.Skeleton)
        {
            const auto inverseScale = glm::scale(glm::mat4(1), glm::vec3(1 / scale));
            for (auto& j : model.Skeleton->Joints)
            {
                j.InverseBind *= inverseScale;
                if (j.Parent < 0)
                {
                    j.RestLocal.Translation *= scale;
                    j.RestLocal.Scale *= scale;
                    j.BindLocal.Translation *= scale;
                    j.BindLocal.Scale *= scale;
                    for (auto& clip : model.Clips)
                        for (auto& track : clip.Tracks)
                            if (track.Joint == j.Path || track.Joint == j.Name)
                            {
                                for (auto& k : track.Translation.Keys)
                                    k.Value *= scale;
                                for (auto& k : track.Scale.Keys)
                                    k.Value *= scale;
                            }
                }
            }
            for (auto& mesh : model.Meshes)
                mesh.BindToModel = glm::scale(glm::mat4(1), glm::vec3(scale)) * mesh.BindToModel;
        }
    }

    std::variant<ImportedModelData, AssetError>
    ParseModelCpu(const std::filesystem::path& path, std::optional<bool> recomputeMorphNormals, bool sourceNormals)
    {
        return ParseModelCpuImpl(path, nullptr, recomputeMorphNormals, sourceNormals);
    }

    std::variant<ImportedModelData, AssetError> ParseModelCpu(const std::filesystem::path&              path,
                                                              const std::vector<std::filesystem::path>& allowedFiles,
                                                              std::optional<bool> recomputeMorphNormals,
                                                              bool                sourceNormals)
    {
        if (allowedFiles.empty() || allowedFiles.size() > 1024)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid model input set size"};
        std::vector<std::filesystem::path> normalized;
        normalized.reserve(allowedFiles.size());
        for (const auto& file : allowedFiles)
        {
            if (file.empty())
                return AssetError {AssetErrorCode::InvalidArgument, "Empty model input path"};
            normalized.push_back(std::filesystem::absolute(file).lexically_normal());
        }
        return ParseModelCpuImpl(path, &normalized, recomputeMorphNormals, sourceNormals);
    }
    std::variant<ImportedModelData, AssetError> InspectModelCpu(const std::filesystem::path& path)
    {
        return ParseModelCpuImpl(path, nullptr, {}, false, true);
    }
    std::variant<ImportedModelData, AssetError> DiscoverModelCpuInputs(const std::filesystem::path& path)
    {
        return ParseModelCpuImpl(path, nullptr, {}, false, false, true);
    }
    std::variant<std::filesystem::path, AssetError> ResolveModelTexture(const std::filesystem::path& modelFile,
                                                                        const std::string&           reference)
    {
        namespace fs           = std::filesystem;
        std::string normalized = reference;
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        if (normalized.empty() || normalized.size() > 4096 || normalized.find('\0') != std::string::npos)
            return AssetError {AssetErrorCode::InvalidData, "Invalid model texture reference"};
        const auto      referenced = fs::u8path(normalized);
        const auto      directory  = modelFile.parent_path();
        std::error_code error;
        // Authoring tools often store absolute paths from another machine, so an
        // absolute reference falls back to its file name next to the model.
        std::vector<fs::path> candidates;
        if (!referenced.is_absolute() && !referenced.has_root_name() && !referenced.has_root_directory())
            candidates.push_back((directory / referenced).lexically_normal());
        candidates.push_back((directory / referenced.filename()).lexically_normal());
        // Exact spelling wins when the file system has distinct names differing only by case.
        const auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
            });
            return text;
        };
        const auto resolveSpelling = [&](const fs::path& candidate) -> fs::path {
            const auto relative = candidate.lexically_relative(directory);
            if (relative.empty() || *relative.begin() == "..")
                return {};
            auto actual = directory;
            for (const auto& part : relative)
            {
                fs::path   match;
                const auto wanted  = lower(part.u8string());
                auto       entries = fs::directory_iterator(actual.empty() ? fs::path(".") : actual, error);
                for (const auto end = fs::directory_iterator(); !error && entries != end; entries.increment(error))
                {
                    const auto name = entries->path().filename();
                    if (name == part)
                    {
                        match = name;
                        break;
                    }
                    if (lower(name.u8string()) == wanted && (match.empty() || name < match))
                        match = name;
                }
                if (match.empty())
                    return {};
                actual /= match;
            }
            return fs::is_regular_file(fs::symlink_status(actual, error)) ? actual : fs::path {};
        };
        for (const auto& candidate : candidates)
        {
#ifndef _WIN32
            if (fs::is_regular_file(fs::symlink_status(candidate, error)))
                return candidate;
#endif
            // Compare the complete relative path first. On case-insensitive file systems,
            // also recover the directory entries' spelling for dependency identity.
            const auto actual = resolveSpelling(candidate);
            if (!actual.empty())
                return actual;
#ifdef _WIN32
            // Existing explicit paths outside the model directory still resolve normally.
            if (fs::is_regular_file(fs::symlink_status(candidate, error)))
            {
                const auto canonical = fs::canonical(candidate, error);
                if (!error)
                    return canonical;
            }
#endif
        }

        // Case-insensitive file name search below the model directory (bounded).
        const auto            wanted = lower(referenced.filename().u8string());
        std::vector<fs::path> matches;
        size_t                visited = 0;
        for (fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied, error), end;
             !error && it != end && visited < 20000;
             it.increment(error), ++visited)
        {
            if (it.depth() > 4)
                it.disable_recursion_pending();
            if (it->is_regular_file(error) && !it->is_symlink(error) &&
                lower(it->path().filename().u8string()) == wanted)
                matches.push_back(it->path().lexically_normal());
        }
        if (matches.empty())
            return AssetError {AssetErrorCode::NotFound, "Model texture not found: " + reference};
        // Deterministic choice: the shallowest, then lexicographically first match.
        std::sort(matches.begin(), matches.end(), [](const fs::path& a, const fs::path& b) {
            const auto da = std::distance(a.begin(), a.end()), db = std::distance(b.begin(), b.end());
            return da != db ? da < db : a < b;
        });
        return matches.front();
    }
} // namespace Kans
