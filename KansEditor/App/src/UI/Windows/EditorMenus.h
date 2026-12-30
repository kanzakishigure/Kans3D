#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// The editor's menus as data: the main menu bar's menus and the viewport toolbar's dropdowns, in
// Unreal's categories. The menus are drawn from these tables (DrawSections), so what the tables
// hold is what the editor shows; each command appears in exactly one place.
namespace Kans::EditorMenus
{
    enum class Item : uint16_t
    {
        // File.
        NewScene,
        OpenScene,
        SaveScene,
        SaveSceneAs,
        RecoverAutosave,
        BakeReflectionProbes,
        NewProject,
        OpenProject,
        RecentProjects,
        Benchmark,
#ifdef _WIN32
        ExportGame,
#endif
        Exit,
        // Edit.
        Undo,
        Redo,
        UndoHistory,
        EditorPreferences,
        ProjectSettings,
        Plugins,
        PluginCommands, // The enabled plugins' own commands.
                        // Tools.
        CreateScriptProject,
        OpenScriptProject,
        CopyEditorPID,
        BuildScripts,
        ScriptStatus,
        MaterialEditor,
        UIDesigner,
        VfxModule,
        VfxSystem,
        AnimationController,
        Ragdoll,
        AudioEvent,
        // Window.
        WindowPanels,
        // Viewport: Transform.
        GizmoSize,
        RPicksScaleTool,
        // Viewport: Camera Options.
        ViewPerspective,
        ViewTop,
        ViewBottom,
        ViewFront,
        ViewBack,
        ViewRight,
        ViewLeft,
        Orthographic,
        CameraSpeed,
        FrameSelected,
        View2D,
        GameView,
        EditorCameraInPlay,
        // Viewport: View Mode.
        ModeLit,
        ModeBaseColor,
        ModeNormals,
        ModeWireframe,
        ModeShadowCascades,
        ModeRayTracedInstances,
        ModeProbeWeights,
        ModeIndirectDiffuse,
        ModeRayTracedShadowMask,
        ModePathTraced,
        BufferVisualization,
        BufferNone,
        BufferAmbientOcclusion,
        BufferBentNormals,
        BufferReflections,
        BufferReflectionHitMask,
        BufferReflectionSource,
        // Viewport: Show.
        ShowGrid,
        ShowProbes,
        ShowVolumes,
        ShowVolumeSamples,
        ShowCameraProbes,
        ShowOutline,
        ShowStencil,
        ShowSprites,
        ShowIcons,
        ShowTake,
        ShowDeveloper,
        ShowDebugNormals,
        ShowVisualize,
        PhysicsColliders,
        PhysicsContacts,
        PhysicsSleeping,
        PhysicsJoints,
        PhysicsCentersOfMass,
        PhysicsRagdolls,
        PhysicsVehicles,
        PhysicsFields,
        PhysicsFieldArrows,
        AudioSources,
        OcclusionRays,
        // Viewport: Performance and Scalability.
        Scalability,
        GpuTarget,
        AntiAliasing,
        Statistics,
        // Viewport: Viewport Options.
        ResetViewOptions,
        ViewportPreferences,
        // Play options (the toolbar's button next to Play and Simulate).
        PlaySelectedViewport,
        PlayNewEditorWindow,
        ShowInFolder,
        Count
    };

    struct Section;
    // A command, or a submenu (with Children) of further sections.
    struct Entry
    {
        Item                 Id;
        const char*          Label    = nullptr;
        const char*          Icon     = nullptr;
        const char*          Shortcut = nullptr;
        std::vector<Section> Children;
        // The panel the command opens; such a panel is listed here only, not in the Window menu.
        const char* Panel = nullptr;
        const char* EditorKind = nullptr;
    };
    // A group of entries under a heading (Widgets::MenuSection); no title: a plain separator.
    struct Section
    {
        const char*        Title = nullptr;
        std::vector<Entry> Entries;
    };
    struct Menu
    {
        const char*          Name = nullptr;
        std::vector<Section> Sections;
    };

    // File, Edit, Tools and Window, left to right.
    const std::vector<Menu>& MainMenus();
    const Menu*              FindMainMenu(const char* name);
    // Whether a main-menu command (outside Window) opens the panel: the Window menu leaves it out.
    bool OpenedFromMainMenus(const std::string& panel);
    // Where Play runs: Selected Viewport or New Editor Window.
    const Menu& PlayOptions();
    const Menu& BrowserAsset();

    // The heading drawn above `sections[index]`: its title only when the menu has two or more sections
    // (a menu of one section lists its items directly); null draws a separator between sections instead.
    const char* SectionHeading(const std::vector<Section>& sections, size_t index);

    // The viewport toolbar's dropdowns, left to right (Transform and Snapping's Transform menu,
    // Camera Options, View Mode, Show, Performance and Scalability, Viewport Options).
    enum class ViewportMenu : uint8_t
    {
        Transform,
        Camera,
        ViewMode,
        Show,
        Performance,
        Options,
        Count
    };
    const Menu& Viewport(ViewportMenu menu);

    // Draws the sections (headings, separators, submenus); `item` draws each command.
    void DrawSections(const std::vector<Section>& sections, const std::function<void(const Entry&)>& item);
    // The default look of a command: an icon menu item with its shortcut; true when chosen.
    bool DrawItem(const Entry& entry, bool selected = false, bool enabled = true);
} // namespace Kans::EditorMenus
