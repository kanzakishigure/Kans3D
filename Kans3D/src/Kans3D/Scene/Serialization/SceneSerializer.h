#pragma once
#include "Kans3D/Core/Base/Api.h"

#include <filesystem>
#include <initializer_list>
#include <variant>
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Scene/Scene.h"

namespace YAML
{
    class Emitter;
    class Node;
} // namespace YAML
namespace Kans
{

    class SceneSerializer
    {
    public:
        KANS_API              SceneSerializer(const Ref<Scene>& Scene);
        static KANS_API const std::initializer_list<const char*>& EntityKeys();

        // Read-only in-memory form of the persistence encoder. Generated prefab entities
        // can be included for runtime asset discovery, without updating/expanding prefabs.
        static KANS_API YAML::Node SerializeNode(const Scene& scene, bool includeGenerated = false);
        static KANS_API            YAML::Node
        SerializeNode(const Scene& scene, bool includeGenerated, bool settingsOnly, bool referencesOnly = false);
        static KANS_API YAML::Node SerializeRow(Entity entity);

        KANS_API void Serialize(const std::filesystem::path& path);
        KANS_API void SerializeEntity(YAML::Emitter& out, Entity entity, bool clipboard = false);
        KANS_API void SerializeRuntime(const std::filesystem::path& path);

        KANS_API void Deserialize(const std::filesystem::path& path);
        KANS_API void DeserializeEntity(YAML::Node& entitiesNode, Ref<Scene> scene);
        // Checked persistence: bounded input and atomic save; Load constructs a candidate
        // Scene and leaves the caller's current Scene untouched on any failure.
        KANS_API std::variant<std::string, AssetError> EncodeChecked();
        KANS_API std::variant<std::monostate, AssetError> SerializeChecked(const std::filesystem::path& path);
        static KANS_API                                   std::variant<std::shared_ptr<const YAML::Node>, AssetError>
                                                          ReadChecked(const std::filesystem::path& path);
        static KANS_API                                   std::variant<std::shared_ptr<const YAML::Node>, AssetError>
                        ReadBytesChecked(const std::filesystem::path& path, const std::vector<std::byte>& bytes);
        static KANS_API std::variant<Ref<Scene>, AssetError> DeserializeChecked(const std::filesystem::path& path);
        // Shared checked entity/component decoder. Clipboard candidates retain generated
        // prefab entities and animator bindings, which scene files normally regenerate.
        static KANS_API std::variant<Ref<Scene>, AssetError> DeserializeNodeChecked(const YAML::Node& root,
                                                                                    bool clipboard = false);

    private:
        static KANS_API std::variant<Ref<Scene>, AssetError>
                        DecodeDocument(const YAML::Node& root, bool clipboard, Ref<Scene> candidate);
        Ref<Scene> m_Scene;
    };
} // namespace Kans
