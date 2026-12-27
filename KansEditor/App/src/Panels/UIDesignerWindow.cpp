#include "UIDesignerWindow.h"
#include "StringTableDocument.h"
#include "UI/EditorIcons.h"
#include "UIStyleDocument.h"

namespace Kans
{
    AssetEditorWindow::Config UIDesignerWindow::WindowConfig()
    {
        AssetEditorWindow::Config config;
        config.Kind         = "UIDesigner";
        config.Title        = "UI Designer";
        config.DocumentIcon = ICON_FA_DESKTOP;
        const ImGuiWindowFlags fixed = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        AssetEditorWindow::InnerPanel tree {UIDesignerPanel::WidgetTreePanel, "Hierarchy", ICON_FA_LIST, PanelDock::Left, true, 0};
        tree.Under      = UIDesignerPanel::PalettePanel;
        tree.UnderShare = 0.7f;
        config.Panels   = {
            {UIDesignerPanel::PalettePanel, "Palette", ICON_FA_SHAPES, PanelDock::Left, true, 0},
            tree,
            {UIDesignerPanel::DesignerPanel, "Designer", ICON_FA_DESKTOP, PanelDock::Center, false, fixed},
            {UIDesignerPanel::AnimationsPanel, "Animations", ICON_FA_PLAY, PanelDock::Bottom, true, 0},
            {UIDesignerPanel::DetailsPanel, "Details", ICON_FA_SLIDERS, PanelDock::Right, true, 0},
        };
        config.LeftShare   = 0.2f;
        config.RightShare  = 0.26f;
        config.BottomShare = 0.28f;
        return config;
    }

    UIDesignerWindow::UIDesignerWindow() :
        m_Window(WindowConfig()), m_Styles({"UIStyle",
                                            "UI Style",
                                            ICON_FA_PAINTBRUSH,
                                            {{"UIStyle.States", "States", ICON_FA_LIST, PanelDock::Left},
                                             {"UIStyle.Preview", "Preview", ICON_FA_DESKTOP, PanelDock::Center, false},
                                             {"UIStyle.Values", "Values", ICON_FA_SLIDERS, PanelDock::Right}},
                                            .16f,
                                            .33f,
                                            0.f}),
        m_Tables({"StringTable",
                  "String Table",
                  ICON_FA_LIST,
                  {{"StringTable.Keys", "Keys", ICON_FA_LIST, PanelDock::Left},
                   {"StringTable.Text", "Translations", ICON_FA_SLIDERS, PanelDock::Center, false}},
                  .3f,
                  .3f,
                  0.f})
    {}

    void UIDesignerWindow::OpenTable(const std::filesystem::path& file)
    {
        if (m_Tables.Focus(file))
            return;
        auto document     = std::make_unique<StringTableDocument>(file);
        document->Service = m_Service;
        document->BindID(m_Choices);
        document->Revert();
        m_Tables.Open(std::move(document));
    }

    void UIDesignerWindow::OpenStyle(const std::filesystem::path& file)
    {
        if (m_Styles.Focus(file))
            return;
        auto document = std::make_unique<UIStyleDocument>(file);
        document->Service = m_Service;
        document->Choices = m_Choices;
        document->SetRenderer(m_Renderer, m_PreviewAssets);
        document->BindID();
        document->Revert();
        m_Styles.Open(std::move(document));
    }

    std::vector<UIDesignerPanel*> UIDesignerWindow::Documents() const
    {
        return m_Window.FileDocuments<UIDesignerPanel>();
    }

    void UIDesignerWindow::Apply(UIDesignerPanel& document) const
    {
        document.Bind(m_Service);
        document.SetAssetChoices(m_Choices);
        document.SetRenderer(m_Renderer, m_PreviewAssets);
        document.SetResolvers(m_UIResolver, m_FontResolver, m_StyleResolver);
        document.ShareSceneBackdrop(m_Scene);
    }

    void UIDesignerWindow::Bind(EditorAssetImportService* service)
    {
        if (m_Service != service)
            UIDesignerPanel::ClearClipboard();
        m_Service = service;
        for (auto* table : m_Tables.FileDocuments<StringTableDocument>())
            table->Service = service;
        for (auto* style : m_Styles.FileDocuments<UIStyleDocument>())
            style->Service = service;
        for (UIDesignerPanel* document : Documents())
            document->Bind(service);
    }
    void UIDesignerWindow::SetAssetChoices(std::vector<EditorAssetChoice> choices)
    {
        m_Choices = std::move(choices);
        for (auto* table : m_Tables.FileDocuments<StringTableDocument>())
            table->BindID(m_Choices);
        for (auto* style : m_Styles.FileDocuments<UIStyleDocument>())
        {
            style->Choices = m_Choices;
            style->BindID();
        }
        for (UIDesignerPanel* document : Documents())
            document->SetAssetChoices(m_Choices);
    }
    void UIDesignerWindow::SetRenderer(std::shared_ptr<Renderer> renderer, std::shared_ptr<RenderAssetCache> assets)
    {
        m_Renderer      = std::move(renderer);
        m_PreviewAssets = std::move(assets);
        for (auto* style : m_Styles.FileDocuments<UIStyleDocument>())
            style->SetRenderer(m_Renderer, m_PreviewAssets);
        for (UIDesignerPanel* document : Documents())
            document->SetRenderer(m_Renderer, m_PreviewAssets);
    }
    void UIDesignerWindow::SetResolvers(UIAssetResolver ui, UIInstance::FontResolver fonts, UIStyleResolver styles)
    {
        m_UIResolver   = std::move(ui);
        m_StyleResolver = std::move(styles);
        m_FontResolver = std::move(fonts);
        for (UIDesignerPanel* document : Documents())
            document->SetResolvers(m_UIResolver, m_FontResolver, m_StyleResolver);
    }
    void UIDesignerWindow::SetScene(UIDesignerPanel::SceneSource scene, UIDesignerPanel::SceneRenderer render,
                                    UIDesignerPanel::SceneVersion version)
    {
        // The documents share m_Scene: setting it through one sets it for all.
        UIDesignerPanel::SceneBackdrop& shared = *m_Scene;
        shared.Source                          = std::move(scene);
        shared.Render                          = std::move(render);
        shared.Version                         = std::move(version);
        shared.Image                           = {};
        shared.Shown.reset();
    }
    void UIDesignerWindow::ClearSceneBackdrop()
    {
        m_Scene->Image = {};
        m_Scene->Shown.reset();
        for (UIDesignerPanel* document : Documents())
            document->ClearSceneBackdrop();
    }

    UIDesignerPanel* UIDesignerWindow::Open(const std::filesystem::path& file)
    {
        m_LastError.clear();
        if (m_Window.Focus(file))
        {
            // Open already, in either host; one that could not be read tries again.
            UIDesignerPanel* open = Find(file);
            if (open && !open->IsLoaded() && !open->Open(file))
                m_LastError = open->Status();
            return open;
        }
        // A file that cannot be read still opens a tab, which shows why (as a material's does).
        auto document = std::make_unique<UIDesignerPanel>();
        Apply(*document);
        if (!document->Open(file))
            m_LastError = document->Status();
        return static_cast<UIDesignerPanel*>(&m_Window.Open(std::move(document)));
    }

    UIDesignerPanel* UIDesignerWindow::Find(const std::filesystem::path& file) const
    {
        return static_cast<UIDesignerPanel*>(m_Window.Find(file));
    }
} // namespace Kans
