#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Physics/TwoD/PhysicsSettings2D.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"

#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Asset/Importer/Build/AssetBuildService.h"
#include "Kans3D/Asset/SourceAssetDatabase.h"
#include "Kans3D/Asset/Storage/AssetProvider.h"
#include "Kans3D/Audio/Spatial/AudioOcclusion.h"
#include "Kans3D/Audio/Spatial/AudioSpatializer.h"
#include "Kans3D/Physics/PhysicsSettings.h"
#include "Kans3D/Renderer/Geometry/MeshLodSettings.h"
#include "Kans3D/Renderer/Resource/TextureStreamingSettings.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>
#include "Kans3D/Plugin/PluginManifest.h"
#include "Kans3D/Plugin/PluginModule.h"

namespace Kans
{

    // 相对目录以 RootDirectory 为基准。
    class ProjectConfig
    {
    public:
        std::vector<std::filesystem::path> ScriptFolders;
        std::map<std::string, bool> Plugins;
        std::map<std::string, AssetID> UIStyles;
        AssetID                     AudioBusLayout;
        AssetID                     AudioHRTF;
        AudioSpatializer            DefaultAudioSpatializer = AudioSpatializer::Panning;
        AudioOcclusionOverrides     DefaultAudioOcclusion;
        uint32_t                    MaxOcclusionRaysPerFrame = DefaultMaxOcclusionRaysPerFrame;
        uint32_t                    OcclusionStaleFrames     = DefaultOcclusionStaleFrames;
        PhysicsSettings       Physics;
        PhysicsSettings2D     Physics2D;
        MeshLodSettings             MeshLod;
        PictureSettings                    Picture;
        RenderLayerSettings                RenderLayers;
        SortingSettings                    Sorting;
        TextureStreamingSettings    TextureStreaming;
        std::string           Name;
        std::filesystem::path RootDirectory;
        std::filesystem::path AssetDirectory = "assets";
        std::filesystem::path CacheDirectory = "Cache";
    };

    struct AssetScanProgress;

    class ProjectOpenOptions
    {
    public:
        bool                                  Editor = false;
        std::vector<PluginModuleRegistration> EditorModules;
        // 留空时使用 CacheDirectory/SourceAssetDatabase.cache.yaml，否则须为绝对路径。
        std::filesystem::path SourceAssetCachePath;
        // Called on the opening thread while the source scan runs.
        std::function<void()> ProcessEvents;
        AssetScanProgress*    ScanProgress = nullptr;
        bool                  AllowProjectBinaries = false;
    };

    struct AssetBuildGraphResult
    {
        // A successful root is retained when dependent builds fail. Warnings
        // report each failed/skipped dependent by source path and reason.
        AssetBuildResult Root;
        // Sources built before the root because it reads or references them.
        std::vector<AssetBuildResult> Dependencies;
        // Successful additional sources built after the root with RebuildDependents.
        std::vector<AssetBuildResult> Dependents;
        // BuildPublishedAssets: successful checks, once per source, dependencies
        // first. Root is the batch summary (invalid Source), with final Registry
        // and warnings for failed sources. Its Disposition says whether anything
        // published, not whether every source succeeded. Single-source builds leave this empty.
        std::vector<AssetBuildResult> CheckedSources;
        // BuildPublishedAssets: files that no longer exist, whose Products were removed. Not failures.
        std::vector<std::string> MissingSources;
    };

    struct SourceAssetDeletionPlan
    {
        SourceAssetMetadata Source;
        // Sources whose Products reference the deleted source; they keep working
        // but lose that reference until rebuilt.
        std::vector<SourceAssetMetadata> Dependents;
    };

    struct ModelMaterialSlot
    {
        std::string            Key, DisplayName;
        AssetID                EmbeddedMaterial;
        std::optional<AssetID> Remap;
    };

    struct ExtractedModelMaterial
    {
        std::string           SlotKey;
        std::filesystem::path File;
        SourceAssetID         Source;
        AssetID               Material;
    };

    struct ModelMaterialExtractionResult
    {
        // Includes every file written, even if registration or mapping later failed.
        std::vector<ExtractedModelMaterial> Created;
        std::vector<std::string>            Skipped;
        bool                                RemapsApplied = false;
        std::optional<AssetError>           Error;
    };

    struct ExportCache;

    // Owns a project's source database and Product store. Operations on one
    // project must be called from one thread at a time; the project directory is
    // locked against other processes while it is open.
    class Project
    {
    public:
        Project(const Project&)            = delete;
        Project& operator=(const Project&) = delete;
        KANS_API ~Project();

        // 校验目录并扫描源资产；缓存读写失败与单个文件的错误记录为警告。
        [[nodiscard]] static KANS_API std::variant<std::unique_ptr<Project>, AssetError>
                                      Open(const ProjectConfig& config, const ProjectOpenOptions& options = {});
        // The editor can run the file phase on a worker and start plugins on its owner thread.
        [[nodiscard]] static KANS_API std::variant<std::unique_ptr<Project>, AssetError>
                                      OpenFiles(const ProjectConfig& config, const ProjectOpenOptions& options);
        KANS_API void                 StartPlugins(const ProjectOpenOptions& options);

        // 重新扫描并按 ID 合并；消失的源保留为 Missing，相同 ID 恢复。
        // 路径身份冲突时保留现有数据库及缓存。
        [[nodiscard]] KANS_API std::variant<std::monostate, AssetError> RefreshAssets();
        [[nodiscard]] KANS_API std::variant<std::monostate, AssetError> SaveAssetCache() const;

        // Moves a source and its sidecar into an existing directory inside the
        // asset root. Identity and published Products are unchanged.
        [[nodiscard]] KANS_API std::variant<std::monostate, AssetError> MoveSourceAsset(SourceAssetID    id,
                                                                                        const AssetPath& destination);
        [[nodiscard]] KANS_API std::variant<SourceAssetDeletionPlan, AssetError>
                               PlanSourceAssetDeletion(SourceAssetID id) const;
        // Unpublishes the source's Products, then deletes the source and its sidecar.
        [[nodiscard]] KANS_API std::variant<Ref<const AssetRegistry>, AssetError> DeleteSourceAsset(SourceAssetID id);

        // Writes the sidecar, then updates the database.
        [[nodiscard]] KANS_API std::variant<std::monostate, AssetError>
                               SetSourceImportConfiguration(SourceAssetID                    id,
                                                            const SourceImportConfiguration& configuration,
                                                            const std::string*               restoreSprites = nullptr);

        // Slots from the last published import for target; does not parse current source content.
        [[nodiscard]] KANS_API std::variant<std::vector<ModelMaterialSlot>, AssetError>
                               GetModelMaterialSlots(SourceAssetID source, const std::string& target = "default") const;
        // Persists settings only. Caller builds the model afterwards.
        [[nodiscard]] KANS_API std::variant<std::monostate, AssetError>
                               SetModelMaterialRemap(SourceAssetID          source,
                                                     const std::string&     slot,
                                                     std::optional<AssetID> material,
                                                     const std::string&     target = "default");
        // Relative directories are relative to the asset root. Empty slots selects all.
        // All remaps commit in one sidecar write after every source is registered.
        // Later failures return a report with Error and Created, without changing remaps.
        [[nodiscard]] KANS_API std::variant<ModelMaterialExtractionResult, AssetError>
                               ExtractModelMaterials(SourceAssetID                   source,
                                                     const std::filesystem::path&    directory,
                                                     const std::vector<std::string>& slots  = {},
                                                     const std::string&              target = "default");

        // Builds the source after building every source it reads or references.
        // RebuildDependents also updates its published dependents for the target.
        [[nodiscard]] KANS_API std::variant<AssetBuildGraphResult, AssetError>
                               BuildAsset(SourceAssetID id, const AssetBuildOptions& options);
        // Uses a custom importer set instead of the default importers.
        [[nodiscard]] KANS_API std::variant<AssetBuildGraphResult, AssetError>
        BuildAsset(SourceAssetID id, const AssetBuildOptions& options, const ImporterRegistry& importers);

        // One outcome per selection, in request order. Force applies only to selected sources.
        using BuildOutcome = std::variant<AssetBuildGraphResult, AssetError>;
        struct BuildReport
        {
            std::vector<AssetBuildResult> Built;
            std::vector<SourceAssetID> Dependents;
            std::map<SourceAssetID, AssetError> Failed;
            std::map<SourceAssetID, SourceAssetID> Blocked;
        };
        [[nodiscard]] KANS_API std::vector<BuildOutcome>
                               BuildAssets(const std::vector<SourceAssetID>& sources,
                                           const AssetBuildOptions&          options,
                                           const ImporterRegistry&           importers,
                                           BuildReport*                      report                = nullptr,
                                           const SourceImportConfiguration*  pictures              = nullptr,
                                           bool                              batchExistingSettings = false);

        // Check the selected scene roots, or all published sources for options.Target.
        // Fingerprints skip current sources; a failed source warns and does not
        // stop other roots. Cancellation stops the session, retaining publications.
        [[nodiscard]] KANS_API std::variant<AssetBuildGraphResult, AssetError>
                               BuildPublishedAssets(const AssetBuildOptions& options, bool importNewPictures = false,
                                                    const std::vector<SourceAssetID>* sceneSources = nullptr);

        KANS_API Ref<const AssetRegistry> GetRuntimeAssetRegistry() const;
        // Project must outlive the provider. Do not build concurrently through another coordinator.
        // Runtime cache repair uses the same BuildAsset path as ordinary project imports.
        [[nodiscard]] KANS_API Ref<IAssetProvider> CreateAssetProvider();
        std::filesystem::path        GetProductDirectory() const { return m_Config.CacheDirectory / "Products"; }
        const ProductStore&          GetProductStore() const { return *m_ProductStore; }
        const std::string&                PluginStartupError() const { return m_PluginStartupError; }
        PluginHost&                       GetPluginHost() { return m_PluginHost; }
        const PluginResolution&           GetPlugins() const { return m_Plugins; }
        const std::map<std::string, std::filesystem::path>& GetContentMounts() const { return m_ContentMounts; }
        KANS_API std::filesystem::path ResolveSourcePath(const AssetPath& path) const;
        KANS_API bool                  IsReadOnly(const AssetPath& path) const;
        // Builds every enabled plugin content source before packaging the Product store.
        KANS_API std::variant<std::vector<AssetBuildGraphResult>, AssetError>
                 BuildPluginContent(const AssetBuildOptions& options);
        KANS_API std::variant<Ref<const AssetRegistry>, AssetError> Cook(const std::filesystem::path& output,
                                                                         const AssetBuildOptions&     options);
        const ProjectConfig&         GetConfig() const { return m_Config; } // 目录已解析为绝对路径。
        const std::filesystem::path& GetSourceAssetCachePath() const { return m_SourceAssetCachePath; }
        const SourceAssetDatabase&   GetSourceAssetDatabase() const { return m_SourceAssetDatabase; }
        // 最近一次打开、刷新或修改过程中产生的警告。
        const std::string&                       GetRecoveryNotice() const { return m_RecoveryNotice; }
        const std::vector<AssetError>& GetAssetWarnings() const { return m_AssetWarnings; }
        const std::map<std::string, AssetError>& GetScanFailures() const { return m_ScanFailures; }

    private:
        friend struct ExportCache;
        Scope<ExportCache> m_ExportCache;
        struct BuildSession;

        Project() = default;
        void                                       DiscoverPluginMounts();
        std::variant<std::monostate, AssetError>   ScanAssets(AssetScanProgress* progress = nullptr);
        std::variant<std::monostate, AssetError>   SaveSourceCache() const;
        std::variant<std::monostate, AssetError>   RecoverInterruptedMove(std::vector<std::filesystem::path>& excluded);
        std::variant<AssetBuildResult, AssetError> BuildSource(SourceAssetID id, BuildSession& session);
        std::variant<AssetBuildResult, AssetError> BuildSourceOnce(SourceAssetID id, BuildSession& session);
        std::variant<SourceAssetID, AssetError>    FindSourceByFile(const std::filesystem::path& file) const;
        std::variant<std::monostate, AssetError>   SaveSidecar(const SourceAssetMetadata& metadata);
        std::filesystem::path                      SourceFile(const SourceAssetMetadata& metadata) const;

        PluginHost                                   m_PluginHost;
        std::string                                  m_PluginStartupError;
        PluginResolution                             m_Plugins;
        std::map<std::string, std::filesystem::path> m_ContentMounts, m_ShaderRoots;
        ProjectConfig           m_Config;
        std::filesystem::path   m_SourceAssetCachePath;
        SourceAssetDatabase     m_SourceAssetDatabase;
        std::string                                  m_RecoveryNotice;
        std::vector<AssetError> m_AssetWarnings;
        std::map<std::string, AssetError>            m_ScanFailures;
        Scope<ProductStoreLock> m_Lock;
        Scope<ProductStore>     m_ProductStore;
        FileDigestCache         m_Digests;
    };

} // namespace Kans
