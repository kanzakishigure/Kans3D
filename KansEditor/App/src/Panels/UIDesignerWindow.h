#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "UIDesignerPanel.h"
#include "UI/AssetEditorWindow.h"

namespace Kans
{
    // The UI Designer: an asset editor (AssetEditorWindow) with a document per open `.kui` (UIDesignerPanel), shown as
    // a major tab of the main window or a tab of its own window. Its inner layout: Palette above Hierarchy on the left,
    // the Designer canvas in the centre, Details on the right. The editor's bindings reach every document, open or
    // opened later; the documents share one Scene background (only the one whose canvas draws renders it).
    class UIDesignerWindow
    {
    public:
        UIDesignerWindow();
        AssetEditorWindow& Tables() { return m_Tables; }
        void OpenTable(const std::filesystem::path& file);
        AssetEditorWindow& Styles() { return m_Styles; }
        void OpenStyle(const std::filesystem::path& file);

        void Bind(EditorAssetImportService* service);
        void SetAssetChoices(std::vector<EditorAssetChoice> choices);
        void SetRenderer(std::shared_ptr<Renderer> renderer, std::shared_ptr<RenderAssetCache> assets);
        void SetScene(UIDesignerPanel::SceneSource scene, UIDesignerPanel::SceneRenderer render,
                      UIDesignerPanel::SceneVersion version = {});
        void SetResolvers(UIAssetResolver ui, UIInstance::FontResolver fonts, UIStyleResolver styles = {});
        // The open scene was replaced: every document lets the old Scene background go.
        void ClearSceneBackdrop();

        // Opens the UI asset in a tab (or focuses its tab when it is open, in either host). A file that cannot be read
        // opens too, its tab saying why (LastError too); focusing it reads it again.
        UIDesignerPanel*   Open(const std::filesystem::path& file);
        const std::string& LastError() const { return m_LastError; }
        UIDesignerPanel*   Find(const std::filesystem::path& file) const;

        void                     Draw() { m_Window.Draw(); m_Styles.Draw(); m_Tables.Draw(); }
        bool                     HasFocus() const { return m_Window.HasFocus(); }
        AssetEditorWindow&       Window() { return m_Window; }
        const AssetEditorWindow& Window() const { return m_Window; }

        static AssetEditorWindow::Config WindowConfig();

    private:
        void Apply(UIDesignerPanel& document) const;
        // Each open document, in either host.
        std::vector<UIDesignerPanel*> Documents() const;

        AssetEditorWindow                               m_Window, m_Styles, m_Tables;
        EditorAssetImportService*                       m_Service = nullptr;
        std::vector<EditorAssetChoice>                  m_Choices;
        std::shared_ptr<Renderer>                       m_Renderer;
        std::shared_ptr<RenderAssetCache>               m_PreviewAssets;
        UIStyleResolver m_StyleResolver;
        UIAssetResolver                                 m_UIResolver;
        UIInstance::FontResolver                        m_FontResolver;
        std::shared_ptr<UIDesignerPanel::SceneBackdrop> m_Scene = std::make_shared<UIDesignerPanel::SceneBackdrop>();
        std::string                                     m_LastError;
    };
} // namespace Kans
