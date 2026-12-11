#include "RagdollEditorWindow.h"
#include <algorithm>
#include <memory>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Scene/Components.h"
#include "UI/EditorIcons.h"

namespace Kans
{
    AssetEditorWindow::Config RagdollEditorWindow::WindowConfig()
    {
        AssetEditorWindow::Config config;
        config.Kind         = "Ragdoll";
        config.Title        = "Ragdoll Editor";
        config.DocumentIcon = ICON_FA_PERSON_FALLING;
        const ImGuiWindowFlags fixed = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        config.Panels                = {
            {RagdollEditorPanel::SkeletonPanel, "Skeleton", ICON_FA_BONE, PanelDock::Left, true, 0},
            {RagdollEditorPanel::ViewportPanel, "Viewport", ICON_FA_VIDEO, PanelDock::Center, false, fixed},
            {RagdollEditorPanel::DetailsPanel, "Details", ICON_FA_SLIDERS, PanelDock::Right, true, 0},
        };
        config.LeftShare   = 0.2f;
        config.RightShare  = 0.28f;
        config.BottomShare = 0.0f;
        return config;
    }

    RagdollEditorWindow::RagdollEditorWindow() : m_Window(WindowConfig()) {}

    std::optional<RagdollEditing::PreviewSource> RagdollEditorWindow::SourceOf(Entity character)
    {
        if (!character || !character.HasComponent<AnimatorComponent>())
            return std::nullopt;
        const auto& animator = character.GetComponent<AnimatorComponent>();
        if (!animator.SkeletonSource)
            return std::nullopt;
        RagdollEditing::PreviewSource source;
        source.Skeleton       = animator.Skeleton;
        source.SkeletonSource = animator.SkeletonSource;
        source.Controller     = animator.Controller;
        if (character.HasComponent<PrefabInstanceComponent>())
            source.Model = character.GetComponent<PrefabInstanceComponent>().Prefab;
        return source;
    }

    std::vector<RagdollEditorPanel*> RagdollEditorWindow::Documents() const
    {
        std::vector<RagdollEditorPanel*> documents;
        for (size_t i = 0; i < m_Window.DocumentCount(); ++i)
            documents.push_back(static_cast<RagdollEditorPanel*>(&m_Window.GetDocument(i)));
        for (size_t i = 0; i < m_Window.MainDocumentCount(); ++i)
            documents.push_back(static_cast<RagdollEditorPanel*>(&m_Window.GetMainDocument(i)));
        return documents;
    }

    void RagdollEditorWindow::Apply(RagdollEditorPanel& document) const
    {
        document.SetAssetManager(m_Assets);
        document.SetAssetChoices(m_Choices);
        document.SetReadOnly(m_ReadOnly);
        document.SetSavedCallback(m_Saved);
    }

    void RagdollEditorWindow::SetAssetManager(AssetManager* assets)
    {
        m_Assets = assets;
        for (RagdollEditorPanel* document : Documents())
            document->SetAssetManager(assets);
    }
    void RagdollEditorWindow::SetAssetChoices(std::vector<EditorAssetChoice> choices)
    {
        m_Choices = std::move(choices);
        for (RagdollEditorPanel* document : Documents())
            document->SetAssetChoices(m_Choices);
    }
    void RagdollEditorWindow::SetReadOnly(std::function<bool(const std::filesystem::path&)> readOnly)
    {
        m_ReadOnly = std::move(readOnly);
        for (RagdollEditorPanel* document : Documents())
            document->SetReadOnly(m_ReadOnly);
    }
    void RagdollEditorWindow::SetSavedCallback(std::function<void(const std::filesystem::path&)> saved)
    {
        m_Saved = std::move(saved);
        for (RagdollEditorPanel* document : Documents())
            document->SetSavedCallback(m_Saved);
    }
    void RagdollEditorWindow::SetPreviewRenderer(RenderPreview render) { m_Render = std::move(render); }

    std::unique_ptr<RagdollEditorPanel> RagdollEditorWindow::Make()
    {
        auto document = std::make_unique<RagdollEditorPanel>();
        Apply(*document);
        // A renderer (its own viewport client and render target) per document, freed with it; the editor's binding
        // renders through it as it is when the preview draws.
        auto renderer = std::make_shared<RagdollPreviewRenderer>();
        m_Renderers.erase(std::remove_if(m_Renderers.begin(), m_Renderers.end(), [](const auto& r) { return r.expired(); }),
                          m_Renderers.end());
        m_Renderers.push_back(renderer);
        document->SetPreviewRenderer([this, renderer = std::move(renderer)](const Ref<Scene>& scene, const EditorCamera& camera,
                                                                            glm::uvec2 size, const std::vector<GizmoDraw>& gizmo) -> uintptr_t {
            return m_Render ? m_Render(*renderer, scene, camera, size, gizmo) : 0;
        });
        // Create never picks a file another open document uses.
        document->SetPathTaken([this](const std::filesystem::path& file) { return Find(file) != nullptr; });
        if (m_Configure)
            m_Configure(*document);
        return document;
    }

    RagdollEditorPanel* RagdollEditorWindow::Open(const std::filesystem::path& file, std::optional<RagdollEditing::PreviewSource> source)
    {
        return Open(file, std::move(source), true);
    }

    RagdollEditorPanel* RagdollEditorWindow::OpenInBackground(const std::filesystem::path&                 file,
                                                              std::optional<RagdollEditing::PreviewSource> source)
    {
        return Open(file, std::move(source), false);
    }

    RagdollEditorPanel* RagdollEditorWindow::Open(const std::filesystem::path& file, std::optional<RagdollEditing::PreviewSource> source,
                                                  bool focus)
    {
        m_LastError.clear();
        if (RagdollEditorPanel* open = Find(file))
        {
            // Open already, in either host: it keeps its preview source; one that could not be read tries again.
            if (!open->IsLoaded() && !open->IsCreating() && !open->Open(file, std::move(source)))
                m_LastError = open->Status();
            if (focus)
                m_Window.Focus(file);
            return open;
        }
        auto document = Make();
        if (!document->Open(file, std::move(source)))
        {
            m_LastError = document->Status();
            if (!focus)
                return nullptr; // A background open of a file that cannot be read opens no tab.
        }
        AssetEditorDocument& shown = focus ? m_Window.Open(std::move(document)) : m_Window.OpenInBackground(std::move(document));
        return static_cast<RagdollEditorPanel*>(&shown);
    }

    RagdollEditorPanel* RagdollEditorWindow::BeginCreate(const std::filesystem::path&                      directory,
                                                         const std::string&                                stem,
                                                         const RagdollEditing::PreviewSource&              source,
                                                         Ref<const MeshAsset>                              mesh,
                                                         std::function<void(const std::filesystem::path&)> created)
    {
        m_LastError.clear();
        auto document = Make();
        if (!document->BeginCreate(directory, stem, source, std::move(mesh), std::move(created)))
        {
            m_LastError = document->Status();
            return nullptr;
        }
        // Until Create writes its file the tab names none on disk: a name of its own, never a file's.
        std::filesystem::path pending = directory / std::filesystem::u8path(stem + ".ragdoll (new)");
        for (int i = 2; Find(pending); ++i)
            pending = directory / std::filesystem::u8path(stem + ".ragdoll (new " + std::to_string(i) + ")");
        document->SetPendingFile(pending);
        return static_cast<RagdollEditorPanel*>(&m_Window.Open(std::move(document)));
    }

    RagdollEditorPanel* RagdollEditorWindow::Find(const std::filesystem::path& file) const
    {
        return static_cast<RagdollEditorPanel*>(m_Window.Find(file));
    }
} // namespace Kans
