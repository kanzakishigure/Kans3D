#include <imgui.h>
#include "Kans3D/ImGui/OffscreenSession.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Components/ComponentEditors.h"
#include "EditorLayer.h"
#include "KansEditorCore/Physics/SecondaryMotionEditing.h"
#include "UI/EditorIcons.h"
#include "KansEditorCore/UI/SourceBuild.h"

namespace Kans
{
    namespace Edit = SecondaryMotionEditing;

    void EditorLayer::BindSecondaryMotion()
    {
        m_ViewportPanel.GetClothPaint().SetReadOnly(
            [this](const std::filesystem::path& file) { return m_AssetImports && m_AssetImports->IsReadOnly(file); });
        m_ViewportPanel.GetClothPaint().SetCloseCallback([this] {
            ConfirmDocuments("closing cloth painting", [this] { FinishClothPaint(); }, PanelID::Viewport);
        });
        PropertiesPanel::ClothActions actions;
        actions.CreateAsset = [this](Entity entity, uint32_t section, bool browserFolder) {
            CreateClothAsset(entity, section, browserFolder);
        };
        actions.Paint      = [this](Entity entity) { BeginClothPaint(entity); };
        actions.IsPainting = [this](Entity entity) { return m_ViewportPanel.GetClothPaint().IsPainting(entity); };
        m_PropertiesPanel.SetClothActions(std::move(actions));
        m_ViewportPanel.GetClothPaint().SetSavedCallback([this](const std::filesystem::path& file) {
            CORE_INFO("{}: {}", file.filename().u8string(), BuildSavedSource(m_AssetImports.get(), file));
            m_ContentBrowserPanel.Refresh();
        });
    }

    std::filesystem::path EditorLayer::SourceFileOf(AssetID asset)
    {
        if (!m_AssetImports || !asset.IsValid())
            return {};
        auto sources = m_AssetImports->GetSources();
        if (const auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& source : *list)
                if (source.sourceAssetID == asset.GetSourceID())
                    return m_AssetImports->ResolveSourcePath(source.Path);
        return {};
    }

    AssetID EditorLayer::FindPublished(const std::filesystem::path& file, AssetType type)
    {
        if (!m_AssetImports)
            return {};
        std::error_code error;
        const auto      wanted  = std::filesystem::weakly_canonical(file, error);
        auto            sources = m_AssetImports->GetSources();
        if (const auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& source : *list)
                if (std::filesystem::weakly_canonical(m_AssetImports->ResolveSourcePath(source.Path), error) == wanted)
                    for (const auto& product : m_AssetImports->GetRuntimeAssetRegistry()->GetAllProducts())
                        if (product.Metadata.assetID.GetSourceID() == source.sourceAssetID &&
                            product.Metadata.Type == type && product.Target == EditorAssetTarget)
                            return product.Metadata.assetID;
        return {};
    }

    void EditorLayer::CreateClothAsset(Entity entity, uint32_t section, bool browserFolder)
    {
        if (!m_ActiveScene || !entity || !entity.HasComponent<ClothComponent>() || m_Play.IsActive())
            return;
        auto mesh = m_ActiveScene->ResolveMesh(entity);
        if (!mesh)
        {
            Record(AssetError {AssetErrorCode::NotFound, "The entity has no loaded mesh"});
            return;
        }
        const AssetID meshID =
            entity.HasComponent<MeshComponent>() ? entity.GetComponent<MeshComponent>().Mesh : mesh->assetID;
        const auto& data   = mesh->GetData();
        const auto  source = SourceFileOf(meshID);
        std::filesystem::path directory =
            browserFolder || source.empty() ? m_ContentBrowserPanel.GetCurrentFolder() : source.parent_path();
        if (directory.empty() && m_AssetImports)
            directory = m_AssetImports->GetConfig().AssetDirectory;
        if (m_AssetImports && m_AssetImports->IsReadOnly(directory))
            directory = m_AssetImports->GetConfig().AssetDirectory;
        // "<model>_<slot>.cloth", so the file says which part it simulates.
        std::string stem = source.empty() ? entity.GetComponent<TagComponent>().Tag : source.stem().u8string();
        if (section < data.Sections.size() && data.Sections[section].MaterialSlot < data.MaterialSlots.size() &&
            !data.MaterialSlots[data.Sections[section].MaterialSlot].Name.empty())
            stem += "_" + data.MaterialSlots[data.Sections[section].MaterialSlot].Name;
        else
            stem += "_Section" + std::to_string(section);
        for (char& c : stem)
            if (std::string("\\/:*?\"<>|").find(c) != std::string::npos)
                c = '_';
        auto created = Edit::CreateClothFile(directory, stem, meshID, data, section);
        if (const auto* error = std::get_if<AssetError>(&created))
        {
            Record(*error);
            return;
        }
        const auto file = std::get<std::filesystem::path>(created);
        CORE_INFO("{}: {}", file.filename().u8string(), BuildSavedSource(m_AssetImports.get(), file));
        const auto& settings = entity.GetComponent<ClothComponent>();
        const auto id = entity.GetUUID();
        // One cloth field per entity. The most recent creation owns its pending assignment.
        m_PendingCloth.erase(std::remove_if(m_PendingCloth.begin(), m_PendingCloth.end(),
                                            [id](const PendingCloth& old) { return old.Entity == id; }),
                             m_PendingCloth.end());
        m_PendingCloth.push_back({file, id, section, meshID, settings.Asset, settings.Section});
        m_ContentBrowserPanel.Refresh();
    }

    void EditorLayer::AssignPendingCloth()
    {
        if (m_Play.IsActive() || !m_ActiveScene)
            return;
        bool assigned = false;
        const auto completed = [&](const PendingCloth& pending) {
            const AssetID cloth = FindPublished(pending.File, AssetType::Cloth);
            if (!cloth.IsValid())
                return false;
            Entity entity = m_ActiveScene->GetEntityByUUID(pending.Entity);
            if (!entity || !entity.HasComponent<ClothComponent>())
                return true;
            const auto& settings = entity.GetComponent<ClothComponent>();
            if (settings.Asset != pending.PreviousAsset || settings.Section != pending.PreviousSection)
                return true;
            if (entity.HasComponent<MeshComponent>())
            {
                if (entity.GetComponent<MeshComponent>().Mesh != pending.Mesh)
                    return true;
            }
            else if (const auto mesh = m_ActiveScene->ResolveMesh(entity); !mesh || mesh->assetID != pending.Mesh)
                return true;
            entity.PatchComponent<ClothComponent>([&](ClothComponent& c) {
                c.Asset   = cloth;
                c.Section = pending.Section;
            });
            assigned = true;
            return true;
        };
        m_PendingCloth.erase(std::remove_if(m_PendingCloth.begin(), m_PendingCloth.end(), completed), m_PendingCloth.end());
        // The assignment is one undoable step.
        if (assigned)
            m_History.Record(*m_ActiveScene);
    }

    void EditorLayer::BeginClothPaint(Entity entity)
    {
        if (!m_ActiveScene || !entity || !entity.HasComponent<ClothComponent>() || m_Play.IsActive())
            return;
        const auto  asset = entity.GetComponent<ClothComponent>().Asset;
        auto&       paint = m_ViewportPanel.GetClothPaint();
        if (paint.IsActive() && paint.Session().GetAsset() == asset)
        {
            if (auto owner = m_ActiveScene->GetEntityByUUID(paint.GetEntity()))
                m_HierarchyPanel.SetSelected(owner);
            m_MajorTabs.ActivateScene();
            return;
        }
        const auto file = SourceFileOf(asset);
        if (file.empty())
        {
            Record(AssetError {AssetErrorCode::NotFound, "The cloth asset has no source file to paint"});
            return;
        }
        if (m_AssetImports->IsReadOnly(file))
        {
            Record(AssetError {AssetErrorCode::InvalidArgument, "Plugin cloth is read-only."});
            return;
        }
        ConfirmDocuments("switching cloth", [this, scene = m_ActiveScene, id = entity.GetUUID(), asset, file] {
            const Entity target = scene->GetEntityByUUID(id);
            if (m_ActiveScene != scene || m_Play.IsActive() || !target || !target.HasComponent<ClothComponent>() ||
                target.GetComponent<ClothComponent>().Asset != asset)
            {
                Record(AssetError {AssetErrorCode::NotFound, "The cloth to paint has changed."});
                return;
            }
            auto loaded = Edit::LoadClothFile(file);
            if (const auto* error = std::get_if<AssetError>(&loaded))
            {
                Record(*error);
                return;
            }
            if (!FinishClothPaint())
                return;
            m_ViewportPanel.GetClothPaint().Begin(target, asset, std::get<ClothData>(std::move(loaded)), file);
            ShowSourceDraft(file);
            m_HierarchyPanel.SetSelected(target);
        }, PanelID::Viewport);
    }

    bool EditorLayer::FinishClothPaint()
    {
        auto& paint = m_ViewportPanel.GetClothPaint();
        if (paint.IsDirty())
        {
            m_SceneFileError = "Save or discard your cloth strokes first.";
            return false;
        }
        if (paint.IsActive())
            paint.Cancel(m_ActiveScene.get());
        return true;
    }

    void EditorLayer::OpenClothFile(const std::filesystem::path& file)
    {
        std::error_code error;
        const Entity    selected = m_HierarchyPanel.GetSelected();
        if (selected && selected.HasComponent<ClothComponent>())
        {
            const auto source = SourceFileOf(selected.GetComponent<ClothComponent>().Asset);
            if (!source.empty() && std::filesystem::equivalent(source, file, error))
            {
                BeginClothPaint(selected);
                return;
            }
        }
        m_ClothInfo = file;
        m_ClothInfoData.reset();
        m_ClothInfoError.clear();
        auto loaded = Edit::LoadClothFile(file);
        if (const auto* failed = std::get_if<AssetError>(&loaded))
            m_ClothInfoError = failed->Message;
        else
            m_ClothInfoData = std::get<ClothData>(std::move(loaded));
    }

    void EditorLayer::DrawClothInfo()
    {
        if (!m_ClothInfo)
            return;
        bool open = true;
        ImGui::SetNextWindowSize({360.0f, 0.0f}, ImGuiCond_Appearing);
        if (ImGui::Begin(ICON_FA_SHIRT "  Cloth Asset###ClothInfo", &open, OffscreenSession::Current ? 0 : ImGuiWindowFlags_NoDocking))
        {
            ImGui::TextUnformatted(m_ClothInfo->filename().u8string().c_str());
            if (!m_ClothInfoError.empty())
                ImGui::TextColored(ComponentEditors::ErrorColor, "%s", m_ClothInfoError.c_str());
            else if (m_ClothInfoData)
            {
                const auto& d    = *m_ClothInfoData;
                const auto  mesh = SourceFileOf(d.Mesh);
                size_t      pins = 0;
                for (float value : d.MaxDistance)
                    pins += value == 0.0f;
                ImGui::Text("Mesh: %s", mesh.empty() ? d.Mesh.ToString().c_str() : mesh.filename().u8string().c_str());
                ImGui::Text("Section: %u", d.Section);
                ImGui::Text("Particles: %zu (%zu pinned)", d.RestPositions.size(), pins);
                ImGui::Text("Triangles: %zu   Tethers: %zu", d.Triangles.size() / 3, d.Tethers.size());
                ImGui::TextDisabled("Select an entity whose Cloth uses this asset to paint it.");
            }
        }
        ImGui::End();
        if (!open)
        {
            m_ClothInfo.reset();
            m_ClothInfoData.reset();
        }
    }
} // namespace Kans
