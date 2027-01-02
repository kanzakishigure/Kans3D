#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <set>
#include "KansEditorCore/Assets/AssetChoiceImport.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"

namespace Kans
{
    class Scene;
    // Owner-thread policy shared by EditorLayer and headless project/scene clients.
    class SceneAssetImportQueue
    {
    public:
        struct Revision
        {
            uint64_t                        Size;
            std::filesystem::file_time_type Time;
            bool                            Exists;
        };
        struct StartupIndex
        {
            std::map<SourceAssetID, SourceAssetMetadata> Sources;
            std::map<SourceAssetID, Revision>            Revisions;
            std::set<SourceAssetID>                      Published;
            std::vector<SourceAssetID>                   Unpublished;
            KANS_EDITOR_API                              StartupIndex(const AssetRegistry&                    registry,
                                                                      const std::vector<SourceAssetMetadata>& sources);
        };
        void PrepareRematch(Scope<StartupIndex> index) { m_StartupIndex = std::move(index); }

        SceneAssetImportQueue() = default;
        KANS_EDITOR_API ~SceneAssetImportQueue();
        SceneAssetImportQueue(const SceneAssetImportQueue&)            = delete;
        SceneAssetImportQueue& operator=(const SceneAssetImportQueue&) = delete;

        // Reads every scene file of the project on a worker. What they use is imported after the assets of the
        // captured scene, so that a later scene switch finds it.
        KANS_EDITOR_API void CollectProject(const EditorAssetImportService& service);
        KANS_EDITOR_API      std::variant<std::monostate, AssetError>
        StartStartupSweep(EditorAssetImportService& service, AssetBuildOptions options, bool pictures);
        // Assets a running game waits for, imported before everything else. Call every frame with those still missing.
        struct Requirement
        {
            float       Item = 0; // How much of the current import is done.
            std::string Error;    // Why one of them cannot come, with its file.
        };
        KANS_EDITOR_API Requirement Require(EditorAssetImportService& service, const std::vector<AssetID>& missing);
        // Files the user asked to import, in this order and before the assets of scenes, also those that are
        // published already. Works while an import runs: they follow it. Cancelling one drops the rest.
        KANS_EDITOR_API void Background(const std::vector<std::filesystem::path>& files);
        KANS_EDITOR_API void UpdateBackground(const AssetFolderWatch::Change& change);
        void ClearBackground() { m_Background.clear(); }
        KANS_EDITOR_API void Request(const std::vector<std::filesystem::path>& files);
        // Whether a requested file still waits for its import.
        KANS_EDITOR_API bool Requested(const std::filesystem::path& file) const;
        // How far the import of a file is; `file` as CanonicalFile gives it.
        KANS_EDITOR_API AssetChoiceImport::State StateOf(const EditorAssetImportService& service,
                                                         const std::filesystem::path&    file) const;
        // Asked before a requested source is built; true when it was handled otherwise.
        std::function<bool(const SourceAssetMetadata&)> Intercept;
        KANS_EDITOR_API std::variant<std::monostate, AssetError> Collect(EditorAssetImportService& service,
                                                                         const Scene&              scene);
        // Matches the sources against the references the last Collect captured, without
        // reading the scene again: for a sweep's completion, which adds sources, not references.
        KANS_EDITOR_API std::variant<std::monostate, AssetError> Rematch(EditorAssetImportService& service);
        KANS_EDITOR_API std::variant<std::monostate, AssetError> StartNext(EditorAssetImportService& service);
        // The sources that are still to be imported, the one being built included.
        KANS_EDITOR_API std::set<SourceAssetID> Expected(const EditorAssetImportService& service);
        // How many of them the scene of the last Collect uses.
        KANS_EDITOR_API size_t PendingOfScene(const EditorAssetImportService& service);
        size_t PendingCount() const { return m_Requests.size() + m_AutoImports.size() + m_Background.size(); }
        bool   Empty() const { return m_Requests.empty() && m_AutoImports.empty() && m_Background.empty(); }

    private:
        std::variant<std::monostate, AssetError> CollectSources(EditorAssetImportService& service);
        // Capture scene references at the scene-change event, even while a build
        // owns Project. Only source matching is deferred until the worker finishes.
        std::set<SourceAssetID> m_Referenced, m_Included;
        struct ProjectRead
        {
            std::atomic<bool>                    Cancel {false};
            std::future<std::set<SourceAssetID>> Sources;
        };
        std::unique_ptr<ProjectRead> m_ProjectRead;
        std::set<SourceAssetID>      m_ProjectReferenced;
        // Started by this queue: the outcome is read when the service is idle again.
        void                                 RecordOutcome(const EditorAssetImportSnapshot& snapshot);
        SourceAssetID                        m_Started;
        uint64_t                             m_StartedSession = 0;
        std::map<SourceAssetID, std::string> m_Failures;
        Scope<StartupIndex> m_StartupIndex;
        // As the last idle match saw them.
        std::map<SourceAssetID, SourceAssetMetadata> m_Sources;
        std::set<SourceAssetID>                      m_Published;
        bool                    m_CollectPending = false;
        std::map<AssetID, std::string> m_LightTextures;
        std::set<AssetID>              m_ReportedTextures;
        std::map<SourceAssetID, Revision> m_Revisions;
        std::variant<std::monostate, AssetError> StartRequest(EditorAssetImportService& service);
        void                                     Started(const EditorAssetImportService& service, SourceAssetID source);
        AssetFolderWatch::Files                  m_Background;
        std::deque<std::filesystem::path> m_Requests;
        // The sources of the requests Expected saw last.
        std::deque<std::filesystem::path> m_MatchedRequests;
        std::set<SourceAssetID>           m_RequestSources;
        std::filesystem::path             m_StartedRequest; // Empty for the import of a scene's asset.
        std::map<std::filesystem::path, std::string> m_RequestErrors;
        std::deque<SourceAssetID>         m_AutoImports;
        std::set<SourceAssetID>           m_AutoImported;
    };
} // namespace Kans
