#include "kspch.h"
#include "AuthoredPrefab.h"
#include <cstring>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Product/ModelProduct.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "../../../vendor/json/single_include/nlohmann/json.hpp"
#include "Entity.h"
#include "SceneAssetReferences.h"
#include "SceneSerializer.h"

namespace Kans
{
    namespace
    {
        constexpr size_t   ByteLimit   = 64 * 1024 * 1024;
        constexpr size_t   ObjectLimit = 16384;
        constexpr uint32_t Magic       = 0x4246504b;

        AssetError Invalid(const std::string& message) { return {AssetErrorCode::InvalidData, message}; }

        void Check(bool valid, const std::string& message)
        {
            if (!valid)
                throw std::runtime_error(message);
        }

        std::variant<std::string, AssetError> ReadSource(const ImportContext& context)
        {
            auto bytes = ReadProductFile(context.SourceFile, ByteLimit);
            if (auto error = std::get_if<AssetError>(&bytes))
                return *error;
            const auto& data = std::get<std::vector<std::byte>>(bytes);
            return std::string(reinterpret_cast<const char*>(data.data()), data.size());
        }

        PrefabResult ReadDefinition(const ImportContext& context)
        {
            auto source = ReadSource(context);
            if (auto error = std::get_if<AssetError>(&source))
                return *error;
            return ParsePrefabSource(std::get<std::string>(source));
        }
    } // namespace

    static PrefabResult ReadPrefab(const std::string& text, const Scene* original)
    {
        try
        {
            Check(!text.empty() && text.size() <= ByteLimit && text.find('\0') == std::string::npos,
                  "Empty or invalid prefab, or larger than 64 MiB");
            const auto documents = YAML::LoadAll(text);
            Check(documents.size() == 1, "Expected one prefab document");
            const YAML::Node source = documents.front();
            ValidateSceneGraph(source);
            Check(source.IsMap(), "Expected a prefab mapping");
            Check(!source["Base"], "Prefab variants are not supported yet");
            std::set<std::string> keys {"Version", "Prefab", "Root", "Entities", "Targets"};
            for (const auto& item : source)
                Check(keys.erase(item.first.Scalar()) == 1, "Unknown or repeated prefab key " + item.first.Scalar());
            Check(source["Version"].as<unsigned>() == 1, "Unsupported prefab version");
            AuthoredPrefabData data;
            data.Root             = source["Root"].as<uint64_t>();
            data.Name             = source["Prefab"].as<std::string>();
            const YAML::Node rows = source["Entities"];
            Check(data.Root && !data.Name.empty() && rows.IsSequence() && rows.size() && rows.size() <= ObjectLimit,
                  "Expected one named prefab with 1 to 16384 objects");
            std::map<uint64_t, unsigned> depths;
            ModelData                    hierarchy;
            std::map<uint64_t, int64_t>  indices;
            for (const YAML::Node row : rows)
            {
                const auto id = row["Entity"].as<uint64_t>();
                Check(id && !depths.count(id), "Repeated or zero object number");
                Check(!row["PrefabOwnedComponent"] && !row["NativeScriptComponent"],
                      "Generated ownership and native scripts cannot be saved in a prefab");
                unsigned depth = 1;
                if (depths.empty())
                    Check(id == data.Root && !row["Parent"], "The first object must be the only prefab root");
                else
                {
                    const auto parent = row["Parent"].as<uint64_t>();
                    Check(depths.count(parent) != 0, "The parent must precede its child");
                    depth += depths.at(parent);
                    Check(depth <= 256, "Prefab hierarchy exceeds 256 levels");
                }
                depths[id]  = depth;
                indices[id] = int64_t(data.Order.size()) - 1;
                data.Order.push_back(id);
                if (id != data.Root)
                {
                    auto& node        = hierarchy.Entities.emplace_back();
                    node.Key          = "p" + std::to_string(id);
                    node.Name         = row["TagComponent"]["Tag"].as<std::string>();
                    node.SourceEntity = id;
                    node.Parent       = indices.at(row["Parent"].as<uint64_t>());
                }
                if (const YAML::Node link = row["PrefabInstanceComponent"])
                {
                    const auto target = AssetID::FromString(link["Prefab"].as<std::string>());
                    const auto type =
                        link["Kind"].as<std::string>("Model") == "Authored" ? AssetType::Prefab : AssetType::Model;
                    Check(id != data.Root,
                          "Place a linked prefab under a new root. Prefab variants are not supported yet.");
                    Check(target.IsValid(), "Invalid nested prefab link");
                    Check(data.Dependencies.emplace(target, type).first->second == type, "Conflicting prefab types");
                    data.Links.push_back(target);
                    if (id != data.Root)
                        hierarchy.Entities.back().Prefab = target;
                }
                if (const YAML::Node scripts = row["ScriptComponent"])
                    for (const YAML::Node entry : scripts["Entries"])
                        Check(!entry["Patch"] && !entry["OverrideEnabled"], "Script patches belong in overrides");
            }
            if (const YAML::Node aliases = source["Targets"])
            {
                Check(aliases.IsMap() && aliases.size() <= ObjectLimit, "Invalid nested prefab targets");
                std::set<std::vector<std::string>> destinations;
                for (const auto& entry : aliases)
                {
                    const auto number = entry.first.as<uint64_t>();
                    const auto path   = entry.second.as<std::vector<std::string>>();
                    Check(number && !depths.count(number) && path.size() >= 2 && path.size() <= 16 &&
                              destinations.insert(path).second && data.Targets.emplace(number, path).second,
                          "Repeated or invalid nested prefab target");
                    for (const auto& key : path)
                        Check(!key.empty() && key.size() <= 4096, "Invalid nested prefab target key");
                }
            }
            YAML::Node doc;
            doc["Version"]     = 1;
            doc["Scene"]       = data.Name;
            doc["PostProcess"] = YAML::Node(YAML::NodeType::Map);
            doc["Entities"]    = rows;
            // Plugin code runs on the scene thread. Keep its original payload for expansion.
            YAML::Node validation = doc;
            for (const YAML::Node row : rows)
                if (!original && row["PluginComponents"])
                {
                    validation.reset(YAML::Clone(doc));
                    for (YAML::Node item : validation["Entities"])
                        item.remove("PluginComponents");
                    break;
                }
            auto decoded = SceneSerializer::DeserializeNodeChecked(validation, true);
            if (auto error = std::get_if<AssetError>(&decoded))
                return *error;
            auto scene = std::get<Ref<Scene>>(decoded);
            for (const auto& [id, depth] : depths)
            {
                auto object = scene->GetEntityByUUID(id);
                if (object.HasComponent<PrefabAttachmentComponent>())
                {
                    const auto& link   = object.GetComponent<PrefabAttachmentComponent>();
                    auto        parent = scene->GetParent(object);
                    Check(parent && parent.HasComponent<PrefabInstanceComponent>() &&
                              parent.GetUUID() == (link.Ancestors.empty() ? link.Instance : link.Ancestors.front()),
                          "Invalid nested prefab attachment");
                }
                VisitEntityReferences(
                    object,
                    [&](uint64_t target) {
                        if (target && !depths.count(target) && !data.Targets.count(target))
                        {
                            auto outside = original ? original->GetEntityByUUID(target) : Entity {};
                            if (outside && outside.HasComponent<PrefabOwnedComponent>())
                            {
                                std::vector<std::string> path;
                                Entity                   part = outside;
                                while (part && part.HasComponent<PrefabOwnedComponent>())
                                {
                                    const auto& owned = part.GetComponent<PrefabOwnedComponent>();
                                    path.push_back(owned.NodeKey);
                                    part = original->GetEntityByUUID(owned.Instance);
                                }
                                if (part && depths.count(part.GetUUID()) && part.GetUUID() != data.Root)
                                {
                                    path.push_back("p" + std::to_string(uint64_t(part.GetUUID())));
                                    std::reverse(path.begin(), path.end());
                                    data.Targets.emplace(target, std::move(path));
                                    return target;
                                }
                            }
                            const auto name =
                                outside ? outside.GetComponent<TagComponent>().Tag : std::to_string(target);
                            const auto  number = std::to_string(target);
                            std::string field;
                            auto locate = [&](auto&& self, const YAML::Node& value, const std::string& path) -> void {
                                if (!field.empty())
                                    return;
                                if (value.IsMap())
                                {
                                    for (const auto& pair : value)
                                        self(self,
                                             pair.second,
                                             path.empty() ? pair.first.Scalar() : path + "." + pair.first.Scalar());
                                }
                                else if (value.IsSequence())
                                {
                                    for (size_t i = 0; i < value.size(); ++i)
                                        self(self, value[i], path + "[" + std::to_string(i) + "]");
                                }
                                else if (value.IsScalar() && (value.Scalar() == number ||
                                                              (path.find(".Fields.") != std::string::npos &&
                                                               value.Scalar().find(number) != std::string::npos)))
                                    field = "." + path;
                            };
                            locate(locate, SceneSerializer::SerializeRow(object), "");
                            throw std::runtime_error(object.GetComponent<TagComponent>().Tag + field + " refers to " +
                                                     name + " outside the prefab");
                        }
                        return target;
                    },
                    original != nullptr);
                if (object.HasComponent<ScriptComponent>())
                    for (const auto& entry : object.GetComponent<ScriptComponent>().Entries)
                        for (const auto& field : entry.Fields)
                        {
                            const auto value = nlohmann::json::parse(field.second, nullptr, false);
                            Check(!value.is_discarded(), entry.ClassName + "." + field.first + " has invalid JSON");
                            const auto collect = [&](auto&& self, const nlohmann::json& item, unsigned level) -> void {
                                Check(level <= 256, "Script field is too deeply nested");
                                if (item.is_object() && item.contains("$asset"))
                                {
                                    const auto asset = AssetID::FromString(item.at("$asset").get<std::string>());
                                    if (asset.IsValid() && !IsBuiltinAsset(asset))
                                        data.Dependencies.emplace(asset, AssetType::None);
                                }
                                if (item.is_structured())
                                    for (const auto& child : item)
                                        self(self, child, level + 1);
                            };
                            collect(collect, value, 0);
                        }
            }
            for (auto asset : CollectSceneAssetReferences(doc))
                if (!IsBuiltinAsset(asset))
                    data.Dependencies.emplace(asset, AssetType::None);
            data.Hierarchy = CreateRef<ModelAsset>(std::move(hierarchy));
            data.Defaults  = scene;
            data.Document  = std::make_shared<const YAML::Node>(doc);
            return data;
        }
        catch (const std::exception& error)
        {
            return Invalid(error.what());
        }
    }

    PrefabResult ParsePrefabSource(const std::string& text) { return ReadPrefab(text, nullptr); }

    YAML::Node PrefabPlacement(const YAML::Node& row)
    {
        YAML::Node placement;
        for (const auto* key :
             {"Entity", "Parent", "PrefabParent", "TagComponent", "TransformComponent", "PrefabInstanceComponent"})
            if (const YAML::Node value = row[key])
                placement[key] = value;
        return placement;
    }

    std::variant<std::string, AssetError> EncodePrefabSource(Scene& scene, Entity root)
    {
        try
        {
            Check(bool(root), "Choose a prefab root");
            scene.CapturePrefabOverrides();
            YAML::Node source;
            source["Version"] = 1;
            source["Prefab"]  = root.GetComponent<TagComponent>().Tag;
            source["Root"]    = uint64_t(root.GetUUID());
            const auto append = [&](auto&& self, Entity entity) -> void {
                Check(!entity.HasComponent<NativeScriptComponent>(), "Native scripts cannot be saved in a prefab");
                if (entity.HasComponent<PrefabOwnedComponent>())
                {
                    Check(entity != root, "Choose the instance root to save a linked prefab");
                    for (auto child : scene.GetChildren(entity))
                        self(self, child);
                    return;
                }
                auto row = SceneSerializer::SerializeRow(entity);
                // A non-fixed camera takes its aspect from the current viewport.
                if (entity.HasComponent<CameraComponent>() && !entity.GetComponent<CameraComponent>().FixedAspectRatio)
                    row["CameraComponent"]["AspectRatio"] = 1;
                if (entity == root)
                {
                    row.remove("Parent");
                    row.remove("PrefabParent");
                }
                else if (entity.HasComponent<PrefabAttachmentComponent>())
                {
                    const auto& link = entity.GetComponent<PrefabAttachmentComponent>();
                    row["Parent"]    = uint64_t(link.Ancestors.empty() ? link.Instance : link.Ancestors.front());
                }
                if (entity.HasComponent<PrefabInstanceComponent>())
                {
                    row["PrefabInstanceComponent"]["DrawOrder"] = 0;
                    if (entity.GetComponent<PrefabInstanceComponent>().Authored)
                        row.reset(PrefabPlacement(row));
                }
                source["Entities"].push_back(row);
                for (auto child : scene.GetChildren(entity))
                    self(self, child);
            };
            append(append, root);
            auto text    = YAML::Dump(source);
            auto checked = ReadPrefab(text, &scene);
            if (auto error = std::get_if<AssetError>(&checked))
                return *error;
            const auto& aliases = std::get<AuthoredPrefabData>(checked).Targets;
            if (!aliases.empty())
            {
                source["Targets"] = aliases;
                text              = YAML::Dump(source);
                Check(text.size() <= ByteLimit, "Prefab exceeds 64 MiB");
            }
            return text;
        }
        catch (const std::exception& error)
        {
            return Invalid(error.what());
        }
    }

    static std::variant<std::vector<std::byte>, AssetError> PackPrefab(const std::string& text)
    {
        if (text.size() > ByteLimit - 12)
            return Invalid("Prefab product exceeds 64 MiB");
        std::vector<std::byte> bytes;
        bytes.reserve(text.size() + 12);
        for (uint32_t word : {Magic, 1u, uint32_t(text.size())})
            for (unsigned shift = 0; shift < 32; shift += 8)
                bytes.push_back(std::byte(word >> shift));
        const auto* start = reinterpret_cast<const std::byte*>(text.data());
        bytes.insert(bytes.end(), start, start + text.size());
        return bytes;
    }

    std::variant<std::vector<std::byte>, AssetError> EncodePrefabProduct(const std::string& text)
    {
        auto parsed = ParsePrefabSource(text);
        if (auto error = std::get_if<AssetError>(&parsed))
            return *error;
        return PackPrefab(text);
    }

    PrefabResult DecodePrefabProduct(const std::byte* bytes, size_t size)
    {
        const auto word = [&](size_t offset) {
            uint32_t result = 0;
            for (unsigned i = 0; i < 4; ++i)
                result |= uint32_t(bytes[offset + i]) << (8 * i);
            return result;
        };
        if (!bytes || size < 12 || size > ByteLimit || word(0) != Magic || word(4) != 1 || word(8) != size - 12)
            return Invalid("Invalid prefab product header or length");
        return ParsePrefabSource(std::string(reinterpret_cast<const char*>(bytes + 12), size - 12));
    }

    std::variant<Ref<AuthoredPrefabAsset>, AssetError>
    Loader<AuthoredPrefabAsset>::Load(const AssetLoadContext& c) const
    {
        if (!c.ID.IsValid() || c.Type != AssetType::Prefab)
            return Invalid("Invalid prefab asset");
        auto result = DecodePrefabProduct(c.Data, c.Size);
        if (auto error = std::get_if<AssetError>(&result))
            return *error;
        auto asset     = CreateRef<AuthoredPrefabAsset>(std::get<AuthoredPrefabData>(std::move(result)));
        asset->assetID = c.ID;
        return asset;
    }

    std::variant<SourceInventory, AssetError> PrefabImporter::Inspect(const ImportContext& c) const
    {
        auto data = ReadDefinition(c);
        if (auto error = std::get_if<AssetError>(&data))
            return *error;
        return SourceInventory {};
    }

    std::variant<ImportInputs, AssetError> PrefabImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto data = ReadDefinition(c);
        if (auto error = std::get_if<AssetError>(&data))
            return *error;
        ImportInputs inputs;
        inputs.ProductsWithDependencies = std::get<AuthoredPrefabData>(data).Dependencies;
        return inputs;
    }

    std::optional<AssetError> ValidatePrefabGraph(const AuthoredPrefabData& data, const ImportContext& c)
    {
        struct Branch
        {
            size_t                         Count;
            std::vector<AssetID>           Links;
            std::map<std::string, AssetID> Nodes;
        };
        std::map<AssetID, Branch> cache;
        std::vector<AssetID>      path;
        size_t                    count = 0;
        const auto                visit = [&](auto&& self, const Branch& branch) -> std::optional<AssetError> {
            if (path.size() >= 16 || (count += branch.Count) > ObjectLimit)
                return Invalid("Prefab exceeds 16 nested levels or 16384 objects");
            for (auto id : branch.Links)
            {
                if (id.GetSourceID() == c.SourceID || std::find(path.begin(), path.end(), id) != path.end())
                {
                    std::string chain = c.SourceFile.u8string();
                    for (auto part : path)
                        chain += " -> " + part.ToString();
                    return Invalid("Prefab cycle: " + chain + " -> " + id.ToString());
                }
                if (!cache.count(id))
                {
                    auto found = c.ProductBytes.find(id);
                    if (found == c.ProductBytes.end())
                        return Invalid("Missing nested prefab " + id.ToString());
                    const auto& bytes = found->second;
                    Branch      child {};
                    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "KPFB", 4) == 0)
                    {
                        auto nested = DecodePrefabProduct(bytes.data(), bytes.size());
                        if (auto error = std::get_if<AssetError>(&nested))
                            return *error;
                        const auto& value = std::get<AuthoredPrefabData>(nested);
                        child.Count       = (*value.Document)["Entities"].size() - 1;
                        child.Links       = value.Links;
                        for (const auto& part : value.Hierarchy->GetEntities())
                            child.Nodes.emplace(part.Key, part.Prefab);
                    }
                    else
                    {
                        auto model = DecodeModelProduct(bytes.data(), bytes.size());
                        if (auto error = std::get_if<AssetError>(&model))
                            return *error;
                        ModelAsset asset(std::get<ModelData>(std::move(model)));
                        child.Count = asset.GetEntities().size();
                        for (const auto& part : asset.GetEntities())
                        {
                            child.Nodes.emplace(part.Key, part.Prefab);
                            if (part.Prefab.IsValid())
                                child.Links.push_back(part.Prefab);
                        }
                    }
                    cache.emplace(id, std::move(child));
                }
                path.push_back(id);
                if (auto error = self(self, cache.at(id)))
                    return error;
                path.pop_back();
            }
            return {};
        };
        Branch top {data.Order.size(), data.Links, {}};
        if (auto error = visit(visit, top))
            return *error;
        if (!data.Targets.empty())
        {
            for (const auto& part : data.Hierarchy->GetEntities())
                top.Nodes.emplace(part.Key, part.Prefab);
            for (const auto& [alias, keys] : data.Targets)
            {
                const Branch* branch = &top;
                for (const auto& key : keys)
                {
                    if (!branch || !branch->Nodes.count(key))
                        return Invalid("Unknown nested prefab target " + std::to_string(alias) + " at " + key);
                    const auto next = cache.find(branch->Nodes.at(key));
                    branch          = next == cache.end() ? nullptr : &next->second;
                }
            }
        }
        return {};
    }

    std::variant<ImportResult, AssetError> PrefabImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty())
            return Invalid("Invalid prefab import context");
        auto source = ReadSource(c);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        const auto& text   = std::get<std::string>(source);
        auto        result = ParsePrefabSource(text);
        if (auto error = std::get_if<AssetError>(&result))
            return *error;
        const auto& data = std::get<AuthoredPrefabData>(result);
        if (auto error = ValidatePrefabGraph(data, c))
            return *error;
        auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
        if (auto error = std::get_if<AssetError>(&ids))
            return *error;
        ImportResult out;
        out.LocalIDs               = std::get<LocalIDMap>(ids);
        const auto           local = out.LocalIDs.at(RootObjectKey);
        std::vector<AssetID> dependencies;
        for (auto& entry : data.Dependencies)
            dependencies.push_back(entry.first);
        out.Products.push_back({local, AssetType::Prefab, std::to_string(local) + ".kprefab", dependencies});
        auto encoded = PackPrefab(text);
        if (auto error = std::get_if<AssetError>(&encoded))
            return *error;
        auto written = WriteProductFile(c.StagingDirectory / out.Products.front().StagedFile,
                                        std::get<std::vector<std::byte>>(encoded));
        if (auto error = std::get_if<AssetError>(&written))
            return *error;
        return out;
    }
} // namespace Kans
