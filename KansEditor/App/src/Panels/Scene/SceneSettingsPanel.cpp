#include "SceneSettingsPanel.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Components/ComponentEditors.h"
#include "PropertiesPanel.h"
#include "UI/Widgets/BloomSettingsWidget.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PictureFields.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    namespace
    {
        // Once an inherited editor map becomes authored scene data, copy it into the project
        // so the scene keeps a portable relative path and preserves the lighting it was showing.
        std::optional<std::filesystem::path> AuthoredEnvironmentMap(const std::filesystem::path& map)
        {
            namespace fs = std::filesystem;
            if (!map.is_absolute())
                return map;
            if (KansFileSystem::GetAssetFolder().empty())
                return std::nullopt;
            const auto      directory = KansFileSystem::GetAssetFolder() / "Environment";
            std::error_code ec;
            fs::create_directories(directory, ec);
            if (ec)
            {
                CORE_ERROR("Cannot copy editor environment into project: {}", ec.message());
                return std::nullopt;
            }
            auto destination = directory / map.filename();
            if (fs::exists(destination, ec))
                destination = directory / fs::u8path(map.stem().u8string() + "-" +
                                                     SourceAssetID::Generate().ToString() + map.extension().u8string());
            fs::copy_file(map, destination, ec);
            if (ec)
            {
                CORE_ERROR("Cannot copy editor environment into project: {}", ec.message());
                return std::nullopt;
            }
            return destination.lexically_relative(KansFileSystem::GetProjectRoot());
        }
    } // namespace

    void SceneSettingsPanel::Draw(uint64_t assetListingGeneration)
    {
        PropertyGrid::DrawSearch(m_Search, m_ModifiedOnly);
        PropertyGrid::SetFilter(m_Search, m_ModifiedOnly);
        Scene* scene = m_Properties.GetScene();
        PropertyGrid::SetSubject(reinterpret_cast<uintptr_t>(scene));
        if (ImGui::BeginChild("##Cards"))
        {
            if (scene)
            {
                DrawSceneSettings(*scene, assetListingGeneration);
                DrawPostProcess(*scene);
                if (PropertyGrid::IsFiltering() && !PropertyGrid::HasMatches())
                    ImGui::TextDisabled("No properties match");
            }
        }
        ImGui::EndChild();
        PropertyGrid::ClearSubject();
        PropertyGrid::ClearFilter();
    }

    void SceneSettingsPanel::DrawSceneSettings(Scene& scene, uint64_t assetListingGeneration)
    {
        if (PropertyGrid::BeginCard("Environment", ICON_FA_GLOBE, "Environment"))
            DrawEnvironmentGroups(scene, assetListingGeneration);
        PropertyGrid::EndCard();
        if (PropertyGrid::BeginCard("MaterialParameterCollections", ICON_FA_SLIDERS, "Material Parameter Collections"))
        {
            auto ids     = scene.GetMaterialParameterCollections();
            bool changed = false;
            if (PropertyGrid::BeginGroup("Active collections"))
            {
                for (size_t i = 0; i < ids.size(); ++i)
                {
                    ImGui::PushID(int(i));
                    AssetID id = ids[i];
                    if (m_Properties.AssetPickerFor({}, "Collection", AssetType::MaterialParameterCollection, id))
                    {
                        ids[i]  = id;
                        changed = true;
                    }
                    if (PropertyGrid::Row("Remove") && ImGui::SmallButton("Remove collection"))
                    {
                        ids[i]  = {};
                        changed = true;
                    }
                    ImGui::PopID();
                }
                if (ids.size() < MaterialCollectionLimit)
                {
                    AssetID added;
                    if (m_Properties.AssetPickerFor(
                            {}, "Add collection", AssetType::MaterialParameterCollection, added) &&
                        added.IsValid())
                    {
                        ids.push_back(added);
                        changed = true;
                    }
                }
                if (changed)
                {
                    ids.erase(std::remove_if(ids.begin(), ids.end(), [](const auto& id) { return !id.IsValid(); }),
                              ids.end());
                    m_MaterialCollectionConflict = !scene.SetMaterialParameterCollections(std::move(ids));
                }
                if (m_MaterialCollectionConflict)
                    PropertyGrid::Text("Collection", "Each active collection needs a unique name and asset.", true);
                PropertyGrid::EndGroup();
            }
            for (const auto& id : scene.GetMaterialParameterCollections())
            {
                ImGui::PushID(id.ToString().c_str());
                if (const auto asset = scene.GetMaterialParameterCollection(id))
                {
                    const auto& data = asset->GetData();
                    if (PropertyGrid::BeginGroup(data.Name.c_str()))
                    {
                        for (const auto& p : data.Parameters)
                        {
                            auto value   = scene.GetMaterialParameter(data.Name, p.Name).value_or(p.Default);
                            bool updated = false;
                            if (p.Type == MaterialParameterType::Scalar)
                                updated = PropertyGrid::Float(p.Name.c_str(),
                                                              value.x,
                                                              0.05f,
                                                              p.Range ? p.Range->x : 0.f,
                                                              p.Range ? p.Range->y : 0.f,
                                                              "%.3f",
                                                              &p.Default.x);
                            else if (PropertyGrid::Row(p.Name.c_str(), nullptr, value != p.Default))
                            {
                                updated = ImGui::DragFloat4(
                                    "##value", &value.x, 0.05f, p.Range ? p.Range->x : 0.f, p.Range ? p.Range->y : 0.f);
                                if (PropertyGrid::RowReset(value != p.Default))
                                {
                                    value   = p.Default;
                                    updated = true;
                                }
                            }
                            if (updated)
                            {
                                if (p.Type == MaterialParameterType::Scalar)
                                    scene.SetMaterialParameter(data.Name, p.Name, value.x);
                                else
                                    scene.SetMaterialParameter(data.Name, p.Name, value);
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                }
                else if (PropertyGrid::BeginGroup("Unavailable collection"))
                {
                    PropertyGrid::Text("Asset", id.ToString(), true);
                    PropertyGrid::EndGroup();
                }
                ImGui::PopID();
            }
        }
        PropertyGrid::EndCard();
    }

    void SceneSettingsPanel::DrawEnvironmentGroups(Scene& scene, uint64_t assetListingGeneration)
    {
        if (ImGui::IsWindowAppearing())
            m_EnvironmentMaps.Invalidate();
        const auto& maps = m_EnvironmentMaps.List(
            KansFileSystem::GetProjectRoot(), KansFileSystem::GetAssetFolder(), assetListingGeneration);
        static const EnvironmentSettings defaults;
        const bool                       authored = scene.HasEnvironmentSettings();
        auto                             settings = scene.GetEnvironmentSettings();
        bool                             changed  = false;
        if (PropertyGrid::BeginGroup("Sky"))
        {
            // "Editor default" leaves the scene without settings: it shows the editor's environment.
            const std::string current = !authored            ? "Editor default" :
                                        settings.Map.empty() ? "None" :
                                                               settings.Map.generic_u8string();
            if (PropertyGrid::Row("Map", "The HDR image lighting the scene and shown as the sky"))
            {
                ImGui::PushID("Map");
                if (ImGui::BeginCombo("##map", current.c_str()))
                {
                    if (ImGui::Selectable("Editor default", !authored))
                        scene.ClearEnvironmentSettings();
                    if (ImGui::Selectable("None", authored && settings.Map.empty()))
                    {
                        settings.Map.clear();
                        scene.SetEnvironmentSettings(settings);
                    }
                    for (const auto& map : maps)
                        if (ImGui::Selectable(map.generic_u8string().c_str(), authored && settings.Map == map))
                        {
                            settings.Map = map;
                            scene.SetEnvironmentSettings(settings);
                        }
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            }
            changed |=
                PropertyGrid::Float("Rotation", settings.Rotation, 0.5f, -360.0f, 720.0f, "%.1f°", &defaults.Rotation);
            changed |= PropertyGrid::Checkbox("Show sky", settings.ShowSkybox, &defaults.ShowSkybox);
            if (settings.ShowSkybox)
                changed |= PropertyGrid::Float(
                    "Sky brightness", settings.SkyboxIntensity, 0.01f, 0.0f, 16.0f, "%.3f", &defaults.SkyboxIntensity);
            if (settings.ShowSkybox && ImGui::IsItemHovered())
                ImGui::SetTooltip("Visible sky and sharp ray-traced sky reflections.");
            // Scene-linear, like Blender's world colour; shown wherever no sky is drawn.
            changed |= PropertyGrid::Color3("Background", settings.BackgroundColor, &defaults.BackgroundColor);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Weather"))
        {
            changed |= PropertyGrid::Float(
                "Surface wetness", settings.SurfaceWetness, .01f, 0.f, 1.f, "%.2f", &defaults.SurfaceWetness);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Lighting"))
        {
            changed |= PropertyGrid::Float(
                "Diffuse", settings.DiffuseIntensity, 0.01f, 0.0f, 16.0f, "%.3f", &defaults.DiffuseIntensity);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Diffuse environment lighting, including dynamic GI and path tracing.");
            changed |= PropertyGrid::Float(
                "Specular", settings.SpecularIntensity, 0.01f, 0.0f, 16.0f, "%.3f", &defaults.SpecularIntensity);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Raster specular environment lighting and rough sky reflections.");
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Ambient Occlusion"))
        {
            auto&       a = settings.AmbientOcclusion;
            const auto& d = defaults.AmbientOcclusion;
            changed |= PropertyGrid::Checkbox("Enabled", a.Enabled, &d.Enabled);
            changed |= PropertyGrid::Checkbox("Bent normals", a.BentNormals, &d.BentNormals);
            changed |= PropertyGrid::Checkbox("Full resolution", a.FullResolution, &d.FullResolution);
            const char* methods[] = {"Screen space", "Ray traced"};
            int         method    = int(a.Method);
            const int   reset     = int(d.Method);
            if (PropertyGrid::Combo("Method", methods, 2, method, &reset))
            {
                a.Method = AmbientOcclusionMethod(method);
                changed  = true;
            }
            if (a.Method == AmbientOcclusionMethod::RayTraced)
            {
                int rays = int(a.RayCount);
                if (PropertyGrid::Int("Rays per pixel", rays, 1, 32))
                {
                    a.RayCount = uint32_t(rays);
                    changed    = true;
                }
                changed |= PropertyGrid::Float("Ray radius (m)", a.RayRadius, .01f, .01f, 100, "%.2f", &d.RayRadius);
                changed |= PropertyGrid::Float(
                    "Denoiser strength", a.DenoiserStrength, .01f, 0, 1, "%.2f", &d.DenoiserStrength);
            }
            else
            {
                int slices = int(a.Slices), steps = int(a.Steps);
                if (PropertyGrid::Int("Slices", slices, 1, 16))
                {
                    a.Slices = uint32_t(slices);
                    changed  = true;
                }
                if (PropertyGrid::Int("Steps", steps, 1, 32))
                {
                    a.Steps = uint32_t(steps);
                    changed = true;
                }
                changed |= PropertyGrid::Float("Radius (m)", a.Radius, .01f, .01f, 100, "%.2f", &d.Radius);
                changed |= PropertyGrid::Float("Intensity", a.Intensity, .01f, 0, 4, "%.2f", &d.Intensity);
                changed |= PropertyGrid::Float("Power", a.Power, .01f, .01f, 8, "%.2f", &d.Power);
                changed |= PropertyGrid::Float("Falloff", a.Falloff, .01f, .01f, 1, "%.2f", &d.Falloff);
                changed |= PropertyGrid::Float("Thickness", a.Thickness, .01f, 0, 1, "%.2f", &d.Thickness);
            }
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Global illumination"))
        {
            auto&       g         = settings.GlobalIllumination;
            const auto& d         = defaults.GlobalIllumination;
            const char* methods[] = {"None", "Ray traced"};
            int         method    = int(g.Method);
            const int   reset     = int(d.Method);
            if (PropertyGrid::Combo("Method", methods, 2, method, &reset))
            {
                g.Method = GlobalIlluminationMethod(method);
                changed  = true;
            }
            ImGui::BeginDisabled(g.Method == GlobalIlluminationMethod::None);
            changed |= PropertyGrid::Checkbox("Camera volume", g.CameraVolume, &d.CameraVolume);
            changed |= PropertyGrid::Float(
                "Camera volume spacing", g.CameraVolumeSpacing, .01f, .001f, 1000, "%.3f", &d.CameraVolumeSpacing);
            const bool modified = g.CameraVolumeProbes != d.CameraVolumeProbes;
            if (PropertyGrid::Row("Camera volume probes", nullptr, modified))
            {
                changed |= ImGui::DragInt3("##probes", &g.CameraVolumeProbes.x, 1, 1, 2048);
                if (PropertyGrid::RowReset(modified))
                {
                    g.CameraVolumeProbes = d.CameraVolumeProbes;
                    changed              = true;
                }
            }
            auto integer = [&](const char* label, uint32_t& field, int low, int high, int initial) {
                int value = int(field);
                if (PropertyGrid::Int(label, value, low, high, &initial))
                {
                    field   = uint32_t(value);
                    changed = true;
                }
            };
            integer("Rays per probe", g.RaysPerProbe, 64, 512, d.RaysPerProbe);
            integer("Camera cascades", g.CameraCascades, 1, 4, d.CameraCascades);
            integer("Probe update budget", g.ProbeUpdateBudget, 0, 32768, d.ProbeUpdateBudget);
            changed |= PropertyGrid::Float("Hysteresis", g.Hysteresis, .001f, 0, 1, "%.3f", &d.Hysteresis);
            changed |= PropertyGrid::Checkbox("Bounces", g.Bounces, &d.Bounces);
            integer("Max hit lights", g.MaxHitLights, 0, 64, d.MaxHitLights);
            ImGui::EndDisabled();
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Reflections"))
        {
            auto&       s         = settings.Reflections;
            const auto& d         = defaults.Reflections;
            const char* methods[] = {"Screen space", "Ray traced", "None"};
            int         method    = int(s.Method);
            const int   reset     = int(d.Method);
            if (PropertyGrid::Combo("Method", methods, 3, method, &reset))
            {
                s.Method = ReflectionMethod(method);
                changed  = true;
            }
            changed |= PropertyGrid::Float("Max roughness", s.MaxRoughness, .01f, 0, 1, "%.2f", &d.MaxRoughness);
            changed |= PropertyGrid::Checkbox("Half resolution", s.HalfResolution, &d.HalfResolution);
            changed |= PropertyGrid::Float(
                "Max ray distance (m)", s.MaxRayDistance, .1f, .01f, 100000, "%.2f", &d.MaxRayDistance);
            changed |= PropertyGrid::Int("Samples per pixel", s.SamplesPerPixel, 1, 4, &d.SamplesPerPixel);
            changed |= PropertyGrid::Checkbox("Screen space first", s.ScreenSpaceFirst, &d.ScreenSpaceFirst);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Screen-space trace"))
        {
            auto&       s = settings.ScreenSpaceReflections;
            const auto& d = defaults.ScreenSpaceReflections;
            changed |= PropertyGrid::Checkbox("Enabled", s.Enabled, &d.Enabled);
            int       steps = int(s.MaxSteps);
            const int reset = int(d.MaxSteps);
            if (PropertyGrid::Int("Max steps", steps, 8, 512, &reset))
            {
                s.MaxSteps = uint32_t(steps);
                changed    = true;
            }
            changed |= PropertyGrid::Float("Thickness (m)", s.Thickness, .01f, .001f, 10, "%.3f", &d.Thickness);
            changed |= PropertyGrid::Float("Intensity", s.Intensity, .01f, 0, 4, "%.2f", &d.Intensity);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Volumetric fog"))
        {
            auto&       f = settings.Fog;
            const auto& d = defaults.Fog;
            changed |= PropertyGrid::Checkbox("Enabled", f.Enabled, &d.Enabled);
            changed |= PropertyGrid::Float("Density", f.Density, .001f, 0, 100, "%.4f", &d.Density);
            changed |=
                PropertyGrid::Float("Start distance (m)", f.StartDistance, .1f, 0, 10000, "%.2f", &d.StartDistance);
            changed |= PropertyGrid::Float("Height falloff", f.HeightFalloff, .01f, 0, 100, "%.3f", &d.HeightFalloff);
            changed |= PropertyGrid::Float("Base height (m)", f.BaseHeight, .1f, -10000, 10000, "%.2f", &d.BaseHeight);
            changed |= PropertyGrid::Color3("Albedo", f.Albedo, &d.Albedo);
            changed |= PropertyGrid::Float("Extinction", f.Extinction, .01f, 0, 100, "%.3f", &d.Extinction);
            changed |= PropertyGrid::Float("Anisotropy", f.Anisotropy, .01f, -.95f, .95f, "%.3f", &d.Anisotropy);
            changed |= PropertyGrid::Float(
                "Distance (m)", f.VolumetricFogDistance, 1, .1f, 10000, "%.1f", &d.VolumetricFogDistance);
            int pixel = int(f.GridPixelSize), slices = int(f.DepthSlices);
            if (PropertyGrid::Int("Grid pixel size", pixel, 2, 64))
            {
                f.GridPixelSize = uint32_t(pixel);
                changed         = true;
            }
            if (PropertyGrid::Int("Depth slices", slices, 8, 128))
            {
                f.DepthSlices = uint32_t(slices);
                changed       = true;
            }
            changed |= PropertyGrid::Float("History weight", f.HistoryWeight, .01f, 0, .99f, "%.2f", &d.HistoryWeight);
            changed |= PropertyGrid::Checkbox("Density noise", f.Noise, &d.Noise);
            changed |= PropertyGrid::Float("Noise scale", f.NoiseScale, .01f, .0001f, 100, "%.3f", &d.NoiseScale);
            changed |= PropertyGrid::Float("Noise amount", f.NoiseAmount, .01f, 0, 1, "%.3f", &d.NoiseAmount);
            changed |= PropertyGrid::Vec3("Noise scroll", f.NoiseScroll, d.NoiseScroll, .01f);
            changed |= PropertyGrid::Checkbox("Follow wind", f.FollowWind, &d.FollowWind);
            PropertyGrid::EndGroup();
        }
        if (changed)
        {
            // The first edit of a scene without settings keeps the map it was showing.
            if (!authored)
            {
                auto map = AuthoredEnvironmentMap(m_DefaultEnvironment);
                if (map)
                {
                    settings.Map = *map;
                    m_EnvironmentMaps.Invalidate();
                }
                scene.SetEnvironmentSettings(settings);
            }
            else
                scene.SetEnvironmentSettings(settings);
        }
    }

    void SceneSettingsPanel::DrawPostProcess(Scene& scene)
    {
        if (PropertyGrid::BeginCard("GamePicture", ICON_FA_SLIDERS, "Game picture"))
        {
            bool use = scene.PictureOverride.has_value();
            if (PropertyGrid::Checkbox("Override project", use))
            {
                if (use)
                    scene.PictureOverride = scene.GetPicture();
                else
                    scene.PictureOverride.reset();
            }
            if (scene.PictureOverride)
                PictureFields(*scene.PictureOverride);
        }
        PropertyGrid::EndCard();
        // Applies to every camera of the scene and to the editor view; a camera may override it.
        if (PropertyGrid::BeginCard("PostProcessing", ICON_FA_SLIDERS, "Post Processing"))
        {
            auto settings = scene.GetPostProcessSettings();
            if (DrawPostProcessSettings(
                    settings,
                    [&](AssetID& dirt) {
                        return m_Properties.AssetPickerFor({}, "Lens dirt", AssetType::Texture, dirt);
                    },
                    [&](const char* label, AssetID& id) {
                        return m_Properties.AssetPickerFor({}, label, AssetType::Material, id);
                    },
                    true,
                    [&](const char* label, AssetID& id) {
                        return m_Properties.AssetPickerFor({}, label, AssetType::Texture, id);
                    },
                    [&](uint64_t& id) { return ComponentEditors::EntityField("Focus target", id, &scene); }))
                scene.SetPostProcessSettings(settings);
        }
        PropertyGrid::EndCard();
    }
} // namespace Kans
