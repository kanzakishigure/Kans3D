#include "kspch.h"
#include "SceneAssetReferences.h"
#include <yaml-cpp/yaml.h>
#include "SceneSerializer.h"

namespace Kans
{
    void ValidateSceneGraph(const YAML::Node& document)
    {
        // Aliases share identity. Bound visits as well as depth so a DAG cannot
        // expand into unbounded work, even if it contains no cycle.
        std::vector<YAML::Node> path;
        size_t visits = 0;
        auto visit = [&](auto&& self, const YAML::Node& node) -> void {
            if (++visits > 4 * 1024 * 1024 || path.size() > 256)
                throw std::runtime_error("Scene document is too large or too deeply nested");
            if (!node.IsMap() && !node.IsSequence())
                return;
            for (const auto& parent : path)
                if (node.is(parent))
                    throw std::runtime_error("Scene document contains a cyclic alias");
            path.push_back(node);
            if (node.IsMap())
                for (const auto& pair : node)
                {
                    self(self, pair.first);
                    self(self, pair.second);
                }
            else
                for (const auto& child : node)
                    self(self, child);
            path.pop_back();
        };
        visit(visit, document);
    }

    std::set<AssetID> CollectSceneAssetReferences(const Scene& scene)
    {
        KANS_PROFILE_SCOPE("Collect scene asset references");
        return CollectSceneAssetReferences(SceneSerializer::SerializeNode(scene, true));
    }

    std::set<AssetID> CollectSceneAssetReferences(const YAML::Node& document)
    {
        ValidateSceneGraph(document);
        std::set<AssetID> references;
        // Only descend along asset-bearing schema paths. Sequences share their
        // field's type. In particular, script Fields and user maps are opaque.
        const auto field = [&](auto&& self, const YAML::Node& node, std::string_view path) -> void {
            if (!node)
                return;
            if (node.IsSequence())
            {
                for (const auto& value : node)
                    self(self, value, path);
            }
            else if ((path.empty() || path == "*") && node.IsScalar())
            {
                const auto id = AssetID::FromString(node.Scalar());
                if (id.IsValid())
                    references.insert(id);
            }
            else if (node.IsMap() && path == "*")
            {
                // Plugin payloads have no engine schema. Inspect every scalar value.
                for (const auto& entry : node)
                    self(self, entry.second, path);
            }
            else if (node.IsMap() && !path.empty())
            {
                const auto dot = path.find('.');
                self(self, node[std::string(path.substr(0, dot))],
                     dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1));
            }
        };
        const auto post = [&](const YAML::Node& settings) {
            for (auto path : {"Bloom.DirtTexture", "Materials.Material", "ColorGrading.LUT"})
                field(field, settings, path);
        };
        const auto deformation = [&](const YAML::Node& settings) {
            for (auto path : {"BlendTexture", "Stack.MaskTexture", "Stack.Shader"})
                field(field, settings, path);
        };
        const auto legacy = [&](const YAML::Node& model) {
            for (auto path : {"Model", "Overrides.Authored", "Overrides.Replacement"})
                field(field, model, path);
        };
        const auto row = [&](auto&& self, const YAML::Node& node) -> void {
            if (!node || !node.IsMap())
                return;
            // Each plugin serializes its own YAML or JSON document into a string.
            if (const YAML::Node plugins = node["PluginComponents"]; plugins && plugins.IsMap())
                for (const auto& entry : plugins)
                {
                    const YAML::Node payload = entry.second.IsScalar() ? YAML::Load(entry.second.Scalar()) : entry.second;
                    ValidateSceneGraph(payload);
                    field(field, payload, "*");
                }
            for (auto path : {
                     "MeshComponent.Mesh", "MeshComponent.Materials",
                     "EditableMeshComponent.Materials",
                     "PrefabInstanceComponent.Prefab", "TextComponent.Font", "SpriteRendererComponent.TextureAsset",
                     "UIScreenComponent.UI", "UIWorldComponent.UI", "UIScreen.UI", "UIWorld.UI",
                     "TimelinePlayerComponent.Timeline", "VideoPlayerComponent.Clip", "VideoPlayerComponent.Target",
                     "AnimatorComponent.Skeleton", "AnimatorComponent.Controller", "AnimatorComponent.RetargetProfile",
                     "AnimatorComponent.InlineController.motions.clip", "AnimatorComponent.InlineController.motions.profile",
                     "IKComponent.Skeleton", "ShapeKeysComponent.Skeleton", "ShapeKeysComponent.Expression",
                     "AudioSourceComponent.Clip", "AudioSourceComponent.Event", "AudioSourceComponent.AttenuationAsset",
                     "MusicSetPlayerComponent.Asset", "ScriptComponent.Entries.Assets", "ParticleSystemComponent.System",
                     "GeometryCacheComponent.Asset", "ClothComponent.Asset", "RagdollComponent.Asset",
                     "BoxColliderComponent.Material.Asset", "SphereColliderComponent.Material.Asset",
                     "CapsuleColliderComponent.Material.Asset", "MeshColliderComponent.Material.Asset",
                     "MeshColliderComponent.Shape.Mesh", "CharacterControllerComponent.Material.Asset",
                     "VehicleComponent.Wheels.MaterialFriction.Material", "VolumeComponent.Profile",
                     "IrradianceVolumeComponent.Baked", "ReflectionProbeComponent.Baked",
                     "ReflectionProbeComponent.Custom", "SpotLightComponent.Cookie", "AreaLightComponent.SourceTexture"})
                field(field, node, path);
            if (const auto mesh = node["MeshComponent"]; mesh && mesh.IsMap())
                deformation(mesh["Deformation"]);
            if (const auto camera = node["CameraComponent"]; camera && camera.IsMap())
                post(camera["PostProcessOverride"]);
            legacy(node["ProductModelComponent"]);
            if (const auto prefab = node["PrefabInstanceComponent"]; prefab && prefab.IsMap())
            {
                legacy(prefab["LegacyPending"]);
                if (const auto overrides = prefab["Overrides"]; overrides && overrides.IsSequence())
                    for (const auto& change : overrides)
                        self(self, change);
            }
            if (node["Node"])
            {
                field(field, node, "Materials.Material");
                if (const YAML::Node edits = node["Fields"]; edits && edits.IsSequence())
                    for (const YAML::Node edit : edits)
                    {
                        const YAML::Node path  = edit["Path"];
                        const YAML::Node value = edit["Value"];
                        if (!value || !path.IsSequence() || !path.size() || path.size() > 256)
                            continue;
                        const auto component = path[0].as<std::string>();
                        if (component == "ScriptComponent")
                        {
                            const auto scan = [&](auto&& descend, const YAML::Node& item) -> void {
                                if (item.IsScalar() && item.Scalar().find("$asset") != std::string::npos)
                                {
                                    const YAML::Node envelope = YAML::Load(item.Scalar());
                                    ValidateSceneGraph(envelope);
                                    field(field, envelope, "*");
                                }
                                else if (item.IsMap())
                                    for (const auto& pair : item)
                                        descend(descend, pair.second);
                                else if (item.IsSequence())
                                    for (const YAML::Node child : item)
                                        descend(descend, child);
                            };
                            scan(scan, value);
                        }
                        else
                        {
                            // Rebuild just the changed branch for the ordinary schema visitor.
                            YAML::Node branch = value;
                            for (size_t i = path.size(); i > 0; --i)
                            {
                                YAML::Node parent;
                                if (i > 1 && path[i - 2].Scalar() == "Materials")
                                    parent.push_back(branch);
                                else
                                    parent[path[i - 1].Scalar()] = branch;
                                branch.reset(parent);
                            }
                            if (component != "Node" && component != "PrefabInstanceComponent")
                                self(self, branch);
                        }
                    }
                deformation(node["Deformation"]);
                self(self, node["Components"]);
                if (const auto nested = node["Nested"]; nested && nested.IsSequence())
                    for (const auto& change : nested)
                        self(self, change);
            }
        };
        if (document.IsMap())
        {
            field(field, document, "MaterialParameterCollections");
            post(document["PostProcess"]);
            if (const auto entities = document["Entities"]; entities && entities.IsSequence())
                for (const auto& entity : entities)
                    row(row, entity);
        }
        return references;
    }
} // namespace Kans
