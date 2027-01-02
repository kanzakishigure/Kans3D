#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    // Where Play runs (the Play options menu next to Play).
    enum class PlayMode : uint8_t
    {
        SelectedViewport, // The docked viewport, at the panel's size.
        NewEditorWindow   // A window of its own at the New Viewport Resolution.
    };

    // Where an asset editor (the Material Editor, ...) shows a document it opens: a major tab of the main window, or
    // the editor's own window.
    enum class AssetEditorHost : uint8_t
    {
        MainWindow,
        NewWindow
    };
    // Editor Preferences > General > Asset editor open location.
    enum class AssetEditorOpenLocation : uint8_t
    {
        Default,    // Where this kind of editor was last; the first time, the main window.
        NewWindow,  // Always the editor's own window.
        MainWindow  // Always a major tab of the main window.
    };

    // The common sizes Editor Preferences > Play offers for the new window.
    struct PlayResolutionPreset
    {
        const char* Name;
        uint32_t    Width = 0, Height = 0;
    };
    KANS_EDITOR_API const std::vector<PlayResolutionPreset>& PlayResolutionPresets();

    // Per-user editor settings (Edit > Editor Preferences), never written into a project.
    struct EditorPreferences
    {
        bool EditorTools = true;
        bool Autosave = true;
        int AutosaveMinutes = 5, AutosaveCopies = 10;
        bool AutoBuildScripts = true;
        bool        AutoImportAssets = true;
        std::string ScriptEditor = "VS Code";
        std::string ScriptCommand;
        // Play.
        PlayMode   Mode = PlayMode::SelectedViewport;
        glm::uvec2 NewWindowResolution {1280, 720}; // 0 x 0: the desktop's resolution.
        bool       CentreNewWindow = true;
        glm::ivec2 NewWindowPosition {0, 0}; // Left and top on the desktop when not centred.
        // Viewports.
        GridSettings Grid;
        bool         VfxSolidBackground = true;
        glm::vec4    VfxBackground {0.06f, 0.065f, 0.075f, 1.0f};
        // Asset editors: where they open, and where each kind (AssetEditorWindow::Config::Kind) was last.
        AssetEditorOpenLocation                  AssetEditorOpen = AssetEditorOpenLocation::Default;
        std::map<std::string, AssetEditorHost>   AssetEditorLastHosts;
        // Layout: the height of each drawer (by panel ID) the user dragged, in pixels at scale 1.
        std::map<std::string, float> DrawerHeights;
    };
    // The heights a drawer accepts from the file (pixels at scale 1).
    inline constexpr float DrawerHeightLowest  = 80.0f;
    inline constexpr float DrawerHeightHighest = 8192.0f;
    KANS_EDITOR_API bool   operator==(const EditorPreferences& a, const EditorPreferences& b);
    inline bool operator!=(const EditorPreferences& a, const EditorPreferences& b) { return !(a == b); }

    // Where a document of the editor kind `kind` opens under these preferences.
    KANS_EDITOR_API AssetEditorHost ChooseAssetEditorHost(const EditorPreferences& preferences,
                                                          const std::string&       kind);

    // The new Play window's client area on a desktop (its work area's position and size): the chosen
    // size (the whole desktop for 0 x 0), centred or at the chosen left and top.
    struct PlayWindowPlacement
    {
        glm::ivec2 Position {0, 0};
        glm::uvec2 Size {0, 0};
    };
    KANS_EDITOR_API PlayWindowPlacement PlacePlayWindow(const EditorPreferences& preferences,
                                                        glm::ivec2               desktopPosition,
                                                        glm::uvec2               desktopSize);

    // The preferences file (YAML) next to the recent projects list. A missing or partly broken file
    // gives defaults for what cannot be read; unknown keys are ignored.
    class EditorPreferencesStore
    {
    public:
        explicit KANS_EDITOR_API EditorPreferencesStore(std::filesystem::path file = DefaultStorageFile());
        static KANS_EDITOR_API std::filesystem::path DefaultStorageFile();
        const std::filesystem::path& File() const { return m_File; }

        KANS_EDITOR_API void     Load();
        const EditorPreferences& Get() const { return m_Preferences; }
        // Changes the preferences; written by the next Flush.
        KANS_EDITOR_API void Set(const EditorPreferences& preferences);
        bool IsDirty() const { return m_Dirty; }
        // Writes pending changes; false when the file could not be written.
        KANS_EDITOR_API bool Flush();

    private:
        std::filesystem::path m_File;
        EditorPreferences     m_Preferences;
        bool                  m_Dirty = false;
    };
} // namespace Kans
