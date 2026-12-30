#pragma once
#include <functional>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"

namespace YAML
{
    class Node;
}

namespace Kans
{
    class Entity;
    class Scene;
    class AssetManager;
    class ModelAsset;
    struct PrefabNodeState;
    struct PrefabField;
    std::string PrefabFieldBase(const PrefabNodeState& state, const PrefabField& field, bool& lost);

    struct AuthoredPrefabData
    {
        uint64_t                                     Root = 0;
        std::string                                  Name;
        std::shared_ptr<const YAML::Node>            Document;
        std::map<AssetID, AssetType>                 Dependencies;
        std::vector<AssetID>                         Links;
        Ref<const ModelAsset>                        Hierarchy;
        Ref<const Scene>                             Defaults;
        std::vector<uint64_t>                        Order;
        std::map<uint64_t, std::vector<std::string>> Targets;
    };

    class AuthoredPrefabAsset final : public Asset
    {
    public:
        explicit AuthoredPrefabAsset(AuthoredPrefabData data) : m_Data(std::move(data)) {}
        static AssetType          GetStaticType() { return AssetType::Prefab; }
        AssetType                 GetAssetType() const override { return GetStaticType(); }
        const AuthoredPrefabData& GetData() const { return m_Data; }

    private:
        AuthoredPrefabData m_Data;
    };

    YAML::Node PrefabPlacement(const YAML::Node& row);
    using PrefabResult = std::variant<AuthoredPrefabData, AssetError>;
    PrefabResult                                     ParsePrefabSource(const std::string& text);
    std::optional<AssetError> ValidatePrefabGraph(const AuthoredPrefabData& data, const ImportContext& context);
    PrefabResult                                     DecodePrefabProduct(const std::byte* bytes, size_t size);
    std::variant<std::vector<std::byte>, AssetError> EncodePrefabProduct(const std::string& text);
    std::variant<std::string, AssetError>            EncodePrefabSource(Scene& scene, Entity root);
    std::optional<AssetError>                        PreparePrefab(AssetManager& assets, AssetID id);
    std::variant<Entity, AssetError>                 InstantiatePrefabChecked(Scene& scene, AssetID id, uint64_t parent);
    void VisitEntityReferences(Entity                                   entity,
                               const std::function<uint64_t(uint64_t)>& reference,
                               bool                                     plugins     = true,
                               bool                                     attachments = true);

    class PrefabImporter final : public AssetImporterBase
    {
    public:
        inline static constexpr const char* RootObjectKey = "prefab:root";
        uint32_t                            GetVersion() const override { return 1; }
        std::optional<RootProduct>          GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::Prefab};
        }
        bool                                      RequiresProductBytes() const override { return true; }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans
