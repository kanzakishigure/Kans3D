#include "EditorMenus.h"
#include <imgui.h>
#include <cstring>
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/Widgets.h"

namespace Kans::EditorMenus
{
    const Menu& BrowserAsset()
    {
        static const Menu menu {"Browser asset", {{nullptr, {{Item::ShowInFolder, "Show in Folder", ICON_FA_FOLDER_OPEN}}}}};
        return menu;
    }

    const std::vector<Menu>& MainMenus()
    {
        static const std::vector<Menu> menus {
            {"File",
             {{"Scene",
               {{Item::NewScene, "New Scene", ICON_FA_FILE, "Ctrl+N"},
                {Item::OpenScene, "Open Scene...", ICON_FA_FOLDER_OPEN, "Ctrl+O"},
                {Item::SaveScene, "Save Scene", ICON_FA_FLOPPY_DISK, "Ctrl+S"},
                {Item::SaveSceneAs, "Save Scene As...", ICON_FA_FLOPPY_DISK, "Ctrl+Shift+S"},
                {Item::RecoverAutosave, "Recover Autosave...", ICON_FA_CLOCK_ROTATE_LEFT},
                {Item::BakeReflectionProbes, "Bake Lighting", ICON_FA_CUBE}}},
              {"Project",
               {{Item::NewProject, "New Project...", ICON_FA_PLUS},
                {Item::OpenProject, "Open Project...", ICON_FA_FOLDER_OPEN},
#ifdef _WIN32
                {Item::ExportGame, "Export Game...", ICON_FA_FILE_EXPORT, nullptr, {}, "ExportGame"},
#endif
                {Item::Benchmark, "Benchmark...", ICON_FA_GAUGE_HIGH},
                {Item::RecentProjects, "Recent Projects", ICON_FA_CLOCK_ROTATE_LEFT}}},
              {nullptr, {{Item::Exit, "Exit", ICON_FA_XMARK}}}}},
            {"Edit",
             {{"History",
               {{Item::Undo, "Undo", ICON_FA_UNDO, "Ctrl+Z"},
                {Item::Redo, "Redo", ICON_FA_REDO, "Ctrl+Y"},
                {Item::UndoHistory, "Undo History", ICON_FA_CLOCK_ROTATE_LEFT}}},
              {"Configuration",
               {{Item::EditorPreferences, "Editor Preferences...", ICON_FA_SLIDERS, nullptr, {}, "EditorPreferences"},
                {Item::ProjectSettings, "Project Settings...", ICON_FA_GEAR, nullptr, {}, "ProjectSettings"},
                {Item::Plugins, "Plugins", ICON_FA_CUBES, nullptr, {}, "Plugins"},
                {Item::PluginCommands}}}}},
            {"Tools",
             {{"Programming",
               {{Item::CreateScriptProject, "Create Script Project", ICON_FA_CODE},
                {Item::OpenScriptProject, "Open Script Project", ICON_FA_CODE},
                {Item::CopyEditorPID, "Copy Editor Process ID", ICON_FA_COPY},
                {Item::BuildScripts, "Build & Reload Scripts", ICON_FA_ROTATE_RIGHT},
                {Item::ScriptStatus}}},
              {"Asset Editors",
               {{Item::MaterialEditor, "Material Editor", ICON_FA_PALETTE, nullptr, {}, nullptr, "MaterialEditor"},
                {Item::UIDesigner, "UI Designer", ICON_FA_DESKTOP, nullptr, {}, nullptr, "UIDesigner"},
                {Item::VfxModule, "VFX Module Editor", ICON_FA_DIAGRAM_PROJECT, nullptr, {}, nullptr, "VfxModule"},
                {Item::VfxSystem, "VFX System Editor", ICON_FA_WAND_MAGIC_SPARKLES, nullptr, {}, nullptr, "VfxSystem"},
                {Item::AnimationController,
                 "Animation Controller",
                 ICON_FA_PERSON_RUNNING,
                 nullptr,
                 {},
                 nullptr,
                 "AnimationController"},
                {Item::Ragdoll, "Ragdoll Editor", ICON_FA_PERSON_FALLING, nullptr, {}, nullptr, "Ragdoll"},
                {Item::AudioEvent, "Audio Event Editor", ICON_FA_LAYER_GROUP, nullptr, {}, nullptr, "AudioEvent"}}}}},
            {"Window", {{nullptr, {{Item::WindowPanels}}}}},
        };
        return menus;
    }

    bool OpenedFromMainMenus(const std::string& panel)
    {
        const std::function<bool(const std::vector<Section>&)> opens = [&](const std::vector<Section>& sections) {
            for (const auto& section : sections)
                for (const auto& entry : section.Entries)
                    if ((entry.Panel && panel == entry.Panel) || opens(entry.Children))
                        return true;
            return false;
        };
        for (const auto& menu : MainMenus())
            if (opens(menu.Sections))
                return true;
        return false;
    }

    const Menu* FindMainMenu(const char* name)
    {
        for (const auto& menu : MainMenus())
            if (std::strcmp(menu.Name, name) == 0)
                return &menu;
        return nullptr;
    }

    const Menu& Viewport(ViewportMenu which)
    {
        static const Menu menus[] = {
            {"Transform",
             {{"Gizmo Options", {{Item::GizmoSize, "Gizmo size", ICON_FA_EXPAND}}},
              {"Transform Tools", {{Item::RPicksScaleTool, "R picks the scale tool over the view", ICON_FA_SCALE}}}}},
            {"Camera Options",
             {{"Perspective", {{Item::ViewPerspective, "Perspective", ICON_FA_VIDEO}}},
              {"Orthographic",
               {{Item::ViewTop, "Top"},
                {Item::ViewBottom, "Bottom"},
                {Item::ViewFront, "Front"},
                {Item::ViewBack, "Back"},
                {Item::ViewRight, "Right"},
                {Item::ViewLeft, "Left"},
                {Item::Orthographic, "Orthographic", ICON_FA_VECTOR_SQUARE}}},
              {"Movement",
               {{Item::CameraSpeed, "Camera speed", ICON_FA_GAUGE_HIGH},
                {Item::View2D, "2D view", ICON_FA_VECTOR_SQUARE, "F6"},
                {Item::FrameSelected, "Frame selected", ICON_FA_CROSSHAIRS, "F"}}},
              {"Options",
               {{Item::GameView, "Game View", ICON_FA_GAMEPAD},
                {Item::EditorCameraInPlay, "Editor camera while playing", ICON_FA_VIDEO}}}}},
            {"View Mode",
             {{"View Mode",
               {{Item::ModeLit, "Lit", ICON_FA_SUN},
                {Item::ModeBaseColor, "Base color", ICON_FA_PALETTE},
                {Item::ModeNormals, "Normals", ICON_FA_ARROW_UP},
                {Item::ModeWireframe, "Wireframe", ICON_FA_DRAW_POLYGON},
                {Item::ModeRayTracedInstances, "Ray traced instances", ICON_FA_CUBE},
                {Item::ModeRayTracedShadowMask, "Ray traced shadow mask", ICON_FA_CUBE},
                {Item::ModePathTraced, "Path traced (reference)", ICON_FA_SUN},
                {Item::ModeProbeWeights, "Reflection probe weights", ICON_FA_CUBE},
                {Item::ModeIndirectDiffuse, "Indirect diffuse", ICON_FA_CUBE},
                {Item::ModeShadowCascades, "Shadow cascades", ICON_FA_LAYER_GROUP},
                {Item::ShowTake, "Take recording", ICON_FA_CIRCLE},
                {Item::BufferVisualization,
                 "Buffer Visualization",
                 ICON_FA_IMAGE,
                 nullptr,
                 {{nullptr,
                   {{Item::BufferNone, "None"},
                    {Item::BufferAmbientOcclusion, "Ambient occlusion"},
                    {Item::BufferBentNormals, "Bent normals"},
                    {Item::BufferReflections, "SSR radiance"},
                    {Item::BufferReflectionHitMask, "SSR hit mask"},
                    {Item::BufferReflectionSource, "Reflection source"}}}}}}}}},
            {"Show",
             {{"Common Show Flags",
               {{Item::ShowGrid, "Grid", ICON_FA_BORDER_ALL},
                {Item::ShowProbes, "Reflection Probes", ICON_FA_CUBE},
                {Item::ShowVolumes, "Irradiance Volumes", ICON_FA_CUBE},
                {Item::ShowVolumeSamples, "Selected volume probes", ICON_FA_CUBE},
                {Item::ShowCameraProbes, "Camera GI probes", ICON_FA_CUBE},
                {Item::ShowOutline, "Outline (all models)", ICON_FA_DRAW_POLYGON},
                {Item::ShowStencil, "Stencil (all models)", ICON_FA_VECTOR_SQUARE}}},
              {"All Show Flags",
               {{Item::ShowSprites,
                 "Sprites",
                 ICON_FA_LIGHTBULB,
                 nullptr,
                 {{nullptr, {{Item::ShowIcons, "Light and camera icons", ICON_FA_LIGHTBULB}}}}},
                {Item::ShowDeveloper,
                 "Developer",
                 ICON_FA_CODE,
                 nullptr,
                 {{nullptr, {{Item::ShowDebugNormals, "Debug normals", ICON_FA_CROSSHAIRS}}}}},
                {Item::ShowVisualize,
                 "Visualize",
                 ICON_FA_EYE,
                 nullptr,
                 {{"Physics",
                   {{Item::PhysicsColliders, "Colliders", ICON_FA_BOX},
                    {Item::PhysicsContacts, "Contacts (playing)", ICON_FA_CROSSHAIRS},
                    {Item::PhysicsSleeping, "Sleeping bodies (playing)", ICON_FA_CIRCLE},
                    {Item::PhysicsJoints, "Joints", ICON_FA_LINK},
                    {Item::PhysicsCentersOfMass, "Centers of mass (playing)", ICON_FA_WEIGHT_HANGING},
                    {Item::PhysicsRagdolls, "Ragdolls", ICON_FA_PERSON_FALLING},
                    {Item::PhysicsVehicles, "Vehicles", ICON_FA_CAR},
                    {Item::PhysicsFields, "Fields", ICON_FA_TORNADO},
                    {Item::PhysicsFieldArrows, "Field arrows", ICON_FA_WIND}}},
                  {"Audio",
                   {{Item::AudioSources, "Audio sources and zones", ICON_FA_VOLUME_HIGH},
                    {Item::OcclusionRays, "Occlusion rays (playing)", ICON_FA_EAR_LISTEN}}}}}}}}},
            {"Performance and Scalability",
             {{"Scalability",
               {{Item::Scalability, "Scalability", ICON_FA_GAUGE_HIGH},
                {Item::GpuTarget, "GPU target (ms, 0 = off)", ICON_FA_MICROCHIP}}},
              {"Anti-Aliasing and Upscaling", {{Item::AntiAliasing, "Anti-aliasing"}}},
              {"Stats", {{Item::Statistics, "Statistics", ICON_FA_CHART_LINE}}}}},
            {"Viewport Options",
             {{"Viewport",
               {{Item::ResetViewOptions, "Reset view options", ICON_FA_ROTATE_LEFT},
                {Item::ViewportPreferences, "Viewport Preferences...", ICON_FA_SLIDERS}}}}},
        };
        static_assert(std::size(menus) == size_t(ViewportMenu::Count));
        return menus[size_t(which)];
    }

    const Menu& PlayOptions()
    {
        static const Menu menu {"Play options",
                                {{"Modes",
                                  {{Item::PlaySelectedViewport, "Selected Viewport", ICON_FA_VIDEO},
                                   {Item::PlayNewEditorWindow, "New Editor Window", ICON_FA_WINDOW_RESTORE}}}}};
        return menu;
    }

    const char* SectionHeading(const std::vector<Section>& sections, size_t index)
    {
        return sections.size() >= 2 && index < sections.size() ? sections[index].Title : nullptr;
    }

    void DrawSections(const std::vector<Section>& sections, const std::function<void(const Entry&)>& item)
    {
        for (size_t s = 0; s < sections.size(); ++s)
        {
            const auto& section = sections[s];
            if (const char* heading = SectionHeading(sections, s))
                Widgets::MenuSection(heading);
            else if (s > 0)
                ImGui::Separator();
            for (const auto& entry : section.Entries)
            {
                if (entry.Children.empty())
                {
                    ImGui::PushID(int(entry.Id));
                    item(entry);
                    ImGui::PopID();
                    continue;
                }
                if (Widgets::BeginIconMenu(entry.Icon, entry.Label))
                {
                    DrawSections(entry.Children, item);
                    Widgets::EndMenu();
                }
            }
        }
    }

    bool DrawItem(const Entry& entry, bool selected, bool enabled)
    {
        return Widgets::IconMenuItem(entry.Icon, entry.Label, entry.Shortcut, selected, enabled);
    }
} // namespace Kans::EditorMenus
