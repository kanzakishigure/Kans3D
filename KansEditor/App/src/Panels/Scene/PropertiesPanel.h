#pragma once
#include <any>
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <tuple>
#include <typeindex>
#include <utility>
#include <vector>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Components/ComponentRegistry.h"
#include "HierarchyPanel.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Physics/SecondaryMotionEditing.h"

namespace Kans
{
    class EditorAssetImportService;
    class AssetDocuments;
    struct TileBrush;
    enum class TileGrid;
    // Edits the components of the entity selected in the hierarchy: a header
    // with the entity name, one collapsible section per component (generated from
    // the ComponentRegistry, with Reset, Copy/Paste, Revert and Remove) and an
    // Add Component menu grouped by category.
    class PropertiesPanel final : public ComponentUI
    {
    public:
        std::filesystem::path TileFile;
        std::string TileError, TileKeyInput, TileValue;
        void DrawTileSource(AssetID, TileBrush&, TileGrid);
        AssetDocuments* TileDocuments = nullptr;
        std::function<void(const std::filesystem::path&)> ReloadTiles;
        struct ActiveEdit
        {
            uint64_t Entity = 0;
            std::string Component;
            int Frame = -1;
        } Editing;
        explicit PropertiesPanel(HierarchyPanel& hierarchy) : m_Hierarchy(hierarchy) {}

        std::string                                       ScriptError;
        std::function<void(const std::string&)>           AddScript, EditScript;
        std::function<std::string(const std::string&, uint64_t)> NewScript;
        std::function<void(const std::filesystem::path&)> DropScript;
        std::function<std::vector<std::string>()>         ScriptClasses;
        bool Draw();
        std::function<void()> OpenSceneSettings;
        bool AssetPickerFor(Entity owner, const char* label, AssetType type, AssetID& id);
        // A picker can apply an import long after the input that requested it.
        bool ConsumeDeferredEdit() { return std::exchange(m_DeferredEdit, false); }
        void ClearPendingPicks();
        void SetPlaying(bool playing);
        std::map<AssetID, std::string> MissingSprites;
        void SetAssetChoices(AssetChoiceList choices) { m_AssetChoices = std::move(choices); }
        const std::vector<EditorAssetChoice>& AssetChoices() const { return m_AssetChoices; }
        // Used to show model parts and material names; may be null.
        void SetAssetManager(AssetManager* assets) { m_Assets = assets; }
        void SetImportService(EditorAssetImportService* imports)
        {
            if (m_Imports != imports)
            {
                // The copied value and its type information may belong to a plugin.
                m_Clipboard.reset();
                m_ClipboardType = typeid(void);
            }
            m_Imports = imports;
        }
        // Material previews (as the Content Browser shows them) and its selected files; set by the editor.
        using ThumbnailProvider = std::function<Ref<Texture2D>(AssetID, uint32_t size)>;
        void SetMaterialThumbnailProvider(ThumbnailProvider provider) { m_Thumbnail = std::move(provider); }
        void SetBrowserSelection(std::function<std::vector<std::filesystem::path>()> selection)
        {
            m_BrowserSelection = std::move(selection);
        }
        // Material actions of the slot rows: open a .material file, show a file in the Content
        // Browser, and create an instance of a material (its ID and source file) for some slots.
        struct MaterialActions
        {
            std::function<void(const std::filesystem::path&)>                            Open, Reveal;
            std::function<void(AssetID, const std::filesystem::path&, const SlotParts&)> CreateInstance;
        };
        void SetMaterialActions(MaterialActions actions) { m_MaterialActions = std::move(actions); }
        void SetControllerActions(std::function<void(AssetID)> open, std::function<void(Entity)> create)
        {
            m_OpenController = std::move(open);
            m_CreateController = std::move(create);
        }
        std::function<void(Entity)> DrawSimulationActions;
        void SimulationActions(Entity e) override { if(DrawSimulationActions)DrawSimulationActions(e); }
        void SetOpenTimeline(std::function<void(Entity)> open) { m_OpenTimeline = std::move(open); }
        // Cloth: create a .cloth asset for a section, enter painting, and whether an entity is painted.
        struct ClothActions
        {
            std::function<void(Entity, uint32_t, bool)> CreateAsset;
            std::function<void(Entity)>           Paint;
            std::function<bool(Entity)>           IsPainting;
        };
        void SetClothActions(ClothActions actions) { m_ClothActions = std::move(actions); }
        // Ragdolls: open a .ragdoll asset in the ragdoll editor, and generate one for a character.
        struct RagdollActions
        {
            std::function<void(AssetID)> Open;
            std::function<void(Entity)>  Create;
        };
        void SetRagdollActions(RagdollActions actions) { m_RagdollActions = std::move(actions); }
        // Particle systems: open a .vfxsystem asset in the VFX system editor.
        void SetOpenVfxSystem(std::function<void(AssetID)> open) { m_OpenVfxSystem = std::move(open); }
        void SetVfxHandles(VfxGizmos::SceneHandles* handles) { m_VfxHandles = handles; }
        // Edit-mode clip previews of the Audio Source card; may be null.
        void SetAudioPreview(AudioClipPreview* preview) { m_AudioPreview = preview; }
        // The Video Player card: its edit-mode preview, the target thumbnails and "Create target".
        void SetVideoPreview(VideoPreviewSession* preview) { m_VideoPreview = preview; }
        void SetRenderAssets(std::shared_ptr<RenderAssetCache> cache) { m_RenderAssets = std::move(cache); }
        void SetCreateVideoTarget(std::function<void(Entity, bool)> create) { m_CreateVideoTarget = std::move(create); }
        // Adds the slot rows' hovered, highlighted and isolated parts to the viewport's highlights.
        void AppendSlotHighlights(ViewHighlights& highlights) const;

        std::function<bool(UUID,bool)> ProbeBake, VolumeBake;
        bool BakeVolume(UUID id,bool start) override { return VolumeBake && VolumeBake(id,start); }
        bool BakeProbe(UUID id,bool start) override { return ProbeBake && ProbeBake(id,start); }

        // ComponentUI
        std::vector<Entity> GetSelection() const { return m_Hierarchy.GetSelection(); }
        Scene*        GetScene() override { return m_Hierarchy.GetScene(); }
        AssetManager* GetAssets() override { return m_Assets; }
        void          Select(Entity entity) override { m_Hierarchy.SetSelected(entity); }
        bool          AssetPicker(const char* label, AssetType type, AssetID& id) override;
        bool          FilteredAssetPicker(const char*                                              label,
                                          AssetType                                                type,
                                          AssetID&                                                 id,
                                          const std::function<bool(const std::filesystem::path&)>& accept) override;
        std::filesystem::path AssetSource(AssetID asset) override { return SourceOf(asset); }
        Ref<Texture2D>        TexturePreview(AssetID texture) override;
        void                  CreateVideoTarget(Entity entity, bool browserFolder) override
        {
            if (m_CreateVideoTarget)
                m_CreateVideoTarget(entity, browserFolder);
        }
        VideoPreviewSession* GetVideoPreview() override { return m_VideoPreview; }
        bool        MaterialPicker(const char* label, AssetID imported, AssetID current, AssetID& chosen) override;
        std::string MaterialName(AssetID material) override;
        bool           MaterialCombo(AssetID imported, AssetID current, AssetID& chosen) override;
        Ref<Texture2D> MaterialThumbnail(AssetID material) override;
        AssetID        BrowserMaterial() override;
        AssetID        AcceptMaterialDrop() override;
        void           HoverSlot(const SlotParts& parts) override { m_HoveredSlot = parts; }
        bool           IsSlotHighlighted(const SlotParts& parts) override;
        void           ToggleSlotHighlight(const SlotParts& parts) override;
        bool IsSlotIsolated(const SlotParts& parts) override { return !parts.empty() && m_IsolatedSlot == parts; }
        void ToggleSlotIsolate(const SlotParts& parts) override;
        bool           CanOpenMaterial(AssetID material) override;
        void           OpenMaterial(AssetID material) override;
        void           RevealAsset(AssetID asset) override;
        void           CreateMaterialInstance(AssetID parent, const SlotParts& parts) override;
        void OpenAnimationController(AssetID id) override { if (m_OpenController) m_OpenController(id); }
        void CreateAnimationController(Entity e) override { if (m_CreateController) m_CreateController(e); }
        void OpenTimeline(Entity owner) override
        {
            if (m_OpenTimeline)
                m_OpenTimeline(owner);
        }

        void CreateClothAsset(Entity entity, uint32_t section, bool browserFolder) override
        {
            if (m_ClothActions.CreateAsset)
                m_ClothActions.CreateAsset(entity, section, browserFolder);
        }
        void PaintCloth(Entity entity) override
        {
            if (m_ClothActions.Paint)
                m_ClothActions.Paint(entity);
        }
        bool IsPaintingCloth(Entity entity) override
        {
            return m_ClothActions.IsPainting && m_ClothActions.IsPainting(entity);
        }
        SecondaryMotionEditing::ChainPicker* GetChainPicker() override { return &m_ChainPicker; }
        void OpenRagdollEditor(AssetID ragdoll) override
        {
            if (m_RagdollActions.Open)
                m_RagdollActions.Open(ragdoll);
        }
        bool AssetCombo(const char* label, AssetType type, AssetID& id,
                        const std::function<bool(const std::filesystem::path&)>& accept = {});
        std::function<void(const std::filesystem::path&)> OpenSprite;
        std::function<void(AssetID&)> EditVolumeProfile;
        void VolumeProfileEditor(AssetID& id) override { if (EditVolumeProfile) EditVolumeProfile(id); }
        void OpenVfxSystem(AssetID system) override
        {
            if (m_OpenVfxSystem)
                m_OpenVfxSystem(system);
        }
        VfxGizmos::SceneHandles* GetVfxHandles() override { return m_VfxHandles; }
        AudioClipPreview*        GetAudioPreview() override { return m_AudioPreview; }
        void CreateRagdoll(Entity entity) override
        {
            if (m_RagdollActions.Create)
                m_RagdollActions.Create(entity);
        }
        int GetSelectedWheel(Entity vehicle) override
        {
            return vehicle && m_WheelOwner == vehicle.GetUUID() ? m_SelectedWheel : -1;
        }
        void SelectWheel(Entity vehicle, int wheel) override
        {
            m_WheelOwner    = vehicle ? vehicle.GetUUID() : UUID(0);
            m_SelectedWheel = wheel;
        }

    private:
        void DrawContents();
        bool AssetComboFor(Entity picked, const char* label, AssetType type, AssetID& id,
                           const std::function<bool(const std::filesystem::path&)>& accept);
        void DrawHeader(Entity entity);
        void DrawPrefabPart(Entity entity);
        UUID                  m_HoveredChange {0};
        std::function<void()> m_ChangeCommand;
        std::array<char, 128> m_ChangeSearch {};
        void DrawSection(Entity entity, const ComponentEntry& component);
        void DrawAddComponent(Entity entity);
        // The published asset of `type` whose source is `file`, or invalid.
        AssetID ChoiceFor(const std::filesystem::path& file, AssetType type) const;
        // The source file an asset was imported from, or empty.
        std::filesystem::path SourceOf(AssetID asset) const;

        HierarchyPanel&                m_Hierarchy;
        AssetChoiceList                m_AssetChoices;
        AssetManager*                  m_Assets = nullptr;
        EditorAssetImportService*      m_Imports = nullptr;
        std::string                    m_Search;
        bool                           m_ModifiedOnly = false;
        struct FilePick
        {
            const Scene*      Owner;
            entt::entity      Handle;
            std::type_index   Component;
            AssetType         Type;
            AssetID           Original;
            EditorAssetChoice File;
        };
        // Play edits use a separate copy of the scene even when the entity and field IDs match.
        using PickKey = std::tuple<bool, uint64_t, unsigned int>; // Playing, entity UUID, ImGui field ID.
        std::map<PickKey, FilePick>    m_FilePicks;
        std::type_index                m_DrawnComponent = typeid(void);
        bool                           m_Playing = false;
        bool                           m_DeferredEdit = false;
        // Copied component values (Copy/Paste in a section's menu).
        std::type_index m_ClipboardType = typeid(void);
        std::any        m_Clipboard;
        ThumbnailProvider                                   m_Thumbnail;
        std::function<std::vector<std::filesystem::path>()> m_BrowserSelection;
        MaterialActions                                     m_MaterialActions;
        std::function<void(AssetID)> m_OpenController;
        std::function<void(Entity)> m_CreateController;
        std::function<void(Entity)>                         m_OpenTimeline;
        ClothActions                                        m_ClothActions;
        RagdollActions                                      m_RagdollActions;
        std::function<void(AssetID)>                        m_OpenVfxSystem;
        VfxGizmos::SceneHandles*                            m_VfxHandles = nullptr;
        AudioClipPreview*                                   m_AudioPreview = nullptr;
        VideoPreviewSession*                                m_VideoPreview = nullptr;
        std::shared_ptr<RenderAssetCache>                   m_RenderAssets;
        std::function<void(Entity, bool)>                   m_CreateVideoTarget;
        // The Vehicle card's selected wheel row (the viewport highlights it).
        UUID m_WheelOwner    = 0;
        int  m_SelectedWheel = -1;
        // A spring chain's "Pick from Hierarchy": selections go to it, then the owner is selected again.
        SecondaryMotionEditing::ChainPicker m_ChainPicker;
        // Slot rows' viewport feedback; pinned and isolated rows reset when the selection changes.
        SlotParts              m_HoveredSlot, m_IsolatedSlot;
        std::vector<SlotParts> m_HighlightedSlots;
        UUID                   m_SlotsOwner = 0;
    };
} // namespace Kans
