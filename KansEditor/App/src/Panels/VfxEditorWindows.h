#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "VfxModuleEditorPanel.h"
#include "VfxSystemEditorPanel.h"
#include "UI/AssetEditorWindow.h"

namespace Kans
{
    // A .vfxmodule open in the VFX Module editor: the module graph editor as an asset editor document. The toolbar's
    // Save, Revert, Undo and Redo, the unsaved prompt and the shortcuts reach it through the editor (AssetEditorWindow).
    class VfxModuleDocument final : public VfxModuleEditorPanel, public AssetEditorDocument
    {
    public:
        const std::filesystem::path& GetFile() const override { return VfxModuleEditorPanel::GetFile(); }
        bool                         IsDirty() const override { return Asset().IsDirty(); }
        bool                         Save() override { return VfxModuleEditorPanel::Save(); }
        void                         Revert() override { VfxModuleEditorPanel::Revert(); }
        bool                         CanUndo() const override { return Asset().CanUndo(); }
        bool                         CanRedo() const override { return Asset().CanRedo(); }
        void                         Undo() override { VfxModuleEditorPanel::Undo(); }
        void                         Redo() override { VfxModuleEditorPanel::Redo(); }
        void DrawPanel(const std::string& panel) override { VfxModuleEditorPanel::DrawPanel(panel); }
        void Update() override { VfxModuleEditorPanel::Update(); }
        void DrawToolbarExtras() override { VfxModuleEditorPanel::DrawToolbarExtras(); }

    private:
        // The panel's document is reached through its non-const accessor.
        VfxModuleEditing::ModuleDocument& Asset() const { return const_cast<VfxModuleDocument*>(this)->Document(); }
    };

    // A .vfxsystem (or .vfxemitter) open in the VFX System editor, as VfxModuleDocument is for modules.
    class VfxSystemDocument final : public VfxSystemEditorPanel, public AssetEditorDocument
    {
    public:
        const std::filesystem::path& GetFile() const override { return VfxSystemEditorPanel::GetFile(); }
        bool                         IsDirty() const override { return Asset().IsDirty(); }
        bool                         Save() override { return VfxSystemEditorPanel::Save(); }
        void                         Revert() override { VfxSystemEditorPanel::Revert(); }
        bool                         CanUndo() const override { return Asset().CanUndo(); }
        bool                         CanRedo() const override { return Asset().CanRedo(); }
        void                         Undo() override { VfxSystemEditorPanel::Undo(); }
        void                         Redo() override { VfxSystemEditorPanel::Redo(); }
        void DrawPanel(const std::string& panel) override { VfxSystemEditorPanel::DrawPanel(panel); }
        void Update() override { VfxSystemEditorPanel::Update(); }
        void DrawToolbarExtras() override { VfxSystemEditorPanel::DrawToolbarExtras(); }

    private:
        VfxSystemEditing::SystemDocument& Asset() const { return const_cast<VfxSystemDocument*>(this)->Document(); }
    };

    // A VFX asset editor (AssetEditorWindow) with a document per open file, shown as a major tab of the main window or a
    // tab of its own window. What the editor binds reaches each document as it opens (Configure).
    template <class Document>
    class VfxEditorKind
    {
    public:
        using Configure = std::function<void(Document&)>;

        explicit VfxEditorKind(AssetEditorWindow::Config config) : m_Window(std::move(config)) {}
        virtual ~VfxEditorKind() = default;

        // Runs on each document before it reads its file (the bindings of the editor: services, resolvers, callbacks).
        void SetConfigure(Configure configure) { m_Configure = std::move(configure); }

        // Opens the file in a tab (or focuses its tab when it is open, in either host); null when it cannot be read
        // (LastError says why).
        Document* Open(const std::filesystem::path& file) { return Open(file, true); }
        // The same without making its tab the active one or bringing its host to the front.
        Document*          OpenInBackground(const std::filesystem::path& file) { return Open(file, false); }
        const std::string& LastError() const { return m_LastError; }
        Document*          Find(const std::filesystem::path& file) const
        {
            AssetEditorDocument* document = m_Window.Find(file);
            return document ? static_cast<Document*>(document) : nullptr;
        }
        // Each open document, in either host.
        std::vector<Document*> Documents() const
        {
            std::vector<Document*> documents;
            for (size_t i = 0; i < m_Window.DocumentCount(); ++i)
                documents.push_back(static_cast<Document*>(&m_Window.GetDocument(i)));
            for (size_t i = 0; i < m_Window.MainDocumentCount(); ++i)
                documents.push_back(static_cast<Document*>(&m_Window.GetMainDocument(i)));
            return documents;
        }

        void                     Draw() { m_Window.Draw(); }
        bool                     HasFocus() const { return m_Window.HasFocus(); }
        AssetEditorWindow&       Window() { return m_Window; }
        const AssetEditorWindow& Window() const { return m_Window; }

    protected:
        // Before Configure: what the kind itself gives each document.
        virtual void Prepare(Document&) {}

    private:
        Document* Open(const std::filesystem::path& file, bool focus)
        {
            m_LastError.clear();
            if (Document* open = Find(file))
            {
                if (focus)
                    m_Window.Focus(file);
                return open;
            }
            auto document = std::make_unique<Document>();
            Prepare(*document);
            if (m_Configure)
                m_Configure(*document);
            if (!document->Open(file))
            {
                m_LastError = document->Status();
                return nullptr;
            }
            AssetEditorDocument& shown = focus ? m_Window.Open(std::move(document)) : m_Window.OpenInBackground(std::move(document));
            return static_cast<Document*>(&shown);
        }

        AssetEditorWindow m_Window;
        Configure         m_Configure;
        std::string       m_LastError;
    };

    // The VFX Module editor. Its inner layout: Inputs above Parameters on the left, the Graph in the centre (it does
    // not close), Details on the right and Diagnostics under the Graph.
    class VfxModuleEditorWindow : public VfxEditorKind<VfxModuleDocument>
    {
    public:
        VfxModuleEditorWindow() : VfxEditorKind(WindowConfig()) {}
        static AssetEditorWindow::Config WindowConfig();
    };

    // The VFX System editor. Its inner layout: the Overview above the Stack (the centre, on the left), the Preview
    // above Parameters on the right, and Output and Spreadsheet as tabs under the Stack. A capture brings the
    // Spreadsheet to the front.
    class VfxSystemEditorWindow : public VfxEditorKind<VfxSystemDocument>
    {
    public:
        VfxSystemEditorWindow() : VfxEditorKind(WindowConfig()) {}
        static AssetEditorWindow::Config WindowConfig();

    protected:
        void Prepare(VfxSystemDocument& document) override;
    };
} // namespace Kans
