#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <deque>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Scene/Entity.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "UI/Windows/AssetEditorWindow.h"

namespace Kans
{
    class SceneHistory;
    class EditorAssetImportService;
    class AnimationControllerEditorWindow;

    class AnimationControllerDocument final : public AssetEditorDocument
    {
        friend class EditorLayer;
    public:
        AnimationControllerDocument(AnimationControllerEditorWindow& editor, std::filesystem::path file);
        static constexpr auto Parameters = "ControllerParameters";
        static constexpr auto Graph = "ControllerGraph";
        static constexpr auto Details = "ControllerDetails";

        const std::filesystem::path& GetFile() const override { return m_File; }
        void SetFile(const std::filesystem::path& file) override { m_File = file; }
        bool                         IsLoaded() const { return !m_Document.Current.empty(); }
        AutosaveSource CaptureAutosave() override;
        bool                         IsDirty() const override { return m_Holder || m_Document.Dirty(); }
        bool                         CanUndo() const override { return m_Holder || !m_Document.Undo.empty(); }
        bool                         CanRedo() const override { return !m_Holder && !m_Document.Redo.empty(); }
        bool Save() override;
        void Revert() override;
        void Undo() override;
        void Redo() override;
        void Update() override;
        void DrawPanel(const std::string& panel) override;
        void DrawToolbarExtras() override;
        void Closed() override { Finish(); }

        const AnimationControllerData& Data() const { return m_Data; }
        const std::string& Status() const { return m_Status; }
        int SelectedState() const { return m_SelectedState; }
        struct Controls
        {
            ImRect Canvas, AddState, AddLayer, RemoveLayer, AddParameter, RemoveParameter, ParameterName, DefaultValue;
            ImRect AddCondition, RemoveCondition, AddMotion, RemoveMotion;
            ImRect DebugCombo, DebugNone, DebugLabel, Separator, StatusText;
            ImVec4 StatusColor;
            ImRect Clip, ClearClip, PickClip, MotionType, ToClip;
            std::vector<std::pair<UUID, ImRect>> Characters;
        };
        const Controls& Boxes() const { return m_Boxes; }
        ImVec2 Pan() const { return m_Pan; }
        void Edit(const std::function<void(AnimationControllerData&)>& change);
        std::vector<Entity> Characters() const;
        Entity DebugCharacter() const;
        void Debug(UUID id) { m_Debug = id; }
        int Playing(size_t layer) const;

    private:
        friend class AnimationControllerEditorWindow;
        Controls m_Boxes;
        void DeleteSelection(AnimationLayer& layer);
        void Finish();
        void Restore();
        void     Commit();

        void DrawLayers(AnimationControllerData& controller);
        bool DrawParameters(AnimationControllerData& controller);
        bool DrawGraph(AnimationControllerData& controller, size_t layer);
        bool DrawSelection(AnimationControllerData& controller, size_t layer);
        bool DrawLayerSettings(AnimationControllerData& controller, size_t layer);
        bool DrawExpressions(AnimationControllerData& controller);
        static ImVec2 NodePosition(const AnimationLayer& layer, size_t state);
        static void   MoveNode(AnimationLayer& layer, size_t state, ImVec2 delta);

        bool ClipCombo(const char* id, const char* label, AnimationMotion& motion);

        AnimationControllerEditorWindow& m_Editor;
        std::filesystem::path m_File;
        AnimationControllerData m_Data;
        // Committed snapshots include the original file. While a field is active, only m_Data changes.
        AssetDocument       m_Document;
        ImGuiID m_Holder = 0;
        std::optional<std::pair<size_t, std::string>> m_ParameterRename;
        bool m_SelectLayer = false;
        std::optional<UUID> m_Debug;
        std::string m_Status;
        bool m_StatusError = false;
        size_t          m_Layer = 0;
        int             m_SelectedState = -1, m_SelectedTransition = -1;
        int             m_LinkFrom = -2; // State a new transition starts from (-1 = Any State), -2 = none.
        ImVec2          m_Pan {240, 60}; // Leaves room for Any State, left of the first state.
    };

    class AnimationControllerEditorWindow
    {
    public:
        AnimationControllerEditorWindow();
        AssetDocument*               ToolDocument(const std::filesystem::path& file, bool editing);
        void                         RefreshPanel(const std::filesystem::path& file);
        AssetEditorWindow& Window() { return m_Window; }
        AnimationControllerDocument* Open(const std::filesystem::path& file, bool focus = true);
        AnimationControllerDocument* OpenInBackground(const std::filesystem::path& file) { return Open(file, false); }
        std::variant<std::filesystem::path, AssetError> Create(const std::filesystem::path& directory,
                                                              const Ref<Scene>& scene = {}, Entity entity = {},
                                                              std::string stem = "NewAnimationController");
        void Assign(const Ref<Scene>& scene, bool editing, SceneHistory& history);
        std::string QueueBuild(const std::filesystem::path& file);
        std::variant<std::monostate, AssetError> StartNextBuild();
        std::variant<std::monostate, AssetError> CompleteBuild();
        void ResetImports();
        AssetID FindController(const std::filesystem::path& file) const;
        EditorAssetImportService* Service = nullptr;
        AssetChoiceList                Choices;
        std::function<AssetID(const std::filesystem::path&)> Published;
        std::function<Scene*()> ActiveScene;
        std::function<Entity()> Selection;

    private:
        struct Pending
        {
            std::filesystem::path File;
            std::weak_ptr<Scene> Owner;
            UUID Character;
            AnimatorComponent Original;
        };
        std::deque<std::filesystem::path> m_Builds;
        std::filesystem::path m_Building;
        void SetStatus(const std::filesystem::path& file, const std::string& message, bool error = false);
        AssetError BuildFailed(const std::filesystem::path& file, AssetError error);
        std::vector<Pending> m_Pending;
        AssetEditorWindow m_Window;
    };
} // namespace Kans
