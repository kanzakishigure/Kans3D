#pragma once
#include "SceneYamlValues.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    namespace SceneYaml
    {
        YAML::Node EncodeGeometry(const GeometryCacheComponent& c);
        void DecodeGeometry(const YAML::Node& n, GeometryCacheComponent& c);
        bool GeneratedGeometry(const EditableMeshComponent& component);
        YAML::Node EncodeScripts(const ScriptComponent& scripts);
        ScriptComponent DecodeScripts(const YAML::Node& node);
        YAML::Node EncodeMusicSet(const MusicSetPlayerComponent& component);
        MusicSetPlayerComponent DecodeMusicSet(const YAML::Node& node);
        YAML::Node EncodeAudioSource(const AudioSourceComponent& c);
        YAML::Node EncodeAudioReverbZone(const AudioReverbZoneComponent& zone);
        AudioReverbZoneComponent DecodeAudioReverbZone(const YAML::Node& node);
        AudioSourceComponent DecodeAudioSource(const YAML::Node& node);
        YAML::Node EncodePose(const PoseDriverComponent& c);
        PoseDriverComponent DecodePose(const YAML::Node& list);
        ProductModelComponent DecodeModel(const YAML::Node& node);
        YAML::Node EncodeTransform(const TransformComponent& transform);
        TransformComponent DecodeTransform(const YAML::Node& value);
        YAML::Node EncodeText(const TextComponent& c);
        TextComponent DecodeText(const YAML::Node& n);
        YAML::Node EncodeDeformation(const MeshDeformation& settings);
        MeshDeformation DecodeDeformation(const YAML::Node& node);
        YAML::Node EncodeMesh(const MeshComponent& mesh);
        MeshComponent DecodeMesh(const YAML::Node& value);
        YAML::Node EncodeEditable(const EditableMeshComponent& c, bool referencesOnly);
        EditableMeshComponent DecodeEditable(const YAML::Node& node, SceneAllocationBudget& budget);
        YAML::Node EncodeUIScreen(const UIScreenComponent& c);
        YAML::Node EncodeUIWorld(const UIWorldComponent& c);
        UIScreenComponent DecodeUIScreen(const YAML::Node& n);
        UIWorldComponent DecodeUIWorld(const YAML::Node& n);
        void
        WritePluginComponent(YAML::Node row, const std::string& name, const std::string& owner, const std::string& text);

        using PartDecoder = std::function<std::shared_ptr<const EntitySnapshot>(const YAML::Node&)>;
        YAML::Node PartDocument(const YAML::Node& fields);
        YAML::Node EncodePrefab(const PrefabInstanceComponent& prefab, Ref<Scene>& scratch);
        PrefabInstanceComponent DecodePrefab(const YAML::Node& value, const PartDecoder& decodePart);
    } // namespace SceneYaml
} // namespace Kans
