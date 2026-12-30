#pragma once
#include <functional>
#include <future>
#include "Kans3D/Animation/AnimationData.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Panels/Import/ImportSettingsDraft.h"

namespace Kans
{
    // The import window of one source file, in steps: Inspect (what the file
    // contains, and what to leave out), Configure (the importer's settings and
    // presets, generated from its schema, plus the model's materials), Import
    // (progress) and Result (warnings, then place the model or open the
    // material). Settings are edited as a draft and saved when importing.
    class ProductImportPanel
    {
        friend class EditorLayer;
        std::optional<std::string> m_RecoveredDisk;

    public:
        enum class Stage
        {
            Inspect,
            Configure,
            Import,
            Result
        };
        using PathCallback = std::function<void(const std::filesystem::path&)>;

        // Non-owning; editor disconnects before destroying the controller.
        std::function<bool(const char*,AssetType,AssetID&)> PickAsset;
        void Bind(EditorAssetImportService* service);
        // Selects the source of `path`; the editor opens the window.
        void OpenWithFile(const std::filesystem::path& path);
        void SetConfirmSwitch(std::function<void(std::function<void()>)> confirm) { m_ConfirmSwitch = std::move(confirm); }
        bool IsDirty() const { return m_Importer != m_SavedImporter || m_Draft.Settings() != m_Draft.Saved(); }
        // Saves the source's import settings without starting a build.
        bool Save();
        bool ReloadSources();
        std::string SelectedPath() const { return Selected() ? Selected()->Path.ToString() : std::string(); }
        void Discard();
        // Result actions: place an imported model in the scene, open a material.
        void SetPlaceCallback(PathCallback callback) { m_Place = std::move(callback); }
        void SetOpenMaterialCallback(PathCallback callback) { m_OpenMaterial = std::move(callback); }
        // Contents of the window the editor's panel manager opened.
        void Draw();
        static int StepColumns(float available);
        void DrawConfigure(bool busy);

        std::filesystem::path      SelectedFile() const;
        Stage                      GetStage() const { return m_Stage; }
        const ImportSettingsDraft& GetDraft() const { return m_Draft; }
        ImportSettingsDraft&       GetDraft() { return m_Draft; }
        void                       EditSprite(struct SpriteRegion region);
        const std::string&         GetError() const { return m_Error; }
        // Moves to Inspect or Configure (the steps that can be revisited) while nothing imports.
        void GoTo(Stage stage);
        // Saves the draft, then imports the selected source.
        void Import();

    private:
        void Select(const SourceAssetMetadata& source);
        // Follows builds of the selected source: Import while it runs, Result after.
        void                       Track(const EditorAssetImportSnapshot& status);
        const SourceAssetMetadata* Selected() const;
        bool                       IsImported() const;

        void DrawHeader(bool busy);
        void DrawSteps(bool busy);
        void DrawFooter(const EditorAssetImportSnapshot& status, bool busy);
        void DrawInspect(bool busy);
        void DrawModelContents(const SourceInventory& inventory);
        void DrawTextureContents(const InspectedTexture& texture);
        void DrawSetting(const ImportSettingDesc& setting);
        void DrawImport(const EditorAssetImportSnapshot& status);
        void DrawResult(const EditorAssetImportSnapshot& status);
        // Developer tools: importer name, raw settings, product IDs, move, delete.
        void DrawDeveloper(bool busy);
        void DrawDeletion();
        // Material slots of a model source: remap each to a project material or extract them.
        void DrawModelMaterials(bool busy);
        void LoadSlots();
        // Per-clip compression overrides with the statistics of the built clips.
        void DrawClipOverrides(bool busy);
        void Record(const std::variant<std::monostate, AssetError>& result);

        EditorAssetImportService*              m_Service = nullptr;
        PathCallback                           m_Place, m_OpenMaterial;
        std::function<void(std::function<void()>)> m_ConfirmSwitch;
        Stage                                  m_Stage = Stage::Configure;
        bool                                   m_Force = false;
        SourceAssetID                          m_Selected;
        std::vector<SourceAssetMetadata>       m_Sources;
        std::string                            m_SourceFilter;
        ImportSettingsDraft                    m_Draft;
        std::string                            m_Importer, m_SavedImporter;
        std::string                            m_TextureInfoDigest;
        std::string                            m_TextureFormat;
        std::string                            m_Error;
        std::string                            m_NewKey;
        std::string                            m_NewValue;
        std::string                            m_MoveDestination;
        std::optional<SourceAssetDeletionPlan> m_DeletionPlan;
        // The last build state seen, to notice when a build of the selection ends.
        EditorAssetImportState m_LastState = EditorAssetImportState::Idle;
        bool                   m_Tracking  = false;

        // What the source contains; read on the first frame of Inspect after a change.
        std::optional<SourceInventory> m_Inventory;
        std::string                    m_InventoryError;
        bool                           m_InventoryStale = true;
        bool                           m_InventoryShown = false;

        // Material slots of the selected model, reloaded after selection changes and builds.
        std::optional<std::vector<ModelMaterialSlot>> m_Slots;
        std::string                                   m_SlotsError;
        bool                                          m_SlotsStale = true;
        std::string                                   m_ExtractDirectory;
        std::vector<std::string>                      m_ExtractReport;

        // Built clips of the selected model, decoded on a worker after LoadSlots.
        struct ClipSummary
        {
            std::string                    Name;
            AnimationCompressionStatistics Statistics;
            std::string                    Error;
        };
        std::vector<ClipSummary>                             m_Clips;
        std::optional<std::future<std::vector<ClipSummary>>> m_ClipsLoading;
    };
} // namespace Kans
