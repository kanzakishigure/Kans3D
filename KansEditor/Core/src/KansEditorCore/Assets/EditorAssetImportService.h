#pragma once
#include <atomic>
#include <condition_variable>
#include <future>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <nlohmann/json_fwd.hpp>
#include "Kans3D/Project/Project.h"
#include "KansEditorCore/Assets/AssetFolderWatch.h"

namespace Kans
{
    // Build target the editor imports into and loads from.
    inline constexpr const char* EditorAssetTarget = "vulkan12";

    enum class EditorAssetImportState
    {
        Idle,
        Building,
        Succeeded,
        Failed,
        Cancelled
    };

    struct EditorAssetImportSnapshot
    {
        EditorAssetImportState               State = EditorAssetImportState::Idle;
        uint64_t                             Session = 0;
        SourceAssetID                        Source;
        SourceAssetID         CurrentSource; // Includes batch/dependency builds; Source remains the requested root.
        std::string           SourcePath;
        uint64_t              Completed = 0, Total = 0;
        std::optional<double> ItemFraction;
        std::string                          Target;
        bool                                 CancelRequested = false;
        std::optional<PublicationPhase>      Phase;
        std::shared_ptr<const AssetBuildGraphResult> Result;
        std::optional<AssetError>            Error;
        std::optional<AssetError>            SessionError; // First nonfatal per-source failure in a sweep.
    };

    // Runs one asset build at a time on a worker thread for the editor. All
    // methods must be called from the thread that created the service; project
    // operations other than polling are rejected while a build runs.
    class EditorAssetImportService
    {
    public:
        [[nodiscard]] static std::variant<Scope<EditorAssetImportService>, AssetError> Create(Scope<Project> project);
        ~EditorAssetImportService();
        EditorAssetImportService(const EditorAssetImportService&)            = delete;
        EditorAssetImportService& operator=(const EditorAssetImportService&) = delete;

        [[nodiscard]] std::variant<std::monostate, AssetError> Start(SourceAssetID source, AssetBuildOptions options);
        std::function<bool(SourceAssetID)> HasPictureDraft;
        std::function<void()> PicturesFinished;
        // Called on the worker after the startup build. Its output is read only after Poll completes.
        std::function<void(Project&)> PrepareStartupAssets;
        struct PictureBatch
        {
            std::vector<SourceAssetID> Sources;
            SourceImportConfiguration  Settings;
            std::filesystem::path      Folder;
        };
        [[nodiscard]] std::variant<std::monostate, AssetError> StartPictures(PictureBatch batch);
        // Check all published sources for a target in one background session.
        // Snapshot names the current source; Result.Root summarizes the session,
        // including its final Registry and per-source failure warnings.
        [[nodiscard]] std::variant<std::monostate, AssetError> StartOutdated(AssetBuildOptions options,
                                                                             bool importNewPictures = false);
        // True once when a started build finishes (successfully or not).
        [[nodiscard]] std::variant<bool, AssetError>                      Poll();
        [[nodiscard]] std::variant<std::monostate, AssetError>            Cancel();
        [[nodiscard]] std::variant<std::monostate, AssetError>            CancelAndWait();
        [[nodiscard]] std::variant<std::monostate, AssetError>            Shutdown();
        [[nodiscard]] std::variant<EditorAssetImportSnapshot, AssetError> GetSnapshot() const;

        // Keep a compact result for hidden tabs even after the next queued import starts.
        struct SourceBuild
        {
            std::optional<AssetFolderWatch::Stamp> Revision;
            std::string                            Status;
            bool                                   Failed = false;
        };
        const SourceBuild* LastBuild(const std::filesystem::path& file) const;
        // Owner thread, idle only, like GetSources.
        std::optional<ProductBuildRecord> PublishedBuild(SourceAssetID id) const
        {
            return m_Project->GetProductStore().FindBuild(id, EditorAssetTarget);
        }
        std::variant<std::vector<std::filesystem::path>, AssetError>
        ImportsForChanges(const AssetFolderWatch::Files& modified, const std::set<SourceAssetID>& expected = {}) const;

        // Owner thread, idle only. While a worker owns Project these return
        // Cancelled ("Project is busy importing") before reading project state.
        // Unavailable from Start until Poll consumes completion, including when
        // the worker has finished but has not been polled. The importer-name
        // schema overload also works while a build runs.
        [[nodiscard]] std::variant<SourceInventory, AssetError>      InspectSource(SourceAssetID source) const;
        [[nodiscard]] std::variant<ImportSettingsSchema, AssetError> GetSettingsSchema(SourceAssetID source) const;
        [[nodiscard]] std::variant<ImportSettingsSchema, AssetError>
        GetSettingsSchema(const std::string& importerName) const;
        [[nodiscard]] std::variant<std::vector<SourceAssetMetadata>, AssetError> GetSources() const;
        nlohmann::json                                                           ReferenceAssets() const;
        nlohmann::json ListAssets(const nlohmann::json& arguments) const;
        static void ReportProgress(const AssetSourceProgress& progress);
        static bool           CanImport(const ImporterRegistry& importers, const SourceAssetMetadata& source);
        static nlohmann::json Import(Project&                   project,
                                     const nlohmann::json&      request,
                                     AssetBuildOptions          options,
                                     std::vector<SourceAssetID> selected = {},
                                     AssetBuildGraphResult*     summary  = nullptr);
        std::variant<std::monostate, AssetError> StartToolImport(const nlohmann::json&           request,
                                                                 std::shared_ptr<nlohmann::json> reply);
        static std::vector<SourceAssetMetadata> SortedSources(const Project& project);
        static nlohmann::json ListAssets(Project& project, const nlohmann::json& arguments,
                                         const std::map<SourceAssetID, std::string>& failures);
        static bool                              Stale(const Project&             project,
                                                       const SourceAssetMetadata& source,
                                                       const ProductBuildRecord&  build,
                                                       const ImporterRegistry&    importers);
        // Like GetSources, but while a build runs the list from its start instead of an error.
        std::vector<SourceAssetMetadata>                                         GetKnownSources() const;
        // Importers with those of the plugins. Works while a build runs.
        std::variant<ImporterRegistry, AssetError>                               CreateImporters() const;
        [[nodiscard]] std::variant<std::monostate, AssetError>                   RefreshSources();
        [[nodiscard]] std::variant<std::monostate, AssetError>          MoveSourceAsset(SourceAssetID    source,
                                                                                        const AssetPath& destination);
        [[nodiscard]] std::variant<SourceAssetDeletionPlan, AssetError> PlanSourceAssetDeletion(SourceAssetID source);
        [[nodiscard]] std::variant<std::monostate, AssetError>          DeleteSourceAsset(SourceAssetID source);
        [[nodiscard]] std::variant<std::monostate, AssetError>
                                                               SetSourceImportConfiguration(SourceAssetID                    source,
                                                                                            const SourceImportConfiguration& configuration,
                                                                                            const std::string*               records = nullptr);
        bool CanRestorePicture(SourceAssetID source, bool redo) const;
        [[nodiscard]] std::variant<std::monostate, AssetError> RestorePicture(SourceAssetID source, bool redo);
        // Owner thread, idle only; uses EditorAssetTarget. Mutations persist without
        // starting a build: call Start(modelSource, options) afterwards.
        [[nodiscard]] std::variant<std::vector<ModelMaterialSlot>, AssetError>
        GetModelMaterialSlots(SourceAssetID source) const;
        [[nodiscard]] std::variant<std::monostate, AssetError>
        SetModelMaterialRemap(SourceAssetID source, const std::string& slot, std::optional<AssetID> material);
        [[nodiscard]] std::variant<ModelMaterialExtractionResult, AssetError>
        ExtractModelMaterials(SourceAssetID                   source,
                              const std::filesystem::path&    directory,
                              const std::vector<std::string>& slots = {});
        std::variant<std::monostate, AssetError> ExtractModelTextures(SourceAssetID source);
        std::variant<std::monostate, AssetError> UndoTextureExtraction(SourceAssetID source);
        bool CanUndoTextureExtraction(SourceAssetID source) const { return m_Extractions.count(source) != 0; }
        // The published Registry after a source deletion or refresh, consumed once.
        [[nodiscard]] std::variant<std::optional<Ref<const AssetRegistry>>, AssetError> ConsumeRuntimeRegistryChange();
        // Loader threads enqueue repairs. Poll starts them on the owner thread between imports.
        std::function<void(const ProductRecord&, const AssetError&)> RepairOnDamage() const;
        // Safe while a build runs.
        Ref<const AssetRegistry> GetRuntimeAssetRegistry() const { return m_Project->GetRuntimeAssetRegistry(); }
        [[nodiscard]] std::variant<std::vector<AssetError>, AssetError> GetProjectWarnings() const;

        bool IsExporting() const { return m_Exporting; }
        std::optional<AssetError> CheckIdle() const;
        void StartExportPlan(const std::filesystem::path& file, std::shared_ptr<nlohmann::json> reply);
        nlohmann::json                                      ExportPlanReport(const std::filesystem::path& projectFile);
        PluginHost&                                         GetPluginHost() { return m_Project->GetPluginHost(); }
        const std::map<std::string, std::filesystem::path>& GetContentMounts() const { return m_ContentMounts; }
        std::filesystem::path                               ResolveSourcePath(const AssetPath& path) const;
        AssetPath                                           LogicalSourcePath(const std::filesystem::path& file) const;
        bool                                                IsReadOnly(const std::filesystem::path& file) const;
        void SetScriptFolders(const std::vector<std::filesystem::path>& folders) { m_Config.ScriptFolders = folders; }
        const ProjectConfig&         GetConfig() const { return m_Config; }
        const std::filesystem::path& GetProductDirectory() const { return m_ProductDirectory; }

    private:
        friend class HeadlessSession;
        friend class ExportService;
        bool m_Exporting = false;
        explicit EditorAssetImportService(Scope<Project> project);
        std::optional<AssetError> CheckOwner() const;
        struct Job;
        std::variant<std::monostate, AssetError> StartJob(SourceAssetID                   source,
                                                          AssetBuildOptions               options,
                                                          std::shared_ptr<nlohmann::json> request    = {},
                                                          std::shared_ptr<nlohmann::json> reply      = {},
                                                          std::filesystem::path           exportFile = {},
                                                          std::shared_ptr<PictureBatch>   pictures   = {},
                                                          Ref<Job>                        job        = {});
        struct Extraction
        {
            std::map<std::string, std::string> Overrides;
            std::map<std::filesystem::path, std::string> Files;
        };
        std::map<SourceAssetID, Extraction> m_Extractions;
        struct Repairs
        {
            std::mutex                             Mutex;
            std::map<SourceAssetID, ProductRecord> Pending;
        };
        Ref<Repairs> m_Repairs = CreateRef<Repairs>();
        struct Job
        {
            std::atomic<bool> Cancel {false};
            bool                                                                             ImportNewPictures = false;
            std::function<void(Project&, const std::function<void(std::function<void()>)>&)> Export;
            std::function<void()> CancelExport;
            std::function<void(const AssetError*)> FinishExport;
            void Stop()
            {
                Cancel.store(true);
                if (CancelExport)
                    CancelExport();
            }
            std::mutex                      Mutex;
            AssetSourceProgress             Progress;
            std::optional<PublicationPhase> Phase;
            std::optional<AssetError>       FirstError;
            std::condition_variable         InspectionReady;
            std::packaged_task<void()> Inspect;
            std::shared_ptr<nlohmann::json> Report, Reply;
            std::shared_ptr<const PictureBatch> Pictures;
        };
        Scope<Project>                                               m_Project;
        struct PictureEdit
        {
            SourceImportConfiguration Settings;
            std::string               Records;
        };
        struct PictureHistory
        {
            std::vector<PictureEdit> Undo, Redo;
        };
        std::map<SourceAssetID, PictureHistory> m_PictureHistory;
        void                                                         RememberPictureEdit(SourceAssetMetadata&             previous,
                                                                                         const SourceImportConfiguration& configuration,
                                                                                         const std::string*               records = nullptr);
        std::map<SourceAssetID, std::string>                         m_ToolFailures;
        std::vector<SourceAssetMetadata>                             m_JobSources;
        ProjectConfig                                                m_Config;
        std::map<std::string, std::filesystem::path>                 m_ContentMounts;
        std::set<std::string>                                        m_ReadOnlyMounts;
        std::filesystem::path                                        m_ProductDirectory;
        std::thread::id                                              m_Owner;
        bool                                                         m_Closed = false;
        uint64_t                                                     m_NextSession = 1;
        Ref<const AssetRegistry>                                     m_RegistryChange;
        // Retain failed startup pictures too. An edit may repair one after the sweep finishes.
        std::set<SourceAssetID>                                      m_SweepPictures;
        Ref<Job>                                                     m_Job;
        std::future<std::variant<AssetBuildGraphResult, AssetError>> m_Future;
        EditorAssetImportSnapshot                                    m_Snapshot;
        std::map<std::string, SourceBuild>                           m_Builds;
    };
} // namespace Kans
