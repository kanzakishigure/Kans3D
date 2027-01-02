#pragma once
#include <functional>
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "Kans3D/Renderer/Preview/MaterialPreviewRenderer.h"
#include "Kans3D/Renderer/Resource/Texture.h"
#include "KansEditorCore/Components/MaterialAssignment.h"
#include "UI/Windows/AssetEditorWindow.h"

namespace Kans
{
    // One `.material` source open in the Material Editor window (a document tab with its own edits, undo history
    // and preview): the Shader (or engine PBR), its parameters and textures. Saving writes the source and builds it
    // so the scene updates. Its parts fill the window's inner panels (Details, Parameters, Preview, Used By).
    class MaterialEditorPanel : public AssetEditorDocument
    {
        friend class EditorLayer;
    public:
        // The Material Editor window's inner panels.
        static constexpr const char* DetailsPanel    = "MaterialEditor.Details";
        static constexpr const char* ParametersPanel = "MaterialEditor.Parameters";
        static constexpr const char* PreviewPanel    = "MaterialEditor.Preview";
        static constexpr const char* UsedByPanel     = "MaterialEditor.UsedBy";

        // Non-owning; the editor disconnects before destroying them.
        void Bind(EditorAssetImportService* service) { m_Service = service; }
        void SetAssetManager(AssetManager* assets) { m_Assets = assets; }
        void SetAssetChoices(AssetChoiceList choices) { m_Choices = std::move(choices); }
        // Renders the live preview; owned by the editor, may be null.
        void SetPreviewRenderer(MaterialPreviewRenderer* preview)
        {
            m_Preview = preview;
            m_PreviewKey.clear();
            m_PreviewImage.reset();
            m_PreviewTexture = 0;
        }

        // "Used by": the scene's mesh slots drawn with a material, and selecting one of them.
        using UsageQuery = std::function<std::vector<MaterialUse>(AssetID)>;
        void SetUsageQuery(UsageQuery query) { m_Usage = std::move(query); }
        void SetSelectCallback(std::function<void(UUID)> select) { m_Select = std::move(select); }

        // Loads a material for editing.
        void Open(const std::filesystem::path& file);
        // Creates a new engine PBR material in `directory` and loads it (no file and a status when it cannot).
        void Create(const std::filesystem::path& directory, const std::string& stem = "NewMaterial");
        static std::variant<std::filesystem::path, AssetError>
        CreateSource(const std::filesystem::path& directory, const std::string& stem, AssetID parent = {});
        const std::string& GetStatus() const { return m_Status; }

        // AssetEditorDocument: the file, saving (false when the file could not be written), Revert (reloads the
        // file), the undo history, and the inner panels' contents.
        const std::filesystem::path& GetFile() const override { return m_File; }
        void SetFile(const std::filesystem::path& file) override { m_File = file; }
        AutosaveSource CaptureAutosave() override;
        bool                         IsDirty() const override { return m_Dirty; }
        bool                         Save() override;
        void                         Revert() override { Open(m_File); }
        bool CanUndo() const override { return !m_Document.Undo.empty() || m_Document.Current != CurrentText(); }
        bool CanRedo() const override { return !m_Document.Redo.empty(); }
        AssetDocument& ToolDocument();
        void ApplySnapshot();
        void                         Undo() override;
        void                         Redo() override;
        void                         DrawPanel(const std::string& panel) override;
        void                         Update() override;
        // For tests: the edited source.
        MaterialSource&       Source() { return m_Source; }
        const MaterialSource& Source() const { return m_Source; }

    private:
        friend class MaterialEditorWindow;
        friend struct MaterialEditorPanelTestAccess;
        friend struct MaterialEditorPanelThemeAccess;
        friend struct MaterialEditorLayoutTestAccess;
        // Schema of the selected Shader; nullptr while it loads or if it is invalid.
        const MaterialSchema* Schema();
        void                  DrawParameter(const MaterialParameterInfo& parameter, const MaterialSchema& schema);
        // Parameters and textures, in the groups the Shader declares.
        void DrawParameters(const MaterialSchema& schema);
        // The edited (unsaved) material on a shape; drag to rotate.
        void DrawPreview();
        void DrawTexture(const std::string& name);
        // Alpha mode, cutoff and double-sided: how the renderer draws the material.
        void DrawRenderState();
        void DrawPasses(bool instance, const MaterialSource* parent);
        // The open scene's entities and slots using the published material; click to select.
        void DrawUsedBy();
        void DrawUses(const std::vector<MaterialUse>& uses);
        // The published Material of the open file, or invalid.
        AssetID PublishedMaterial() const;
        // Instances: a parent material whose values are inherited unless overridden.
        bool IsInstance() const { return m_Source.Parent.IsValid(); }
        void DrawParent();
        // The parent's effective values (what an instance inherits); null while loading or on error.
        const MaterialSource* ParentEffective();
        // Marker before an instance's value: filled when overridden (click to reset to the
        // parent's value), hollow when inherited. True when a reset was requested.
        bool OverrideMarker(bool overridden);
        // Thumbnail button for a texture (or an empty slot); shows a larger preview on hover.
        void DrawThumbnail(AssetID texture, float size);
        // Assigns a file dropped from the content browser, importing it first if needed.
        void AssignDroppedFile(const std::string& slot, const std::filesystem::path& file);
        void FinishPendingTexture();
        void SetTexture(const std::string& slot, AssetID texture);
        // The inner panels: name, parent, Shader and render state; parameters and textures; the status line under
        // the Used By list.
        void DrawDetails();
        // Name, parent and Shader rows.
        void DrawIdentity();
        void DrawStatus();
        std::string CurrentText() const;
        // Undo history of the edited source, as serialized snapshots. An edit is
        // recorded once the interaction that made it ends (one drag, one step).
        void        TrackEdits();
        void        ResetHistory() { m_Document.Reset(m_Document.Disk, CurrentText()); m_Dirty = false; }
        std::string ChoiceName(AssetID id) const;

        EditorAssetImportService*      m_Service = nullptr;
        UsageQuery                     m_Usage;
        std::function<void(UUID)>      m_Select;
        AssetManager*                  m_Assets = nullptr;
        AssetChoiceList                m_Choices;

        bool                     m_ParseFailed = false;
        bool                     m_Dirty   = false;
        AssetDocument            m_Document;
        std::filesystem::path    m_File;
        MaterialSource           m_Source;
        std::string              m_Status;

        // GPU thumbnails of texture Products, rebuilt when the asset changes.
        struct Thumbnail
        {
            Ref<const TextureAsset> Source;
            Ref<Texture2D>          Texture;
        };
        std::unordered_map<AssetID, Thumbnail> m_Thumbnails;
        // Texture slot waiting for a dropped source to finish importing.
        std::optional<std::pair<std::string, SourceAssetID>> m_PendingTexture;

        // Live preview: re-rendered when the source, view or shader changes, or while incomplete.
        MaterialPreviewRenderer*                        m_Preview      = nullptr;
        MaterialPreviewShape                            m_PreviewShape = MaterialPreviewShape::Sphere;
        glm::vec2                                       m_PreviewRotation {0.6f, 0.3f};
        std::string                                     m_PreviewKey;
        RenderHardware::Handle<RenderHardware::Texture> m_PreviewImage;
        uintptr_t                                       m_PreviewTexture  = 0;
        bool                                            m_PreviewComplete = false;
        std::string                                     m_PreviewError;
        int                                             m_PreviewDrawnFrame = -1;

        // Parent cache of an instance, keyed by the parent's material and Shader assets.
        AssetID                       m_ParentFor;
        Ref<const MaterialDataAsset>  m_ParentAsset;
        Ref<const ShaderDataAsset>    m_ParentShaderAsset;
        std::optional<MaterialSource> m_ParentEffective;
        std::string                   m_ParentError;

        // Schema cache, keyed by the Shader asset it was built from.
        Ref<const ShaderDataAsset>    m_SchemaShader;
        std::optional<MaterialSchema> m_Schema;
        std::string                   m_SchemaError;
    };
} // namespace Kans
