#include "MaterialEditorWindow.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/EditorIcons.h"

namespace Kans
{
    AssetEditorWindow::Config MaterialEditorWindow::WindowConfig()
    {
        AssetEditorWindow::Config config;
        config.Kind         = "MaterialEditor";
        config.Title        = "Material Editor";
        config.DocumentIcon = ICON_FA_PALETTE;
        const ImGuiWindowFlags fixed = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        config.Panels = {
            {MaterialEditorPanel::DetailsPanel, "Details", ICON_FA_SLIDERS, PanelDock::Left, true, 0},
            {MaterialEditorPanel::ParametersPanel, "Parameters", ICON_FA_LIST, PanelDock::Left, true, 0},
            {MaterialEditorPanel::PreviewPanel, "Preview", ICON_FA_EYE, PanelDock::Center, false, fixed},
            {MaterialEditorPanel::UsedByPanel, "Used By", ICON_FA_CUBES, PanelDock::Bottom, true, 0},
        };
        config.LeftShare   = 0.34f;
        config.RightShare  = 0.0f;
        config.BottomShare = 0.26f;
        return config;
    }

    MaterialEditorWindow::MaterialEditorWindow() : m_Window(WindowConfig()) {}

    void MaterialEditorWindow::Apply(MaterialEditorPanel& document) const
    {
        document.Bind(m_Service);
        document.SetAssetManager(m_Assets);
        document.SetAssetChoices(m_Choices);
        document.SetPreviewRenderer(m_Preview);
        document.SetUsageQuery(m_Usage);
        document.SetSelectCallback(m_Select);
    }

#define KANS_EACH_DOCUMENT(statement)                                                                               \
    for (size_t i = 0; i < m_Window.DocumentCount(); ++i)                                                           \
    {                                                                                                               \
        if (m_Window.GetDocument(i).IsStartPage()) continue;                                                        \
        auto& document = GetDocument(i);                                                                            \
        statement;                                                                                                  \
    }

    void MaterialEditorWindow::Bind(EditorAssetImportService* service)
    {
        if (!service || m_Service != service)
            m_Background.clear();
        m_Service = service;
        KANS_EACH_DOCUMENT(document.Bind(service));
    }
    void MaterialEditorWindow::SetAssetManager(AssetManager* assets)
    {
        m_Assets = assets;
        KANS_EACH_DOCUMENT(document.SetAssetManager(assets));
    }
    void MaterialEditorWindow::SetAssetChoices(std::vector<EditorAssetChoice> choices)
    {
        m_Choices = std::move(choices);
        KANS_EACH_DOCUMENT(document.SetAssetChoices(m_Choices));
    }
    void MaterialEditorWindow::SetPreviewRenderer(MaterialPreviewRenderer* preview)
    {
        m_Preview = preview;
        KANS_EACH_DOCUMENT(document.SetPreviewRenderer(preview));
    }
    void MaterialEditorWindow::SetUsageQuery(MaterialEditorPanel::UsageQuery query)
    {
        m_Usage = std::move(query);
        KANS_EACH_DOCUMENT(document.SetUsageQuery(m_Usage));
    }
    void MaterialEditorWindow::SetSelectCallback(std::function<void(UUID)> select)
    {
        m_Select = std::move(select);
        KANS_EACH_DOCUMENT(document.SetSelectCallback(m_Select));
    }
#undef KANS_EACH_DOCUMENT

    MaterialEditorPanel& MaterialEditorWindow::Open(const std::filesystem::path& file)
    {
        if (m_Window.Focus(file))
            return *Find(file); // Open already, in either host.
        auto document = std::make_unique<MaterialEditorPanel>();
        Apply(*document);
        document->Open(file);
        auto found = m_Background.find(CanonicalFile(file));
        if (found != m_Background.end())
        {
            auto& saved = found->second;
            if (!saved.Current.empty() && (saved.Dirty() || saved.Disk == document->m_Document.Disk))
            {
                document->m_Document = std::move(saved);
                document->ApplySnapshot();
            }
            m_Background.erase(found);
        }
        return static_cast<MaterialEditorPanel&>(m_Window.Open(std::move(document)));
    }

    std::vector<std::filesystem::path> MaterialEditorWindow::UnsavedDrafts() const
    {
        std::vector<std::filesystem::path> files;
        for (const auto& [file, document] : m_Background)
            if (document.Dirty())
                files.push_back(file);
        return files;
    }

    void MaterialEditorWindow::MoveDrafts(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        decltype(m_Background) moved;
        for (auto& [path, doc] : m_Background)
            moved.emplace(Browser::FollowMove(path, from, to).value_or(path), std::move(doc));
        m_Background = std::move(moved);
    }

    AssetDocument* MaterialEditorWindow::ToolDocument(const std::filesystem::path& file, bool editing)
    {
        if (auto* panel = Find(file))
            return &panel->ToolDocument();
        if (editing)
            return &m_Background[file];
        const auto found = m_Background.find(file);
        return found == m_Background.end() ? nullptr : &found->second;
    }

    std::optional<std::string> MaterialEditorWindow::Create(const std::filesystem::path& directory,
                                                            const std::string& stem, std::filesystem::path* created)
    {
        auto document = std::make_unique<MaterialEditorPanel>();
        Apply(*document);
        document->Create(directory, stem);
        if (document->GetFile().empty())
            return document->GetStatus();
        if (created)
            *created = document->GetFile();
        m_Window.Open(std::move(document));
        return std::nullopt;
    }

    MaterialEditorPanel* MaterialEditorWindow::Find(const std::filesystem::path& file) const
    {
        return static_cast<MaterialEditorPanel*>(m_Window.Find(file));
    }
    MaterialEditorPanel* MaterialEditorWindow::Active() const { return dynamic_cast<MaterialEditorPanel*>(m_Window.Active()); }
    MaterialEditorPanel& MaterialEditorWindow::GetDocument(size_t index) const
    {
        return static_cast<MaterialEditorPanel&>(m_Window.GetDocument(index));
    }
} // namespace Kans
