#include "kspch.h"
#include "TimelineProperty.h"
#include <charconv>
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Importer/Material/ShaderProgramSource.h"
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Plugin/PluginModule.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
namespace Kans
{
    const std::vector<std::string>& TimelinePropertyPaths()
    {
        // Pattern tracks default to the first common field. Keep the original picker order.
        static const std::vector<std::string> paths {"SpotLight.Intensity",
                                                     "SpotLight.Color",
                                                     "SpotLight.Temperature",
                                                     "SpotLight.Range",
                                                     "SpotLight.DiffuseScale",
                                                     "SpotLight.SpecularScale",
                                                     "PointLight.Intensity",
                                                     "PointLight.Color",
                                                     "PointLight.Temperature",
                                                     "PointLight.Range",
                                                     "PointLight.DiffuseScale",
                                                     "PointLight.SpecularScale",
                                                     "AreaLight.Intensity",
                                                     "AreaLight.Color",
                                                     "AreaLight.Temperature",
                                                     "AreaLight.Range",
                                                     "AreaLight.DiffuseScale",
                                                     "AreaLight.SpecularScale",
                                                     "DirLight.Intensity",
                                                     "DirLight.Color",
                                                     "DirLight.Temperature",
                                                     "DirLight.DiffuseScale",
                                                     "DirLight.SpecularScale",
                                                     "Transform.Rotation",
                                                     "Transform.Position",
                                                     "Transform.Scale",
                                                     "SpotLight.InnerConeAngle",
                                                     "SpotLight.OuterConeAngle",
                                                     "SpotLight.CookieRotation",
                                                     "SpotLight.CookieScale",
                                                     "SpotLight.Beam.Intensity",
                                                     "SpotLight.Beam.Length",
                                                     "AreaLight.Width",
                                                     "AreaLight.Height",
                                                     "AreaLight.Radius",
                                                     "DirLight.Direction",
                                                     "Text.Size",
                                                     "Text.Color",
                                                     "Text.WrapWidth",
                                                     "Text.BoxHeight",
                                                     "Text.LineSpacing",
                                                     "Text.LetterSpacing",
                                                     "Line.Color",
                                                     "Line.EndColor",
                                                     "Line.Width",
                                                     "Line.EndWidth",
                                                     "Line.Emitting",
                                                     "Line.SortingLayer",
                                                     "Line.SortingOrder",
                                                     "Line.MaskInteraction",
                                                     "Trail.Color",
                                                     "Trail.EndColor",
                                                     "Trail.Width",
                                                     "Trail.EndWidth",
                                                     "Trail.Emitting",
                                                     "Trail.SortingLayer",
                                                     "Trail.SortingOrder",
                                                     "Trail.MaskInteraction",
                                                     "Sprite.Sprite",
                                                     "Sprite.Size",
                                                     "Sprite.PivotOffset",
                                                     "Sprite.Color",
                                                     "Sprite.TilingFactor",
                                                     "Sprite.UVRect",
                                                     "Wind.Strength",
                                                     "ForceField.Strength",
                                                     "Volume.Weight",
                                                     "AimConstraint.Weight",
                                                     "MultiParentConstraint.Weight",
                                                     "Transform.RenderLayers",
                                                     "Transform.CastWhenHidden",
                                                     "Transform.SortingLayer",
                                                     "Transform.SortingOrder",
                                                     "Transform.MaskInteraction",
                                                     "DirLight.RenderLayers",
                                                     "SpotLight.RenderLayers",
                                                     "PointLight.RenderLayers",
                                                     "AreaLight.RenderLayers",
                                                     "Camera.RenderLayers",
                                                     "Camera.Output",
                                                     "Camera.PictureWidth",
                                                     "Camera.PictureHeight",
                                                     "Camera.PictureMode",
                                                     "Camera.PictureFilter",
                                                     "Camera.Order",
                                                     "Camera.Clear",
                                                     "Camera.ClearColour",
                                                     "Camera.Rectangle",
                                                     "Camera.PostEffects",
                                                     "Camera.Exposure",
                                                     "Camera.PerspectiveVerticalFOV",
                                                     "Camera.OrthographicSize",
                                                     "Camera.DepthOfField.FocusDistance",
                                                     "Camera.Aperture",
                                                     "AimConstraint.Active",
                                                     "AreaLight.TwoSided",
                                                     "AreaLight.UseTemperature",
                                                     "Camera.ColorGrading.Contrast",
                                                     "Camera.ColorGrading.Saturation",
                                                     "Camera.ColorGrading.Temperature",
                                                     "Camera.ColorGrading.Tint",
                                                     "Camera.Exposure.Compensation",
                                                     "Camera.Exposure.ManualEV100",
                                                     "Camera.Lens.ChromaticAberration.Intensity",
                                                     "Camera.Lens.FilmGrain.Intensity",
                                                     "Camera.Lens.Halation.Intensity",
                                                     "Camera.Lens.Vignette.Intensity",
                                                     "Camera.OrthographicFarClip",
                                                     "Camera.OrthographicNearClip",
                                                     "Camera.PerspectiveFarClip",
                                                     "Camera.PerspectiveNearClip",
                                                     "MultiParentConstraint.Active",
                                                     "SpotLight.Beam.Enabled",
                                                     "Text.Outline.Color",
                                                     "Text.Outline.Width",
                                                     "Text.Shadow.Color",
                                                     "Text.Shadow.Offset",
                                                     "Text.Shadow.Softness",
                                                     "Light2D.Color",
                                                     "Light2D.Strength",
                                                     "Light2D.Height",
                                                     "Light2D.InnerRadius",
                                                     "Light2D.Radius",
                                                     "Light2D.InnerAngle",
                                                     "Light2D.Angle",
                                                     "Light2D.Falloff",
                                                     "Light2D.ShadowStrength",
                                                     "Light2D.Softness",
                                                     "Light2D.Glow"};
        return paths;
    }

    std::vector<std::string> EntityRecordPaths(Entity e)
    {
        std::vector<std::string> paths;
        AppendPluginTimelinePaths(paths);
        if (e.HasComponent<AnimatorComponent>())
            if (const auto& skeleton = e.GetComponent<AnimatorComponent>().SkeletonSource)
                for (const auto& j : skeleton->GetData().Joints)
                    if (j.NodeKey.rfind("sprite/", 0) == 0)
                        paths.push_back("Bone." + j.Name + ".Turn");
        if (e.HasComponent<MeshComponent>())
            for (size_t i = 0; i < e.GetComponent<MeshComponent>().Deformation.Stack.size(); ++i)
                for (auto suffix :
                     {"Weight", "Amount", "Radius", "HalfLength", "Falloff", "Offset.x", "Offset.y", "Offset.z"})
                    paths.push_back("Deformer." + std::to_string(i) + "." + suffix);
        if (e.HasComponent<IKComponent>())
            for (auto& constraint : e.GetComponent<IKComponent>().Constraints)
            {
                auto prefix = "IK." + constraint.Name + ".";
                paths.push_back(prefix + "Weight");
                if (auto limb = std::get_if<TwoBoneIK>(&constraint.Data); limb && limb->Planar)
                    for (auto suffix : {"Target.x", "Target.y", "FlipBend"})
                        paths.push_back(prefix + suffix);
                if (auto body = std::get_if<FullBodyIK>(&constraint.Data))
                    for (size_t i = 0; i < body->Effectors.size(); ++i)
                        for (auto suffix : {".PositionWeight", ".RotationWeight"})
                            paths.push_back(prefix + "Effectors." + std::to_string(i) + suffix);
                if (auto feet = std::get_if<FootPlacementIK>(&constraint.Data))
                    for (size_t i = 0; i < feet->Legs.size(); ++i)
                        paths.push_back(prefix + "Legs." + std::to_string(i) + ".LockWeight");
            }
        if (e.HasComponent<MaterialParameterDriversComponent>())
        {
            auto& drivers    = e.GetComponent<MaterialParameterDriversComponent>();
            auto  parameters = [&](uint32_t slot, const auto& values) {
                if (values)
                    for (auto& value : *values)
                        if (value.Resolved)
                            paths.push_back("Material." + std::to_string(slot) + "." + value.Parameter);
            };
            parameters(0, drivers.Values);
            for (auto& [slot, values] : drivers.SlotValues)
                parameters(slot, values);
        }
        return paths;
    }

    static bool
    MaterialToggle(Scene& scene, Entity entity, uint32_t slot, const std::string& name, int* width = nullptr)
    {
        auto toggle = [&](const ShaderParameterHints& hints) {
            const auto hint = hints.find(name);
            return hint != hints.end() && hint->second.Type == ShaderParameterHint::Kind::Toggle;
        };
        if (auto* assets = scene.GetAssetManager(); entity && assets)
        {
            AssetID id;
            auto overrideAt = [&](const auto& mesh) {
                if (slot < mesh.Materials.size())
                    id = mesh.Materials[slot];
            };
            if (entity.HasComponent<EditableMeshComponent>())
                overrideAt(entity.GetComponent<EditableMeshComponent>());
            else if (entity.HasComponent<MeshComponent>())
                overrideAt(entity.GetComponent<MeshComponent>());
            if (!id.IsValid())
            {
                auto slots = scene.GetMeshSlots(entity);
                if (slot < slots.size())
                    id = slots[slot].DefaultMaterial;
            }
            if (id.IsValid())
            {
                const auto material = assets->Request<MaterialDataAsset>(id);
                if (!material.IsReady())
                    return false;
                const auto shaderID = material.Asset->GetData().Shader;
                if (!IsStandardShader(shaderID))
                {
                    const auto shader = assets->Request<ShaderDataAsset>(shaderID);
                    if (!shader.IsReady())
                        return false;
                    const auto& data = shader.Asset->GetData();
                    if (width)
                        for (const auto& stage : data.Reflection)
                            for (const auto& block : stage.Bindings)
                                if (block.Set == 1)
                                    for (const auto& member : block.Members)
                                        if (member.Name == name)
                                            *width = int(member.Components);
                    return toggle(data.ParameterHints);
                }
            }
        }
        // Timeline evaluation can run without a renderer. Read the metadata without compiling Standard.
        if (width)
        {
            static const auto defaults =
                std::get<ShaderParameterDefaults>(ParseShaderProgramDefaults(ShaderText::StandardManifest));
            if (auto it = defaults.find(name); it != defaults.end())
                *width = int(it->second.size());
        }
        static const auto hints = std::get<ShaderParameterHints>(ParseShaderProgramHints(ShaderText::StandardManifest));
        return toggle(hints);
    }

    bool TimelineHasComponent(Entity e, const std::string& name)
    {
        if (name == "VolumeComponent")
            return e.HasComponent<VolumeComponent>();
        if (name == "TransformComponent")
            return e.HasComponent<TransformComponent>();
        if (name == "AnimatorComponent")
            return e.HasComponent<AnimatorComponent>();
        if (name == "ParticleSystemComponent")
            return e.HasComponent<ParticleSystemComponent>();
        if (name == "CameraComponent")
            return e.HasComponent<CameraComponent>();
        if (name == "PointLightComponent")
            return e.HasComponent<PointLightComponent>();
        if (name == "SpotLightComponent")
            return e.HasComponent<SpotLightComponent>();
        if (name == "Light2DComponent")
            return e.HasComponent<Light2DComponent>();
        if (name == "AreaLightComponent")
            return e.HasComponent<AreaLightComponent>();
        if (name == "DirLightComponent")
            return e.HasComponent<DirLightComponent>();
        if (name == "TextComponent")
            return e.HasComponent<TextComponent>();
        if (name == "LineComponent")
            return e.HasComponent<LineComponent>();
        if (name == "TrailComponent")
            return e.HasComponent<TrailComponent>();
        if (name == "SpriteRendererComponent")
            return e.HasComponent<SpriteRendererComponent>();
        if (name == "MeshComponent")
            return e.HasComponent<MeshComponent>();
        if (name == "EditableMeshComponent")
            return e.HasComponent<EditableMeshComponent>();
        if (name == "PrefabInstanceComponent")
            return e.HasComponent<PrefabInstanceComponent>();
        if (name == "MaterialParameterDriversComponent")
            return e.HasComponent<MaterialParameterDriversComponent>();
        if (name == "ScriptComponent")
            return e.HasComponent<ScriptComponent>();
        if (name == "ActiveComponent")
            return e.HasComponent<ActiveComponent>();
        if (name == "AimConstraintComponent")
            return e.HasComponent<AimConstraintComponent>();
        if (name == "MultiParentConstraintComponent")
            return e.HasComponent<MultiParentConstraintComponent>();
        if (name == "IKComponent")
            return e.HasComponent<IKComponent>();
        if (name == "ShapeKeysComponent")
            return e.HasComponent<ShapeKeysComponent>();
        return PluginTimelineHasComponent(e, name);
    }
    std::optional<std::pair<std::string_view, std::string_view>> MaterialParameterPath(std::string_view path)
    {
        constexpr std::string_view prefix = "MaterialParameters.";
        if (path.substr(0, prefix.size()) != prefix)
            return std::nullopt;
        path.remove_prefix(prefix.size());
        const auto dot = path.find('.');
        if (dot == std::string_view::npos || !IsMaterialParameterName(path.substr(0, dot)) ||
            !IsMaterialParameterName(path.substr(dot + 1)))
            return std::nullopt;
        return std::make_pair(path.substr(0, dot), path.substr(dot + 1));
    }

    bool TimelineProperty(Scene& scene, Entity e, const std::string& path, glm::vec4& value, bool write, int* width)
    {
        if (width)
            *width = 1;
        if (path == "Camera.Output")
        {
            if (width)
                *width = 0;
            value = {};
            return !write && e && e.HasComponent<CameraComponent>();
        }
        if (path == "Sprite.Sprite")
        {
            if (width)
                *width = 0;
            value = {};
            return !write && e && e.HasComponent<SpriteRendererComponent>();
        }
        if (const auto names = MaterialParameterPath(path))
        {
            if (width)
            {
                auto parameter = scene.FindMaterialParameter(names->first, names->second);
                *width         = !parameter ? 0 : parameter->Type == MaterialParameterType::Scalar ? 1 : 4;
                return parameter != nullptr;
            }
            if (write)
            {
                const auto* parameter = scene.FindMaterialParameter(names->first, names->second);
                return parameter && (parameter->Type == MaterialParameterType::Scalar ?
                                         scene.SetMaterialParameter(names->first, names->second, value.x) :
                                         scene.SetMaterialParameter(names->first, names->second, value));
            }
            const auto current = scene.GetMaterialParameter(names->first, names->second);
            if (!current)
                return false;
            value = *current;
            return true;
        }
        if (!e && !width)
            return false;
        if (e && ApplyPluginTimelineProperty(scene, e, path, value, write))
            return true;
        std::string_view field   = path;
        int         channel = -1;
        if (path.size() > 2 && path[path.size() - 2] == '.')
        {
            auto i = std::string_view("xyzw").find(path.back());
            if (i == std::string_view::npos)
                i = std::string_view("rgba").find(path.back());
            if (i != std::string_view::npos)
            {
                channel = int(i);
                field.remove_suffix(2);
            }
        }
        if (field.rfind("Deformer.", 0) == 0 && e && e.HasComponent<MeshComponent>())
        {
            auto dot = field.find('.', 9);
            if (dot == std::string_view::npos)
                return false;
            size_t index  = 0;
            auto   parsed = std::from_chars(field.data() + 9, field.data() + dot, index);
            auto&  stack  = e.GetComponent<MeshComponent>().Deformation.Stack;
            if (parsed.ec != std::errc {} || parsed.ptr != field.data() + dot || index >= stack.size())
                return false;
            auto   name   = field.substr(dot + 1);
            auto&  d      = stack[index];
            float* scalar = name == "Weight"     ? &d.Weight :
                            name == "Amount"     ? &d.Amount :
                            name == "Radius"     ? &d.Radius :
                            name == "HalfLength" ? &d.HalfLength :
                            name == "Falloff"    ? &d.Falloff :
                                                   nullptr;
            if (name == "Offset" && channel >= 0 && channel < 3)
                scalar = &d.Offset[channel];
            if (!scalar)
                return false;
            if (write)
            {
                if (!std::isfinite(value.x))
                    return false;
                e.PatchComponent<MeshComponent>([&](auto&) {
                    *scalar = name == "Weight"                     ? std::clamp(value.x, 0.f, 1.f) :
                              name == "Amount" || name == "Offset" ? value.x :
                                                                     std::max(0.f, value.x);
                });
            }
            else
                value = glm::vec4(*scalar, 0, 0, 0);
            return true;
        }
        if (field == "Wind.Strength" && e && e.HasComponent<WindZoneComponent>())
        {
            auto& strength = e.GetComponent<WindZoneComponent>().Strength;
            if (write)
                strength = value.x;
            else
                value = glm::vec4(strength, 0, 0, 0);
            return true;
        }
        if (field == "ForceField.Strength" && e && e.HasComponent<ForceFieldComponent>())
        {
            auto& strength = e.GetComponent<ForceFieldComponent>().Strength;
            if (write)
                strength = value.x;
            else
                value = glm::vec4(strength, 0, 0, 0);
            return true;
        }
        if (field.rfind("Material.", 0) == 0)
        {
            auto dot = field.find('.', 9);
            if (dot == std::string::npos || dot + 1 == field.size())
                return false;
            uint32_t slot   = 0;
            auto     result = std::from_chars(field.data() + 9, field.data() + dot, slot);
            if (result.ec != std::errc() || result.ptr != field.data() + dot)
                return false;
            const auto name = field.substr(dot + 1);
            if (width)
            {
                *width = 0;
                if (channel >= 0 || MaterialToggle(scene, e, slot, std::string(name), width))
                    *width = 1;
                return true;
            }
            if (!e.HasComponent<MaterialParameterDriversComponent>())
            {
                if (!write)
                {
                    value = {};
                    return true;
                }
                e.AddComponent<MaterialParameterDriversComponent>();
            }
            auto& drivers = e.GetComponent<MaterialParameterDriversComponent>();
            scene.UpdateMaterialParameterDrivers(e);
            glm::vec4  effective(0);
            auto       table  = drivers.SlotValues.find(slot);
            const auto values = table == drivers.SlotValues.end() ? drivers.Values : table->second;
            if (values)
                for (const auto& v : *values)
                    if (v.Parameter == name && v.Resolved)
                        effective = {v.Value[0], v.Value[1], v.Value[2], v.Value[3]};
            if (write)
            {
                glm::vec4 output = value;
                if (channel >= 0)
                {
                    output          = effective;
                    output[channel] = value.x;
                }
                if (MaterialToggle(scene, e, slot, std::string(name)))
                    for (int i = 0; i < 4; ++i)
                        output[i] = output[i] >= .5f ? 1.f : 0.f;
                auto& overrides = drivers.SlotOverrides[slot];
                auto  found =
                    std::find_if(overrides.begin(), overrides.end(), [&](const auto& v) { return v.first == name; });
                std::array<float, 4> v {output.x, output.y, output.z, output.w};
                if (found == overrides.end())
                    overrides.emplace_back(name, v);
                else
                    found->second = v;
                scene.UpdateMaterialParameterDrivers(e);
            }
            else
                value = channel >= 0 ? glm::vec4(effective[channel], 0, 0, 0) : effective;
            return true;
        }
        auto access = [&](auto& v) {
            using T             = std::decay_t<decltype(v)>;
            constexpr int count = std::is_same_v<T, float>     ? 1 :
                                  std::is_same_v<T, glm::vec2> ? 2 :
                                  std::is_same_v<T, glm::vec3> ? 3 :
                                                                 4;
            if (channel >= count)
                return false;
            if (width)
            {
                *width = channel < 0 ? count : 1;
                return true;
            }
            auto get = [&](int i) -> float& {
                if constexpr (std::is_same_v<T, float>)
                    return v;
                else
                    return v[i];
            };
            if (channel >= 0)
            {
                if (write)
                    get(channel) = value.x;
                else
                    value = {get(channel), 0, 0, 0};
            }
            else
            {
                if (write)
                    for (int i = 0; i < count; ++i)
                        get(i) = value[i];
                else
                {
                    value = {};
                    for (int i = 0; i < count; ++i)
                        value[i] = get(i);
                }
            }
            return true;
        };
        auto component = [&](auto type, auto member) {
            using T = decltype(type);
            if (width)
            {
                if constexpr (std::is_same_v<std::decay_t<decltype(type.*member)>, bool>)
                    return true;
                else
                    return access(type.*member);
            }
            if (!e.HasComponent<T>())
                return false;
            bool ok = false;
            auto apply = [&](auto& c) {
                if constexpr (std::is_same_v<std::decay_t<decltype(c.*member)>, bool>)
                {
                    float scalar = c.*member ? 1.f : 0.f;
                    ok           = access(scalar);
                    if (write && ok)
                        c.*member = scalar >= .5f;
                }
                else
                    ok = access(c.*member);
            };
            if (write)
                e.PatchComponent<T>(apply);
            else
                apply(e.GetComponent<T>());
            return ok;
        };
        if (field.size() > 10 && field.rfind("Bone.", 0) == 0 && field.substr(field.size() - 5) == ".Turn" &&
            channel == -1 && e && e.HasComponent<AnimatorComponent>())
        {
            auto& actor = e.GetComponent<AnimatorComponent>();
            if (!actor.SkeletonSource && !scene.PrepareAnimator(e))
                return false;
            const auto& skeleton = actor.SkeletonSource->GetData();
            auto        name     = std::string(field.substr(5, field.size() - 10));
            int         joint    = skeleton.FindJoint(name);
            if (joint < 0 || skeleton.Joints[joint].NodeKey.rfind("sprite/", 0) != 0)
                return false;
            if (write)
            {
                if (!std::isfinite(value.x))
                    return false;
                if (value.x == 0)
                    actor.SpriteTurns.erase(name);
                else
                    actor.SpriteTurns[name] = value.x;
                if (actor.Player)
                    scene.ApplyAnimatorPose(e, actor.Player->GetPose());
            }
            else
            {
                auto it = actor.SpriteTurns.find(name);
                value   = {it == actor.SpriteTurns.end() ? 0.f : it->second, 0, 0, 0};
            }
            return true;
        }
        if (field.rfind("IK.", 0) == 0 && e && e.HasComponent<IKComponent>())
        {
            auto& constraints = e.GetComponent<IKComponent>().Constraints;
            for (auto& c : constraints)
            {
                const auto prefix = "IK." + c.Name + ".";
                if (field.rfind(prefix, 0) != 0)
                    continue;
                const auto member = field.substr(prefix.size());
                if (auto limb = std::get_if<TwoBoneIK>(&c.Data);
                    limb && limb->Planar &&
                    ((member == "Target" && (channel == 0 || channel == 1)) || (member == "FlipBend" && channel == -1)))
                {
                    if (write && !std::isfinite(value.x))
                        return false;
                    if (member == "FlipBend")
                    {
                        if (write)
                            limb->FlipBend = value.x >= .5f;
                        else
                            value = {float(limb->FlipBend), 0, 0, 0};
                    }
                    else
                    {
                        auto& axis = limb->Target.Position[channel];
                        if (write)
                            axis = value.x;
                        else
                            value = {axis, 0, 0, 0};
                    }
                    return true;
                }
                float*     target = member == "Weight" ? &c.Weight : nullptr;
                if (auto* body = std::get_if<FullBodyIK>(&c.Data); body && member.rfind("Effectors.", 0) == 0)
                {
                    auto   dot   = member.find('.', 10);
                    size_t index = 0;
                    if (dot != std::string::npos)
                    {
                        auto parsed = std::from_chars(member.data() + 10, member.data() + dot, index);
                        if (parsed.ec == std::errc() && parsed.ptr == member.data() + dot &&
                            index < body->Effectors.size())
                        {
                            auto& eff      = body->Effectors[index];
                            auto  property = member.substr(dot + 1);
                            if (property == "PositionWeight")
                                target = &eff.PositionWeight;
                            if (property == "RotationWeight")
                                target = &eff.RotationWeight;
                        }
                    }
                }
                if (auto* feet = std::get_if<FootPlacementIK>(&c.Data); feet && member.rfind("Legs.", 0) == 0)
                {
                    auto   dot   = member.find('.', 5);
                    size_t index = 0;
                    if (dot != std::string::npos)
                    {
                        const auto parsed = std::from_chars(member.data() + 5, member.data() + dot, index);
                        if (parsed.ec == std::errc() && parsed.ptr == member.data() + dot &&
                            index < feet->Legs.size() && member.substr(dot + 1) == "LockWeight")
                            target = &feet->Legs[index].LockWeight;
                    }
                }
                if (!target || (write && !std::isfinite(value.x)))
                    return false;
                if (write)
                    *target = std::clamp(value.x, 0.f, 1.f);
                else
                    value = {*target, 0, 0, 0};
                return true;
            }
            return false;
        }
        if (field == "AimConstraint.Weight")
        {
            if (write && !std::isfinite(value.x))
                return false;
            if (write)
                value.x = std::clamp(value.x, 0.f, 1.f);
            return component(AimConstraintComponent {}, &AimConstraintComponent::Weight);
        }
        if (field == "AimConstraint.Active")
            return component(AimConstraintComponent {}, &AimConstraintComponent::Active);
        if (field == "MultiParentConstraint.Weight")
        {
            if (write && !std::isfinite(value.x))
                return false;
            if (write)
                value.x = std::clamp(value.x, 0.f, 1.f);
            return component(MultiParentConstraintComponent {}, &MultiParentConstraintComponent::Weight);
        }
        if (field == "MultiParentConstraint.Active")
            return component(MultiParentConstraintComponent {}, &MultiParentConstraintComponent::Active);
        // Two exact 16-bit lanes survive a float curve even when layer 31 is set.
        auto mask = [&](auto type, auto member, bool sorting = false) {
            using T = decltype(type);
            if (width)
            {
                *width = channel < 0 ? 2 : 1;
                return channel < 2;
            }
            if (!e.HasComponent<T>())
                return false;
            uint32_t  bits = sorting ? SortingLayerValue(e) : e.GetComponent<T>().*member;
            glm::vec2 pair {float(bits & 65535u), float(bits >> 16)};
            if (!access(pair) || !std::isfinite(pair.x) || !std::isfinite(pair.y))
                return false;
            if (write)
            {
                pair = glm::round(glm::clamp(pair, 0.f, 65535.f));
                const uint32_t layer = uint32_t(pair.x) | (uint32_t(pair.y) << 16);
                if (sorting)
                    SortingLayerValue(e, &layer);
                else
                    e.PatchComponent<T>([&](T& c) { c.*member = layer; });
            }
            return true;
        };
        if (field == "Line.SortingLayer")
            return mask(LineComponent {}, &RibbonStyle::SortingLayer);
        if (field == "Trail.SortingLayer")
            return mask(TrailComponent {}, &RibbonStyle::SortingLayer);
        auto ribbonKey = [&](auto* type, bool order) {
            using T = std::remove_pointer_t<decltype(type)>;
            if (!width && !e.HasComponent<T>())
                return false;
            auto  member = order ? &RibbonStyle::SortingOrder : &RibbonStyle::MaskInteraction;
            float scalar = width ? 0.f : float(e.GetComponent<T>().*member);
            if (!access(scalar) || !std::isfinite(scalar))
                return false;
            if (!width && write)
            {
                const int key = order ?
                                    int(std::clamp(std::round(double(scalar)), double(INT32_MIN), double(INT32_MAX))) :
                                    int(std::clamp(std::round(scalar), 0.f, 2.f));
                SortingValue<T>(e, member, &key);
            }
            return true;
        };
        if (field == "Line.SortingOrder" || field == "Line.MaskInteraction")
            return ribbonKey(static_cast<LineComponent*>(nullptr), field == "Line.SortingOrder");
        if (field == "Trail.SortingOrder" || field == "Trail.MaskInteraction")
            return ribbonKey(static_cast<TrailComponent*>(nullptr), field == "Trail.SortingOrder");
        if (field == "Transform.SortingLayer")
            return mask(TransformComponent {}, &TransformComponent::SortingLayer, true);
        if (field == "Transform.SortingOrder" || field == "Transform.MaskInteraction")
        {
            const bool order  = field == "Transform.SortingOrder";
            float      scalar = width ? 0.f : float(order ? ReadSortingOrder(e) : SortingInteraction(e));
            if (!access(scalar) || !std::isfinite(scalar))
                return false;
            if (!width && write)
            {
                if (order)
                    WriteSortingOrder(
                        e, int(std::clamp(std::round(double(scalar)), double(INT32_MIN), double(INT32_MAX))));
                else
                {
                    const int mode = int(std::clamp(std::round(scalar), 0.f, 2.f));
                    SortingInteraction(e, &mode);
                }
            }
            return true;
        }
        if (field == "Transform.RenderLayers")
            return mask(TransformComponent {}, &TransformComponent::RenderLayers);
        if (field == "Transform.CastWhenHidden")
            return component(TransformComponent {}, &TransformComponent::CastWhenHidden);
        if (field == "DirLight.RenderLayers")
            return mask(DirLightComponent {}, &DirLightComponent::RenderLayers);
        if (field == "PointLight.RenderLayers")
            return mask(PointLightComponent {}, &PointLightComponent::RenderLayers);
        if (field == "SpotLight.RenderLayers")
            return mask(SpotLightComponent {}, &SpotLightComponent::RenderLayers);
        if (field == "AreaLight.RenderLayers")
            return mask(AreaLightComponent {}, &AreaLightComponent::RenderLayers);
        if (field == "Camera.RenderLayers")
            return mask(CameraComponent {}, &CameraComponent::RenderLayers);
        if (field == "Camera.Rectangle")
            return component(CameraComponent {}, &CameraComponent::Rectangle);
        if (field == "Camera.ClearColour")
            return component(CameraComponent {}, &CameraComponent::ClearColour);
        if (field == "Camera.PostEffects")
            return component(CameraComponent {}, &CameraComponent::PostEffects);
        if (field == "Camera.PictureWidth" || field == "Camera.PictureHeight" || field == "Camera.PictureMode" ||
            field == "Camera.PictureFilter")
        {
            if (width)
                return channel <= 0;
            if (!e.HasComponent<CameraComponent>())
                return false;
            auto  picture = scene.GetPicture();
            float scalar  = field == "Camera.PictureWidth"  ? float(picture.Width) :
                            field == "Camera.PictureHeight" ? float(picture.Height) :
                            field == "Camera.PictureMode"   ? float(picture.Mode) :
                                                              float(picture.Filter);
            if (!access(scalar) || !std::isfinite(scalar))
                return false;
            if (write)
            {
                auto number = uint32_t(std::clamp(std::round(scalar), 0.f, 16384.f));
                if (field == "Camera.PictureWidth")
                    picture.Width = number;
                if (field == "Camera.PictureHeight")
                    picture.Height = number;
                if (field == "Camera.PictureMode")
                    picture.Mode = PictureMode(number);
                if (field == "Camera.PictureFilter")
                    picture.Filter = PictureFilter(number);
                if (!picture.Valid())
                    return false;
                scene.PictureOverride = picture;
            }
            return true;
        }
        if (field == "Camera.Order" || field == "Camera.Clear")
        {
            if (width)
                return channel <= 0;
            if (!e.HasComponent<CameraComponent>())
                return false;
            const auto& camera = e.GetComponent<CameraComponent>();
            float       scalar = field == "Camera.Order" ? float(camera.Order) : float(camera.Clear);
            if (!access(scalar) || !std::isfinite(scalar))
                return false;
            if (write)
                e.PatchComponent<CameraComponent>([&](auto& c) {
                    if (field == "Camera.Clear")
                        c.Clear = CameraClear(int(std::round(std::clamp(scalar, 0.f, 3.f))));
                    else
                        c.Order = int(std::clamp(std::round(double(scalar)), double(INT32_MIN), double(INT32_MAX)));
                });
            return true;
        }
        if (field == "Transform.Position")
            return component(TransformComponent {}, &TransformComponent::Position);
        if (field == "Transform.Rotation")
            return component(TransformComponent {}, &TransformComponent::Rotation);
        if (field == "Transform.Scale")
            return component(TransformComponent {}, &TransformComponent::Scale);
        if (field == "Text.Size")
            return component(TextComponent {}, &TextComponent::Size);
        if (field == "Text.Color")
            return component(TextComponent {}, &TextComponent::Color);
        if (field == "Text.WrapWidth")
            return component(TextComponent {}, &TextComponent::WrapWidth);
        if (field == "Text.BoxHeight")
            return component(TextComponent {}, &TextComponent::BoxHeight);
        if (field == "Text.LineSpacing")
            return component(TextComponent {}, &TextComponent::LineSpacing);
        if (field == "Text.LetterSpacing")
            return component(TextComponent {}, &TextComponent::LetterSpacing);
        if (field == "Line.Color")
            return component(LineComponent {}, &LineComponent::Color);
        if (field == "Line.EndColor")
            return component(LineComponent {}, &LineComponent::EndColor);
        if (field == "Line.Width")
            return component(LineComponent {}, &LineComponent::Width);
        if (field == "Line.EndWidth")
            return component(LineComponent {}, &LineComponent::EndWidth);
        if (field == "Line.Emitting")
            return component(LineComponent {}, &LineComponent::Emitting);
        if (field == "Trail.Color")
            return component(TrailComponent {}, &TrailComponent::Color);
        if (field == "Trail.EndColor")
            return component(TrailComponent {}, &TrailComponent::EndColor);
        if (field == "Trail.Width")
            return component(TrailComponent {}, &TrailComponent::Width);
        if (field == "Trail.EndWidth")
            return component(TrailComponent {}, &TrailComponent::EndWidth);
        if (field == "Trail.Emitting")
            return component(TrailComponent {}, &TrailComponent::Emitting);
        if (field == "Sprite.Size")
            return component(SpriteRendererComponent {}, &SpriteRendererComponent::Size);
        if (field == "Sprite.PivotOffset")
            return component(SpriteRendererComponent {}, &SpriteRendererComponent::PivotOffset);
        if (field == "Sprite.Color")
            return component(SpriteRendererComponent {}, &SpriteRendererComponent::Color);
        if (field == "Volume.Weight")
        {
            if (width)
                return true;
            if (!e.HasComponent<VolumeComponent>())
                return false;
            float weight = e.GetComponent<VolumeComponent>().Weight;
            if (!access(weight))
                return false;
            if (write)
                e.PatchComponent<VolumeComponent>([&](auto& v) { v.Weight = std::clamp(weight, 0.f, 1.f); });
            return true;
        }
        if (field == "Sprite.TilingFactor")
            return component(SpriteRendererComponent {}, &SpriteRendererComponent::TilingFactor);
        if (field == "Sprite.UVRect")
            return component(SpriteRendererComponent {}, &SpriteRendererComponent::UVRect);
        // Published Light.Intensity is vector radiance; typed PointLight/DirLight.Intensity paths use physical units.
        auto legacyLight = [&](auto type, bool specular, bool ambient) {
            using T = decltype(type);
            if (width)
            {
                glm::vec3 radiance {};
                return access(radiance);
            }
            if (!e.HasComponent<T>())
                return false;
            auto apply = [&](auto& light) {
                float intensity = light.Intensity;
                if constexpr (std::is_same_v<T, PointLightComponent>)
                    intensity = ToCandela(intensity, light.Unit);
                auto      radiance = LightRadiance(light, intensity);
                glm::vec3 diffuse  = radiance * light.DiffuseScale;
                glm::vec3 legacy   = ambient ? glm::vec3(0) : specular ? radiance * light.SpecularScale : diffuse;
                bool      ok       = access(legacy);
                if (write && ok && !ambient)
                {
                    if (specular)
                    {
                        float magnitude     = glm::length(radiance);
                        light.SpecularScale = magnitude > 0 ? glm::length(legacy) / magnitude : 0;
                    }
                    else
                    {
                        auto spec = radiance * light.SpecularScale;
                        MigrateLightEmission(light, legacy, spec);
                        if constexpr (std::is_same_v<T, PointLightComponent>)
                            light.Intensity = FromCandela(light.Intensity, light.Unit);
                    }
                }
                return ok;
            };
            bool ok = false;
            if (write)
                e.PatchComponent<T>([&](auto& light) { ok = apply(light); });
            else
            {
                auto copy = e.GetComponent<T>();
                ok        = apply(copy);
            }
            return ok;
        };
        if (field == "PointLight.Diffuse_Intensity")
            return legacyLight(PointLightComponent {}, false, false);
        if (field == "PointLight.Specular_Intensity")
            return legacyLight(PointLightComponent {}, true, false);
        if (field == "PointLight.Ambient_Intensity")
            return legacyLight(PointLightComponent {}, false, true);
        if (field == "DirLight.Diffuse_Intensity")
            return legacyLight(DirLightComponent {}, false, false);
        if (field == "DirLight.Specular_Intensity")
            return legacyLight(DirLightComponent {}, true, false);
        if (field == "DirLight.Ambient_Intensity")
            return legacyLight(DirLightComponent {}, false, true);
        if (field == "Light.Intensity" || field == "Light.DiffuseIntensity")
        {
            if (width || e.HasComponent<PointLightComponent>())
                return legacyLight(PointLightComponent {}, false, false);
            if (e.HasComponent<DirLightComponent>())
                return legacyLight(DirLightComponent {}, false, false);
            return false;
        }
#define LIGHT_PROPERTY(TYPE, PREFIX, FIELD) \
    if (field == PREFIX "." #FIELD) \
        return component(TYPE {}, &TYPE::FIELD);
#define EMISSION_PROPERTIES(TYPE, PREFIX) \
    LIGHT_PROPERTY(TYPE, PREFIX, Color) \
    LIGHT_PROPERTY(TYPE, PREFIX, Intensity) \
    LIGHT_PROPERTY(TYPE, PREFIX, Temperature) \
    LIGHT_PROPERTY(TYPE, PREFIX, DiffuseScale) LIGHT_PROPERTY(TYPE, PREFIX, SpecularScale)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Color)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Strength)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Height)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", InnerRadius)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Radius)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", InnerAngle)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Angle)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Falloff)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", ShadowStrength)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Softness)
        LIGHT_PROPERTY(Light2DComponent, "Light2D", Glow)
        EMISSION_PROPERTIES(PointLightComponent, "PointLight")
        EMISSION_PROPERTIES(DirLightComponent, "DirLight")
        EMISSION_PROPERTIES(SpotLightComponent, "SpotLight")
        EMISSION_PROPERTIES(AreaLightComponent, "AreaLight")
        LIGHT_PROPERTY(AreaLightComponent, "AreaLight", Width)
        LIGHT_PROPERTY(AreaLightComponent, "AreaLight", Height)
        LIGHT_PROPERTY(AreaLightComponent, "AreaLight", Radius)
        LIGHT_PROPERTY(AreaLightComponent, "AreaLight", Range)
        LIGHT_PROPERTY(AreaLightComponent, "AreaLight", TwoSided)
        LIGHT_PROPERTY(AreaLightComponent, "AreaLight", UseTemperature)
        if (field == "SpotLight.Beam.Intensity" || field == "SpotLight.Beam.Length" ||
            field == "SpotLight.Beam.Enabled")
        {
            if (width)
                return true;
            if (!e.HasComponent<SpotLightComponent>())
                return false;
            bool ok    = false;
            auto apply = [&](auto& c) {
                if (field == "SpotLight.Beam.Enabled")
                {
                    float enabled = c.Beam.Enabled ? 1.f : 0.f;
                    ok            = access(enabled);
                    if (write && ok)
                        c.Beam.Enabled = enabled >= .5f;
                }
                else
                {
                    ok = access(field == "SpotLight.Beam.Intensity" ? c.Beam.Intensity : c.Beam.Length);
                }
            };
            if (write)
                e.PatchComponent<SpotLightComponent>(apply);
            else
            {
                auto c = e.GetComponent<SpotLightComponent>();
                apply(c);
            }
            return ok;
        }
        LIGHT_PROPERTY(SpotLightComponent, "SpotLight", Range)
        LIGHT_PROPERTY(SpotLightComponent, "SpotLight", InnerConeAngle)
        LIGHT_PROPERTY(SpotLightComponent, "SpotLight", OuterConeAngle)
        LIGHT_PROPERTY(SpotLightComponent, "SpotLight", CookieRotation)
        LIGHT_PROPERTY(SpotLightComponent, "SpotLight", CookieScale)
        LIGHT_PROPERTY(PointLightComponent, "PointLight", Range)
        LIGHT_PROPERTY(DirLightComponent, "DirLight", Direction)
#undef EMISSION_PROPERTIES
#undef LIGHT_PROPERTY
        if (field.rfind("Camera.", 0) == 0 && e && e.HasComponent<CameraComponent>())
        {
            auto& c = e.GetComponent<CameraComponent>().SceneCamera;
#define CAMERA(N) \
    if (field == "Camera." #N) \
    { \
        if (write) \
            c.Set##N(value.x); \
        else \
            value = {c.Get##N(), 0, 0, 0}; \
        return true; \
    }
            CAMERA(PerspectiveVerticalFOV)
            CAMERA(PerspectiveNearClip)
            CAMERA(PerspectiveFarClip)
            CAMERA(OrthographicSize) CAMERA(OrthographicNearClip)
                CAMERA(OrthographicFarClip) if (field == "Camera.Exposure")
            {
                if (write)
                    c.SetExposure(value.x);
                else
                    value = {static_cast<const Camera&>(c).GetExposure(), 0, 0, 0};
                return true;
            }
            if (field.rfind("Camera.Lens.", 0) == 0)
            {
                auto   post   = c.ResolvePostProcess(scene.GetPostProcessSettings());
                float* target = nullptr;
                if (field == "Camera.Lens.Vignette.Intensity")
                    target = &post.Lens.Vignette.Intensity;
                if (field == "Camera.Lens.ChromaticAberration.Intensity")
                    target = &post.Lens.ChromaticAberration.Intensity;
                if (field == "Camera.Lens.FilmGrain.Intensity")
                    target = &post.Lens.FilmGrain.Intensity;
                if (field == "Camera.Lens.Halation.Intensity")
                    target = &post.Lens.Halation.Intensity;
                if (!target)
                    return false;
                if (write)
                {
                    *target = value.x;
                    c.SetPostProcessOverride(post.Validated());
                }
                else
                    value = {*target, 0, 0, 0};
                return true;
            }
            if (field == "Camera.DepthOfField.FocusDistance" || field == "Camera.Aperture")
            {
                auto  post = c.ResolvePostProcess(scene.GetPostProcessSettings());
                auto& target =
                    field == "Camera.Aperture" ? post.Exposure.Camera.Aperture : post.DepthOfField.FocusDistance;
                if (write)
                {
                    target = value.x;
                    c.SetPostProcessOverride(post);
                }
                else
                    value = {target, 0, 0, 0};
                return true;
            }
            if (field.rfind("Camera.ColorGrading.", 0) == 0)
            {
                auto settings =
                    static_cast<const Camera&>(c).GetPostProcessOverride().value_or(scene.GetPostProcessSettings());
                auto&  g      = settings.ColorGrading;
                float* target = nullptr;
                if (field == "Camera.ColorGrading.Temperature")
                    target = &g.Temperature;
                if (field == "Camera.ColorGrading.Tint")
                    target = &g.Tint;
                if (field == "Camera.ColorGrading.Contrast")
                    target = &g.Contrast;
                if (field == "Camera.ColorGrading.Saturation")
                    target = &g.Saturation;
                if (!target)
                    return false;
                if (write)
                {
                    *target = value.x;
                    c.SetPostProcessOverride(settings);
                }
                else
                    value = {*target, 0, 0, 0};
                return true;
            }
            if (field == "Camera.Exposure.ManualEV100" || field == "Camera.Exposure.Compensation")
            {
                auto  post     = c.ResolvePostProcess(scene.GetPostProcessSettings());
                auto& settings = post.Exposure;
                auto& target   = field == "Camera.Exposure.ManualEV100" ? settings.ManualEV100 : settings.Compensation;
                if (write)
                {
                    target = value.x;
                    c.SetPostProcessOverride(post);
                }
                else
                    value = {target, 0, 0, 0};
                return true;
            }
#undef CAMERA
        }
        if (e && e.HasComponent<TextComponent>())
        {
            bool ok    = false;
            auto apply = [&](TextComponent& c) {
                if (field == "Text.Outline.Width")
                    ok = access(c.Outline.Width);
                if (field == "Text.Outline.Color")
                    ok = access(c.Outline.Color);
                if (field == "Text.Shadow.Offset")
                    ok = access(c.Shadow.Offset);
                if (field == "Text.Shadow.Softness")
                    ok = access(c.Shadow.Softness);
                if (field == "Text.Shadow.Color")
                    ok = access(c.Shadow.Color);
            };
            if (write)
                e.PatchComponent<TextComponent>(apply);
            else
                apply(e.GetComponent<TextComponent>());
            return ok;
        }
        return false;
    }
} // namespace Kans
