#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Kans3D/Project/ProjectFile.h"
#include "KansEditorCore/Audio/AudioSpatialEditing.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"

namespace Kans
{
    struct ProjectFile;
    class AudioEngine;
    class AssetManager;

    // Project-wide settings, a page per area (Physics, Audio). Edits apply at once (the runtime
    // copy, and the editor's audio engine) and are written to the project file when the interaction ends.
    class ProjectSettingsPanel
    {
        friend class EditorLayer;
        std::optional<std::string> m_RecoveredDisk;
        ProjectFile Snapshot() const;
    public:
        enum class Page
        {
            Physics,
            Audio,
            Rendering,
            Game,
            UI,
            Export
        };

        // Reads the settings of `projectFile`; empty unbinds.
        void Bind(const std::filesystem::path& projectFile);
        std::function<void(const ProjectFile&)> ExportChanged;
        bool IsDirty() const;
        bool Discard();
        bool Save();
        const std::filesystem::path& GetFile() const { return m_ProjectFile; }
        const std::string& GetStatus() const;
        // The engine the Audio page applies to and the assets it loads a HRTF from (either may be null).
        void SetAudio(AudioEngine* engine, AssetManager* assets)
        {
            m_Engine = engine;
            m_Assets = assets;
        }
        // The published assets; the AudioHRTFs are offered as the active HRTF.
        void SetAssetChoices(const AssetChoiceList& choices);
        // Called after the Audio page changed a value (the editor keeps its project config in step).
        void SetAudioChangedCallback(std::function<void(const AudioSpatialEditing::ProjectAudioValues&)> callback)
        {
            m_AudioChanged = std::move(callback);
        }
        void ShowPage(Page page) { m_Page = page; }
        void Draw();

        const AudioSpatialEditing::ProjectAudioSettings& GetAudioSettings() const { return m_Audio; }
        // Where the Audio page drew its controls in the last frame, for UI tests.
        struct AudioBoxes
        {
            ImRect                                  Spatializer, HRTF, Rays, Stale;
            std::vector<std::pair<int, ImRect>>     SpatializerItems;
            std::vector<std::pair<AssetID, ImRect>> HRTFItems; // Invalid: Built-in.
            std::string                             HRTFNote;  // The availability or load-failure note.
        };
        const AudioBoxes& GetAudioBoxes() const { return m_AudioBoxes; }

    private:
        void DrawPhysics();
        void DrawAudio();
        void DrawCollisionMatrix(PhysicsSettings& settings, bool& changed);
        void DrawGame();
        void DrawExport();

        std::vector<ExportRoot>        m_AlwaysInclude;
        AssetChoiceList                m_ExportAssets;
        struct ExportChoice
        {
            std::string Label, Kind, Value;
        };
        std::vector<ExportChoice>      m_Choices;
        std::vector<int>               m_Matches;
        std::string                    m_PickerError, m_ExportKeyId, m_EngineVersion, m_EngineBuild;
        bool                           m_HasEngineVersion = false, m_HasEngineBuild = false;
        std::filesystem::path          m_AssetFolder;
        bool                           m_ExportPending = false;

        PhysicsEditing::ProjectPhysicsSettings                              m_Physics;
        AudioSpatialEditing::ProjectAudioSettings                           m_Audio;
        AudioEngine*                                                        m_Engine = nullptr;
        AssetManager*                                                       m_Assets = nullptr;
        std::vector<EditorAssetChoice>                                      m_HRTFs, m_Styles;
        std::map<std::string, AssetID> m_UIStyles;
        std::function<void(const AudioSpatialEditing::ProjectAudioValues&)> m_AudioChanged;
        AudioBoxes                                                          m_AudioBoxes;
        Page                                                                m_Page  = Page::Physics;
        bool                                                                m_Bound = false;
        std::filesystem::path                                               m_ProjectFile;
        std::string                                                         m_RenderStatus;
        // The shipped game's start-up resolution and window mode (ProjectFile), written when an edit ends.
        glm::uvec2                                                          m_GameResolution {1920, 1080};
        int                                                                 m_WindowMode  = 0;
        bool                                                                m_GamePending = false;
        std::string                                                         m_GameStatus;
        bool                                                                m_RenderPending = false;
        bool        m_AllLayers = false, m_SavePending = false;
        std::string m_Status, m_AudioStatus;
    };
} // namespace Kans
