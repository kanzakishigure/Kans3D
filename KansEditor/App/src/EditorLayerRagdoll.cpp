#include <functional>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "EditorLayer.h"
#include "KansEditorCore/Physics/RagdollEditing.h"
#include "KansEditorCore/UI/SourceBuild.h"

namespace Kans
{
    namespace
    {
        // Characters of a file name that are not allowed on some systems.
        std::string SafeStem(std::string stem)
        {
            for (char& c : stem)
                if (std::string("\\/:*?\"<>|").find(c) != std::string::npos)
                    c = '_';
            return stem;
        }
    } // namespace

    void EditorLayer::BindRagdolls()
    {
        m_Ragdolls.SetReadOnly(
            [this](const std::filesystem::path& file) { return m_AssetImports && m_AssetImports->IsReadOnly(file); });
        PropertiesPanel::RagdollActions actions;
        actions.Open   = [this](AssetID ragdoll) { OpenRagdollAsset(ragdoll); };
        actions.Create = [this](Entity entity) { CreateRagdollFor(entity); };
        m_PropertiesPanel.SetRagdollActions(std::move(actions));
        m_PropertiesPanel.SetOpenVfxSystem([this](AssetID system) {
            const auto file = SourceFileOf(system);
            if (file.empty())
                Record(AssetError {AssetErrorCode::NotFound, "The VFX system has no source file to edit"});
            else
                m_PendingVfxSystems.push_back(file);
        });
        m_Ragdolls.SetSavedCallback([this](const std::filesystem::path& file) {
            CORE_INFO("{}: {}", file.filename().u8string(), BuildSavedSource(m_AssetImports.get(), file));
            m_ContentBrowserPanel.Refresh();
        });
        m_Ragdolls.SetPreviewRenderer([this](RagdollPreviewRenderer& renderer, const Ref<Scene>& scene, const EditorCamera& camera,
                                             glm::uvec2 size, const std::vector<GizmoDraw>& gizmo) {
            return RenderRagdollPreview(renderer, scene, camera, size, gizmo);
        });
        m_ContentBrowserPanel.SetCreateRagdollCallback(
            [this](const std::filesystem::path& model) { CreateRagdollForModel(model); });
        m_ContentBrowserPanel.SetCreateRagdollFromSkeletonCallback([this](AssetID skeleton) { CreateRagdollForSkeleton(skeleton); });
        m_ViewportPanel.SetWheelSelection([this](Entity vehicle) { return m_PropertiesPanel.GetSelectedWheel(vehicle); });
    }

    uintptr_t EditorLayer::RenderRagdollPreview(RagdollPreviewRenderer& renderer, const Ref<Scene>& scene, const EditorCamera& camera,
                                                glm::uvec2 size, const std::vector<GizmoDraw>& gizmo)
    {
        if (!m_Viewport || !m_Assets)
            return 0;
        renderer.SetAssetManager(m_Assets.get());
        return renderer.Render(scene, camera, size, gizmo, m_ActiveScene.get());
    }

    void EditorLayer::OpenRagdollFile(const std::filesystem::path& file, Entity character)
    {
        // A tab of the Ragdoll editor, previewing the character (its skeleton, model and controller: pose matching
        // follows it); a file open already only has its tab focused, keeping the source it was opened with.
        m_Ragdolls.SetAssetManager(m_Assets.get());
        m_Ragdolls.Open(file, RagdollEditorWindow::SourceOf(character));
        if (!m_Ragdolls.LastError().empty())
            Record(AssetError {AssetErrorCode::InvalidData, m_Ragdolls.LastError()});
    }

    void EditorLayer::OpenRagdollAsset(AssetID ragdoll)
    {
        const auto file = SourceFileOf(ragdoll);
        if (file.empty())
        {
            Record(AssetError {AssetErrorCode::NotFound, "The ragdoll asset has no source file to edit"});
            return;
        }
        OpenRagdollFile(file, m_HierarchyPanel.GetSelected());
    }

    void EditorLayer::CreateRagdollFor(Entity character)
    {
        if (!m_ActiveScene || !character || PlayingHere())
            return;
        const auto products = m_AssetImports ? m_AssetImports->GetRuntimeAssetRegistry()->GetAllProducts() :
                                               std::vector<ProductRecord> {};
        auto       found    = RagdollEditing::SourceFromEntity(*m_ActiveScene, character, m_Assets.get(), products,
                                                               EditorAssetTarget);
        if (const auto* reason = std::get_if<std::string>(&found))
        {
            Record(AssetError {AssetErrorCode::NotFound, *reason});
            return;
        }
        auto&      created   = std::get<RagdollEditing::CreateSource>(found);
        const auto model     = SourceFileOf(created.Source.Skeleton);
        auto       directory = model.empty() ? m_ContentBrowserPanel.GetCurrentFolder() : model.parent_path();
        if (directory.empty() && m_AssetImports)
            directory = m_AssetImports->GetConfig().AssetDirectory;
        const std::string stem =
            SafeStem((model.empty() ? character.GetComponent<TagComponent>().Tag : model.stem().u8string()) + "_Ragdoll");
        const UUID                 owner = character.GetUUID();
        const std::weak_ptr<Scene> scene = m_ActiveScene;
        // A new ragdoll's tab; once Create writes the file, the character gets it when it is imported, in the scene it
        // is in.
        m_Ragdolls.SetAssetManager(m_Assets.get());
        if (!m_Ragdolls.BeginCreate(directory, stem, created.Source, created.Mesh, [this, owner, scene](const std::filesystem::path& file) {
                m_PendingRagdolls.Add(file, scene.lock(), owner);
            }))
            Record(AssetError {AssetErrorCode::InvalidArgument, m_Ragdolls.LastError()});
    }

    void EditorLayer::CreateRagdollForModel(const std::filesystem::path& file)
    {
        const auto sourceID = FindModelSource(file);
        if (!sourceID || !m_Assets || !m_AssetImports)
        {
            Record(AssetError {AssetErrorCode::NotFound, file.filename().u8string() + " is not an imported model"});
            return;
        }
        BeginRagdollFromImport(file, *sourceID, {});
    }

    void EditorLayer::CreateRagdollForSkeleton(AssetID skeleton)
    {
        const auto file = SourceFileOf(skeleton);
        if (!skeleton.IsValid() || file.empty() || !m_Assets || !m_AssetImports)
        {
            Record(AssetError {AssetErrorCode::NotFound, "The skeleton has no imported source"});
            return;
        }
        BeginRagdollFromImport(file, skeleton.GetSourceID(), skeleton);
    }

    void EditorLayer::BeginRagdollFromImport(const std::filesystem::path& file, SourceAssetID import, AssetID skeleton)
    {
        auto found = RagdollEditing::SourceFromImport(m_AssetImports->GetRuntimeAssetRegistry()->GetAllProducts(), import,
                                                      skeleton, *m_Assets, EditorAssetTarget);
        if (const auto* reason = std::get_if<std::string>(&found))
        {
            Record(AssetError {AssetErrorCode::NotFound, file.filename().u8string() + ": " + *reason});
            return;
        }
        auto& created = std::get<RagdollEditing::CreateSource>(found);
        m_Ragdolls.SetAssetManager(m_Assets.get());
        if (!m_Ragdolls.BeginCreate(file.parent_path(), SafeStem(file.stem().u8string() + "_Ragdoll"), created.Source, created.Mesh, {}))
            Record(AssetError {AssetErrorCode::InvalidArgument, m_Ragdolls.LastError()});
    }

    void EditorLayer::AssignPendingRagdolls()
    {
        // Only while the scene is edited: Stop restores the scene as it was when Play started (StopPlay assigns
        // those that waited). The assignment is one undoable step.
        const bool editing = !PlayingHere();
        if (m_PendingRagdolls.Assign(m_ActiveScene, editing,
                                     [this](const std::filesystem::path& file) { return FindPublished(file, AssetType::Ragdoll); }) &&
            editing && m_ActiveScene)
            m_History.Record(*m_ActiveScene);
    }
} // namespace Kans
