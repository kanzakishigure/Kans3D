#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include "MaterialEditorPanel.h"
#include "UI/AssetEditorWindow.h"

namespace Kans
{
    // The Material Editor: an asset editor window (AssetEditorWindow) with a document tab per open `.material`
    // (MaterialEditorPanel). Its inner layout: Details and Parameters on the left, the Preview in the centre, Used By
    // (with the status line) below the Preview. The editor's bindings reach every document, open or opened later.
    class MaterialEditorWindow
    {
    public:
        MaterialEditorWindow();

        void Bind(EditorAssetImportService* service);
        void SetAssetManager(AssetManager* assets);
        void SetAssetChoices(std::vector<EditorAssetChoice> choices);
        void SetPreviewRenderer(MaterialPreviewRenderer* preview);
        void SetUsageQuery(MaterialEditorPanel::UsageQuery query);
        void SetSelectCallback(std::function<void(UUID)> select);

        // Opens the material in a tab of the window (or focuses its tab when it is open).
        MaterialEditorPanel& Open(const std::filesystem::path& file);
        // Creates a new engine PBR material in `directory` and opens it; the reason when it could not.
        std::optional<std::string> Create(const std::filesystem::path& directory,
                                          const std::string&           stem = "NewMaterial",
                                          std::filesystem::path*       created = nullptr);
        MaterialEditorPanel*       Find(const std::filesystem::path& file) const;
        std::vector<std::filesystem::path> UnsavedDrafts() const;
        void                       MoveDrafts(const std::filesystem::path& from, const std::filesystem::path& to);
        AssetDocument*             ToolDocument(const std::filesystem::path& file, bool editing);
        MaterialEditorPanel*       Active() const;
        MaterialEditorPanel&       GetDocument(size_t index) const;

        void               Draw() { m_Window.Draw(); }
        bool               HasFocus() const { return m_Window.HasFocus(); }
        AssetEditorWindow& Window() { return m_Window; }
        const AssetEditorWindow& Window() const { return m_Window; }

        static AssetEditorWindow::Config WindowConfig();

    private:
        void Apply(MaterialEditorPanel& document) const;

        AssetEditorWindow                 m_Window;
        std::map<std::filesystem::path, AssetDocument> m_Background;
        EditorAssetImportService*         m_Service = nullptr;
        AssetManager*                     m_Assets  = nullptr;
        std::vector<EditorAssetChoice>    m_Choices;
        MaterialPreviewRenderer*          m_Preview = nullptr;
        MaterialEditorPanel::UsageQuery   m_Usage;
        std::function<void(UUID)>         m_Select;
    };
} // namespace Kans
