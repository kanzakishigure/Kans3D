#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <variant>
#include <vector>
#include "AudioEventEditorPanel.h"
#include "Kans3D/Core/Events/Event.h"
#include "UI/AssetEditorWindow.h"

namespace Kans
{
    // An .audioevent open in the Audio Event editor: the panel as an asset editor document. The toolbar's Save, Revert,
    // Undo and Redo, the unsaved prompt and the shortcuts reach it through the editor (AssetEditorWindow). A file that
    // cannot be read still has a document: its tab names the file and its panels say why (opening it again, or Revert,
    // reads it again). A new event (OpenNew) is a document too, named "New Audio Event" until its first Save writes its
    // file and it becomes that file's.
    class AudioEventDocument final : public AudioEventEditorPanel, public AssetEditorDocument
    {
    public:
        // Reads the file (false when it cannot be: GetStatus says why).
        bool Load(const std::filesystem::path& file)
        {
            m_Requested = file;
            return AudioEventEditorPanel::Open(file);
        }
        // A new event to be written in `directory`; until then its tab names `pending` (no file on disk) and `name`.
        void BeginNew(const std::filesystem::path& directory,
                      const std::string&           stem,
                      std::filesystem::path        pending,
                      std::string                  name)
        {
            m_Requested = std::move(pending);
            m_Name      = std::move(name);
            AudioEventEditorPanel::OpenNew(directory, stem);
        }
        bool IsLoaded() const { return IsOpen(); }

        // ---- AssetEditorDocument ----
        const std::filesystem::path& GetFile() const override
        {
            return IsOpen() && !IsNew() ? AudioEventEditorPanel::GetFile() : m_Requested;
        }
        void SetFile(const std::filesystem::path& file) override
        {
            if (IsOpen() && !IsNew())
                AudioEventEditorPanel::SetFile(file);
            m_Requested = file;
        }
        std::string GetName() const override { return IsNew() ? m_Name : AssetEditorDocument::GetName(); }
        // Each edit applies as it is made (a drag, a typed value): an edit in progress is unsaved too, and so is an entry
        // being dragged to another row.
        AutosaveSource CaptureAutosave() override;
        bool IsDirty() const override { return IsOpen() && (GetDocument().IsDirty() || IsReordering()); }
        bool Save() override { return AudioEventEditorPanel::Save(); }
        void Revert() override
        {
            if (IsOpen())
                AudioEventEditorPanel::Revert();
            else
                AudioEventEditorPanel::Open(m_Requested);
        }
        bool CanUndo() const override { return IsOpen() && GetDocument().CanUndo(); }
        bool CanRedo() const override { return IsOpen() && GetDocument().CanRedo(); }
        void Undo() override
        {
            if (IsOpen())
                AudioEventEditorPanel::Undo();
        }
        void Redo() override
        {
            if (IsOpen())
                AudioEventEditorPanel::Redo();
        }
        void DrawPanel(const std::string& panel) override { AudioEventEditorPanel::DrawPanel(panel); }
        void Update() override
        {
            if (IsOpen())
                AudioEventEditorPanel::Update();
        }
        void DrawToolbarExtras() override { AudioEventEditorPanel::DrawToolbarExtras(); }
        void Closed() override { AudioEventEditorPanel::Close(); }

    private:
        std::filesystem::path m_Requested; // The file asked for (read again by Revert), or a new event's pending name.
        std::string           m_Name;
    };

    // The Audio Event editor: an asset editor (AssetEditorWindow) with a document per open `.audioevent`, shown as a
    // major tab of the main window or a tab of its own window, and per new event not written yet. Its inner layout:
    // Entries in the centre (it does not close), Details on the right; the audition is on the toolbar. The editor's
    // bindings reach every document, open or opened later. One audition plays at a time: one starting stops the
    // others, and a document not shown in a frame (its tab hidden or closed, its OS window minimized) stops its own.
    class AudioEventEditorWindow
    {
    public:
        AudioEventEditorWindow();

        // The project's import service, the editor's engine and asset manager (any may be null).
        void Bind(EditorAssetImportService* service, AudioEngine* engine, AssetManager* assets);
        void SetAssetChoices(std::vector<EditorAssetChoice> choices);
        void SetWaveformSource(std::function<const std::vector<uint8_t>*(AssetID)> source);
        // True while the scene plays: no audition.
        void SetPlayModeQuery(std::function<bool()> query);

        // Opens the file in a tab (or focuses its tab when it is open, in either host). A file that cannot be read
        // opens a tab that says why (LastError too); one open already that could not be read is read again.
        AudioEventDocument* Open(const std::filesystem::path& file);
        // The same without making its tab the active one or bringing its host to the front; null (and no tab) when it
        // cannot be read.
        AudioEventDocument* OpenInBackground(const std::filesystem::path& file);
        // A new event in a tab of its own ("New Audio Event"): its first valid Save writes NewAudioEvent*.audioevent in
        // `directory` and the tab becomes that file's document. Closed untouched, it asks nothing.
        AudioEventDocument* OpenNew(const std::filesystem::path& directory, const std::string& stem = "NewAudioEvent");
        const std::string&  LastError() const { return m_LastError; }
        AudioEventDocument* Find(const std::filesystem::path& file) const;
        // Each open document, in either host.
        std::vector<AudioEventDocument*> Documents() const;
        // Stops every document's audition but `except`'s (Play starting, another audition starting).
        void StopAuditions(const AudioEventEditorPanel* except = nullptr);
        // The application's events: the main window minimized (resized to nothing) stops every audition, as the frames
        // that follow draw no UI to stop it (audio still updates).
        void OnEvent(Event& event);
        // Writes `data` as `directory`/`stem`.audioevent, or `stem` 2, 3... when that file exists or an open document
        // uses it (Create from clips); returns its path.
        std::variant<std::filesystem::path, AssetError>
        CreateEvent(const std::filesystem::path& directory, const std::string& stem, const AudioEventData& data) const;

        // Draws the editor's window, then stops the audition of each document not shown this frame.
        void                     Draw();
        bool                     HasFocus() const { return m_Window.HasFocus(); }
        AssetEditorWindow&       Window() { return m_Window; }
        const AssetEditorWindow& Window() const { return m_Window; }

        static AssetEditorWindow::Config WindowConfig();

    private:
        std::unique_ptr<AudioEventDocument> Make();
        AudioEventDocument*                 Open(const std::filesystem::path& file, bool focus);

        AssetEditorWindow                                   m_Window;
        EditorAssetImportService*                           m_Service = nullptr;
        AudioEngine*                                        m_Engine  = nullptr;
        AssetManager*                                       m_Assets  = nullptr;
        std::vector<EditorAssetChoice>                      m_Choices;
        std::function<const std::vector<uint8_t>*(AssetID)> m_Waveforms;
        std::function<bool()>                               m_PlayMode;
        std::string                                         m_LastError;
    };
} // namespace Kans
