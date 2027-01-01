#include "Kans3D/Scene/Serialization/SceneFields.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "../Debug/CaptureControls.h"
#include "../../../../Kans3D/vendor/json/single_include/nlohmann/json.hpp"
#include <glm/gtc/quaternion.hpp>
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/Renderer/Geometry/OcclusionMap.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Lighting/DynamicGI.h"
#include "Kans3D/RHI/Backend.h"
#include <algorithm>
#include "KansEditorCore/UI/SourceBuild.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Scene/Scene.h"
#include "ComponentEditors.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "ScriptFieldWidgets.h"
#include "UI/Fields/PropertyRow.h"
#include <misc/cpp/imgui_stdlib.h>
#include "../Panels/Scene/PropertiesPanel.h"
#include "../Panels/Timeline/TimelineFieldPreview.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "UI/Widgets/BloomSettingsWidget.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "ScriptList.h"
#include "UI/Widgets/ShadowSettingsWidget.h"

namespace Kans::ComponentEditors
{
    static void LayerPicker(const char* label, uint32_t& mask)
    {
        if (!PropertyGrid::Row(label))
            return;
        const auto& layers = KansFileSystem::RenderLayers();
        std::string summary;
        if (!mask)
            summary = "None";
        else if (mask == UINT32_MAX)
            summary = "All";
        else
            for (unsigned slot : layers.Order)
                if (mask & (1u << slot))
                {
                    if (!summary.empty())
                        summary += ", ";
                    summary += layers.Names[slot].empty() ? "Unknown " + std::to_string(slot) : layers.Names[slot];
                }
        if (ImGui::BeginCombo("##RenderLayers", summary.c_str()))
        {
            if (ImGui::Selectable("None", !mask))
                mask = 0;
            if (ImGui::Selectable("All", mask == UINT32_MAX))
                mask = UINT32_MAX;
            for (unsigned slot : layers.Order)
                if (!layers.Names[slot].empty())
                    ImGui::CheckboxFlags(layers.Names[slot].c_str(), &mask, 1u << slot);
            ImGui::EndCombo();
        }
    }

    void DrawTransform(Entity entity, ComponentUI&)
    {
        const int buttons = entity.GetComponent<TransformComponent>().Scale == glm::vec3(1.0f) ? 1 : 2;
        // Leave room for three single digits and the scale controls on narrow, high-DPI cards.
        const float controls = buttons * (ImGui::GetFrameHeight() + EditorTheme::Px(4)) +
                               3 * ImGui::CalcTextSize("0").x + EditorTheme::Px(18);
        if (!PropertyGrid::Begin("##Transform", 0.f, controls))
            return;
        // Uniform scaling stays on for the session, for every entity.
        static bool linkedScale = false;
        // Edits go through PatchComponent so the render world sees them; it only
        // notifies on an actual change.
        entity.PatchComponent<TransformComponent>([buttons](TransformComponent& c) {
            const char* names[]  = {"Movable", "Static"};
            int         mobility = int(c.RenderMobility);
            if (PropertyGrid::Combo("Mobility", names, 2, mobility))
                c.RenderMobility = Mobility(mobility);
            PropertyGrid::Checkbox("Cast when hidden", c.CastWhenHidden);
            PropertyGrid::Vec3("Position", c.Position, 0.0f, 0.1f, nullptr, buttons);
            glm::vec3 rotation = glm::degrees(c.Rotation);
            if (PropertyGrid::Vec3("Rotation", rotation, 0.0f, 0.5f, nullptr, buttons))
                c.Rotation = glm::radians(rotation);
            PropertyGrid::Vec3("Scale", c.Scale, 1.0f, 0.01f, &linkedScale, buttons);
        });
        if (entity.HasComponent<PrefabInstanceComponent>())
        {
            const char* names[]  = {"Movable", "Static"};
            int         mobility = int(entity.GetComponent<PrefabInstanceComponent>().SceneryMobility);
            if (entity.HasComponent<PrefabOwnedComponent>())
                PropertyGrid::Text("Prefab scenery", "Set this on the parent prefab.", true);
            else if (PropertyGrid::Combo("Prefab scenery", names, 2, mobility))
                entity.PatchComponent<PrefabInstanceComponent>(
                    [&](auto& c) { c.SceneryMobility = Mobility(mobility); });
        }
        PropertyGrid::End();
    }

    static void SceneSettingsLink(ComponentUI& ui)
    {
        auto* panel = dynamic_cast<PropertiesPanel*>(&ui);
        if (panel && panel->OpenSceneSettings && PropertyGrid::Begin("##SceneLink"))
        {
            if (PropertyGrid::Row("Scene"))
            {
                const float width = ImGui::CalcTextSize("Scene Settings").x + 2 * ImGui::GetStyle().FramePadding.x;
                if (ImGui::Button(width <= ImGui::GetContentRegionAvail().x ? "Scene Settings" : "Settings"))
                    panel->OpenSceneSettings();
            }
            PropertyGrid::End();
        }
    }

    void DrawCamera(Entity entity, ComponentUI& ui)
    {
        static SceneCamera defaults {}; // Its getters are not const.
        entity.PatchComponent<CameraComponent>([&](CameraComponent& c) {
            auto& camera = c.SceneCamera;
            if (PropertyGrid::BeginGroup("Basics"))
            {
                PropertyGrid::Checkbox("Primary", c.Primary);
                bool draw = c.Draw.value_or((ui.GetScene() && ui.GetScene()->GetCameraEntity() == entity) ||
                                            c.Output.IsValid());
                if (PropertyGrid::Checkbox("Draw", draw))
                    c.Draw = draw;
                LayerPicker("Show layers", c.RenderLayers);
                if (PropertyGrid::Row("Order"))
                    ImGui::InputInt("##Order", &c.Order);
                const char* options[] = {"Sky", "Colour", "Only depth", "Nothing"};
                int         clear     = int(c.Clear);
                if (PropertyGrid::Combo("Clear", options, 4, clear))
                    c.Clear = CameraClear(clear);
                if (c.Clear == CameraClear::Colour && PropertyGrid::Row("Colour"))
                    ImGui::ColorEdit4("##Clear", &c.ClearColour.x);
                if (PropertyGrid::Row("Rectangle", "Left, top, width and height as fractions of the picture."))
                    ImGui::DragFloat4("##Rectangle", &c.Rectangle.x, .005f, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                if (PropertyGrid::Row("Post effects",
                                      "Effects run once on the whole picture and skip cameras with this option off."))
                    ImGui::Checkbox("##PostEffects", &c.PostEffects);
                ui.FilteredAssetPicker("Output", AssetType::Texture, c.Output, [](const std::filesystem::path& path) {
                    auto ext = path.extension().string();
                    std::transform(
                        ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return std::tolower(ch); });
                    return ext == ".rendertexture";
                });
                ImGui::TextDisabled("Only a Render Texture can receive a camera picture.");
                if (c.Output.IsValid())
                    PropertyGrid::Checkbox("Full quality", c.FullQuality);
                static const bool fixedDefault = false;
                PropertyGrid::Checkbox("Constrain aspect ratio", c.FixedAspectRatio, &fixedDefault);
                // Width over height the camera keeps while constrained (the viewport letterboxes to it).
                const float aspectDefault = defaults.GetAspectRatio();
                float       aspect        = camera.GetAspectRatio();
                ImGui::BeginDisabled(!c.FixedAspectRatio);
                if (PropertyGrid::Float("Aspect ratio", aspect, 0.01f, 0.1f, 10.0f, "%.4f", &aspectDefault) &&
                    c.FixedAspectRatio)
                    camera.SetAspectRatio(std::clamp(aspect, 0.1f, 10.0f));
                ImGui::EndDisabled();
                auto& projections = SceneFields::projections;
                int         projection        = int(camera.GetProjectionType());
                const int   projectionDefault = int(defaults.GetProjectionType());
                if (PropertyGrid::Combo("Projection", projections, 2, projection, &projectionDefault))
                    camera.SetProjectionType(SceneCamera::ProjectionType(projection));
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Lens"))
            {
                if (camera.GetProjectionType() == SceneCamera::ProjectionType::Perspective)
                {
                    const float fovDefault = defaults.GetPerspectiveVerticalFOV(), nearDefault = defaults.GetPerspectiveNearClip(),
                                farDefault = defaults.GetPerspectiveFarClip();
                    float fov = camera.GetPerspectiveVerticalFOV();
                    if (PropertyGrid::Float("Vertical FOV", fov, 0.1f, SceneFields::FovLower, SceneFields::FovUpper, "%.1f°", &fovDefault))
                        camera.SetPerspectiveVerticalFOV(fov);
                    float nearClip = camera.GetPerspectiveNearClip();
                    if (PropertyGrid::Float("Near clip", nearClip, 0.01f, 0.001f, 1000.0f, "%.3f m", &nearDefault))
                        camera.SetPerspectiveNearClip(nearClip);
                    float farClip = camera.GetPerspectiveFarClip();
                    if (PropertyGrid::Float("Far clip", farClip, 1.0f, 0.01f, 100000.0f, "%.1f m", &farDefault))
                        camera.SetPerspectiveFarClip(farClip);
                }
                else
                {
                    const float sizeDefault = defaults.GetOrthographicSize(), nearDefault = defaults.GetOrthographicNearClip(),
                                farDefault = defaults.GetOrthographicFarClip();
                    float size = camera.GetOrthographicSize();
                    if (PropertyGrid::Float("Size", size, 0.1f, 0.01f, 10000.0f, "%.3f m", &sizeDefault))
                        camera.SetOrthographicSize(size);
                    float nearClip = camera.GetOrthographicNearClip();
                    if (PropertyGrid::Float("Near clip", nearClip, 0.1f, 0.0f, 0.0f, "%.3f m", &nearDefault))
                        camera.SetOrthographicNearClip(nearClip);
                    float farClip = camera.GetOrthographicFarClip();
                    if (PropertyGrid::Float("Far clip", farClip, 0.1f, 0.0f, 0.0f, "%.3f m", &farDefault))
                        camera.SetOrthographicFarClip(farClip);
                }
                PropertyGrid::EndGroup();
            }
            {
                // Sharpness and the reactive settings are post-processing: changing them here gives the
                // camera a post override (a copy of the scene's settings), like editing it below.
                auto antiAliasing = camera.GetAntiAliasing();
                auto upscaling    = camera.GetUpscaling();
                auto settings     = camera.ResolvePostProcess(ui.GetScene() ? ui.GetScene()->GetPostProcessSettings() :
                                                                              PostProcessSettings {});
                const auto defaultMode = defaults.GetAntiAliasing();
                const auto edits =
                    DrawAntiAliasingGroup(antiAliasing, upscaling, settings.Temporal, nullptr, &defaultMode);
                if (edits.Mode)
                    camera.SetAntiAliasing(antiAliasing);
                if (camera.GetProjectionType() == SceneCamera::ProjectionType::Orthographic &&
                    antiAliasing == AntiAliasing::TAA)
                    PropertyGrid::Text("Orthographic view", "FXAA at native size");
                if (edits.Upscaling)
                    camera.SetUpscaling(upscaling);
                if (edits.Temporal)
                    camera.SetPostProcessOverride(settings);
            }
            SceneSettingsLink(ui);
            // Post-processing normally comes from the scene; an override applies to this camera only.
            bool overridden = camera.GetPostProcessOverride().has_value();
            bool toggled    = false;
            const bool open = PropertyGrid::BeginGroup("Override post", &overridden, &toggled);
            if (toggled)
                camera.SetPostProcessOverride(
                    overridden ? std::optional<PostProcessSettings>(
                                     ui.GetScene() ? ui.GetScene()->GetPostProcessSettings() : PostProcessSettings {}) :
                                 std::nullopt);
            if (open)
            {
                if (camera.GetPostProcessOverride())
                {
                    auto settings = *camera.GetPostProcessOverride();
                    if (DrawPostProcessSettings(
                            settings,
                            [&](AssetID& dirt) { return ui.AssetPicker("Lens dirt", AssetType::Texture, dirt); },
                            [&](const char* label, AssetID& id) {
                                return ui.AssetPicker(label, AssetType::Material, id);
                            },
                            false,
                            [&](const char* label, AssetID& id) {
                                return ui.AssetPicker(label, AssetType::Texture, id);
                            },
                            [&](uint64_t& id) { return EntityField("Focus target", id, ui.GetScene()); }))
                        camera.SetPostProcessOverride(settings);
                }
                PropertyGrid::EndGroup();
            }
        });
    }

    namespace
    {
        void DrawEmission(LightEmission& c, const LightEmission& defaults, const char* unit)
        {
            LayerPicker("Light layers", c.RenderLayers);
            PropertyGrid::Color3("Color (linear)", c.Color, &defaults.Color);
            PropertyGrid::Checkbox("Use temperature", c.UseTemperature, &defaults.UseTemperature);
            if (c.UseTemperature)
                PropertyGrid::Float("Temperature (K)", c.Temperature, 10, 1000, 40000, "%.0f", &defaults.Temperature);
            PropertyGrid::Float(unit, c.Intensity, .1f, 0, 100000000, "%.3f", &defaults.Intensity);
            PropertyGrid::Float("Diffuse scale", c.DiffuseScale, .01f, 0, 1, "%.3f", &defaults.DiffuseScale);
            PropertyGrid::Float("Specular scale", c.SpecularScale, .01f, 0, 1, "%.3f", &defaults.SpecularScale);
            PropertyGrid::Float(
                "Volumetric scattering", c.VolumetricScattering, .01f, 0, 1000, "%.3f", &defaults.VolumetricScattering);
        }
        template<class T>
        void DrawPunctual(T& c, const T& defaults, float solidAngle)
        {
            int         unit    = int(c.Unit);
            const char* names[] = {"Candela", "Lumens"};
            if (PropertyGrid::Combo("Intensity unit", names, 2, unit))
            {
                c.Intensity = FromCandela(ToCandela(c.Intensity, c.Unit, solidAngle), LightUnit(unit), solidAngle);
                c.Unit      = LightUnit(unit);
            }
            DrawEmission(c, defaults, c.Unit == LightUnit::Candela ? "Intensity (cd)" : "Intensity (lm)");
            PropertyGrid::Checkbox("Volumetric shadow", c.VolumetricShadow, &defaults.VolumetricShadow);
            PropertyGrid::Float("Range (m)", c.Range, .1f, 0, SceneFields::RangeUpper, "%.2f", &defaults.Range);
        }
    } // namespace
    void DrawFogVolume(Entity entity, ComponentUI& ui)
    {
        SceneSettingsLink(ui);
        static const FogVolumeComponent defaults;
        entity.PatchComponent<FogVolumeComponent>([](auto& c) {
            if (PropertyGrid::BeginGroup("Medium"))
            {
                const char* shapes[] = {"Box", "Sphere"};
                int         shape    = int(c.Shape);
                constexpr int shapeCount = 2;
                static_assert(shapeCount == std::size(shapes));
                if (PropertyGrid::Combo("Shape", shapes, shapeCount, shape))
                    c.Shape = FogVolumeShape(shape);
                PropertyGrid::Float("Density", c.Density, .001f, 0, 100, "%.4f", &defaults.Density);
                PropertyGrid::Color3("Albedo", c.Albedo, &defaults.Albedo);
                PropertyGrid::Float("Edge falloff", c.EdgeFalloff, .01f, 0, 1, "%.3f", &defaults.EdgeFalloff);
                PropertyGrid::Checkbox("Density noise", c.Noise, &defaults.Noise);
                PropertyGrid::Float("Noise scale", c.NoiseScale, .01f, .0001f, 100, "%.3f", &defaults.NoiseScale);
                PropertyGrid::Float("Noise amount", c.NoiseAmount, .01f, 0, 1, "%.3f", &defaults.NoiseAmount);
                PropertyGrid::Vec3("Noise scroll", c.NoiseScroll, defaults.NoiseScroll, .01f);
                PropertyGrid::Checkbox("Follow wind", c.FollowWind, &defaults.FollowWind);
                PropertyGrid::EndGroup();
            }
        });
    }
    void DrawDirectionalLight(Entity entity, ComponentUI& ui)
    {
        SceneSettingsLink(ui);
        static const DirLightComponent defaults = [] {
            DirLightComponent light;
            DefaultDirectionalLight(light);
            return light;
        }();
        entity.PatchComponent<DirLightComponent>([](DirLightComponent& c) {
            if (PropertyGrid::BeginGroup("Light"))
            {
                PropertyGrid::Vec3("Direction", c.Direction, defaults.Direction, 0.01f);
                DrawEmission(c, defaults, "Intensity (lux)");
                PropertyGrid::Checkbox("Volumetric shadow", c.VolumetricShadow, &defaults.VolumetricShadow);
                PropertyGrid::EndGroup();
            }
            auto shadows = c.Shadows;
            if (DrawShadowSettings(shadows, true))
                c.Shadows = shadows.Validated();
            auto contact = c.ContactShadows;
            if (DrawContactShadowSettings(contact))
                c.ContactShadows = contact.Validated();
        });
    }

    void DrawPointLight(Entity entity, ComponentUI& ui)
    {
        SceneSettingsLink(ui);
        static const PointLightComponent defaults = [] {
            PointLightComponent light;
            DefaultPointLight(light);
            return light;
        }();
        entity.PatchComponent<PointLightComponent>([](PointLightComponent& c) {
            if (PropertyGrid::BeginGroup("Light"))
            {
                DrawPunctual(c, defaults, PointSolidAngle());
                PropertyGrid::Text("Position", "From the Transform", true);
                PropertyGrid::EndGroup();
            }
            auto shadows = c.Shadows;
            if (DrawShadowSettings(shadows, false))
                c.Shadows = shadows.Validated();
            auto contact = c.ContactShadows;
            if (DrawContactShadowSettings(contact))
                c.ContactShadows = contact.Validated();
        });
    }

    std::filesystem::path NewVolumeProfileFile(const std::filesystem::path& directory, const std::string& stem)
    {
        auto file = directory / std::filesystem::u8path(stem + ".volume");
        for (int i = 1; std::filesystem::exists(file); ++i)
            file = directory / std::filesystem::u8path(stem + std::to_string(i) + ".volume");
        if (auto error = WriteEditorSource(file, "{}\n", false))
        {
            CORE_ERROR("{}", error->Message);
            return {};
        }
        return file;
    }

    bool DrawVolumeProfilePicker(AssetID& id, const std::function<void()>& picker,
                                 const std::function<AssetID()>& create)
    {
        if (!PropertyGrid::Row("Profile"))
            return false;
        const auto& style = ImGui::GetStyle();
        const float width = ImGui::CalcTextSize("New").x + 2 * style.FramePadding.x;
        ImGui::SetNextItemWidth(-width - style.ItemSpacing.x);
        picker();
        ImGui::SameLine();
        if (!ImGui::SmallButton("New"))
            return false;
        auto created = create();
        if (!created.IsValid())
            return false;
        id = created;
        return true;
    }

    void DrawVolume(Entity entity, ComponentUI& ui)
    {
        SceneSettingsLink(ui);
        entity.PatchComponent<VolumeComponent>([&](auto& p) {
            if (PropertyGrid::BeginGroup("Settings", &p.Enabled))
            {
                ui.VolumeProfileEditor(p.Profile);
                PropertyGrid::Checkbox("Occlusion capture", p.CaptureOcclusion);
                if (p.CaptureOcclusion)
                {
                    p.Shape = VolumeShape::Box;
                    PropertyGrid::Int("Resolution", p.CaptureResolution, 16, 2048);
                    PropertyGrid::Vec3("Direction", p.CaptureDirection, 0.f);
                }
                const char* names[] = {"Global", "Box", "Sphere"};
                int shape = int(p.Shape);
                if (PropertyGrid::Combo("Shape", names, 3, shape))
                    p.Shape = VolumeShape(shape);
                if (p.Shape == VolumeShape::Box)
                {
                    PropertyGrid::Vec3("Half extents", p.HalfExtents, 1.f);
                    p.HalfExtents = glm::max(p.HalfExtents, glm::vec3(0));
                }
                if (p.Shape == VolumeShape::Sphere)
                    PropertyGrid::Float("Radius", p.Radius, .01f, 0, 100000);
                if (p.Shape != VolumeShape::Global)
                    PropertyGrid::Float("Blend distance", p.BlendDistance, .01f, 0, 100000);
                PropertyGrid::Float("Priority", p.Priority, .1f, -100000, 100000);
                PropertyGrid::Float("Weight", p.Weight, .01f, 0, 1);
                PropertyGrid::EndGroup();
            }
        });
        if (entity.GetComponent<VolumeComponent>().CaptureOcclusion && ui.GetScene() &&
            CaptureControls::Tree("Occlusion depth preview"))
        {
            auto& world = ui.GetScene()->GetRenderWorld();
            world.Synchronize(false);
            world.UpdateCover();
            if (auto map = world.Cover)
            {
                ImGui::Text("Active capture %d x %d, %zu sections",map->Size,map->Size,map->Inputs.size());
                auto origin=ImGui::GetCursorScreenPos();
                for (int y=0;y<64;++y)
                    for (int x=0;x<64;++x)
                    {
                        int shade=int(255*(1-map->Packed[16+(y*map->Size/64)*map->Size+x*map->Size/64]));
                        ImGui::GetWindowDrawList()->AddRectFilled({origin.x+3*x,origin.y+3*y},
                            {origin.x+3*x+3,origin.y+3*y+3},IM_COL32(shade,shade,shade,255));
                    }
                ImGui::Dummy({192,192});
            }
            ImGui::TreePop();
        }
    }

    void DrawVolumeProfile(VolumeProfileData& data, ComponentUI& ui)
    {
        auto* scene = ui.GetScene();
        const auto& params = VolumeParameters();
        auto inherited = [&](size_t i) {
            return scene ? params[i].Read(scene->GetPostProcessSettings(), scene->GetEnvironmentSettings()) :
                           params[i].Read({}, {});
        };
        if (scene && ImGui::Button("Copy from scene"))
            for (size_t i = 0; i < params.size(); ++i)
                data.Overrides[i] = inherited(i);
        // Keep override keys in registry order while presenting the editor cards' group order.
        static const auto groups = [] {
            std::vector<std::pair<std::string_view, std::vector<size_t>>> result;
            const auto& registry = VolumeParameters();
            for (std::string_view name : {"Post Processing", "Exposure", "Physical Camera", "Auto Exposure",
                                          "Depth of Field", "Color Grading", "Bloom", "Vignette",
                                          "Chromatic Aberration", "Film Grain", "Halation", "Sky", "Weather",
                                          "Lighting", "Ambient Occlusion", "Global illumination", "Reflections",
                                          "Screen-space trace", "Volumetric fog"})
                result.emplace_back(name, std::vector<size_t>{});
            for (size_t i = 0; i < registry.size(); ++i)
            {
                auto it = std::find_if(result.begin(), result.end(), [&](const auto& entry) {
                    return entry.first == registry[i].Group;
                });
                if (it == result.end())
                    result.push_back({registry[i].Group, {i}});
                else
                    it->second.push_back(i);
            }
            return result;
        }();
        for (const auto& [name, indices] : groups)
        {
            const char* group = name.data();
            if (indices.empty() || !PropertyGrid::BeginGroup(group))
                continue;
            ImGui::PushID(group);
            if (PropertyGrid::Row("Overrides"))
            {
                if (ImGui::SmallButton("All"))
                    for (size_t i : indices)
                        data.Overrides.try_emplace(i, inherited(i));
                ImGui::SameLine();
                if (ImGui::SmallButton("None"))
                    for (size_t i : indices)
                        data.Overrides.erase(i);
            }
            for (size_t i : indices)
            {
                const auto& p = params[i];
                bool on = data.Overrides.count(i) != 0;
                if (!PropertyGrid::Row(p.Label, p.ID, on))
                    continue;
                ImGui::PushID(p.ID);
                if (ImGui::Checkbox("##override", &on))
                {
                    if (on)
                        data.Overrides.emplace(i, inherited(i));
                    else
                        data.Overrides.erase(i);
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(!on);
                auto fallback = inherited(i);
                auto& value = on ? data.Overrides.at(i) : fallback;
                ImGui::SetNextItemWidth(-FLT_MIN);
                std::visit([&](auto& v) {
                    using T = std::decay_t<decltype(v)>;
                    const char* id = "##value";
                    if constexpr (std::is_same_v<T, bool>)
                        ImGui::Checkbox(id, &v);
                    else if constexpr (std::is_same_v<T, float>)
                    {
                        float upper = p.Upper;
                        if (!strcmp(p.ID, "PostProcess.Bloom.Intensity"))
                        {
                            auto mode = std::find_if(params.begin(), params.end(), [](const auto& entry) {
                                return !strcmp(entry.ID, "PostProcess.Bloom.Mode");
                            });
                            size_t index = size_t(mode - params.begin());
                            if (std::get<int>(data.Overrides.count(index) ? data.Overrides.at(index) : inherited(index))
                                == BloomSettings::EnergyConserving)
                                upper = 1;
                        }
                        ImGui::DragFloat(id, &v, p.Step, p.Lower, upper, p.Format, ImGuiSliderFlags_AlwaysClamp);
                    }
                    else if constexpr (std::is_same_v<T, glm::vec2>)
                        ImGui::DragFloat2(id, &v.x, p.Step, p.Lower, p.Upper, p.Format, ImGuiSliderFlags_AlwaysClamp);
                    else if constexpr (std::is_same_v<T, glm::vec3>)
                    {
                        if (strcmp(p.ID, "Environment.Fog.NoiseScroll"))
                            ImGui::ColorEdit3(id, &v.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                        else
                            ImGui::DragFloat3(id, &v.x, .01f);
                    }
                    else if constexpr (std::is_same_v<T, glm::ivec3>)
                        ImGui::DragInt3(id, &v.x, p.Step, int(p.Lower), int(p.Upper), "%d", ImGuiSliderFlags_AlwaysClamp);
                    else if constexpr (std::is_same_v<T, int>)
                    {
                        if (p.Choices)
                            ImGui::Combo(id, &v, p.Choices);
                        else
                            ImGui::DragInt(id, &v, p.Step, int(p.Lower), int(p.Upper), "%d", ImGuiSliderFlags_AlwaysClamp);
                    }
                    else if constexpr (std::is_same_v<T, AssetID>)
                    {
                        ImGui::NewLine();
                        ui.AssetPicker("", AssetType::Texture, v);
                    }
                    else
                    {
                        if (!strcmp(p.ID, "PostProcess.DepthOfField.Samples"))
                        {
                            int selected = v == 64 ? 1 : 0;
                            if (ImGui::Combo(id, &selected, "32\0" "64\0"))
                                v = selected ? 64 : 32;
                        }
                        else if (p.Upper > p.Lower)
                        {
                            int number = int(v);
                            if (ImGui::DragInt(id, &number, p.Step, int(p.Lower), int(p.Upper), "%d",
                                               ImGuiSliderFlags_AlwaysClamp))
                                v = T(number);
                        }
                        else
                            ImGui::InputScalar(id, sizeof(T) == 8 ? ImGuiDataType_U64 : ImGuiDataType_U32, &v);
                    }
                }, value);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::PopID();
            PropertyGrid::EndGroup();
        }
    }

    void DrawIrradianceVolume(Entity entity, ComponentUI& ui)
    {
        entity.PatchComponent<IrradianceVolumeComponent>([&](auto& p) {
            auto transform = ui.GetScene()->GetWorldTransform(entity);
            if (PropertyGrid::BeginGroup("Volume"))
            {
                const char* modes[] = {"Baked", "Realtime"};
                const int reset = int(IrradianceVolumeComponent{}.Mode);
                int mode = int(p.Mode);
                if (PropertyGrid::Combo("Mode", modes, 2, mode, &reset))
                    p.Mode = IrradianceVolumeMode(mode);
                PropertyGrid::Vec3("Extents", p.Extents, 2.f);
                p.Extents = glm::max(p.Extents, glm::vec3(.001f));
                PropertyGrid::Float("Spacing (m)", p.ProbeSpacing, .01f, .001f, 100000);
                IrradianceGrid grid(
                    p, transform, ui.GetScene()->GetRenderWorld().Settings.IrradianceVolumes.MaxProbesPerVolume);
                PropertyGrid::Text("Grid",
                                   std::to_string(grid.Size.x) + " x " + std::to_string(grid.Size.y) + " x " +
                                       std::to_string(grid.Size.z) + " (" + std::to_string(grid.Count()) + " probes)");
                PropertyGrid::Text(
                    "Memory", std::to_string(grid.Count() * (p.SHOrder == IrradianceOrder::L1 ? 24 : 56)) + " bytes");
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Sampling"))
            {
                PropertyGrid::Int("Importance", p.Importance, -1000000, 1000000);
                PropertyGrid::Float("Intensity", p.Intensity, .01f, 0, 10000);
                PropertyGrid::Float("Blend distance", p.BlendDistance, .01f, 0, 100000);
                PropertyGrid::Float("Normal bias (cells)", p.NormalBias, .01f, 0, 10);
                PropertyGrid::Float("View bias (cells)", p.ViewBias, .01f, 0, 10);
                PropertyGrid::EndGroup();
            }
            if (p.Mode == IrradianceVolumeMode::Realtime)
            {
                if (PropertyGrid::BeginGroup("Realtime"))
                {
                    const auto& storage = ui.GetScene()->GetRenderWorld().DynamicGI;
                    uint32_t probes = 0, active = 0;
                    if (storage)
                        for (const auto& grid : storage->VolumeStats)
                            if (grid.Id == uint64_t(entity.GetUUID()))
                            {
                                probes = grid.Probes;
                                active = grid.Active;
                            }
                    PropertyGrid::Text("Probes", std::to_string(probes));
                    PropertyGrid::Text("Active", std::to_string(active));
                    PropertyGrid::Text("Inactive", std::to_string(probes - active));
                    PropertyGrid::Text("Status", "Updated in real time");
                    auto device = RenderHardware::FindSharedDevice();
                    if (!device || !device->GetRayTracingCapabilities().RayTracingPipeline)
                        PropertyGrid::Text("Fallback", "VK_KHR_ray_tracing_pipeline unavailable, uses baked data if present");
                    PropertyGrid::EndGroup();
                }
            }
            else if (PropertyGrid::BeginGroup("Bake"))
            {
                const char* orders[] = {"L1", "L2"};
                int         order    = int(p.SHOrder) - 1;
                if (PropertyGrid::Combo("SH order", orders, 2, order))
                    p.SHOrder = IrradianceOrder(order + 1);
                const char* sizes[]    = {"16", "32", "64"};
                int         resolution = int(std::log2(p.CaptureResolution)) - 4;
                if (PropertyGrid::Combo("Capture resolution", sizes, 3, resolution))
                    p.CaptureResolution = 16u << resolution;
                PropertyGrid::Float("Validity threshold", p.ValidityThreshold, .01f, 0, 1);
                auto path = ui.AssetSource(p.Baked);
                PropertyGrid::Text("State",
                                   !p.Baked.IsValid() || path.empty() || !std::filesystem::exists(path) ? "Not baked" :
                                   p.BakeSignature != p.Signature(transform) ? "Out of date" :
                                                                               "Baked");
                if (PropertyGrid::Row("Irradiance volume"))
                {
                    ImGui::BeginDisabled(!ui.BakeVolume(entity.GetUUID(), false));
                    if (ImGui::Button("Bake"))
                        ui.BakeVolume(entity.GetUUID(), true);
                    ImGui::EndDisabled();
                }
                PropertyGrid::EndGroup();
            }
        });
    }

    void DrawReflectionProbe(Entity entity, ComponentUI& ui)
    {
        entity.PatchComponent<ReflectionProbeComponent>([&](auto& p) {
            if (PropertyGrid::BeginGroup("Influence"))
            {
                const char* shapes[] = {"Box", "Sphere"};
                int         shape    = int(p.Shape);
                if (PropertyGrid::Combo("Shape", shapes, 2, shape))
                    p.Shape = ReflectionProbeShape(shape);
                if (p.Shape == ReflectionProbeShape::Box)
                {
                    PropertyGrid::Vec3("Extents", p.Extents, 5.f);
                    p.Extents = glm::max(p.Extents, glm::vec3(.001f));
                }
                else
                    PropertyGrid::Float("Radius", p.Radius, .1f, .001f, 100000);
                PropertyGrid::Float("Blend distance", p.BlendDistance, .01f, 0, 100000);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Projection"))
            {
                const bool box = p.Shape == ReflectionProbeShape::Box;
                PropertyGrid::Checkbox(box ? "Box projection" : "Sphere projection", p.BoxProjection);
                if (box && p.BoxProjection)
                {
                    PropertyGrid::Checkbox("Separate box", p.SeparateProjection);
                    if (p.SeparateProjection)
                    {
                        PropertyGrid::Vec3("Projection extents", p.ProjectionExtents, 5.f);
                        p.ProjectionExtents = glm::max(p.ProjectionExtents, glm::vec3(.001f));
                        PropertyGrid::Vec3("Projection offset", p.ProjectionOffset);
                    }
                }
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Capture"))
            {
                auto device = RenderHardware::FindSharedDevice();
                if (!device || !device->SupportsCubeArrays())
                    PropertyGrid::Text("Unavailable", "The device does not support cube arrays.");
                const char* modes[] = {"Baked", "Realtime", "Custom"};
                int         mode    = int(p.Mode);
                if (PropertyGrid::Combo("Mode", modes, 3, mode))
                    p.Mode = ReflectionProbeMode(mode);
                const char* sizes[]    = {"64", "128", "256", "512"};
                int         resolution = int(std::log2(p.Resolution)) - 6;
                if (PropertyGrid::Combo("Resolution", sizes, 4, resolution))
                    p.Resolution = 64u << resolution;
                PropertyGrid::Float("Near clip", p.CaptureNearClip, .01f, .001f, 1000);
                PropertyGrid::Vec3("Capture offset", p.CaptureOffset);
                PropertyGrid::Int("Importance", p.Importance, -1000000, 1000000);
                PropertyGrid::Float("Intensity", p.Intensity, .01f, 0, 10000);
                if (p.Mode == ReflectionProbeMode::Realtime)
                {
                    const char* refresh[] = {"On enable", "Every frame", "Via scripting"};
                    int         index     = int(p.RefreshMode);
                    if (PropertyGrid::Combo("Refresh mode", refresh, 3, index))
                        p.RefreshMode = ProbeRefreshMode(index);
                    PropertyGrid::Checkbox("Time slicing", p.TimeSlicing);
                }
                else if (p.Mode == ReflectionProbeMode::Custom)
                    ui.AssetPicker("Cube texture", AssetType::Texture, p.Custom);
                else
                {
                    const auto path  = ui.AssetSource(p.Baked);
                    const bool baked = p.Baked.IsValid() && !path.empty() && std::filesystem::exists(path);
                    PropertyGrid::Text("State",
                                       !baked ? "Not baked" :
                                       p.BakeSignature != p.Signature(ui.GetScene()->GetWorldTransform(entity)) ?
                                                "Out of date" :
                                                "Baked");
                    if (PropertyGrid::Row("Reflection probe"))
                    {
                        ImGui::BeginDisabled(!ui.BakeProbe(entity.GetUUID(), false));
                        if (ImGui::Button("Bake"))
                            ui.BakeProbe(entity.GetUUID(), true);
                        ImGui::EndDisabled();
                    }
                }
                PropertyGrid::EndGroup();
            }
        });
    }

    void DrawSpotLight(Entity entity, ComponentUI& ui)
    {
        SceneSettingsLink(ui);
        static const SpotLightComponent defaults;
        entity.PatchComponent<SpotLightComponent>([&](auto& c) {
            if (PropertyGrid::BeginGroup("Light"))
            {
                DrawPunctual(c, defaults, SpotSolidAngle(c.InnerConeAngle, c.OuterConeAngle));
                PropertyGrid::Float("Inner cone (degrees)",
                                    c.InnerConeAngle,
                                    .1f,
                                    0,
                                    c.OuterConeAngle,
                                    "%.1f",
                                    &defaults.InnerConeAngle);
                PropertyGrid::Float(
                    "Outer cone (degrees)", c.OuterConeAngle, .1f, .01f, 89, "%.1f", &defaults.OuterConeAngle);
                c.InnerConeAngle = std::min(c.InnerConeAngle, c.OuterConeAngle);
                PropertyGrid::Text("Aim", "Transform local -Z", true);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Cookie"))
            {
                ui.AssetPicker("Texture", AssetType::Texture, c.Cookie);
                PropertyGrid::Float(
                    "Rotation (degrees)", c.CookieRotation, .5f, 0, 0, "%.1f", &defaults.CookieRotation);
                PropertyGrid::Float("Scale X", c.CookieScale.x, .01f, .001f, 100, "%.3f", &defaults.CookieScale.x);
                PropertyGrid::Float("Scale Y", c.CookieScale.y, .01f, .001f, 100, "%.3f", &defaults.CookieScale.y);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Beam"))
            {
                auto&       b = c.Beam;
                const auto& d = defaults.Beam;
                PropertyGrid::Checkbox("Enabled", b.Enabled, &d.Enabled);
                PropertyGrid::Float("Intensity", b.Intensity, .01f, 0, 1000, "%.3f", &d.Intensity);
                PropertyGrid::Float("Length (0 = Range)", b.Length, .1f, 0, SceneFields::RangeUpper, "%.2f", &d.Length);
                PropertyGrid::Float("Start fade (m)", b.StartFade, .01f, 0, 10000, "%.2f", &d.StartFade);
                PropertyGrid::Float("End fade (m)", b.EndFade, .01f, 0, 10000, "%.2f", &d.EndFade);
                PropertyGrid::Checkbox("Use shadow", b.UseShadow, &d.UseShadow);
                PropertyGrid::Checkbox("Use cookie", b.UseCookie, &d.UseCookie);
                int samples = int(b.Samples), reset = int(d.Samples);
                if (PropertyGrid::Int("Samples", samples, SceneFields::SamplesLower, SceneFields::SamplesUpper, &reset))
                    b.Samples = uint32_t(samples);
                b = b.Validated();
                PropertyGrid::EndGroup();
            }
            auto shadows = c.Shadows;
            if (DrawShadowSettings(shadows, false))
                c.Shadows = shadows.Validated();
            auto contact = c.ContactShadows;
            if (DrawContactShadowSettings(contact))
                c.ContactShadows = contact.Validated();
        });
    }
    static void EditPlanePoints(Polygon2D& points)
    {
        ImGui::TextWrapped("Hold L over a point in the viewport to move it.");
        for (size_t i = 0; i < points.size(); ++i)
        {
            ImGui::PushID(int(i));
            auto label = "Point " + std::to_string(i + 1);
            if (PropertyGrid::Row(label.c_str()))
                ImGui::DragFloat2("##Position", &points[i].x, .01f);
            ImGui::PopID();
        }
        if (ImGui::Button("Add point"))
            points.push_back(points.empty() ? glm::vec2(0) : (points.front() + points.back()) * .5f);
        if (points.size() > 3 && ImGui::Button("Remove last"))
            points.pop_back();
    }

    void DrawLight2D(Entity entity, ComponentUI& ui)
    {
        auto        light  = entity.GetComponent<Light2DComponent>();
        const auto& layers = KansFileSystem::Sorting().Layers;
        auto        reach  = [&](const char* label, std::vector<uint32_t>& ids) {
            if (!PropertyGrid::Row(label))
                return;
            ImGui::PushID(label);
            auto preview = ids.empty() ? std::string("All") : std::to_string(ids.size()) + " selected";
            if (ImGui::BeginCombo("##layers", preview.c_str()))
            {
                if (ImGui::Selectable("All", ids.empty()))
                    ids.clear();
                for (const auto& layer : layers)
                {
                    auto found = std::find(ids.begin(), ids.end(), layer.ID);
                    if (ImGui::Selectable(layer.Name.c_str(), found != ids.end(), ImGuiSelectableFlags_DontClosePopups))
                    {
                        if (found != ids.end())
                            ids.erase(found);
                        else
                            ids.push_back(layer.ID);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopID();
        };
        if (PropertyGrid::BeginGroup("Light"))
        {
            const char* shapes[] = {"Point or spot", "Whole layer", "Freeform", "Sprite"};
            int         shape    = int(light.Shape);
            if (PropertyGrid::Combo("Shape", shapes, 4, shape))
                light.Shape = LightShape2D(shape);
            PropertyGrid::Color3("Colour", light.Color);
            PropertyGrid::Float("Strength", light.Strength, .01f, 0, FLT_MAX);
            PropertyGrid::Checkbox("Multiply", light.Multiply);
            reach("Sorting layers", light.Layers);
            if (light.Shape != LightShape2D::Global)
                PropertyGrid::Float("Height", light.Height, .01f, 0, FLT_MAX);
            if (light.Shape == LightShape2D::Point)
            {
                PropertyGrid::Float("Radius", light.Radius, .01f, 0, FLT_MAX);
                PropertyGrid::Float("Inner radius", light.InnerRadius, .01f, 0, light.Radius);
                PropertyGrid::Float("Angle", light.Angle, .5f, 0, 360);
                PropertyGrid::Float("Inner angle", light.InnerAngle, .5f, 0, light.Angle);
            }
            if (light.Shape == LightShape2D::Sprite)
                ui.AssetPicker("Sprite", AssetType::Sprite, light.Sprite);
            if (light.Shape == LightShape2D::Polygon)
            {
                PropertyGrid::Float("Falloff", light.Falloff, .01f, 0, FLT_MAX);
                EditPlanePoints(light.Points);
            }
            PropertyGrid::EndGroup();
        }
        if (light.Shape != LightShape2D::Global && PropertyGrid::BeginGroup("Shadows and glow"))
        {
            PropertyGrid::Float("Shadow strength", light.ShadowStrength, .01f, 0, 1);
            PropertyGrid::Float("Softness", light.Softness, .001f, 0, 1);
            reach("Shadow layers", light.ShadowLayers);
            PropertyGrid::Float("Glow", light.Glow, .01f, 0, FLT_MAX);
            if (PropertyGrid::Row("In front of") &&
                ImGui::BeginCombo("##glow", layers[KansFileSystem::Sorting().Rank(light.GlowLayer)].Name.c_str()))
            {
                for (auto& layer : layers)
                    if (ImGui::Selectable(layer.Name.c_str(), light.GlowLayer == layer.ID))
                        light.GlowLayer = layer.ID;
                ImGui::EndCombo();
            }
            PropertyGrid::EndGroup();
        }
        if (!(light == entity.GetComponent<Light2DComponent>()))
            entity.SetComponent(light);
    }

    void DrawCaster2D(Entity entity, ComponentUI&)
    {
        if (!PropertyGrid::BeginGroup("Shadow"))
            return;
        auto        caster   = entity.GetComponent<ShadowCaster2DComponent>();
        int         shape    = int(caster.Shape);
        const char* shapes[] = {"Sprite outline", "Polygon", "2D colliders"};
        if (PropertyGrid::Combo("Shape", shapes, 3, shape))
            caster.Shape = ShadowShape2D(shape);
        PropertyGrid::Checkbox("Self shadow", caster.SelfShadow);
        if (caster.Shape == ShadowShape2D::Polygon)
            EditPlanePoints(caster.Points);
        PropertyGrid::EndGroup();
        if (!(caster == entity.GetComponent<ShadowCaster2DComponent>()))
            entity.SetComponent(caster);
    }

    void DrawAreaLight(Entity entity, ComponentUI& ui)
    {
        SceneSettingsLink(ui);
        static const AreaLightComponent defaults;
        entity.PatchComponent<AreaLightComponent>([&](auto& c) {
            // ComponentUI and PropertyGrid provide the shared EditorTheme tokens.
            if (PropertyGrid::BeginGroup("Light"))
            {
                int         shape = int(c.Shape), unit = int(c.Unit);
                const char* shapes[] = {"Rectangle", "Disc"};
                const char* units[]  = {"Nits (cd/m²)", "Lumens"};
                if (PropertyGrid::Combo("Shape", shapes, 2, shape))
                    c.Shape = AreaLightShape(shape);
                const float area = AreaLightArea(c.Shape, c.Width, c.Height, c.Radius);
                if (PropertyGrid::Combo("Intensity unit", units, 2, unit))
                {
                    float radiance = AreaLightRadiance(c.Intensity, c.Unit, area, c.TwoSided);
                    c.Unit         = AreaLightUnit(unit);
                    c.Intensity =
                        c.Unit == AreaLightUnit::Nits ? radiance : radiance * LightPi * area * (c.TwoSided ? 2 : 1);
                }
                DrawEmission(c, defaults, c.Unit == AreaLightUnit::Nits ? "Intensity (cd/m²)" : "Intensity (lm)");
                PropertyGrid::Float("Range (m)", c.Range, .1f, 0, SceneFields::RangeUpper, "%.2f", &defaults.Range);
                PropertyGrid::Checkbox("Two sided", c.TwoSided, &defaults.TwoSided);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Shape"))
            {
                if (c.Shape == AreaLightShape::Rectangle)
                {
                    PropertyGrid::Float("Width (m)", c.Width, .01f, .001f, 10000, "%.3f", &defaults.Width);
                    PropertyGrid::Float("Height (m)", c.Height, .01f, .001f, 10000, "%.3f", &defaults.Height);
                    ui.AssetPicker("Source texture", AssetType::Texture, c.SourceTexture);
                }
                else
                    PropertyGrid::Float("Radius (m)", c.Radius, .01f, .001f, 10000, "%.3f", &defaults.Radius);
                PropertyGrid::Text("Facing", "Transform local -Z", true);
                PropertyGrid::EndGroup();
            }
            DrawShadowSettings(c.Shadows, false, true);
        });
    }

#include "ScriptFields.inl"

    void DrawScript(Entity entity, ComponentUI& ui)
    {
        auto* panel = dynamic_cast<PropertiesPanel*>(&ui);
        DrawScriptSelection(entity, ui, panel ? panel->GetSelection() : std::vector<Entity>{});
    }

    void DrawScriptSelection(Entity entity, ComponentUI& ui, const std::vector<Entity>& selection)
    {
        if (!PropertyGrid::Begin("##Script"))
            return;
        if (auto preview = TimelineFieldPreview::Current.lock(); preview && preview->World == ui.GetScene())
        {
            const auto& scripts = entity.GetComponent<ScriptComponent>().Entries;
            for (size_t i = 0; i < scripts.size(); ++i)
            {
                auto& script = scripts[i];
                PropertyGrid::Text(("Script " + std::to_string(i + 1)).c_str(), script.ClassName);
                auto found = preview->Values.find({entity.GetUUID(), script.InstanceID});
                if (found != preview->Values.end())
                    for (const auto& [name, value] : found->second)
                        PropertyGrid::Text(name.c_str(), value);
            }
            PropertyGrid::End();
            return;
        }
        entity.PatchComponent<ScriptComponent>([&](ScriptComponent& c) {
            const auto classes = ScriptEngine::GetEntityClasses(true);
            const float size = ImGui::GetFrameHeight();
            const float gap = ImGui::GetStyle().ItemSpacing.x;
            const auto action = [size](const char* icon, const char* tooltip, bool enabled) {
                ImGui::SameLine();
                ImGui::BeginDisabled(!enabled);
                const bool clicked = ImGui::Button(icon, {size, size});
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", tooltip);
                return clicked;
            };
            size_t swapFrom = c.Entries.size(), swapTo = 0;
            for (size_t i = 0; i < c.Entries.size(); ++i)
            {
                auto& entry = c.Entries[i];
                const auto label = "Script " + std::to_string(i + 1);
                if (!PropertyGrid::Row(label.c_str(), "C# script class"))
                {
                    ImGui::PushID(std::to_string(entry.InstanceID).c_str());
                    DrawFields(entity, entry, ui, i, selection);
                    ImGui::PopID();
                    continue;
                }
                ImGui::PushID(std::to_string(entry.InstanceID).c_str());
                const auto openId = ImGui::GetID("Expanded");
                auto* storage = ImGui::GetStateStorage();
                bool open = storage->GetBool(openId, true);
                if (ImGui::IsItemClicked())
                    storage->SetBool(openId, open = !open);
                const auto corner = ImGui::GetItemRectMax();
                const auto top = ImGui::GetItemRectMin();
                auto* draw = ImGui::GetWindowDrawList();
                draw->AddRectFilled({top.x,top.y}, {corner.x,corner.y}, ImGui::GetColorU32(ImGuiCol_Text,0.05f));
                draw->AddText({corner.x - size,top.y + ImGui::GetStyle().FramePadding.y},
                              ImGui::GetColorU32(ImGuiCol_TextDisabled),
                              open ? ICON_FA_CHEVRON_DOWN : ICON_FA_CHEVRON_RIGHT);
                if (ImGui::Checkbox("##Enabled", &entry.Enabled) && ScriptEngine::GetSceneContext())
                    ScriptEngine::Fields(entity.GetUUID(), entry.InstanceID, entry.ClassName,
                                         entry.Enabled ? R"({"$enabled":true})" : R"({"$enabled":false})");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Enable this script");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-3.0f * (size + gap));
                if (ScriptClassCombo("##ClassList", entry.ClassName))
                {
                    auto name = PickScript(ui, classes, entry.ClassName, entry.InstanceID);
                    if (!name.empty())
                        ScriptTools::ChangeClass(entry, name);
                    ImGui::EndCombo();
                }
                if (action(ICON_FA_ARROW_UP "##up", "Move up", i > 0))
                    swapFrom = i, swapTo = i - 1;
                if (action(ICON_FA_ARROW_DOWN "##down", "Move down", i + 1 < c.Entries.size()))
                    swapFrom = i, swapTo = i + 1;
                const bool remove = action(ICON_FA_TRASH "##remove", "Remove script", true);
                if (open && !remove)
                    DrawFields(entity, entry, ui, i, selection);
                ImGui::PopID();
                if (remove)
                {
                    c.Entries.erase(c.Entries.begin() + i);
                    break;
                }
            }
            if (swapFrom < c.Entries.size())
                std::swap(c.Entries[swapFrom], c.Entries[swapTo]);
            if (PropertyGrid::Row("Scripts", "Append a script") && ImGui::Button("Add Script"))
                ImGui::OpenPopup("##AddScript");
            ImGui::SetNextWindowSizeConstraints({240,0},{FLT_MAX,400});
            if (ImGui::BeginPopup("##AddScript"))
            {
                auto name = PickScript(ui, classes, {});
                if (!name.empty())
                    c.Entries.push_back({name});
                ImGui::EndPopup();
            }
        });
        PropertyGrid::End();
    }
} // namespace Kans::ComponentEditors
