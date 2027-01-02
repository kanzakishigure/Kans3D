#pragma once
#include <array>
#include <deque>
#include <future>
#include <set>
#include "Kans3D/Asset/AssetScanner.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Project/Project.h"
#include <Kans3D.h>
#include "Panels/Scene/EditorSceneUpdate.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/AssetFolderWatch.h"
#include "KansEditorCore/Audio/AudioClipPreview.h"
#include "KansEditorCore/Workspace/EditorStartup.h"
#include "KansEditorCore/Assets/ImportProgress.h"
#include "KansEditorCore/Assets/MaterialThumbnailCache.h"
#include "KansEditorCore/Assets/SceneAssetImportQueue.h"
#include "KansEditorCore/Script/ScriptBuildProgress.h"
#include "KansEditorCore/VFX/VfxThumbnail.h"
#include "KansEditorCore/Video/VideoEditing.h"
#include "UI/Windows/ProgressPopup.h"

#include "Kans3D/Renderer/Preview/MaterialPreviewRenderer.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"
#include "KansEditorCore/Script/ScriptSession.h"
#include "KansEditorCore/Script/ScriptTools.h"
#include "KansEditorCore/Viewport/EditorCamera.h"
#include "KansEditorCore/Assets/EditorResources.h"
#include "KansEditorCore/Workspace/EditorPreferences.h"
#include "KansEditorCore/Workspace/EditorViewState.h"
#include "KansEditorCore/Launcher/WindowPlacementFlow.h"
#include "KansEditorCore/Scene/SceneHistory.h"
#include "KansEditorCore/Agent/EditorLink.h"
#include "KansEditorCore/Scene/SceneOpenQueue.h"
#include "KansEditorCore/Workspace/UnsavedChanges.h"
#include "KansEditorCore/Viewport/ViewportClient.h"
#include "UI/Windows/ProjectBrowserWindow.h"
#include "Panels/Animation/ActionMarkersPanel.h"
#include "Panels/Animation/AnimatorGraphPanel.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Panels/Animation/RetargetEditor.h"
#include "Panels/Audio/AudioAttenuationEditorPanel.h"
#include "Panels/Audio/AudioEventEditorWindow.h"
#include "Panels/Audio/AudioMixerPanel.h"
#include "Panels/Audio/AudioProfilerPanel.h"
#include "Panels/ContentBrowser/ContentBrowserPanel.h"
#include "Panels/Project/EditorPreferencesPanel.h"
#include "Panels/Profiling/FrameGraphPanel.h"
#include "Panels/Scene/HierarchyPanel.h"
#include "Panels/Material/MaterialEditorWindow.h"
#include "Panels/Material/MaterialParameterCollectionPanel.h"
#include "Panels/Audio/MusicSetEditorPanel.h"
#include "Panels/Physics/PhysicsMaterialPanel.h"
#include "Panels/Project/PluginsPanel.h"
#include "Panels/ContentBrowser/ProductImportPanel.h"
#include "Panels/Profiling/ProfilerPanel.h"
#include "Panels/Project/ProjectSettingsPanel.h"
#include "Panels/Project/ExportGamePanel.h"
#include "Panels/Scene/PropertiesPanel.h"
#include "Panels/Scene/SceneSettingsPanel.h"
#include "Panels/Physics/RagdollEditorWindow.h"
#include "Panels/Material/RenderTexturePanel.h"
#include "Panels/Timeline/TimelinePanel.h"
#include "Panels/UIDesigner/UIDesignerWindow.h"
#include "Panels/VFX/VfxEditorWindows.h"
#include "Panels/Scene/ViewportPanel.h"
#include "UI/Windows/ConsolePanel.h"
#include "UI/Windows/EditorMenus.h"
#include "UI/Docking/EditorWindows.h"
#include "UI/Docking/MajorTabs.h"
#include "UI/Widgets/EditorIcons.h"
#include "Panels/Sprite/SpriteEditorLayout.h"
#include "UI/Docking/PanelManager.h"
#include "UI/Windows/PlayWindow.h"
#include "KansEditorCore/Viewport/ViewportInput.h"
#include "UI/Windows/SceneFileDialog.h"
#include "UI/Windows/Titlebar.h"
#include "Panels/Scene/UndoRouting.h"
namespace Kans
{
    // Identities of the editor panels (see PanelManager).
    namespace PanelID
    {
        inline constexpr const char* Viewport       = "Viewport";
        inline constexpr const char* Hierarchy      = "Hierarchy";
        inline constexpr const char* SceneSettings  = "SceneSettings";
        inline constexpr const char* Properties     = "Properties";
        inline constexpr const char* ContentBrowser = "ContentBrowser";
        inline constexpr const char* Console        = "Console";
        inline constexpr const char* Stats          = "Stats";
        inline constexpr const char* AssetImporter  = "AssetImporter";
        inline constexpr const char* FrameGraph     = "FrameGraph";
        inline constexpr const char* Timeline       = "Timeline";
        inline constexpr const char* TakeRecorder   = "TakeRecorder";
        inline constexpr const char* Plugins         = "Plugins";
        inline constexpr const char* ExportGame = "ExportGame";
        inline constexpr const char* ProjectSettings = "ProjectSettings";
        inline constexpr const char* EditorPreferences = "EditorPreferences";
        inline constexpr const char* MaterialParameterCollections = "MaterialParameterCollections";
        inline constexpr const char* RenderTexture   = "RenderTexture";
        inline constexpr const char* PhysicsMaterial = "PhysicsMaterial";
        inline constexpr const char* AudioMixer                   = "AudioMixer";
        inline constexpr const char* Retarget = "Retarget";
        inline constexpr const char* VolumeProfile = "VolumeProfile";
        inline constexpr const char* AudioAttenuation             = "AudioAttenuation";
        inline constexpr const char* MusicSet                     = "MusicSet";
        inline constexpr const char* ActionMarkers                = "ActionMarkers";
        inline constexpr const char* AudioProfiler                = "AudioProfiler";
        inline constexpr const char* Profiler                     = "Profiler";
    } // namespace PanelID

    struct SceneLoadState;
    struct TextureStreamingStats;
    class EditorLayer : public Kans::Layer
    {

        // Plugin code must outlive panels, clipboards, scene pools and viewports.
        Scope<EditorAssetImportService> m_AssetImports;
        friend struct CaptureRunner;
        friend struct ViewportInputTest;
        friend struct StartupFrameTest;
    public:
        // Replace this editor after the frame, releasing the project lock.
        using LeaveProject = std::function<void(Layer* editor, bool benchmark)>;
        explicit EditorLayer(std::filesystem::path                          projectFile,
                             std::shared_ptr<Launcher::WindowPlacementFlow> placements   = nullptr,
                             LeaveProject                                   leaveProject = {});
        virtual ~EditorLayer() = default;
        void WaitForStartupScene() { m_WaitForScene = true; }
        bool StartupScenePending(std::string& label, float& progress);
        void WindowShown() { m_WaitForScene = false; }
        const std::string& StartupProblem() const { return m_Startup.Failed() ? m_Startup.Error() : m_StartupDiagnostic; }
        bool StartupQuestion() const
        {
            return m_Startup.Running() && !m_Inspection && (!m_PluginNames.empty() || !m_SavedVersion.empty());
        }
        const EditorStartup* Loading() const { return m_Startup.Running() && !m_Inspection ? &m_Startup : nullptr; }

        virtual void OnAttach() override;
        virtual void OnDetach() override;

        bool OpenPrefab(Entity instance);
        bool OpenPrefab(const std::filesystem::path& file);

        void         OnUpdate(Kans::TimeStep ts) override;
        void         OnEvent(Kans::Event& e) override;
        virtual void OnImGuiRender() override;

    private:
        // ---- Startup (EditorLayer.cpp, the splash in EditorLayerUI.cpp) ----
        // The startup stages run one per frame, after the frame that shows the splash.
        void BuildStartup();
        // The window's close button, File > Exit and switching projects: every unsaved asset asks, then the scene
        // (asking before `what`); true when the editor may close now, otherwise `close` runs once all were answered
        // (see MainWindowCommands::RequestClose).
        bool RequestClose(std::string what = "closing the editor", std::function<void()> close = {});
        void CreateDefaultScene();
        // The editor view, its environment and the material preview renderers.
        void CreateViewport();
        // Records the editor camera and the viewport options (EditorViewStateStore) and writes
        // them now: before a scene is left and when the editor closes.
        void SaveViewState();
        void DrawStartupSplash();
        bool        DrawProjectVersion();
        std::string m_SavedVersion, m_VersionNotice;
        struct Inspection
        {
            std::string                        Name, Detail;
            std::vector<std::filesystem::path> Assets;
            std::filesystem::path              Selected;
            Ref<Scene>                         Level;
            Ref<Texture2D>                     Picture;
        };
        std::optional<Inspection>              m_Inspection;
        bool                                   OpenInspection();
        void                                   InspectAsset(const std::filesystem::path& asset);
        void                                   DrawInspection();
        void                                   BeginUpgrade(bool keepCopy);
        EditorProgressState                    PollUpgrade();
        EditorProgressID                       m_UpgradeProgress = 0;
        std::future<std::optional<AssetError>> m_Upgrade;
        std::filesystem::path                  m_UpgradeCopy;
        bool                                   m_ProjectChecked = false;
        // The Hub after a failed startup: in this process or a new one; this editor closes.
        void                                     BackToProjects();
        std::string m_StartupDiagnostic;
        bool m_StartupViewportDrawn = false;
        unsigned m_DemandFrames = 0;
        bool WaitingForStartupTextures(const TextureStreamingStats& stats);
        bool m_WaitForScene = false, m_DeferProjectImports = false, m_ImportingScene = false;
        std::chrono::steady_clock::time_point m_SceneDeadline {};
        void BeginOpeningAssets();
        bool OpeningAssetsPending(const SceneLoadState& state, std::chrono::steady_clock::time_point deadline);
        EditorStartup                            m_Startup;
        bool                                     m_StartupStepQueued = false;
        std::variant<std::monostate, AssetError> m_StartupAssets;
        LeaveProject                             m_LeaveProject;
        bool                                     m_LeavingStartup = false;
        std::string                              m_BackError;
        // ---- Assets and scenes (EditorLayerAssets.cpp) ----
        // Loads and opens the project; an error message when it cannot.
        void BindPrefabCommands();
        std::optional<std::string> OpenProject();
        std::optional<std::string>                            CheckProjectPlugins();
        bool                                                  DrawPluginPermission();
        Scope<Project>                                        m_StartingProject;
        std::string                                           m_PluginNames;
        bool                                                  m_AllowProjectBinaries = false;
        std::optional<std::string>                            FinishOpeningProject();
        AssetScanProgress                                     m_ScanProgress;
        std::atomic<bool>                                     m_CancelScan {false};
        std::future<std::variant<Scope<Project>, AssetError>> m_OpeningProject;
        std::filesystem::path m_ProjectFile, m_StartupScene, m_LayoutFile;
        Scope<Autosave>            m_Autosave;
        void                       TickAutosave(bool beforePlay = false);
        std::vector<AutosaveCopy>  m_Recovery;
        bool                       m_StartupRecovery = false;
        void                       DrawRecovery();
        void                       ResolveRecovery(bool recover);
        void                       ApplyRecovery(std::vector<AutosaveCopy> rows, bool recover);
        void                       RecoverDocument(const AutosaveCopy& row);
        void                       LoadStartupScene();
        void                       ShowAutosaves();
        bool                       m_AutosaveErrorShown = false;
        std::string           m_ProjectName;
        // Points ImGui at the project's layout file and loads it.
        void LoadLayout();
        // ---- Projects (EditorLayerUI.cpp) ----
        // The File menu's Project section (also the project pill's menu without a custom titlebar).
        void DrawProjectMenu();
        // One command of the main menus (EditorMenus::MainMenus).
        void DrawMainMenuItem(const EditorMenus::Entry& entry);
        void DrawRecentProjects(const EditorMenus::Entry& entry);
        void DrawProjectBrowser();
        // Starts an editor for `project` and closes this one.
        std::function<std::optional<std::string>(const std::filesystem::path&)> m_LaunchProject;
        void SwitchProject(const std::filesystem::path& project, bool restart = false);
        ProjectBrowserWindow  m_ProjectBrowser;
        std::vector<std::pair<RecentProjectEntry, bool>> m_RecentMenu;
        std::string                                      m_RecentError;
        int                                              m_RecentFrame = -2;
        std::shared_ptr<Launcher::WindowPlacementFlow> m_Placements;
        // Project thumbnail: after a scene save the viewport image is read back without
        // waiting, then written on a worker thread.
        ProjectConfig                            m_ProjectConfig;
        bool                                     m_ThumbnailPending = false;
        std::future<std::optional<AssetError>>   m_ThumbnailWrite;
        void                                     PollProjectThumbnail();
        struct PreparedAssets;
        Ref<PreparedAssets> m_StartupProducts;
        void StartProjectImports();
        std::variant<std::monostate, AssetError> RefreshProductAssets(Ref<const AssetRegistry> snapshot = {},
                                                                      Ref<PreparedAssets> prepared = {});
        std::vector<EditorAssetChoice>           CollectAssetChoices(const AssetRegistry& registry) const;
        // The name the Stats panel shows for a published AudioEvent; empty for any other ID.
        std::string AudioEventName(AssetID event) const;
        // Content Browser: a new AudioEvent playing the selected audio files, opened in its editor.
        // The AudioClip of each audio file, in this order; those never imported are imported now.
        std::vector<AssetID> AudioClipsOf(const std::vector<std::filesystem::path>& files);
        void CreateAudioEventFromClips(const std::vector<std::filesystem::path>& files);
        // Content Browser: a new .audioattenuation (the built-in Inverse model) in `directory`, opened in its editor.
        RetargetEditor m_Retarget;
        std::optional<RetargetProfileData> m_SavedRetarget;
        bool IsRetargetDirty() const;
        bool SaveRetarget();
        void OpenRetarget(const std::filesystem::path&);
        // Every open document and the open scene follow a file or folder renamed or moved in the Content Browser.
        void FileMoved(const std::filesystem::path& from, const std::filesystem::path& to);
        void DrawRetarget();
        AssetID CreateVolumeProfile(const std::filesystem::path& directory, bool inlineEdit = false);
        void OpenVolumeProfile(const std::filesystem::path& file, bool inlineEdit = false);
        void DrawVolumeProfile(bool inlineEdit = false);
        bool IsVolumeDirty() const;
        bool SaveVolumeProfile();
        std::filesystem::path m_VolumePath;
        VolumeProfileData m_VolumeProfile, m_SavedVolume;
        bool m_VolumeRecovered = false;
        std::string m_VolumeStatus;
        // Fills the Add menu of the Content Browser.
        void AddNewAssets();
        // Content Browser: a new .musicset (empty, or one segment with the selected audio files as stems),
        // opened in the Music Set editor.
        void CreateMusicSet(const std::filesystem::path&              directory,
                            const std::vector<std::filesystem::path>& clips = {});
        // Adds a dropped model, sound or VFX system to the scene, importing it first if needed.
        // `parent` (may be null) receives the placed model entity; `position`
        // (world space) is where it goes, the parent's origin otherwise.
        void PlaceAsset(const std::filesystem::path& file, Entity parent = {}, std::optional<glm::vec3> position = {});
        // An audio file dropped on the scene: an entity with an Audio Source playing it, placed once
        // the file is imported (importing it first when needed).
        void PlaceAudio(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position);
        // Places the dropped audio files that are imported and starts the import of one still waiting;
        // after each finished build.
        void PlacePendingAudio();
        struct PendingAudio
        {
            std::filesystem::path    File;
            UUID                     Parent = 0;
            std::optional<glm::vec3> Position;
            bool                     Started = false; // Its import was started: no clip after it means it failed.
        };
        std::vector<PendingAudio> m_PendingAudio;
        // The source of a model file in the project, if it is one.
        std::optional<SourceAssetID>             FindModelSource(const std::filesystem::path& file, bool prefab = false);
        void                                     PlacePendingModel();
        // A file dropped with the rest of its selection: what can stand in the scene is placed, the rest imported.
        AssetID SingleSprite(AssetID texture) const;
        void DropSprite(AssetID id, Entity parent, std::optional<glm::vec3> position);
        void                                     DropAssets(const std::filesystem::path& file,
                                                            Entity                       parent   = {},
                                                            std::optional<glm::vec3>     position = {});
        void                                     PlaceNextDrop();
        // Writes a model's embedded materials to editable .material files next to it
        // (in a Materials folder), makes the model use them and rebuilds it.
        void                                     ExtractMaterials(const std::filesystem::path& file);
        // Writes `<Name>_Instance.material` next to `file` with it as the parent, builds it and opens it.
        void                                     CreateMaterialInstance(const std::filesystem::path& file);
        // Writes `<directory>/<stem>_Instance.material` (numbered when taken) with `parent`, and
        // starts its build; the written file, or empty on failure.
        std::filesystem::path
        WriteMaterialInstance(AssetID parent, const std::filesystem::path& directory, const std::string& stem);
        // A slot row's Create Material Instance: the instance goes beside `source` (the parent's
        // .material, or the model holding it) and replaces the material on `parts` once imported.
        void CreateSlotInstance(AssetID parent, const std::filesystem::path& source, const SlotParts& parts);
        void AssignPendingSlotInstances();
        // ---- Secondary motion (EditorLayerSecondaryMotion.cpp) ----
        // Cloth card actions, the painting session's save hook and the preset folders.
        void BindSecondaryMotion();
        // Writes a .cloth for `section` of the entity's mesh (beside the mesh's source, or in the
        // Content Browser's folder), imports it and assigns it once published.
        void CreateClothAsset(Entity entity, uint32_t section, bool browserFolder);
        void AssignPendingCloth();
        // Paints the entity's cloth asset in the viewport (its .cloth source file).
        void BeginClothPaint(Entity entity);
        // Leaves painting; unsaved strokes are saved first (switching scenes, Play).
        bool FinishClothPaint();
        // A .cloth file opened in the Content Browser: paint it on the selected entity when that
        // uses it, else show what it is bound to.
        void OpenClothFile(const std::filesystem::path& file);
        void DrawClothInfo();
        // The source file of an asset, or empty.
        std::filesystem::path SourceFileOf(AssetID asset);
        AssetID               FindPublished(const std::filesystem::path& file, AssetType type);
        struct PendingCloth
        {
            std::filesystem::path File;
            UUID                  Entity  = 0;
            uint32_t              Section = 0;
            AssetID               Mesh, PreviousAsset;
            uint32_t              PreviousSection = 0;
        };
        std::vector<PendingCloth>            m_PendingCloth;
        // ---- Video (EditorLayerAssets.cpp) ----
        // "Create target" of a Video Player: a Video render texture sized to its clip (beside the clip's source,
        // or in the Content Browser's folder), imported and assigned once published.
        void                                 CreateVideoTarget(Entity player, bool browserFolder);
        void                                 AssignPendingVideoTargets();
        VideoEditing::PendingTargets         m_PendingVideoTargets;
        VideoPreviewSession                  m_VideoPreview;
        std::optional<std::filesystem::path> m_ClothInfo;
        std::optional<ClothData>             m_ClothInfoData;
        std::string                          m_ClothInfoError;
        // ---- Ragdolls (EditorLayerRagdoll.cpp) ----
        // The Ragdoll card's and Content Browser's actions, and the ragdoll editor's preview and save.
        void BindRagdolls();
        // A .ragdoll from the Content Browser or the card: the editor with the model it was made for.
        void OpenRagdollFile(const std::filesystem::path& file, Entity character = {});
        void OpenRagdollAsset(AssetID ragdoll);
        // The generation dialog for a skinned entity (assigned to it once imported) or a model file.
        void CreateRagdollFor(Entity character);
        void CreateRagdollForModel(const std::filesystem::path& model);
        // A skeleton product (the Content Browser's product list): the model and mesh of its import.
        void CreateRagdollForSkeleton(AssetID skeleton);
        void BeginRagdollFromImport(const std::filesystem::path& file, SourceAssetID import, AssetID skeleton);
        void AssignPendingRagdolls();
        // A ragdoll document's preview scene rendered through its camera, with its own renderer.
        uintptr_t RenderRagdollPreview(RagdollPreviewRenderer& renderer, const Ref<Scene>& scene, const EditorCamera& camera,
                                       glm::uvec2 size, const std::vector<GizmoDraw>& gizmo);
        // Ragdolls created for a character, given to it once published (in its scene, in edit mode).
        RagdollEditing::PendingAssignments m_PendingRagdolls;
        // The VFX editors' documents (m_VfxModules, m_VfxSystems) opened after this frame's drawing, and the New
        // dialogs.
        std::vector<std::filesystem::path> m_PendingVfxModules;
        VfxModuleCreateDialog              m_VfxModuleCreate;
        void                               OpenVfxModule(const std::filesystem::path& file);
        std::vector<std::filesystem::path> m_PendingVfxSystems;
        VfxSystemCreateDialog              m_VfxSystemCreate;
        void                               OpenVfxSystem(const std::filesystem::path& file);
        // What each VFX document gets as it opens (services, resolvers, its preview's renderer).
        void                               BindVfxEditors();
        void                               DrawVfxDialogs();
        // Project products of `type` with their source files.
        std::vector<std::pair<AssetID, std::filesystem::path>> ProjectVfxAssets(AssetType type);
        Vfx::EmitterResolver ProjectEmitterResolver();
        // Meshes and skeletons for a compile on its own thread. With `import`, files that were never imported are:
        // the systems compile again when that is done.
        std::pair<Vfx::MeshResolver, Vfx::SkeletonResolver> ProjectMeshResolvers(bool import);
        void RefreshVfxEditors(const ProductChangeSet* changes = nullptr); // After a change of the project's assets.
        struct WantedAssets
        {
            std::mutex        Mutex;
            std::set<AssetID> IDs;
        };
        std::shared_ptr<WantedAssets> m_VfxWanted = std::make_shared<WantedAssets>();
        void ImportVfxAssets();
        std::map<AssetID, std::filesystem::file_time_type> m_VfxAsked; // Once per version of the mesh's file.
        // The scene viewport's handles for particle entities, and the read-only copies of the
        // systems they show while no system editor has them open (reloaded when the file changes).
        VfxGizmos::SceneHandles m_VfxSceneHandles;
        struct VfxSceneDocument
        {
            VfxSystemEditing::SystemDocument Document;
            VfxSystemEditing::ModuleLibrary  Library;
            VfxSystemEditing::Context        Context;
            std::filesystem::file_time_type  Written {};
        };
        std::map<std::filesystem::path, std::unique_ptr<VfxSceneDocument>> m_VfxSceneDocuments;
        void BindVfxSceneHandles();
        VfxGizmos::SceneHandles::Source VfxSceneSource(AssetID system, bool forEditing);
        // The asset of `type` a source file makes, or invalid; a file that was never imported is imported now.
        AssetID                                  FindAsset(const std::filesystem::path& file, AssetType type);
        // Content-browser thumbnail of a .material file: rendered a few per frame,
        // re-rendered when the material is rebuilt. Null until ready.
        Ref<Texture2D> MaterialThumbnail(const std::filesystem::path& file, uint32_t size);
        void UpdateMaterialThumbnails();
        // Files that appear in the asset folder or leave it, from outside too: listed, registered as sources, and scripts
        // among them built.
        void             WatchAssetFolder();
        AssetFolderWatch m_AssetFolder;
        bool             m_RegisterSources = false; // Waiting for a running import.
        std::future<Vfx::CompileResult> CompileVfxThumbnail(AssetID id, AssetType type);
        Scope<MaterialThumbnailCache> m_MaterialThumbnails;
        Scope<VfxThumbnailRenderer>   m_VfxThumbnails;
        Scope<MaterialPreviewRenderer>                          m_MaterialPreview, m_ThumbnailRenderer;
        AssetID                                  FindPublishedModel(SourceAssetID source) const;
        std::optional<SourceAssetID>             m_PendingPlacement;
        struct Drop
        {
            std::filesystem::path    File;
            UUID                     Parent;
            std::optional<glm::vec3> Position;
        };
        std::deque<Drop> m_Drops; // Dropped while something was imported or placed.
        struct OutsideFiles
        {
            std::vector<std::filesystem::path> Files;
            std::filesystem::path              Directory;
            bool                               Scene  = false;
            UUID                               Parent = 0;
            std::optional<glm::vec3>           Position;
            std::optional<glm::vec3>           SpriteOrigin;
            Browser::DropChoice                Choice = Browser::DropChoice::Ask;
            std::vector<std::filesystem::path> Conflicts;
        };
        std::deque<OutsideFiles> m_OutsideFiles;
        std::deque<OutsideFiles> m_FilePlacements;
        void                     DrawFileConflicts();
        void                     ProcessFileDrops();
        void                     PlaceImported(const OutsideFiles& batch);
        void                     CancelFileDrops();
        // Instances created from slot rows, assigned to their slots when their build is published.
        struct SlotTarget
        {
            UUID     Part;
            uint32_t Slot;
            AssetID  Mesh {}, PreviousMaterial {};
            bool     Editable = false;
        };
        struct PendingSlotInstance
        {
            std::filesystem::path   File;
            std::vector<SlotTarget> Targets;
        };
        static std::optional<SlotTarget> ReadSlot(Entity part, uint32_t slot);
        std::vector<PendingSlotInstance> m_PendingSlotInstances;
        UUID                                     m_PendingPlacementParent = 0;
        std::optional<glm::vec3>                 m_PendingPlacementPosition;
        // Sources imported without being asked, one build after another: assets the open
        // scene references that were never imported (e.g. the materials of a scene copied
        // into the project) and every shader program, so it can be picked in materials.
        // Each source revision is queued once, so a failing import waits for a file change.
        void                                     QueueMissingSceneAssets();
        void                                     StartNextAutoImport();
        SceneAssetImportQueue                   m_SceneAssetImports;
        std::variant<std::monostate, AssetError> ActivateScene(Ref<Scene> scene, std::filesystem::path path);
        std::variant<std::monostate, AssetError> NewScene();
        std::variant<std::monostate, AssetError> OpenScene(const std::filesystem::path& path, bool allowAsync = true);
        std::variant<std::monostate, AssetError> FinishOpenScene(Ref<Scene> scene, std::filesystem::path path);
        void                                     CancelSceneOpen();
        void                                     PumpSceneOpen();
        std::variant<std::monostate, AssetError> SaveScene(const std::filesystem::path& path);
        // Logs an error and shows it in the main toolbar.
        void Record(const std::variant<std::monostate, AssetError>& result);
        void SaveCurrentScene();
        // Runs `action` (described by `what`, e.g. "opening another scene") at once, or after
        // asking to save the scene's unsaved changes.
        void ConfirmDiscard(std::string what, std::function<void()> action, bool allDocuments = false);
        struct SavePrompt
        {
            std::string           Name;
            std::function<bool()> Save;
            std::function<bool()> Discard;
            bool                  RequireSave = false;
        };
        struct DirtyDocument : SavePrompt
        {
            DirtyDocument(std::function<void(AutosaveBatch&)> capture,
                          std::string                         name,
                          std::function<bool()>               save,
                          std::function<bool()>               discard = {}) :
                SavePrompt {std::move(name), std::move(save), std::move(discard)}, Capture(std::move(capture))
            {}
            std::function<void(AutosaveBatch&)> Capture;
        };
        std::vector<DirtyDocument> DirtyDocuments(const std::string& panel = {}, bool closingPanel = false);
        void ConfirmListed(std::vector<DirtyDocument> documents, std::string what, std::function<void()> action);
        void ConfirmDocuments(std::string what, std::function<void()> action, const std::string& panel,
                              bool closingPanel = false);
        bool LoadRetarget(const std::filesystem::path& path);
        bool LoadVolumeProfile(const std::filesystem::path& file);
        void ResolveUnsaved(UnsavedChanges::Choice choice);
        template<typename Panel>
        void OpenPanelDocument(Panel& panel, const std::string& id, const std::filesystem::path& file);
        SavePrompt m_PromptDocument;
        bool m_SaveLevelAfterDocuments = false;
        void DrawUnsavedPrompt();
        UnsavedChanges m_Unsaved;
        bool           m_UnsavedPromptRequested = false;
        void DrawSceneFileDialogs();

        // ---- UI (EditorLayerUI.cpp) ----
        void RegisterPanels();
        void DrawMenuBar();
        // The menus (File, Edit, Tools, Window), in the menu bar or the titlebar.
        void DrawMenus();
        // Windows: the editor draws its own titlebar in the top band (Titlebar).
        Titlebar m_Titlebar;
        // Right edge the toolbar's status may reach (before the window buttons).
        float m_BandRight = 0.0f;
        void DrawToolbar();
        void DrawStats();
        void HandleShortcuts();
        void PrepareViewportInput();
        void FinishViewportInput(ImGuiLayer& overlay);
        void UpdateGameInput();
        void ReleaseGameInput();
        bool  GameKeyPressed(KeyCode key);
        // Records a history step once an interaction that may have edited the scene ends.
        void TrackSceneEdits();
        void CommitSceneEdits();
        void PumpTools();
        void OnMinimized() override;
        void PollImports();
        double m_PumpMs = 0;
        EditorLink::Clock::time_point m_LastToolPump {};
        double m_ImportMs = 0, m_ReloadMs = 0;
        int m_SecondsLeft = 0;
        uint64_t m_ShownQuestion = 0;
        std::string m_Worker;
        double m_WorkTime = 0;
        uint64_t m_CaptureRequest = 0;
        std::shared_ptr<const std::string> m_CaptureError;
        std::filesystem::path m_CaptureFile;
        ImRect m_CaptureRegion;
        std::string CapturePanel(std::string name) const;
        std::filesystem::path FinishToolCapture();
        std::function<std::filesystem::path(const std::string&)> m_ToolCapture;
        void DrawActivity();
        std::unique_ptr<EditorLink> m_Tools;
        AssetDocuments                                           m_AssetTools;
        void                                                     DrawSourceHistory(const std::filesystem::path&);
        void                                                     ShowSourceDraft(const std::filesystem::path&);
        AssetDocument* SourcePanel(const std::filesystem::path&, bool editing, const std::string& refresh = {});
        struct Activity
        {
            std::string Time, Client, Label, Error;
            uint64_t Entity = 0, Stamp = 0;
            bool Read = false, Expanded = false;
        };
        std::deque<Activity> m_Activity;
        std::filesystem::file_time_type m_SceneDiskTime {};
        bool                            m_RecoveredScene = false;
        bool m_LinkFailed = false, m_ErrorsOnly = false;
        uint64_t m_Question = 0;
        std::string m_QuestionText;
        int m_Answer = 0;
        // `routed`: the VFX asset edited in the viewport takes part (UndoRouting); the History
        // menu lists the scene's own steps and passes false.
        void UndoScene(int steps = 1, bool routed = true);
        // Play mode: the scene runs from a snapshot that Stop restores.
        void StartPlay();
        void BeginPlay();
        // Simulate: physics without scripts, restored on stop like play.
        void StartSimulate();
        void BeginSimulate();
        // Play and Simulate wait for the imports of the assets the scene uses. True while they wait; asking again gives up.
        bool WaitForSceneImports(bool simulate);
        void PumpWaitingPlay();
        void CancelWaitingPlay();
        struct WaitingPlay
        {
            std::weak_ptr<Scene> Owner;
            bool                 Simulate = false;
            size_t               Total    = 0, Pending = 0;
            EditorProgressID     Progress = 0;
        };
        std::optional<WaitingPlay> m_WaitingPlay;
        void StopPlay();
        void ResumePendingEdits();
        void TogglePause();
        // Returns the right edge of the controls (Play, Simulate and the Play options menu).
        float DrawPlayControls(ImVec2 position);
        // Opens Editor Preferences at `page`.
        void OpenEditorPreferences(EditorPreferencesPanel::Page page);
        // Play in a New Editor Window: renders the game at `size` through its own viewport client.
        ImTextureID RenderPlayWindow(glm::uvec2 size);
        UIDesignerPanel::SceneImage RenderUIDesignerScene(const Ref<Scene>& scene, glm::uvec2 size);
        // Draws the Play window while it is open; closing it stops Play.
        void DrawPlayWindow();
        void ClosePlayWindow();
        void RedoScene(int steps = 1, bool routed = true);
        // The selected particle entity's system document while "Edit asset in viewport" is on and
        // its system editor is open; null otherwise.
        VfxSystemEditing::SystemDocument* ViewportVfxDocument();
        void                              OpenSprite(const std::filesystem::path& file);
        void OpenImporter(const std::filesystem::path& file);
        void OpenMaterial(const std::filesystem::path& file);
        // A UI asset in the UI Designer (a major tab or its window; focused when it is open); false when it cannot be
        // read (the reason goes to the console).
        bool OpenUIAsset(const std::filesystem::path& file);
        // The asset editors (Material Editor, UI Designer): their windows, drawers, preferences and major tabs.
        std::vector<AssetEditorWindow*> AssetEditors();
        void                            BindAssetEditor(AssetEditorWindow& editor, const PanelSpec& browser, const PanelSpec& console);
        void  OpenPhysicsMaterial(const std::filesystem::path& file);

        // Project C# scripts: <project root>/Scripts/GameScripts.csproj, built with the SDK.
        std::filesystem::path ScriptProjectPath() const;
        std::filesystem::path ScriptAssemblyPath() const;
        void                  CreateScriptProject();
        // At start: creates the script project when the project has C# files without one, then loads it.
        void                  OpenProjectScripts();
        void                  BuildScripts();
        void                  PollScriptBuild();
        void                  LoadProjectScripts(bool explicitBuild = false);
        void                  DrawScriptsMenuItem(const EditorMenus::Entry& entry);

        enum class SceneDialog
        {
            None,
            Open,
            Save
        };
        SceneDialog            m_SceneDialog = SceneDialog::None;
        bool BakeProbes(UUID only, bool start, bool volume = false);
        void PumpProbeBake();
        struct ProbeBakeJob
        {
            std::weak_ptr<Scene> Owner;
            std::filesystem::path Folder, Pending;
            std::deque<UUID> Queue, Volumes;
            std::shared_ptr<struct IrradianceBake> Bake;
            bool VolumePhase = false, Cancelled = false;
            std::function<void()> Rollback;
            uint64_t Signature = 0, Total = 0;
            EditorProgressID Progress = 0;
        } m_ProbeBake;
        std::filesystem::path  m_ScenePath;
        SceneFileDialog        m_SceneFileDialog;
        // Last editor error, shown in the main toolbar until dismissed.
        std::string m_SceneFileError;

        SceneHistory     m_History;
        ScenePlaySession m_Play;
        EditorSceneUpdate m_SceneUpdate;
        bool             m_PlayErrorNotification = false;
        // The script build runs on a worker thread; loading happens on the main thread.
        EditorProgress                   m_Progress;
        ScriptBuildProgress              m_ScriptBuildProgress;
        ImportProgressReporter           m_ImportProgress;
        ProgressPopup                    m_ProgressPopup;
        ScriptSession m_Scripts;
        ScriptBuild::Result m_ToolBuild;
        uint64_t m_ToolBuildRequest = 0;
        uint64_t m_ToolStartRequest = 0;
        // The play_ operations of the editor tools; a discarded value: not finished. A client waits half a minute at most,
        // so Play that waits longer for imports is answered with that.
        nlohmann::json PlayTool(const std::string&          op,
                                const nlohmann::json&       args,
                                uint64_t                    request,
                                EditorLink::Clock::duration elapsed,
                                std::string&                label);
        bool m_ToolReloaded = false;
        ScriptTools::Index m_ScriptSources;
        bool m_AttachHint=false;
        void BindScriptActions();
        void                                                                         ScriptCreated();
        std::function<std::string(const std::filesystem::path&, const std::string&)> m_CreateScriptFile;
        AssetID m_NewActionClip; // Chosen for the action that is being created.
        void DropScript(const std::filesystem::path& path,Entity target,bool inspector=false);
        void OpenScript(const std::filesystem::path& file, int line=1, int column=1);
        void DrawProjectTests();
        std::string m_TestReport, m_TestError;
        std::function<bool(EditorLink::Json&)> m_TestStep;
        std::weak_ptr<EditorLink::Json> m_TestClient;
        bool m_RemoteTest = false;
        EditorLink::Json m_TestProgress;
        void FinishTests(std::string error);
        void TickTests();
        std::string                      m_ScriptStatus;
        bool         m_EditPending = false;

        Scope<AssetManager>             m_Assets;
        // Clip auditions outside Play mode (Content Browser, Audio Source card), through the
        // application's audio engine; unbound before the asset manager goes.
        AudioClipPreview m_AudioPreview;

        SceneOpenQueue        m_SceneOpen;
        Ref<Scene>            m_OpeningScene;
        std::filesystem::path m_OpeningScenePath;
        std::deque<std::pair<AssetID, AssetType>> m_OpeningMaterials;
        uint64_t              m_SceneOpenVersion = 0;
        size_t                m_SceneOpenTotal = 0, m_SceneOpenPending = 0;
        Ref<Scene>            m_ActiveScene;
        Scope<ViewportClient> m_Viewport;
        // The scenes' editor cameras and the viewport options, under Cache/Editor/ViewState.yaml.
        Scope<EditorViewStateStore> m_ViewState;
        struct PendingView
        {
            EditorViewCamera Initial;
            EditorCamera::State Direction;
            std::chrono::steady_clock::time_point Deadline;
            uint64_t Version;
        };
        std::optional<PendingView> m_PendingView;
        // Only the visible scene occupies the editor's active fields. Inactive tabs park
        // their state here, including asynchronous assignments keyed by entity ID.
        struct SceneTabState
        {
            decltype(m_ActiveScene) ActiveScene {};
            decltype(m_History) History {};
            decltype(m_PendingView) PendingView {};
            decltype(m_PendingAudio) PendingAudio {};
            decltype(m_PendingCloth) PendingCloth {};
            decltype(m_PendingPlacement) PendingPlacement {};
            decltype(m_PendingPlacementParent) PendingPlacementParent {};
            decltype(m_PendingPlacementPosition) PendingPlacementPosition {};
            decltype(m_PendingSlotInstances) PendingSlotInstances {};
            decltype(m_PendingVideoTargets) PendingVideoTargets {};
            decltype(m_Drops) Drops {};
            decltype(m_OutsideFiles) OutsideFiles {};
            decltype(m_FilePlacements) FilePlacements {};
            UUID Root = 0;
            UUID VideoPlayer = 0;
            double VideoTime = 0;
            bool VideoPlaying = false;
            bool PreviewLight = true;
            EditorViewCamera Camera;
            std::vector<UUID> Selection;
            EditorVisibilityStore Visibility;
        };
        SceneTabState m_Level;
        std::shared_ptr<SceneTabState> m_EditingPrefab;
        void SwapSceneState(SceneTabState& state);
        bool SwitchSceneTab(std::shared_ptr<SceneTabState> next);
        void BindScenePanels();
        SceneHistory& LevelHistory() { return m_EditingPrefab ? m_Level.History : m_History; }
        const Ref<Scene>& LevelScene() const { return m_EditingPrefab ? m_Level.ActiveScene : m_ActiveScene; }
        struct PrefabDocument final : AssetEditorDocument
        {
            explicit PrefabDocument(EditorLayer& owner) : Owner(owner) {}
            EditorLayer& Owner;
            std::filesystem::path File;
            std::shared_ptr<SceneTabState> State;
            std::string Disk;
            std::weak_ptr<Scene> Context;
            UUID Instance = 0;
            bool ShowScene = false;
            void SubmitContext();
            void DrawToolbarExtras() override;
            const std::filesystem::path& GetFile() const override { return File; }
            void SetFile(const std::filesystem::path& file) override { File = file; }
            bool Active() const { return State == Owner.m_EditingPrefab; }
            SceneHistory& History() const { return Active() ? Owner.m_History : State->History; }
            Ref<Scene> World() const { return Active() ? Owner.m_ActiveScene : State->ActiveScene; }
            bool IsDirty() const override { return History().IsModified(); }
            bool CanUndo() const override { return History().CanUndo(); }
            bool CanRedo() const override { return History().CanRedo(); }
            void Undo() override { History().Undo(*World()); }
            void Redo() override { History().Redo(*World()); }
            void DrawPanel(const std::string&) override {}
            bool Load(const std::string* recovered = nullptr);
            bool Save() override;
            void Revert() override { Load(); }
            AutosaveSource CaptureAutosave() override;
        };
        AssetEditorWindow m_SpriteEditor {SpriteEditorConfig()};
        AssetEditorWindow m_Prefabs {{"Prefab", "Prefab", ICON_FA_CUBES, {}}};
        PrefabDocument* CurrentPrefab() const;
        void SyncSceneTab();
        void ApplyPreviewLight();
        bool AcceptPrefab(const std::filesystem::path& file);
        bool m_ResumeLevel = false;
        bool ShowLevel();
        bool PlayingHere() const { return !m_EditingPrefab && m_Play.IsActive(); }
        void UpdateFirstView();
        bool CanAlign(bool moveEntity);
        void AlignSelection(bool moveEntity);
        // Per-user editor preferences (next to the recent projects list) and their window.
        EditorPreferencesStore m_Preferences;
        EditorPreferencesPanel m_PreferencesPanel;
        // Play in a New Editor Window and the client rendering it (while it is open).
        PlayWindow            m_PlayWindow;
        Scope<ViewportClient> m_GameClient;
        // The open scene from its main camera behind the UI Designer's canvas.
        Scope<ViewportClient> m_UIDesignerScene;

        Entity m_CameraEntity;
        Entity m_SecondCameraEntity;

        EditorWindows       m_Windows;
        PanelManager        m_Panels;
        HierarchyPanel      m_HierarchyPanel;
        PropertiesPanel     m_PropertiesPanel {m_HierarchyPanel};
        SceneSettingsPanel  m_SceneSettingsPanel {m_PropertiesPanel};
        ViewportPanel       m_ViewportPanel {m_HierarchyPanel};
        ContentBrowserPanel m_ContentBrowserPanel;
        ProductImportPanel  m_ProductImportPanel;
        // A tab per open material: in its own OS window, or a major tab of the main window (m_MajorTabs).
        MaterialEditorWindow m_MaterialEditor;
        // A tab per open UI asset (.kui), in the same two hosts.
        UIDesignerWindow     m_UIDesigner;
        // A tab per open .vfxmodule, and per open .vfxsystem or .vfxemitter, in the same two hosts.
        VfxModuleEditorWindow m_VfxModules;
        VfxSystemEditorWindow m_VfxSystems;
        // A tab per open .ragdoll, and per new ragdoll being generated, in the same two hosts.
        RagdollEditorWindow   m_Ragdolls;
        // A tab per open .audioevent, and per new event not written yet, in the same two hosts.
        AudioEventEditorWindow m_AudioEvents;
        // The title band's major tabs: Scene and the asset documents open in the main window.
        MajorTabs            m_MajorTabs;
        FrameGraphPanel     m_FrameGraphPanel;
        AnimationControllerEditorWindow m_Controllers;
        TimelinePanel       m_TimelinePanel {m_HierarchyPanel};
        PluginsPanel         m_PluginsPanel;
        ProjectSettingsPanel m_ProjectSettingsPanel;
#ifdef _WIN32
        ExportGamePanel m_Export;
        std::filesystem::path m_DeferredScriptProject;
        void DrawExportGame();
        std::string ExportBlock();
        void RequestExport();
        void PumpExport();
        void ResolveExportClose(bool accept);
        std::function<void()> m_AfterExport;
        std::string m_ExportCloseReason;
        void LocateExportIssue(const std::string& message);
#endif
        PhysicsMaterialPanel m_PhysicsMaterialPanel;
        AudioMixerPanel                  m_AudioMixerPanel;
        AudioProfilerPanel                       m_AudioProfilerPanel;
        ProfilerPanel                            m_ProfilerPanel;
        AudioAttenuationEditorPanel              m_AudioAttenuationPanel;
        MusicSetEditorPanel                      m_MusicSetPanel;
        ActionMarkersPanel                       m_ActionMarkersPanel;
        std::unordered_map<AssetID, std::string> m_AudioEventNames; // Published AudioEvents by ID.
        RenderTexturePanel   m_RenderTexturePanel;
        MaterialParameterCollectionPanel m_MaterialParameterCollectionPanel;
        // Keys and text typed while playing with the viewport focused, for the game's UI.
        UIInputState m_UIInput;
        ViewportInput m_GameInput;
        ViewportInput::Action m_GameCommand = ViewportInput::Action::Game;
        bool m_FocusGame = false;
        double m_InputSince = 0;
        ImGuiConfigFlags m_GameFlags = 0;
        // Editor view frame times (ms) for the Stats panel's graph, oldest first.
        std::array<float, 240> m_FrameTimes {};
        size_t                 m_FrameTimeCursor = 0;
        ConsolePanel        m_Console;
    };

} // namespace Kans
