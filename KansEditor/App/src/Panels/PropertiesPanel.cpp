#include "KansEditorCore/EntityNames.h"
#include "KansEditorCore/SceneOperations.h"
#include "UI/AssetChoiceRow.h"
#include "UI/NormalMapWarning.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "PropertiesPanel.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/SceneSnapshot.h"
#include "Components/ComponentEditors.h"
#include "KansEditorCore/Panels/HierarchyVisibility.h"
#include "UI/BloomSettingsWidget.h"
#include "UI/EditorIcons.h"
#include "UI/MaterialSlotRow.h"
#include "Components/ScriptList.h"
#include "UI/PropertyGrid.h"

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
            const auto directory = KansFileSystem::GetAssetFolder() / "Environment";
            std::error_code ec;
            fs::create_directories(directory, ec);
            if (ec)
            {
                CORE_ERROR("Cannot copy editor environment into project: {}", ec.message());
                return std::nullopt;
            }
            auto destination = directory / map.filename();
            if (fs::exists(destination, ec))
                destination = directory / (map.stem().string() + "-" + SourceAssetID::Generate().ToString() + map.extension().string());
            fs::copy_file(map, destination, ec);
            if (ec)
            {
                CORE_ERROR("Cannot copy editor environment into project: {}", ec.message());
                return std::nullopt;
            }
            return destination.lexically_relative(KansFileSystem::GetProjectRoot());
        }
    } // namespace

    // ---------------------------------------------------------------------- layout

    bool PropertiesPanel::Draw(uint64_t assetListingGeneration)
    {
        // Rows set the hover again while drawn; pinned and isolated rows belong to one entity.
        m_HoveredSlot.clear();
        if (Scene* scene = m_Hierarchy.GetScene(); scene && m_ChainPicker.IsActive())
            if (Entity owner = SecondaryMotionEditing::FeedChainPicker(m_ChainPicker, *scene, m_Hierarchy.GetSelected()))
                m_Hierarchy.SetSelected(owner);
        const Entity selected = m_Hierarchy.GetSelected();
        const UUID   owner    = selected ? selected.GetUUID() : UUID(0);
        if (owner != m_SlotsOwner)
        {
            m_SlotsOwner = owner;
            m_HighlightedSlots.clear();
            m_IsolatedSlot.clear();
        }
        DrawSearch();
        PropertyGrid::SetFilter(m_Search, m_ModifiedOnly);
        PropertyGrid::SetSubject(uint64_t(owner));
        bool edited = false;
        if (ImGui::BeginChild("##Cards", {0, 0}, ImGuiChildFlags_None))
        {
            // Cards (including plugins) can edit a reference in place. Compare authored
            // values once per panel, even for changes delivered after an asset pick.
            std::optional<EntitySnapshot> before;
            if (selected && selected.HasComponent<PrefabOwnedComponent>())
                before = CaptureComponentValues(selected);
            DrawContents(assetListingGeneration);
            if (before && GetScene() && GetScene()->GetEntityByUUID(owner) == selected &&
                !(*before == CaptureComponentValues(selected)))
            {
                selected.QueuePrefabEdit();
                edited = true;
            }
            if (PropertyGrid::IsFiltering() && !PropertyGrid::HasMatches())
                ImGui::TextDisabled("No properties match");
        }
        ImGui::EndChild();
        auto payload = ImGui::GetDragDropPayload();
        if (selected && DropScript && payload && payload->IsDataType("asset_payload"))
        {
            auto file = std::filesystem::u8path(
                std::string(static_cast<const char*>(payload->Data), size_t(payload->DataSize)));
            if (file.extension() == ".cs" &&
                ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->InnerRect, ImGui::GetID("##ScriptDrop")))
            {
                if (ImGui::AcceptDragDropPayload("asset_payload"))
                    DropScript(file);
                ImGui::EndDragDropTarget();
            }
        }
        PropertyGrid::ClearSubject();
        PropertyGrid::ClearFilter();
        return edited;
    }

    void PropertiesPanel::DrawSearch()
    {
        // The toggle keeps only rows that differ from their default.
        const float toggle = ImGui::GetFrameHeight();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - toggle - ImGui::GetStyle().ItemSpacing.x);
        ImGui::InputTextWithHint("##Search", ICON_FA_MAGNIFYING_GLASS "  Search properties", &m_Search);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, m_ModifiedOnly ? EditorTheme::Colors().Selection : ImVec4(0, 0, 0, 0));
        if (ImGui::Button(ICON_FA_FILTER "##ModifiedOnly", {toggle, toggle}))
            m_ModifiedOnly = !m_ModifiedOnly;
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(m_ModifiedOnly ? "Showing modified values only" : "Show modified values only");
        ImGui::Dummy({0, EditorTheme::Px(2.0f)});
    }

    void PropertiesPanel::DrawContents(uint64_t assetListingGeneration)
    {
        Entity entity = m_Hierarchy.GetSelected();
        if (!entity)
        {
            if (Scene* scene = GetScene())
            {
                DrawSceneSettings(*scene, assetListingGeneration);
                DrawPostProcess(*scene);
            }
            if (!m_Search.empty())
                return;
            ImGui::Spacing();
            ImGui::TextDisabled("Select an entity in the hierarchy to edit its components.");
            return;
        }
        if (m_Search.empty())
        {
            DrawHeader(entity);
            DrawPrefabPart(entity);
            ImGui::Spacing();
        }
        for (const auto& component : ComponentRegistry::Get().Entries())
            if (component.Has(entity))
                DrawSection(entity, component);
        ImGui::Spacing();
        if (m_Search.empty())
            DrawAddComponent(entity);
    }

    void PropertiesPanel::DrawSceneSettings(Scene& scene, uint64_t assetListingGeneration)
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
                    if (AssetPicker("Collection", AssetType::MaterialParameterCollection, id))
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
                    if (AssetPicker("Add collection", AssetType::MaterialParameterCollection, added) && added.IsValid())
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

    void PropertiesPanel::DrawEnvironmentGroups(Scene& scene, uint64_t assetListingGeneration)
    {
        if (ImGui::IsWindowAppearing())
            m_EnvironmentMaps.Invalidate();
        const auto& maps = m_EnvironmentMaps.List(
            KansFileSystem::GetProjectRoot(), KansFileSystem::GetAssetFolder(), assetListingGeneration);
        static const EnvironmentSettings defaults;
        const bool authored = scene.HasEnvironmentSettings();
        auto       settings = scene.GetEnvironmentSettings();
        bool       changed  = false;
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
            changed |= PropertyGrid::Float("Rotation", settings.Rotation, 0.5f, -360.0f, 720.0f, "%.1f°", &defaults.Rotation);
            changed |= PropertyGrid::Checkbox("Show sky", settings.ShowSkybox, &defaults.ShowSkybox);
            if (settings.ShowSkybox)
                changed |= PropertyGrid::Float("Sky brightness", settings.SkyboxIntensity, 0.01f, 0.0f, 16.0f, "%.3f",
                                               &defaults.SkyboxIntensity);
            if (settings.ShowSkybox && ImGui::IsItemHovered())
                ImGui::SetTooltip("Visible sky and sharp ray-traced sky reflections.");
            // Scene-linear, like Blender's world colour; shown wherever no sky is drawn.
            changed |= PropertyGrid::Color3("Background", settings.BackgroundColor, &defaults.BackgroundColor);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Weather"))
        {
            changed |= PropertyGrid::Float("Surface wetness", settings.SurfaceWetness, .01f, 0.f, 1.f, "%.2f",
                                           &defaults.SurfaceWetness);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Lighting"))
        {
            changed |= PropertyGrid::Float("Diffuse", settings.DiffuseIntensity, 0.01f, 0.0f, 16.0f, "%.3f",
                                           &defaults.DiffuseIntensity);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Diffuse environment lighting, including dynamic GI and path tracing.");
            changed |= PropertyGrid::Float("Specular", settings.SpecularIntensity, 0.01f, 0.0f, 16.0f, "%.3f",
                                           &defaults.SpecularIntensity);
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
            auto& g = settings.GlobalIllumination;
            const auto& d = defaults.GlobalIllumination;
            const char* methods[] = {"None", "Ray traced"};
            int method = int(g.Method);
            const int reset = int(d.Method);
            if (PropertyGrid::Combo("Method", methods, 2, method, &reset))
            {
                g.Method = GlobalIlluminationMethod(method);
                changed = true;
            }
            ImGui::BeginDisabled(g.Method == GlobalIlluminationMethod::None);
            changed |= PropertyGrid::Checkbox("Camera volume", g.CameraVolume, &d.CameraVolume);
            changed |= PropertyGrid::Float("Camera volume spacing", g.CameraVolumeSpacing, .01f, .001f, 1000, "%.3f", &d.CameraVolumeSpacing);
            const bool modified = g.CameraVolumeProbes != d.CameraVolumeProbes;
            if (PropertyGrid::Row("Camera volume probes", nullptr, modified))
            {
                changed |= ImGui::DragInt3("##probes", &g.CameraVolumeProbes.x, 1, 1, 2048);
                if (PropertyGrid::RowReset(modified))
                {
                    g.CameraVolumeProbes = d.CameraVolumeProbes;
                    changed = true;
                }
            }
            auto integer = [&](const char* label, uint32_t& field, int low, int high, int initial) {
                int value = int(field);
                if (PropertyGrid::Int(label, value, low, high, &initial))
                {
                    field = uint32_t(value);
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
            auto& s = settings.Reflections;
            const auto& d = defaults.Reflections;
            const char* methods[] = {"Screen space", "Ray traced", "None"};
            int method = int(s.Method);
            const int reset = int(d.Method);
            if (PropertyGrid::Combo("Method", methods, 3, method, &reset))
            {
                s.Method = ReflectionMethod(method);
                changed = true;
            }
            changed |= PropertyGrid::Float("Max roughness", s.MaxRoughness, .01f, 0, 1, "%.2f", &d.MaxRoughness);
            changed |= PropertyGrid::Checkbox("Half resolution", s.HalfResolution, &d.HalfResolution);
            changed |= PropertyGrid::Float("Max ray distance (m)", s.MaxRayDistance, .1f, .01f, 100000, "%.2f", &d.MaxRayDistance);
            changed |= PropertyGrid::Int("Samples per pixel", s.SamplesPerPixel, 1, 4, &d.SamplesPerPixel);
            changed |= PropertyGrid::Checkbox("Screen space first", s.ScreenSpaceFirst, &d.ScreenSpaceFirst);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Screen-space trace"))
        {
            auto&       s = settings.ScreenSpaceReflections;
            const auto& d = defaults.ScreenSpaceReflections;
            changed |= PropertyGrid::Checkbox("Enabled", s.Enabled, &d.Enabled);
            int steps = int(s.MaxSteps);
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
            changed |= PropertyGrid::Float("Start distance (m)", f.StartDistance, .1f, 0, 10000, "%.2f", &d.StartDistance);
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

    void PropertiesPanel::DrawPostProcess(Scene& scene)
    {
        // Applies to every camera of the scene and to the editor view; a camera may override it.
        if (PropertyGrid::BeginCard("PostProcessing", ICON_FA_SLIDERS, "Post Processing"))
        {
            auto settings = scene.GetPostProcessSettings();
            if (DrawPostProcessSettings(
                    settings,
                    [&](AssetID& dirt) { return AssetPicker("Lens dirt", AssetType::Texture, dirt); },
                    [&](const char* label, AssetID& id) { return AssetPicker(label, AssetType::Material, id); },
                    true,
                    [&](const char* label, AssetID& id) { return AssetPicker(label, AssetType::Texture, id); },
                    [&](uint64_t& id) { return ComponentEditors::EntityField("Focus target", id, &scene); }))
                scene.SetPostProcessSettings(settings);
        }
        PropertyGrid::EndCard();
    }

    void PropertiesPanel::DrawHeader(Entity entity)
    {
        auto& tag = entity.GetComponent<TagComponent>().Tag;
        // Active state applies at runtime. With several
        // entities selected it sets all of them, as one undo step; mixed states show a dash.
        {
            const auto selection = m_Hierarchy.GetSelection();
            bool       active    = HierarchyVisibility::IsSelfActive(entity);
            const bool mixed     = std::any_of(selection.begin(), selection.end(), [&](Entity e) {
                return HierarchyVisibility::IsSelfActive(e) != active;
            });
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
            if (ImGui::Checkbox("##Active", &active) && GetScene())
                HierarchyVisibility::SetActive(*GetScene(), selection, active);
            ImGui::PopItemFlag();
            if (ImGui::IsItemHovered())
            {
                const bool byParent = GetScene() && HierarchyVisibility::ResolveActive(*GetScene(), entity) ==
                                                        HierarchyVisibility::Activity::InactiveByParent;
                ImGui::SetTooltip("Active (Shift+H): inactive entities and their children are not drawn, simulated or "
                                  "scripted%s",
                                  byParent ? "\nInactive now through a parent" : "");
            }
        }
        ImGui::SameLine();
        char       name[256] = {};
        const auto label     = EntityLabel(entity);
        // A part of a mesh shows what it is; its stored name is the key it is found by.
        const bool key = label != tag || entity.HasComponent<PrefabOwnedComponent>();
        label.copy(name, sizeof(name) - 1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText("##Name", name, sizeof(name), key ? ImGuiInputTextFlags_ReadOnly : 0) && !key)
            tag = name;
        if (key && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tag.c_str());
        // With several entities selected, Properties edits the primary one (the last clicked).
        if (ImGui::IsItemActive())
            Editing = {uint64_t(entity.GetUUID()), "TagComponent", ImGui::GetFrameCount()};
        if (const size_t count = m_Hierarchy.SelectionSize(); count > 1)
            ImGui::TextColored(EditorTheme::Colors().AccentHover, ICON_FA_LAYER_GROUP "  %zu selected  |  editing %s", count,
                               label.c_str());
        if (entity.HasComponent<IDComponent>())
        {
            const auto id = std::to_string(static_cast<uint64_t>(entity.GetUUID()));
            ImGui::TextDisabled("ID %s", id.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_FA_COPY "##CopyID"))
                ImGui::SetClipboardText(id.c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Copy the entity ID");
        }
    }

    void PropertiesPanel::DrawSection(Entity entity, const ComponentEntry& component)
    {
        Scene*     scene      = GetScene();
        const bool overridden = scene && component.Overridden && component.Overridden(entity, *scene);
        bool       remove     = false;
        PropertyGrid::CardOptions options;
        // A prefab part's card that carries an override gets the accent bar, as the Hierarchy tints it.
        options.Overridden = overridden;
        options.Note       = overridden ? "Overridden" : nullptr;
        options.Menu       = [&] {
            const auto cancelPicks = [&] {
                for (auto it = m_FilePicks.begin(); it != m_FilePicks.end();)
                {
                    const auto& [playing, owner, field] = it->first;
                    if (playing == m_Playing && owner == uint64_t(entity.GetUUID()) && it->second.Component == component.Type)
                        it = m_FilePicks.erase(it);
                    else
                        ++it;
                }
            };
            bool any = false;
            if (component.Type == typeid(ScriptComponent) && EditScript)
            {
                const auto& entries = entity.GetComponent<ScriptComponent>().Entries;
                for (const auto& script : entries)
                {
                    ImGui::PushID(&script);
                    if (ImGui::MenuItem(
                            ("Edit script  " + script.ClassName).c_str(), nullptr, false, !script.ClassName.empty()))
                        EditScript(script.ClassName);
                    ImGui::PopID();
                    any = true;
                }
            }
            const bool canReset = component.Reset &&
                                  !(component.Type == typeid(PrefabInstanceComponent) && entity.HasComponent<PrefabOwnedComponent>());
            if (canReset && ImGui::MenuItem(ICON_FA_ROTATE_RIGHT "  Reset"))
            {
                cancelPicks();
                component.Reset(entity);
            }
            any |= canReset;
            if (component.Copy)
            {
                if (ImGui::MenuItem(ICON_FA_COPY "  Copy values"))
                {
                    m_Clipboard     = component.Copy(entity);
                    m_ClipboardType = component.Type;
                }
                if (ImGui::MenuItem(ICON_FA_PASTE "  Paste values", nullptr, false,
                                    component.Paste && m_ClipboardType == component.Type))
                {
                    cancelPicks();
                    component.Paste(entity, m_Clipboard);
                }
                any = true;
            }
            if (component.Revert && ImGui::MenuItem(ICON_FA_ROTATE_LEFT "  Revert to prefab", nullptr, false, overridden))
            {
                cancelPicks();
                component.Revert(entity, *scene);
            }
            any |= overridden;
            const bool removable = component.CanRemove && component.CanRemove(entity);
            if (removable)
            {
                if (any)
                    ImGui::Separator();
                if (ImGui::MenuItem(ICON_FA_TRASH "  Remove Component"))
                {
                    cancelPicks();
                    remove = true;
                }
            }
            if (!removable && component.Type == typeid(AnimatorComponent))
                ImGui::TextDisabled("This model needs its Animator.");
            else if (!any && !removable)
                ImGui::TextDisabled("No actions");
        };
        if (PropertyGrid::BeginCard(component.Name.c_str(), component.Icon, component.Name.c_str(), options))
        {
            ImGui::BeginGroup();
            m_DrawnComponent = component.Type;
            component.Draw(entity, *this);
            m_DrawnComponent = typeid(void);
            ImGui::EndGroup();
            if (ImGui::IsItemActive())
                Editing = {uint64_t(entity.GetUUID()), SceneOperations::ComponentKey(component.Type), ImGui::GetFrameCount()};
        }
        PropertyGrid::EndCard();
        if (remove)
            component.Remove(entity);
    }

    void PropertiesPanel::DrawAddComponent(Entity entity)
    {
        const auto& components = ComponentRegistry::Get().Entries();
        const auto  addable    = [&](const ComponentEntry& c) {
            return c.Add && !c.Has(entity) && (!c.CanAdd || c.CanAdd(entity));
        };
        const bool available = NewScript || AddScript || std::any_of(components.begin(), components.end(), addable);
        ImGui::BeginDisabled(!available);
        if (ImGui::Button(ICON_FA_PLUS "  Add Component", {-FLT_MIN, 0.0f}))
            ImGui::OpenPopup("##AddComponent");
        ImGui::EndDisabled();
        const ImVec2 top = ImGui::GetItemRectMin();
        const ImVec2 bottom = ImGui::GetItemRectMax();
        const auto* viewport = ImGui::GetWindowViewport();
        const float width = std::min(bottom.x - top.x, viewport->Size.x);
        const float x = std::clamp(top.x, viewport->Pos.x, viewport->Pos.x + viewport->Size.x - width);
        const float below = viewport->Pos.y + viewport->Size.y - bottom.y;
        const float above = top.y - viewport->Pos.y;
        const bool flip = below < 400.0f && above > below;
        const float height = std::min(400.0f, flip ? above : below);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::SetNextWindowPos({x, flip ? top.y : bottom.y}, ImGuiCond_Always, {0, flip ? 1.0f : 0.0f});
        ImGui::SetNextWindowSizeConstraints({width, 0.0f}, {width, height});
        if (!ImGui::BeginPopup("##AddComponent"))
            return;
        if (Picker::Filter() || ImGui::IsWindowAppearing())
            ScriptError.clear();
        // Grouped by category, in the order the categories first appear.
        std::vector<std::string> categories;
        for (const auto& c : components)
            if (std::find(categories.begin(), categories.end(), c.Category) == categories.end())
                categories.push_back(c.Category);
        for (const auto& category : categories)
        {
            bool heading = false;
            for (const auto& c : components)
            {
                if (c.Category != category || !addable(c) || !Picker::Matches(c.Name))
                    continue;
                if (!heading)
                {
                    ImGui::Separator();
                    ImGui::TextDisabled("%s", category.c_str());
                    heading = true;
                }
                if (Picker::Row((std::string(c.Icon) + "  " + c.Name).c_str(), false))
                {
                    if (!PhysicsEditing::AddPrimitiveCollider(*GetScene(), entity, c.Type))
                        c.Add(entity);
                    ImGui::CloseCurrentPopup();
                }
            }
        }
        if (AddScript && ScriptClasses)
        {
            ImGui::Separator();
            ImGui::TextDisabled("Scripts");
            if (auto name = ScriptList(ScriptClasses(), Picker::Text(), {}); !name.empty())
                AddScript(name);
        }
        if(NewScript)NewScriptItem(*this,Picker::Text());
        ImGui::EndPopup();
    }

    // ---------------------------------------------------------------------- prefab parts

    void PropertiesPanel::DrawPrefabPart(Entity entity)
    {
        // A part of a prefab instance: its structure comes from the prefab; transform and
        // material edits are kept as overrides on the instance.
        if (!entity.HasComponent<PrefabOwnedComponent>())
            return;
        Scene*      scene = GetScene();
        const auto& owned = entity.GetComponent<PrefabOwnedComponent>();
        Entity      root  = scene ? scene->GetEntityByUUID(owned.Instance) : Entity {};
        if (!root)
            return;
        ImGui::Spacing();
        ImGui::TextDisabled(ICON_FA_CUBES "  Part of %s", EntityLabel(root).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Select instance"))
            m_Hierarchy.SetSelected(root);
        const auto& overrides = root.GetComponent<PrefabInstanceComponent>().Overrides;
        if (overrides.count(owned.NodeKey))
        {
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_FA_ROTATE_RIGHT " Revert part"))
                scene->ClearPrefabOverride(root, owned.NodeKey);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Restore this part's transform and materials from the prefab");
        }
    }

    // ---------------------------------------------------------------------- pickers

    bool PropertiesPanel::AssetPicker(const char* label, AssetType type, AssetID& id)
    {
        return FilteredAssetPicker(label, type, id, {});
    }

    bool PropertiesPanel::FilteredAssetPicker(const char*                                              label,
                                              AssetType                                                type,
                                              AssetID&                                                 id,
                                              const std::function<bool(const std::filesystem::path&)>& accept)
    {
        if (!PropertyGrid::Row(label))
            return false;
        return AssetCombo(label, type, id, accept);
    }

    void PropertiesPanel::ClearPendingPicks()
    {
        m_FilePicks.clear();
        m_DeferredEdit = false;
        m_Playing      = false;
    }

    void PropertiesPanel::SetPlaying(bool playing)
    {
        if (m_Playing == playing)
            return;
        m_Playing = playing;
        // Stop restores the edit-time snapshot with fresh entity handles. Only those
        // picks that belonged to that snapshot should follow their UUIDs across Stop.
        Scene* scene = GetScene();
        for (auto it = m_FilePicks.begin(); it != m_FilePicks.end();)
        {
            const auto& [runtime, owner, field] = it->first;
            auto&       pick = it->second;
            const Entity entity = scene && owner ? scene->GetEntityByUUID(UUID(owner)) : Entity {};
            if (runtime || pick.Owner != scene || (owner && !entity) ||
                (playing && pick.Handle != static_cast<entt::entity>(entity)))
                it = m_FilePicks.erase(it);
            else
            {
                pick.Handle = static_cast<entt::entity>(entity);
                ++it;
            }
        }
    }

    bool PropertiesPanel::AssetCombo(const char* label, AssetType type, AssetID& id,
                                     const std::function<bool(const std::filesystem::path&)>& accept)
    {
        ImGui::PushID(label);
        bool        changed = false;
        std::string preview = id.IsValid() ? "(missing) " + id.ToString() : "(none)";
        for (const auto& choice : m_AssetChoices)
            if (choice.ID == id)
                preview = AssetChoiceImport::Get().Label(choice);
        // A file chosen for what it holds: assigned once its import tells, when there is only one answer.
        const Entity  picked = m_Hierarchy.GetSelected();
        const PickKey field {m_Playing, picked ? uint64_t(picked.GetUUID()) : 0, ImGui::GetID("##asset")};
        auto          pending = m_FilePicks.find(field);
        if (pending != m_FilePicks.end())
        {
            const auto& pick = pending->second;
            if (pick.Owner != GetScene() || pick.Handle != static_cast<entt::entity>(picked) ||
                pick.Component != m_DrawnComponent || pick.Type != type || pick.Original != id)
            {
                m_FilePicks.erase(pending);
                pending = m_FilePicks.end();
            }
        }
        if (pending != m_FilePicks.end())
        {
            const auto& file = pending->second.File;
            preview = AssetChoiceImport::Get().Label(file);
            std::vector<AssetID> held;
            for (const auto& choice : m_AssetChoices)
                if (choice.Type == type && choice.SourcePath == file.SourcePath)
                    held.push_back(choice.ID);
            if (!held.empty())
            {
                if (held.size() == 1)
                {
                    changed = held.front() != id;
                    id      = held.front();
                    m_DeferredEdit |= changed;
                }
                m_FilePicks.erase(pending);
            }
        }
        if (ImGui::BeginCombo("##asset", preview.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            for (const auto& choice : m_AssetChoices)
            {
                if ((type != AssetType::None && choice.Type != type) || !Picker::Matches(choice.Name) ||
                    (accept && !accept(choice.SourcePath)))
                    continue;
                const bool selected = choice.ID == id;
                if (AssetChoiceRow(choice, selected))
                {
                    m_FilePicks.erase(field);
                    changed |= !selected;
                    id      = choice.ID;
                }
            }
            if (const auto* file = AssetFileRows(type, [&](const std::string& name) {
                    return Picker::Matches(name) && !accept;
                }))
                m_FilePicks.insert_or_assign(field, FilePick {GetScene(), static_cast<entt::entity>(picked),
                                                             m_DrawnComponent, type, id, *file});
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered() && id.IsValid())
            ImGui::SetTooltip("%s\nDrop a source file here to replace it.", preview.c_str());
        // Accept a source file dragged from the content browser.
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("asset_payload"))
                if (const AssetID dropped = ChoiceFor(std::filesystem::u8path(std::string(
                                                          static_cast<const char*>(payload->Data), payload->DataSize)),
                                                      type);
                    dropped.IsValid() && (!accept || accept(SourceOf(dropped))))
                {
                    m_FilePicks.erase(field);
                    changed |= dropped != id;
                    id      = dropped;
                    AssetChoiceImport::Get().Use(dropped);
                }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
        return changed;
    }

    std::string PropertiesPanel::MaterialName(AssetID material)
    {
        if (!material.IsValid())
            return "(default)";
        for (const auto& choice : m_AssetChoices)
            if (choice.ID == material)
                return AssetChoiceImport::Get().Label(choice);
        std::string name = material.ToString();
        if (m_Assets)
        {
            const auto status = m_Assets->Request<MaterialDataAsset>(material);
            if (status.IsReady())
                name = status.Asset->GetData().Name.empty() ? "(unnamed)" : status.Asset->GetData().Name;
            else if (status.State == AssetLoadState::Loading)
                name = "(loading)";
        }
        return name;
    }

    AssetID PropertiesPanel::ChoiceFor(const std::filesystem::path& file, AssetType type) const
    {
        std::error_code error;
        const auto      path = std::filesystem::weakly_canonical(file, error);
        if (error)
            return {};
        for (const auto& choice : m_AssetChoices)
            if ((type == AssetType::None || choice.Type == type) && choice.SourcePath == path)
                return choice.ID;
        return {};
    }

    bool PropertiesPanel::MaterialPicker(const char* label, AssetID imported, AssetID current, AssetID& chosen)
    {
        return PropertyGrid::Row(label) && MaterialCombo(imported, current, chosen);
    }

    bool PropertiesPanel::MaterialCombo(AssetID imported, AssetID current, AssetID& chosen)
    {
        bool       picked     = false;
        const bool overridden = current != imported;
        if (overridden)
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::Colors().Selection);
        const bool open = ImGui::BeginCombo("##material", MaterialName(current).c_str(), ImGuiComboFlags_HeightLarge);
        if (overridden)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(overridden ? "Replaced; imported: %s" : "Imported material: %s",
                              MaterialName(imported).c_str());
        if (!open)
        {
            if (m_Assets && m_Imports && current.IsValid())
            {
                const auto material = m_Assets->Request<MaterialDataAsset>(current);
                if (material.IsReady())
                {
                    std::set<AssetID> shown;
                    for (const auto& binding : material.Asset->GetData().Textures)
                        if (binding.Semantic == uint32_t(MaterialTextureSemantic::Normal) &&
                            shown.insert(binding.Texture).second)
                            Widgets::NormalMapWarning(m_Assets, m_Imports, binding.Texture);
                }
            }
            return false;
        }
        Picker::Filter();
        if (Picker::None(("Imported: " + MaterialName(imported)).c_str(), !overridden))
        {
            chosen = {};
            picked = true;
        }
        ImGui::Separator();
        for (const auto& choice : m_AssetChoices)
        {
            if (choice.Type != AssetType::Material)
                continue;
            const auto& name = choice.Name;
            if (!Picker::Matches(name))
                continue;
            ImGui::PushID(choice.ID.ToString().c_str());
            if (AssetChoiceRow(choice, choice.ID == current))
            {
                chosen = choice.ID;
                picked = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
        return picked;
    }

    Ref<Texture2D> PropertiesPanel::MaterialThumbnail(AssetID material)
    {
        return m_Thumbnail && material.IsValid() ? m_Thumbnail(material, 128) : nullptr;
    }

    Ref<Texture2D> PropertiesPanel::TexturePreview(AssetID texture)
    {
        return m_RenderAssets && texture.IsValid() ? m_RenderAssets->GetTexture(texture) : nullptr;
    }

    std::filesystem::path PropertiesPanel::SourceOf(AssetID asset) const
    {
        for (const auto& choice : m_AssetChoices)
            if (choice.ID == asset)
                return choice.SourcePath;
        return {};
    }

    bool PropertiesPanel::CanOpenMaterial(AssetID material)
    {
        return m_MaterialActions.Open && SourceOf(material).extension() == ".material";
    }

    void PropertiesPanel::OpenMaterial(AssetID material)
    {
        if (CanOpenMaterial(material))
            m_MaterialActions.Open(SourceOf(material));
    }

    void PropertiesPanel::RevealAsset(AssetID asset)
    {
        if (const auto file = SourceOf(asset); !file.empty() && m_MaterialActions.Reveal)
            m_MaterialActions.Reveal(file);
    }

    void PropertiesPanel::CreateMaterialInstance(AssetID parent, const SlotParts& parts)
    {
        if (const auto file = SourceOf(parent); !file.empty() && m_MaterialActions.CreateInstance)
            m_MaterialActions.CreateInstance(parent, file, parts);
    }

    AssetID PropertiesPanel::BrowserMaterial()
    {
        if (!m_BrowserSelection)
            return {};
        // The single selected material; several leave the choice open.
        AssetID found;
        for (const auto& file : m_BrowserSelection())
            if (file.extension() == ".material")
            {
                if (found.IsValid())
                    return {};
                found = ChoiceFor(file, AssetType::Material);
            }
        return found;
    }

    AssetID PropertiesPanel::AcceptMaterialDrop()
    {
        AssetID dropped;
        if (!ImGui::BeginDragDropTarget())
            return dropped;
        // Only materials light the row up; other files are left to the targets that take them.
        const auto* dragged = ImGui::GetDragDropPayload();
        if (dragged && dragged->IsDataType("asset_payload"))
        {
            const auto file =
                std::filesystem::u8path(std::string(static_cast<const char*>(dragged->Data), dragged->DataSize));
            if (file.extension() == ".material" && ImGui::AcceptDragDropPayload("asset_payload"))
            {
                dropped = ChoiceFor(file, AssetType::Material);
                AssetChoiceImport::Get().Use(dropped);
            }
        }
        ImGui::EndDragDropTarget();
        return dropped;
    }

    bool PropertiesPanel::IsSlotHighlighted(const SlotParts& parts)
    {
        return std::find(m_HighlightedSlots.begin(), m_HighlightedSlots.end(), parts) != m_HighlightedSlots.end();
    }

    void PropertiesPanel::ToggleSlotHighlight(const SlotParts& parts)
    {
        const auto found = std::find(m_HighlightedSlots.begin(), m_HighlightedSlots.end(), parts);
        if (found != m_HighlightedSlots.end())
            m_HighlightedSlots.erase(found);
        else if (!parts.empty())
            m_HighlightedSlots.push_back(parts);
    }

    void PropertiesPanel::ToggleSlotIsolate(const SlotParts& parts)
    {
        m_IsolatedSlot = IsSlotIsolated(parts) ? SlotParts {} : parts;
    }

    void PropertiesPanel::AppendSlotHighlights(ViewHighlights& highlights) const
    {
        const auto add = [&](const SlotParts& parts, glm::vec4 color) {
            for (const auto& [entity, slot] : parts)
                highlights.Highlights.push_back({entity, slot, color});
        };
        for (const auto& parts : m_HighlightedSlots)
            add(parts, Widgets::SlotPinnedColor);
        add(m_HoveredSlot, Widgets::SlotHoverColor);
        highlights.Isolate = m_IsolatedSlot;
    }
} // namespace Kans
