#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include "Kans3D/Renderer/View/RenderView.h"
#include "KansEditorCore/Viewport/EditorCamera.h"
#include "KansEditorCore/Gizmo/GizmoTargets.h"
#include "KansEditorCore/Gizmo/Planar.h"
#include "KansEditorCore/Gizmo/TransformGizmo.h"
#include "KansEditorCore/Panels/TakeSettings.h"

namespace Kans
{
    // The scene view's camera as the editor restores it: the navigation state and the name of the
    // axis view it was last set to (the camera button's label).
    struct EditorViewCamera
    {
        EditorCamera::State Camera;
        std::string         View = "Perspective";
        std::optional<EditorCamera::State> ReturnCamera;
        std::string                        ReturnView;
        bool                               UnlitSprites = false;
    };
    KANS_EDITOR_API bool operator==(const EditorViewCamera& a, const EditorViewCamera& b);
    inline bool operator!=(const EditorViewCamera& a, const EditorViewCamera& b) { return !(a == b); }

    // The scene view's display options (its toolbar menus) and toolbar settings. Editor preferences:
    // the grid, outline, stencil and debug-normal switches live in the scene's RenderWorld while
    // editing, but are never written into the scene file.
    struct ViewportOptions
    {
        // View menu.
        bool          AmbientOcclusionBuffer = false, BentNormalsBuffer = false;
        int           ReflectionDebug        = 0; // 0 off, 1 radiance, 2 hit mask.
        SceneViewMode ViewMode               = SceneViewMode::Lit;
        bool          ShowTake               = true;
        bool          ShowIcons = true, ShowStats = false, ShowProbes = true, ShowVolumes = true, ShowVolumeSamples = false, ShowCameraProbes = false;
        float         GizmoSize       = 85.0f; // Pixels at scale 1.
        bool          RPicksScaleTool = false;
        bool          Grid            = true;
        bool          Outline = false, Stencil = false, DebugNormals = false;
        uint32_t      PhysicsView  = 0; // PhysicsDebugFlags.
        bool          ShowAllAudio = false, ShowOcclusionRays = false;
        bool          EditorCameraInPlay = false;
        // Renders as the game would: no icons, grid or selection outline (Camera Options > Game View).
        bool          GameView = false;
        // Toolbar.
        uint8_t            Tool        = 1; // ViewportPanel::Tool (Move).
        Gizmo::Orientation Orientation = Gizmo::Orientation::Local;
        Gizmo::PivotMode   Pivot       = Gizmo::PivotMode::Median;
        Gizmo::Snap2D      SnapPlane;
        bool               Snap        = false;
        float              SnapMove = 0.5f, SnapRotate = 15.0f, SnapScale = 0.1f;
    };
    KANS_EDITOR_API bool operator==(const ViewportOptions& a, const ViewportOptions& b);
    inline bool operator!=(const ViewportOptions& a, const ViewportOptions& b) { return !(a == b); }

    struct DockedViewportRefresh
    {
        bool Valid = false;
        glm::uvec2 Size {};
        glm::mat4 Camera {1};
        ViewportOptions Options;
        GridSettings Grid;

        bool Update(bool playVisible, bool hovered, glm::uvec2 size, const glm::mat4& camera,
                    const ViewportOptions& options, const GridSettings& grid)
        {
            if (!playVisible)
            {
                Valid = false;
                return true;
            }
            if (Valid && !hovered && size == Size && camera == Camera && options == Options &&
                grid.Enabled == Grid.Enabled && grid.CellSize == Grid.CellSize && grid.MajorEvery == Grid.MajorEvery &&
                grid.MinorColor == Grid.MinorColor && grid.MajorColor == Grid.MajorColor &&
                grid.XAxisColor == Grid.XAxisColor && grid.YAxisColor == Grid.YAxisColor &&
                grid.ZAxisColor == Grid.ZAxisColor && grid.LineWidth == Grid.LineWidth && grid.FadeDistance == Grid.FadeDistance)
                return false;
            *this = {true, size, camera, options, grid};
            return true;
        }
    };

    // Per-project editor view state in <project>/Cache/Editor/ViewState.yaml: the viewport options
    // (one set for the project) and the editor camera of each scene, keyed like the Hierarchy's
    // eye column (EditorVisibilityStore::SceneKey). A missing, unreadable or partly broken file
    // gives defaults for what cannot be read; unknown keys are ignored.
    //
    // Track is called every frame with the live camera and options. It records the camera under
    // the bound scene except while the scene plays (Play and Simulate keep the Edit camera saved
    // before them), and writes the file once nothing has changed for DebounceSeconds, so a crash
    // loses at most the last second. Flush writes pending changes at once (scene switch, close).
    class EditorViewStateStore
    {
    public:
        static constexpr double DebounceSeconds = 1.0;

        explicit KANS_EDITOR_API EditorViewStateStore(std::filesystem::path file = {});
        // Reads the file, replacing what this store holds.
        KANS_EDITOR_API void   Load();
        const ViewportOptions& Options() const { return m_Options; }
        // Binds a scene by its key (empty: an unsaved scene, which keeps no camera) and returns its
        // saved camera, if any.
        KANS_EDITOR_API std::optional<EditorViewCamera> BindScene(std::string key);
        const std::string&              SceneKey() const { return m_Key; }
        // Save As: the bound scene's camera is kept under the new key too.
        KANS_EDITOR_API void            RenameScene(std::string key);
        std::optional<EditorViewCamera> Camera(const std::string& key) const;
        KANS_EDITOR_API void            Track(const EditorViewCamera& camera,
                                              const ViewportOptions&  options,
                                              bool                    playing,
                                              double                  seconds,
                                              const TakeSettings*     recorder = nullptr);
        KANS_EDITOR_API TakeSettings    Recorder() const;
        bool IsDirty() const { return m_Dirty; }
        // Writes pending changes now; false when nothing could be written.
        KANS_EDITOR_API bool Flush();

    private:
        bool                                    Save();
        std::filesystem::path                   File() const;
        std::filesystem::path                   m_File;
        ViewportOptions                         m_Options;
        std::map<std::string, TakeSettings>     m_Recorders;
        std::map<std::string, EditorViewCamera> m_Cameras;
        std::string                             m_Key;
        bool                                    m_Dirty      = false;
        double                                  m_LastChange = 0.0;
    };
} // namespace Kans
