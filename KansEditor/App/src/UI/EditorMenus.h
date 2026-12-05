#pragma once
#include <cstdint>
#include <functional>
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
        NewProject,
        OpenProject,
        RecentProjects,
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
        BuildScripts,
        ScriptStatus,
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
        GameView,
        EditorCameraInPlay,
        // Viewport: View Mode.
        ModeLit,
        ModeBaseColor,
        ModeNormals,
        ModeWireframe,
        ModeShadowCascades,
        BufferVisualization,
        BufferNone,
        BufferAmbientOcclusion,
        BufferReflections,
        BufferReflectionHitMask,
        // Viewport: Show.
        ShowGrid,
        ShowOutline,
        ShowStencil,
        ShowSprites,
        ShowIcons,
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
