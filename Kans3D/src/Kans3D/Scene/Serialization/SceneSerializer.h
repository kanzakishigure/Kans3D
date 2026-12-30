#pragma once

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
        SceneSerializer(const Ref<Scene>& Scene);
        static const std::initializer_list<const char*>& EntityKeys();

        // Read-only in-memory form of the persistence encoder. Generated prefab entities
        // can be included for runtime asset discovery, without updating/expanding prefabs.
        static YAML::Node SerializeNode(const Scene& scene, bool includeGenerated = false);
        static YAML::Node
        SerializeNode(const Scene& scene, bool includeGenerated, bool settingsOnly, bool referencesOnly = false);
        static YAML::Node SerializeRow(Entity entity);

        void Serialize(const std::filesystem::path& path);
        void SerializeEntity(YAML::Emitter& out, Entity entity, bool clipboard = false);
        void SerializeRuntime(const std::filesystem::path& path);

        void Deserialize(const std::filesystem::path& path);
        void DeserializeEntity(YAML::Node& entitiesNode, Ref<Scene> scene);
        // Checked persistence: bounded input and atomic save; Load constructs a candidate
        // Scene and leaves the caller's current Scene untouched on any failure.
        std::variant<std::string, AssetError>    EncodeChecked();
        std::variant<std::monostate, AssetError> SerializeChecked(const std::filesystem::path& path);
        static std::variant<std::shared_ptr<const YAML::Node>, AssetError>
                                                    ReadChecked(const std::filesystem::path& path);
        static std::variant<std::shared_ptr<const YAML::Node>, AssetError>
        ReadBytesChecked(const std::filesystem::path& path, const std::vector<std::byte>& bytes);
        static std::variant<Ref<Scene>, AssetError> DeserializeChecked(const std::filesystem::path& path);
        // Shared checked entity/component decoder. Clipboard candidates retain generated
        // prefab entities and animator bindings, which scene files normally regenerate.
        static std::variant<Ref<Scene>, AssetError> DeserializeNodeChecked(const YAML::Node& root,
                                                                           bool              clipboard = false);

    private:
        static std::variant<Ref<Scene>, AssetError>
        DecodeDocument(const YAML::Node& root, bool clipboard, Ref<Scene> candidate);
        Ref<Scene> m_Scene;
    };
} // namespace Kans
