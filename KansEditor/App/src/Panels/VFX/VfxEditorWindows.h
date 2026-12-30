#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "VfxModuleEditorPanel.h"
#include "VfxSystemEditorPanel.h"
#include <imgui.h>
#include "Kans3D/ImGui/EditorTheme.h"
#include "UI/Windows/AssetEditorWindow.h"

namespace Kans
{
    // A VFX asset open in its editor: the panel as an asset editor document. The toolbar's Save, Revert, Undo and Redo,
    // the unsaved prompt and the shortcuts reach it through the editor (AssetEditorWindow). A file that cannot be read
    // still has a document: its tab names the file and its panels say why (opening it again, or Revert, reads it again).
    template <class Panel>
    class VfxDocument : public Panel, public AssetEditorDocument
    {
        friend class EditorLayer;
    public:
        // Reads the file (false when it cannot be: Status says why).
        bool Load(const std::filesystem::path& file)
        {
            m_File   = file;
            m_Loaded = Panel::Open(file);
            m_Error  = m_Loaded ? std::string() : "Cannot read " + file.filename().u8string() + ": " + Panel::Status();
            return m_Loaded;
        }
        bool               IsLoaded() const { return m_Loaded; }
        const std::string& Status() const { return m_Loaded ? Panel::Status() : m_Error; }

        const std::filesystem::path& GetFile() const override { return m_File; }
        void                         SetFile(const std::filesystem::path& file) override
        {
            m_File = file;
            if (m_Loaded)
                Asset().SetFile(file);
        }
        // An edit still in progress (a value being dragged or typed) is unsaved too.
        bool IsDirty() const override { return m_Loaded && (Asset().IsDirty() || Panel::EditInProgress()); }
        bool Save() override { return m_Loaded && Panel::Save(); }
        void Revert() override
        {
            if (m_Loaded)
                Panel::Revert();
            else
                Load(m_File);
        }
        bool CanUndo() const override { return m_Loaded && (Asset().CanUndo() || Panel::EditInProgress()); }
        bool CanRedo() const override { return m_Loaded && Asset().CanRedo(); }
        void Undo() override
        {
            if (m_Loaded)
                Panel::Undo();
        }
        void Redo() override
        {
            if (m_Loaded)
                Panel::Redo();
        }
        void DrawPanel(const std::string& panel) override
        {
            if (m_Loaded)
                Panel::DrawPanel(panel);
            else
                ImGui::TextWrapped("%s", m_Error.c_str());
        }
        void Update() override
        {
            if (m_Loaded)
                Panel::Update();
        }
        void DrawToolbarExtras() override
        {
            if (m_Loaded)
                Panel::DrawToolbarExtras();
            else
            {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(EditorTheme::Colors().Danger, "%s", m_Error.c_str());
            }
        }

    private:
        // The panel's document is reached through its non-const accessor.
        auto& Asset() const { return const_cast<VfxDocument*>(this)->Panel::Document(); }

        std::filesystem::path m_File;
        bool                  m_Loaded = false;
        std::string           m_Error;
    };

    // A .vfxmodule open in the VFX Module editor.
    class VfxModuleDocument final : public VfxDocument<VfxModuleEditorPanel>
    {
    public:
        AutosaveSource CaptureAutosave() override;
    };
    // A .vfxsystem (or .vfxemitter) open in the VFX System editor.
    class VfxSystemDocument final : public VfxDocument<VfxSystemEditorPanel>
    {
    public:
        AutosaveSource CaptureAutosave() override;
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

        // Opens the file in a tab (or focuses its tab when it is open, in either host). A file that cannot be read
        // opens a tab that says why (LastError too); one open already that could not be read is read again.
        Document* Open(const std::filesystem::path& file) { return Open(file, true); }
        // Opens it without making its tab the active one or bringing its host to the front; null (and no tab) when it
        // cannot be read.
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
            return m_Window.FileDocuments<Document>();
        }

        // Each open document compiles (debounced, in the background) whether its tab shows or not; then the editor draws.
        void Draw()
        {
            const double now = ImGui::GetTime();
            for (Document* document : Documents())
                if (document->IsLoaded())
                    document->Tick(now);
            m_Window.Draw();
        }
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
                if (!open->IsLoaded() && !open->Load(file))
                    m_LastError = open->Status();
                if (focus)
                    m_Window.Focus(file);
                return open;
            }
            auto document = std::make_unique<Document>();
            Prepare(*document);
            if (m_Configure)
                m_Configure(*document);
            if (!document->Load(file))
            {
                m_LastError = document->Status();
                if (!focus)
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
