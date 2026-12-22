#include "kspch.h"
#include "ModelProduct.h"
#include "MaterialBindingRecipe.h"
#include "MaterialRenderStateYaml.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <yaml-cpp/yaml.h>

namespace Kans
{
    namespace
    {
        constexpr size_t kMaximumBytes = 64 * 1024 * 1024;
        constexpr size_t kMaximumItems = 1000000;

        bool ValidName(const std::string& name) { return name.size() <= 4096 && name.find('\0') == std::string::npos; }

        template<size_t N>
        bool Finite(const std::array<float, N>& values)
        {
            return std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); });
        }

        template<size_t N>
        void EmitFloats(YAML::Emitter& out, const std::array<float, N>& values)
        {
            out << YAML::Flow << YAML::BeginSeq;
            for (float value : values)
                out << value;
            out << YAML::EndSeq;
        }

        template<size_t N>
        bool ReadFloats(const YAML::Node& node, std::array<float, N>& values)
        {
            if (!node.IsSequence() || node.size() != N)
                return false;
            for (size_t i = 0; i < N; ++i)
            {
                const auto value = node[i];
                if (!value.IsScalar())
                    return false;
                const auto& text   = value.Scalar();
                const auto  end    = text.data() + text.size();
                const auto  parsed = std::from_chars(text.data(), end, values[i]);
                if (parsed.ec != std::errc {} || parsed.ptr != end)
                    values[i] = value.as<float>(); // Preserve YAML's accepted scalar forms.
            }
            return Finite(values);
        }

        std::variant<YAML::Node, AssetError>
        ReadRoot(const std::byte* bytes, size_t size, const char* magic, uint32_t maximumVersion = 1)
        {
            if (!bytes || !size || size > kMaximumBytes)
                return AssetError {AssetErrorCode::InvalidData, "Invalid model/material Product size"};
            auto documents = YAML::LoadAll(std::string(reinterpret_cast<const char*>(bytes), size));
            if (documents.size() != 1)
                return AssetError {AssetErrorCode::InvalidData, "Product must contain exactly one document"};
            auto root = documents.front();
            if (!root.IsMap() || !root["magic"].IsScalar() || root["magic"].as<std::string>() != magic ||
                !root["version"].IsScalar())
                return AssetError {AssetErrorCode::InvalidData, "Invalid model/material Product header"};
            if (!root["version"].as<uint32_t>() || root["version"].as<uint32_t>() > maximumVersion)
                return AssetError {AssetErrorCode::UnsupportedVersion, "Unsupported model/material Product version"};
            return root;
        }

        std::variant<std::vector<std::byte>, AssetError> Finish(const YAML::Emitter& out)
        {
            if (!out.good() || out.size() > kMaximumBytes)
                return AssetError {AssetErrorCode::InvalidData,
                                   "Cannot encode model/material Product within size limit"};
            std::vector<std::byte> bytes(out.size());
            std::memcpy(bytes.data(), out.c_str(), bytes.size());
            return bytes;
        }

        bool ValidMaterial(const MaterialData& data)
        {
            return std::holds_alternative<std::monostate>(ValidateMaterialData(data));
        }

        std::variant<std::string, AssetError> RecipeText(const MaterialBindingRecipe& recipe)
        {
            auto encoded = EncodeMaterialBindingRecipe(recipe);
            if (auto error = std::get_if<AssetError>(&encoded))
                return *error;
            const auto& bytes = std::get<std::vector<std::byte>>(encoded);
            std::string text;
            text.reserve(bytes.size() * 2);
            constexpr char digits[] = "0123456789abcdef";
            for (auto byte : bytes)
            {
                auto value = std::to_integer<unsigned char>(byte);
                text.push_back(digits[value >> 4]);
                text.push_back(digits[value & 15]);
            }
            return text;
        }

        std::variant<MaterialBindingRecipe, AssetError> ReadRecipe(const YAML::Node& node)
        {
            if (!node.IsScalar())
                return AssetError {AssetErrorCode::InvalidData, "Material recipe must be a hex scalar"};
            const auto& text = node.Scalar();
            if (text.size() < 32 || text.size() > 2 * 1024 * 1024 || text.size() % 2)
                return AssetError {AssetErrorCode::InvalidData, "Invalid Material recipe size"};
            const auto nibble = [](char value) -> int {
                if (value >= '0' && value <= '9')
                    return value - '0';
                if (value >= 'a' && value <= 'f')
                    return value - 'a' + 10;
                return -1;
            };
            std::vector<std::byte> bytes;
            bytes.reserve(text.size() / 2);
            for (size_t i = 0; i < text.size(); i += 2)
            {
                auto high = nibble(text[i]), low = nibble(text[i + 1]);
                if (high < 0 || low < 0)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid Material recipe hex"};
                bytes.push_back(std::byte((high << 4) | low));
            }
            return DecodeMaterialBindingRecipe(bytes.data(), bytes.size());
        }

        bool ValidModel(const ModelData& data)
        {
            if (data.Nodes.empty() || data.Nodes.size() > kMaximumItems)
                return false;
            size_t bindings = 0;
            for (size_t i = 0; i < data.Nodes.size(); ++i)
            {
                const auto& node = data.Nodes[i];
                if (!ValidName(node.Name) || !Finite(node.LocalTransform) ||
                    (i == 0 ? node.Parent != -1 : node.Parent < 0 || uint64_t(node.Parent) >= i))
                    return false;
                if (node.Meshes.size() > kMaximumItems - bindings)
                    return false;
                bindings += node.Meshes.size();
                for (const auto& id : node.Meshes)
                    if (!id.IsValid())
                        return false;
            }
            if (data.SectionIdentities.size() > kMaximumItems)
                return false;
            std::unordered_map<AssetID, uint32_t> nextSection;
            for (const auto& identity : data.SectionIdentities)
                if (identity.ObjectKey.empty() || !ValidName(identity.ObjectKey) || !identity.OldMesh.IsValid() ||
                    !identity.Mesh.IsValid() || identity.Section >= kMaximumItems ||
                    identity.Section != nextSection[identity.Mesh]++)
                    return false;
            return true;
        }
    } // namespace

    std::variant<std::vector<std::byte>, AssetError> EncodeMaterialProduct(const MaterialData& data)
    {
        if (!ValidMaterial(data))
            return AssetError {AssetErrorCode::InvalidData, "Invalid material Product data"};
        std::string recipe;
        if (data.Bindings)
        {
            auto encoded = RecipeText(*data.Bindings);
            if (auto error = std::get_if<AssetError>(&encoded))
                return *error;
            recipe = std::get<std::string>(std::move(encoded));
        }
        YAML::Emitter out;
        out.SetFloatPrecision(9);
        out << YAML::BeginMap << YAML::Key << "magic" << YAML::Value << "KMAT" << YAML::Key << "version" << YAML::Value
            << 4 << YAML::Key << "name" << YAML::Value << data.Name << YAML::Key << "base_color" << YAML::Value;
        EmitFloats(out, data.BaseColor);
        out << YAML::Key << "metallic" << YAML::Value << data.Metallic << YAML::Key << "roughness" << YAML::Value
            << data.Roughness << YAML::Key << "textures" << YAML::Value << YAML::BeginSeq;
        for (const auto& texture : data.Textures)
            out << YAML::BeginMap << YAML::Key << "semantic" << YAML::Value << texture.Semantic << YAML::Key << "uv"
                << YAML::Value << texture.UVChannel << YAML::Key << "asset" << YAML::Value << texture.Texture.ToString()
                << YAML::EndMap;
        out << YAML::EndSeq;
        if (data.Shader.IsValid())
            out << YAML::Key << "shader" << YAML::Value << data.Shader.ToString();
        if (data.Bindings)
            out << YAML::Key << "bindings" << YAML::Value << YAML::DoubleQuoted << recipe;
        EmitMaterialRenderState(out, data.Render);
        if (!data.DisabledPasses.empty())
        {
            out << YAML::Key << "disabled_passes" << YAML::Value << YAML::Flow << YAML::BeginSeq;
            for (const auto& name : data.DisabledPasses)
                out << name;
            out << YAML::EndSeq;
        }
        out << YAML::EndMap;
        return Finish(out);
    }

    std::variant<MaterialData, AssetError> DecodeMaterialProduct(const std::byte* bytes, size_t size)
    {
        try
        {
            auto loaded = ReadRoot(bytes, size, "KMAT", 4);
            if (const auto* error = std::get_if<AssetError>(&loaded))
                return *error;
            const auto& root          = std::get<YAML::Node>(loaded);
            const auto  version       = root["version"].as<uint32_t>();
            const bool  shaderVersion = version == 4 ? bool(root["shader"]) : version >= 2;
            const bool  recipeVersion = version == 4 ? bool(root["bindings"]) : version == 3;
            if (root.size() != (version == 4  ? 8 + size_t(shaderVersion) + size_t(recipeVersion) +
                                                    size_t(bool(root["disabled_passes"])) :
                                version == 3  ? 9 :
                                shaderVersion ? 8 :
                                                7) ||
                !root["textures"].IsSequence() || root["textures"].size() > kMaximumItems)
                return AssetError {AssetErrorCode::InvalidData, "Invalid material Product fields"};
            MaterialData data;
            if (auto disabled = root["disabled_passes"])
            {
                if (!disabled.IsSequence() || disabled.size() > 32)
                    throw std::runtime_error("invalid disabled_passes");
                data.DisabledPasses = disabled.as<std::vector<std::string>>();
            }
            if (version == 4)
            {
                if (!root["render"])
                    return AssetError {AssetErrorCode::InvalidData, "Missing material render state"};
                data.Render = ReadMaterialRenderState(root["render"]);
            }
            if (recipeVersion)
            {
                auto recipe = ReadRecipe(root["bindings"]);
                if (auto error = std::get_if<AssetError>(&recipe))
                    return *error;
                data.Bindings = std::get<MaterialBindingRecipe>(std::move(recipe));
            }
            if (shaderVersion)
            {
                data.Shader = AssetID::FromString(root["shader"].as<std::string>());
                if (!data.Shader.IsValid())
                    return AssetError {AssetErrorCode::InvalidData, "Invalid material Shader reference"};
            }
            data.Name = root["name"].as<std::string>();
            if (!ReadFloats(root["base_color"], data.BaseColor))
                return AssetError {AssetErrorCode::InvalidData, "Invalid material color"};
            data.Metallic  = root["metallic"].as<float>();
            data.Roughness = root["roughness"].as<float>();
            for (const auto& texture : root["textures"])
            {
                if (!texture.IsMap() || texture.size() != 3)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid material texture binding"};
                data.Textures.push_back({texture["semantic"].as<uint32_t>(),
                                         texture["uv"].as<uint32_t>(),
                                         AssetID::FromString(texture["asset"].as<std::string>())});
            }
            if (!ValidMaterial(data))
                return AssetError {AssetErrorCode::InvalidData, "Invalid material Product values"};
            return data;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData,
                               "Cannot decode material Product: " + std::string(error.what())};
        }
    }

    std::variant<std::vector<std::byte>, AssetError> EncodeModelProduct(const ModelData& data)
    {
        if (!ValidModel(data))
            return AssetError {AssetErrorCode::InvalidData, "Invalid model Product data"};
        YAML::Emitter out;
        out.SetFloatPrecision(9);
        const bool components = std::any_of(
            data.Entities.begin(), data.Entities.end(), [](const auto& node) { return node.Component.has_value(); });
        const bool nested = std::any_of(
            data.Entities.begin(), data.Entities.end(), [](const auto& node) { return node.Prefab.IsValid(); });
        const bool animated = data.Skeleton.IsValid() || !data.AnimationClips.empty();
        out << YAML::BeginMap << YAML::Key << "magic" << YAML::Value << "KMOD" << YAML::Key << "version" << YAML::Value
            << (std::any_of(data.Entities.begin(), data.Entities.end(), [](const auto& n) {
                    return n.SourceEntity || !n.Scripts.empty();
                }) ? 8 : components ? 7 :
                nested     ? 6 :
                animated   ? 5 :
                             3)
            << YAML::Key << "nodes" << YAML::Value << YAML::BeginSeq;
        for (const auto& node : data.Nodes)
        {
            out << YAML::BeginMap << YAML::Key << "name" << YAML::Value << node.Name << YAML::Key << "parent"
                << YAML::Value << node.Parent << YAML::Key << "transform" << YAML::Value;
            EmitFloats(out, node.LocalTransform);
            out << YAML::Key << "key" << YAML::Value << node.Key;
            out << YAML::Key << "meshes" << YAML::Value << YAML::BeginSeq;
            for (const auto& mesh : node.Meshes)
                out << mesh.ToString();
            out << YAML::EndSeq << YAML::EndMap;
        }
        out << YAML::EndSeq << YAML::Key << "section_identities" << YAML::Value << YAML::BeginSeq;
        for (const auto& identity : data.SectionIdentities)
            out << YAML::BeginMap << YAML::Key << "object_key" << YAML::Value << identity.ObjectKey << YAML::Key
                << "old_mesh" << YAML::Value << identity.OldMesh.ToString() << YAML::Key << "mesh" << YAML::Value
                << identity.Mesh.ToString() << YAML::Key << "section" << YAML::Value << identity.Section
                << YAML::EndMap;
        out << YAML::EndSeq << YAML::Key << "entities" << YAML::Value << YAML::BeginSeq;
        const auto            entities = data.Entities.empty() ? BuildPrefabEntities(data) : data.Entities;
        std::set<std::string> keys;
        for (size_t i = 0; i < entities.size(); ++i)
        {
            const auto& node = entities[i];
            if (node.Key.empty() || !ValidName(node.Key) || !keys.insert(node.Key).second ||
                !Finite(node.LocalTransform) || node.Parent < -1 || node.Parent >= int64_t(i))
                return AssetError {AssetErrorCode::InvalidData, "Invalid prefab entity identity/hierarchy"};
            out << YAML::BeginMap << YAML::Key << "key" << YAML::Value << node.Key << YAML::Key << "name" << YAML::Value
                << node.Name << YAML::Key << "parent" << YAML::Value << node.Parent << YAML::Key << "transform"
                << YAML::Value;
            EmitFloats(out, node.LocalTransform);
            out << YAML::Key << "mesh" << YAML::Value << (node.Mesh.IsValid() ? node.Mesh.ToString() : "") << YAML::Key
                << "section" << YAML::Value << (node.Section ? int64_t(*node.Section) : -1) << YAML::Key << "materials"
                << YAML::Value << YAML::BeginSeq;
            for (auto material : node.Materials)
                out << (material.IsValid() ? material.ToString() : "");
            out << YAML::EndSeq;
            if (node.SourceEntity)
                out << YAML::Key << "sourceEntity" << YAML::Value << node.SourceEntity;
            if (!node.Scripts.empty())
            {
                out << YAML::Key << "scripts" << YAML::Value << YAML::BeginSeq;
                for (const auto& entry : node.Scripts)
                    out << YAML::BeginMap << YAML::Key << "InstanceID" << YAML::Value << entry.InstanceID
                        << YAML::Key << "ClassName" << YAML::Value << entry.ClassName
                        << YAML::Key << "Enabled" << YAML::Value << entry.Enabled
                        << YAML::Key << "Fields" << YAML::Value << YAML::Node(entry.Fields) << YAML::EndMap;
                out << YAML::EndSeq;
            }
            if (node.Component)
            {
                const auto& c = *node.Component;
                out << YAML::Key << "component" << YAML::Value << YAML::BeginMap << YAML::Key << "kind" << YAML::Value
                    << int(c.Type) << YAML::Key << "radiance" << YAML::Value;
                EmitFloats(out, c.Radiance);
                if (c.Type == ModelComponent::Kind::Directional)
                    out << YAML::Key << "directionalShadows" << YAML::Value << c.DirectionalShadows;
                out << YAML::Key << "cone" << YAML::Value;
                EmitFloats(out, std::array<float, 2> {c.InnerDegrees, c.OuterDegrees});
                out << YAML::Key << "projection" << YAML::Value;
                EmitFloats(out, std::array<float, 3> {c.VerticalDegrees, c.NearClip, c.FarClip});
                out << YAML::EndMap;
            }
            if (node.Prefab.IsValid())
                out << YAML::Key << "prefab" << YAML::Value << node.Prefab.ToString();
            out << YAML::EndMap;
        }
        out << YAML::EndSeq;
        if (animated)
        {
            out << YAML::Key << "skeleton" << YAML::Value << data.Skeleton.ToString();
            out << YAML::Key << "clips" << YAML::Value << YAML::BeginSeq;
            for (auto clip : data.AnimationClips)
                out << clip.ToString();
            out << YAML::EndSeq;
        }
        out << YAML::EndMap;
        return Finish(out);
    }

    std::variant<ModelData, AssetError> DecodeModelProduct(const std::byte* bytes, size_t size)
    {
        try
        {
            auto loaded = ReadRoot(bytes, size, "KMOD", 8);
            if (const auto* error = std::get_if<AssetError>(&loaded))
                return *error;
            const auto& root = std::get<YAML::Node>(loaded);
            const auto  version = root["version"].as<uint32_t>();
            if (version != 2 && version != 3 && version != 5 && version != 6 && version != 7 && version != 8)
                return AssetError {AssetErrorCode::UnsupportedVersion, "Unsupported Model Product version"};
            const bool animated = version == 5 || (version >= 6 && root["skeleton"]);
            if (root.size() != (animated     ? 7u :
                                version >= 3 ? 5u :
                                               4u) ||
                !root["section_identities"].IsSequence() || root["section_identities"].size() > kMaximumItems ||
                !root["nodes"].IsSequence() || root["nodes"].size() > kMaximumItems)
                return AssetError {AssetErrorCode::InvalidData, "Invalid model Product fields"};
            ModelData data;
            if (animated)
            {
                data.Skeleton = AssetID::FromString(root["skeleton"].as<std::string>());
                if (!data.Skeleton.IsValid() || !root["clips"].IsSequence() || root["clips"].size() > 65536)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid model skeleton/clips"};
                for (const auto& value : root["clips"])
                {
                    auto id = AssetID::FromString(value.as<std::string>());
                    if (!id.IsValid())
                        return AssetError {AssetErrorCode::InvalidData, "Invalid model clip"};
                    data.AnimationClips.push_back(id);
                }
            }
            size_t    bindings = 0;
            for (const auto& input : root["nodes"])
            {
                if (!input.IsMap() || input.size() != (version >= 3 ? 5u : 4u) || !input["meshes"].IsSequence() ||
                    input["meshes"].size() > kMaximumItems - bindings)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid model node fields"};
                ModelNodeData node;
                node.Name   = input["name"].as<std::string>();
                node.Parent = input["parent"].as<int64_t>();
                if (version >= 3)
                    node.Key = input["key"].as<std::string>();
                if (!ReadFloats(input["transform"], node.LocalTransform))
                    return AssetError {AssetErrorCode::InvalidData, "Invalid model node transform"};
                for (const auto& mesh : input["meshes"])
                    node.Meshes.push_back(AssetID::FromString(mesh.as<std::string>()));
                bindings += node.Meshes.size();
                data.Nodes.push_back(std::move(node));
            }
            for (const auto& input : root["section_identities"])
            {
                if (!input.IsMap() || input.size() != 4)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid model section identity fields"};
                data.SectionIdentities.push_back({input["object_key"].as<std::string>(),
                                                  AssetID::FromString(input["old_mesh"].as<std::string>()),
                                                  AssetID::FromString(input["mesh"].as<std::string>()),
                                                  input["section"].as<uint32_t>()});
            }
            if (version >= 3)
            {
                const auto entities = root["entities"];
                if (!entities.IsSequence() || entities.size() > kMaximumItems || entities.size() == 0)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid prefab entities"};
                std::set<std::string> keys;
                for (const auto& input : entities)
                {
                    if (!input.IsMap() ||
                        input.size() !=
                            7 + size_t(version >= 8 && input["scripts"]) + size_t(version >= 8 && input["sourceEntity"]) +
                            size_t(version >= 6 && input["prefab"]) + size_t(version >= 7 && input["component"]) ||
                        !input["materials"].IsSequence() || input["materials"].size() > kMaximumItems)
                        return AssetError {AssetErrorCode::InvalidData, "Invalid prefab entity fields"};
                    PrefabNodeData node;
                    if (version >= 8)
                    {
                        node.SourceEntity = input["sourceEntity"].as<uint64_t>(0);
                        std::set<uint64_t> slots;
                        if (input["scripts"] && (!input["scripts"].IsSequence() || input["scripts"].size() > kMaximumItems))
                            return AssetError {AssetErrorCode::InvalidData, "Invalid prefab scripts"};
                        for (auto script : input["scripts"] ? input["scripts"] : YAML::Node(YAML::NodeType::Sequence))
                        {
                            auto id = script["InstanceID"].as<uint64_t>();
                            if (!id || !slots.insert(id).second)
                                return AssetError {AssetErrorCode::InvalidData, "Invalid prefab script slot"};
                            node.Scripts.push_back({script["ClassName"].as<std::string>(), script["Enabled"].as<bool>(),
                                id, script["Fields"].as<std::map<std::string, std::string>>()});
                        }
                    }
                    node.Key        = input["key"].as<std::string>();
                    node.Name       = input["name"].as<std::string>();
                    node.Parent     = input["parent"].as<int64_t>();
                    const auto mesh = input["mesh"].as<std::string>();
                    node.Mesh       = AssetID::FromString(mesh);
                    auto section    = input["section"].as<int64_t>();
                    if (node.Key.empty() || !ValidName(node.Key) || !ValidName(node.Name) ||
                        !keys.insert(node.Key).second || node.Parent < -1 ||
                        node.Parent >= int64_t(data.Entities.size()) ||
                        !ReadFloats(input["transform"], node.LocalTransform) ||
                        (!mesh.empty() && !node.Mesh.IsValid()) || section < -1 || section >= int64_t(kMaximumItems) ||
                        (section >= 0 && !node.Mesh.IsValid()))
                        return AssetError {AssetErrorCode::InvalidData, "Invalid prefab entity values"};
                    if (section >= 0)
                        node.Section = uint32_t(section);
                    for (const auto& value : input["materials"])
                    {
                        const auto text = value.as<std::string>();
                        const auto id   = AssetID::FromString(text);
                        if (!text.empty() && !id.IsValid())
                            return AssetError {AssetErrorCode::InvalidData, "Invalid prefab material"};
                        node.Materials.push_back(id);
                    }
                    if (version >= 6 && input["prefab"])
                    {
                        node.Prefab = AssetID::FromString(input["prefab"].as<std::string>());
                        if (!node.Prefab.IsValid())
                            return AssetError {AssetErrorCode::InvalidData, "Invalid nested prefab reference"};
                    }
                    if (version >= 7 && input["component"])
                    {
                        const auto           value = input["component"];
                        const int            kind  = value["kind"].as<int>();
                        auto&                c     = node.Component.emplace();
                        std::array<float, 2> cone {};
                        std::array<float, 3> projection {};
                        if (kind < 0 || kind > 3 || !ReadFloats(value["radiance"], c.Radiance) ||
                            !ReadFloats(value["cone"], cone) || !ReadFloats(value["projection"], projection) ||
                            cone[0] < 0 || cone[1] < cone[0] || cone[1] >= 90 || projection[0] <= 0 ||
                            projection[0] >= 180 || projection[1] <= 0 || projection[2] <= projection[1])
                            return AssetError {AssetErrorCode::InvalidData, "Invalid prefab camera or light"};
                        c.Type            = ModelComponent::Kind(kind);
                        if (c.Type == ModelComponent::Kind::Directional)
                            c.DirectionalShadows = value["directionalShadows"].as<bool>(false);
                        c.InnerDegrees    = cone[0];
                        c.OuterDegrees    = cone[1];
                        c.VerticalDegrees = projection[0];
                        c.NearClip        = projection[1];
                        c.FarClip         = projection[2];
                    }
                    data.Entities.push_back(std::move(node));
                }
            }
            if (!ValidModel(data))
                return AssetError {AssetErrorCode::InvalidData, "Invalid model node hierarchy or references"};
            return data;
        }
        catch (const YAML::Exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData,
                               "Cannot decode model Product: " + std::string(error.what())};
        }
    }
} // namespace Kans
