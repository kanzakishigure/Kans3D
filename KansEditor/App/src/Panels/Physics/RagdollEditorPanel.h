#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <imgui.h>
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Gizmo/Handles.h"
#include "KansEditorCore/Gizmo/ModalTransform.h"
#include "KansEditorCore/Gizmo/TransformGizmo.h"
#include "KansEditorCore/Viewport/EditorCamera.h"
#include "Kans3D/Renderer/Renderer.h"
#include "KansEditorCore/Physics/RagdollEditing.h"
#include "UI/Windows/AssetEditorWindow.h"

namespace Kans
{
    class AssetDocuments;
    class AssetManager;
    class ViewportClient;

    // The ragdoll editor's preview renderer: the preview scene through the editor camera in its own
    // viewport client, lit by the edited scene's environment and shown at the model's current pose.
    class RagdollPreviewRenderer
    {
    public:
        RagdollPreviewRenderer();
        ~RagdollPreviewRenderer();
        void SetAssetManager(AssetManager* assets);
        // Drops the viewport client and its asset leases.
        void Reset();
        // The image-based lighting's precompute sizes (the editor's defaults unless set).
        void SetEnvironmentSizes(EnvironmentPrecomputeSizes sizes) { m_EnvironmentSizes = sizes; }
        // `environment`: the scene whose environment lights a preview scene without its own (none: unlit by one).
        uintptr_t Render(const Ref<Scene>&             scene,
                         const EditorCamera&           camera,
                         glm::uvec2                    size,
                         const std::vector<GizmoDraw>& gizmo,
                         const Scene*                  environment = nullptr);
        ViewportClient* GetClient() const { return m_Client.get(); }

    private:
        std::unique_ptr<ViewportClient> m_Client;
        AssetManager*                   m_Assets = nullptr;
        EnvironmentPrecomputeSizes      m_EnvironmentSizes;
    };

    // Edits a .ragdoll asset (in the manner of UE's Physics Asset Editor): a skeleton tree marking
    // the bones with bodies and constraints, a preview of the model (or bare skeleton) with the body
    // primitives, the constraint limit cones and their handles, and the details of the selected
    // body and constraint. Edits are steps of the session's own undo stack; Simulate drops the
    // ragdoll in a private preview scene; Save writes the file and the editor rebuilds it.
    // Each open file is a document of the Ragdoll editor kind (RagdollEditorWindow): its panels are the Skeleton tree,
    // the Viewport and Details; Save, Revert, Undo and Redo come from the editor's toolbar, menus and shortcuts. A new
    // ragdoll being generated (BeginCreate) is a document too, until Create writes its file and it becomes that file's.
    class RagdollEditorPanel : public AssetEditorDocument
    {
        friend class EditorLayer;
        AssetDocuments* m_Sources = nullptr;

    public:
        enum class Selection
        {
            Body,
            Constraint
        };
        // The inner panels (AssetEditorWindow::InnerPanel IDs).
        static constexpr const char* SkeletonPanel = "Ragdoll.Skeleton";
        static constexpr const char* ViewportPanel = "Ragdoll.Viewport";
        static constexpr const char* DetailsPanel  = "Ragdoll.Details";

        void SetAssetManager(AssetManager* assets) { m_Assets = assets; }
        void SetAssetChoices(AssetChoiceList choices) { m_Choices = std::move(choices); }
        // Renders the preview scene through the camera at a size, with the transform gizmo's handles,
        // and returns the image to show (0: none); without one the overlay draws on a plain backdrop.
        using PreviewRenderer =
            std::function<uintptr_t(const Ref<Scene>&, const EditorCamera&, glm::uvec2, const std::vector<GizmoDraw>&)>;
        void SetPreviewRenderer(PreviewRenderer render) { m_Render = std::move(render); }
        void SetReadOnly(std::function<bool(const std::filesystem::path&)> readOnly)
        {
            m_ReadOnly = std::move(readOnly);
        }
        // After a save: rebuild the file.
        void SetSavedCallback(std::function<void(const std::filesystem::path&)> saved) { m_Saved = std::move(saved); }
        // Paths other documents use: Create picks none of them for the new file.
        void SetPathTaken(std::function<bool(const std::filesystem::path&)> taken) { m_Taken = std::move(taken); }

        // Opens a .ragdoll; `source` supplies the skeleton and model to preview (looked up through the
        // asset manager by the asset's skeleton when not given). False with the reason in the status: the
        // document then says why (IsLoaded false) and reading it again (Revert) uses the same source.
        bool Open(const std::filesystem::path& file, std::optional<RagdollEditing::PreviewSource> source = {});
        // A new ragdoll of `source`'s skeleton, generated in Details; Create writes "<stem>.ragdoll" in
        // `directory`, this document becomes that file's, and `created` gets the file. False (the status
        // says why) when the directory is read-only.
        bool BeginCreate(const std::filesystem::path&                      directory,
                         const std::string&                                stem,
                         const RagdollEditing::PreviewSource&              source,
                         Ref<const MeshAsset>                              mesh,
                         std::function<void(const std::filesystem::path&)> created);
        bool IsOpen() const { return m_Session.IsOpen() || m_Creating; }
        bool IsLoaded() const { return m_Session.IsOpen(); }
        bool IsCreating() const { return m_Creating; }
        // A generating document's file until Create writes the real one (it names no file on disk).
        void SetPendingFile(std::filesystem::path file) { m_File = std::move(file); }

        // ---- AssetEditorDocument ----
        const std::filesystem::path& GetFile() const override { return m_File; }
        void                         SetFile(const std::filesystem::path& file) override
        {
            m_File = file;
            m_Session.SetFile(file);
        }
        void Closed() override;
        // A new ragdoll is named after the stem it will be created as.
        std::string GetName() const override;
        // An edit in progress (a drag, a field, the gizmo, a modal G/R that changed the data) is unsaved too.
        AutosaveSource CaptureAutosave() override;
        bool IsDirty() const override { return m_Session.IsOpen() && m_Session.IsDirty(); }
        // Save, Undo and Redo end an edit in progress first (Save writes it, Undo takes it back as one step).
        bool Save() override;
        // Reads the file again (dropping an edit in progress) and clears the history; a file that cannot be read keeps
        // the working copy and its history (the status says why). Nothing to revert while generating.
        void Revert() override;
        bool CanRevert() const override { return !m_Creating; }
        bool CanUndo() const override { return m_Session.CanUndo() || m_Session.HasPendingChange(); }
        bool CanRedo() const override { return m_Session.CanRedo(); }
        void Undo() override;
        void Redo() override;
        void DrawPanel(const std::string& panel) override;
        // An edit ends (one undo step) when its control lets go or another control takes over.
        void Update() override { TrackEdit(); }
        // Regenerate, Simulate / Reset, Pose matching, Frame, and the validation and status.
        void DrawToolbarExtras() override;

        // The three panels side by side in the current window, with the toolbar's own controls above (the screenshot
        // test draws them directly).
        void DrawContents();
        // Whether a handle, the gizmo or a modal G/R is changing the data.
        bool IsTransforming() const { return m_Handles.IsDragging() || m_Gizmo.IsDragging() || m_Modal.IsActive(); }
        const Gizmo::HandleContext&  Handles() const { return m_Handles; }
        const Gizmo::ModalTransform& Modal() const { return m_Modal; }
        static constexpr Gizmo::HandleId GizmoHandleId = 0x7261676467697a6dull;

        RagdollEditing::RagdollSession&      Session() { return m_Session; }
        RagdollEditing::RagdollPreview&      Preview() { return m_Preview; }
        const RagdollEditing::PreviewSource& Source() const { return m_Source; }
        EditorCamera&                        Camera() { return m_Camera; }
        const std::string&                   Status() const { return m_Status; }
        void                                 Select(const std::string& bone, Selection kind = Selection::Body);
        const std::vector<std::string>&      Selected() const { return m_Selected; }
        Selection                            SelectionKind() const { return m_Kind; }
        int                                  GizmoOperation() const { return m_GizmoOperation; }
        // Options of the generation dialog.
        RagdollGenerationOptions& Options() { return m_Options; }
        // For tests: the Generate group's Create button as the last frame drew it (empty when not drawn).
        ImRect CreateButtonRect() const { return m_CreateRect; }
        // For tests: the toolbar's own controls as the last frame drew them, and whether they were enabled.
        enum class ToolbarItem
        {
            Regenerate,
            Simulate,
            PoseMatching
        };
        bool ToolbarItemEnabled(ToolbarItem item) const { return m_ToolbarEnabled[size_t(item)]; }

    private:
        void DrawTree();
        void DrawViewport(ImVec2 size);
        void DrawDetails();
        void DrawGenerate();
        void Create();
        void Frame();
        bool ToScreen(glm::vec3 point, ImVec2& out) const;
        // The skeleton (from the preview) and its asset ID.
        const SkeletonData* Skeleton() const { return m_Preview.GetSkeleton(); }
        // Starts an edit gesture (a drag or a field) from the committed data.
        void Edited(const RagdollData& data);
        // Ends the edit in progress: a transform stops where it is and the control holding the edit lets go without
        // writing its value back; with `keep` the change becomes a step.
        void EndEdit(bool keep);
        void TrackEdit();
        // Takes the file's data as the working copy (a new history), previewing `source`.
        void Adopt(const std::filesystem::path& file, RagdollData data, std::optional<RagdollEditing::PreviewSource> source);

        AssetManager*                  m_Assets = nullptr;
        PreviewRenderer                m_Render;
        AssetChoiceList                m_Choices;
        std::function<bool(const std::filesystem::path&)> m_ReadOnly;
        std::function<void(const std::filesystem::path&)> m_Saved;
        std::function<bool(const std::filesystem::path&)> m_Taken;

        std::filesystem::path                        m_File;
        std::optional<RagdollEditing::PreviewSource> m_OpenSource; // As the file was opened (read again with it).
        RagdollEditing::RagdollSession m_Session;
        RagdollEditing::RagdollPreview m_Preview;
        RagdollEditing::PreviewSource  m_Source;
        Ref<const MeshAsset>           m_Mesh;
        EditorCamera                   m_Camera;
        ImVec2                         m_Min {}, m_Max {};
        bool                           m_Framed = false;
        ImGuiID                        m_EditHolder = 0; // The control holding the edit in progress.
        int                            m_ViewportFrame = -1; // The frame the viewport last drew in.
        bool                           m_ToolbarEnabled[3] = {};

        std::vector<std::string> m_Selected; // Bones; the first is the primary.
        Selection                m_Kind      = Selection::Body;
        int                      m_Primitive = 0;
        int                      m_GizmoOperation = 0; // 0 none, 1 move primitive, 2 rotate primitive, 3 rotate joint frame.

        // The preview's handles (primitive sizes, limits), which share hover with the gizmo.
        Gizmo::HandleContext m_Handles;
        bool                 m_GizmoWasUsing = false;
        // Modal G and R on the selected primitive: the data and its transform when it began.
        Gizmo::ModalTransform m_Modal;
        RagdollData           m_ModalStart;
        glm::mat4             m_ModalStartWorld {1};
        bool                  m_ModalWasActive = false;
        // The move/rotate gizmo, the data and handle transform when its drag began, and the
        // handles for the next preview frame.
        Gizmo::TransformGizmo  m_Gizmo;
        RagdollData            m_GizmoStart;
        glm::mat4              m_GizmoStartWorld {1};
        std::vector<GizmoDraw> m_GizmoDraws;

        // Generation (new asset, or Regenerate).
        RagdollGenerationOptions                          m_Options;
        bool                                              m_Creating = false, m_ShowGenerate = false;
        std::filesystem::path                             m_CreateDirectory;
        std::string                                       m_CreateStem;
        std::function<void(const std::filesystem::path&)> m_Created;
        ImRect                                            m_CreateRect;
        std::string                                       m_Status;
    };
} // namespace Kans
