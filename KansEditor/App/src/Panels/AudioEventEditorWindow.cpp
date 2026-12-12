#include "AudioEventEditorWindow.h"
#include "Kans3D/Core/Events/ApplicationEvent.h"
#include "UI/EditorIcons.h"

namespace Kans
{
    AssetEditorWindow::Config AudioEventEditorWindow::WindowConfig()
    {
        AssetEditorWindow::Config config;
        config.Kind         = "AudioEvent";
        config.Title        = "Audio Event Editor";
        config.DocumentIcon = ICON_FA_LAYER_GROUP;
        config.Panels       = {
            {AudioEventEditorPanel::EntriesPanel, "Entries", ICON_FA_LIST, PanelDock::Center, false, 0},
            {AudioEventEditorPanel::DetailsPanel, "Details", ICON_FA_SLIDERS, PanelDock::Right, true, 0},
        };
        config.LeftShare   = 0.0f;
        config.RightShare  = 0.36f;
        config.BottomShare = 0.0f;
        return config;
    }

    AudioEventEditorWindow::AudioEventEditorWindow() : m_Window(WindowConfig()) {}

    std::vector<AudioEventDocument*> AudioEventEditorWindow::Documents() const
    {
        std::vector<AudioEventDocument*> documents;
        for (size_t i = 0; i < m_Window.DocumentCount(); ++i)
            documents.push_back(static_cast<AudioEventDocument*>(&m_Window.GetDocument(i)));
        for (size_t i = 0; i < m_Window.MainDocumentCount(); ++i)
            documents.push_back(static_cast<AudioEventDocument*>(&m_Window.GetMainDocument(i)));
        return documents;
    }

    void AudioEventEditorWindow::Bind(EditorAssetImportService* service, AudioEngine* engine, AssetManager* assets)
    {
        m_Service = service;
        m_Engine  = engine;
        m_Assets  = assets;
        for (AudioEventDocument* document : Documents())
            document->Bind(service, engine, assets);
    }

    void AudioEventEditorWindow::SetAssetChoices(std::vector<EditorAssetChoice> choices)
    {
        m_Choices = std::move(choices);
        for (AudioEventDocument* document : Documents())
            document->SetAssetChoices(m_Choices);
    }

    void AudioEventEditorWindow::SetWaveformSource(std::function<const std::vector<uint8_t>*(AssetID)> source)
    {
        m_Waveforms = std::move(source);
        for (AudioEventDocument* document : Documents())
            document->SetWaveformSource(m_Waveforms);
    }

    void AudioEventEditorWindow::SetPlayModeQuery(std::function<bool()> query)
    {
        m_PlayMode = std::move(query);
        for (AudioEventDocument* document : Documents())
            document->SetPlayModeQuery(m_PlayMode);
    }

    void AudioEventEditorWindow::StopAuditions(const AudioEventEditorPanel* except)
    {
        for (AudioEventDocument* document : Documents())
            if (document != except)
                document->StopPreview();
    }

    void AudioEventEditorWindow::OnEvent(Event& event)
    {
        if (event.GetEventType() != EventType::WindowResize)
            return;
        const auto& resize = static_cast<const WindowResizeEvent&>(event);
        if (resize.GetWidth() == 0 || resize.GetHeight() == 0)
            StopAuditions();
    }

    std::variant<std::filesystem::path, AssetError> AudioEventEditorWindow::CreateEvent(
        const std::filesystem::path& directory, const std::string& stem, const AudioEventData& data) const
    {
        return AudioEventEditing::CreateEventFile(
            directory, stem, data, [this](const std::filesystem::path& file) { return Find(file) != nullptr; });
    }

    std::unique_ptr<AudioEventDocument> AudioEventEditorWindow::Make()
    {
        auto document = std::make_unique<AudioEventDocument>();
        document->Bind(m_Service, m_Engine, m_Assets);
        document->SetAssetChoices(m_Choices);
        document->SetWaveformSource(m_Waveforms);
        document->SetPlayModeQuery(m_PlayMode);
        // One audition at a time: this document's starting stops the others'.
        document->SetAuditionStarting([this, self = document.get()] { StopAuditions(self); });
        // A new event's first Save never picks a file another open document uses.
        document->SetPathTaken([this](const std::filesystem::path& file) { return Find(file) != nullptr; });
        return document;
    }

    AudioEventDocument* AudioEventEditorWindow::Open(const std::filesystem::path& file) { return Open(file, true); }

    AudioEventDocument* AudioEventEditorWindow::OpenInBackground(const std::filesystem::path& file) { return Open(file, false); }

    AudioEventDocument* AudioEventEditorWindow::Open(const std::filesystem::path& file, bool focus)
    {
        m_LastError.clear();
        if (AudioEventDocument* open = Find(file))
        {
            // Open already, in either host: one that could not be read tries again.
            if (!open->IsLoaded() && !open->Load(file))
                m_LastError = open->GetStatus();
            if (focus)
                m_Window.Focus(file);
            return open;
        }
        auto document = Make();
        if (!document->Load(file))
        {
            m_LastError = document->GetStatus();
            if (!focus)
                return nullptr; // A background open of a file that cannot be read opens no tab.
        }
        AssetEditorDocument& shown = focus ? m_Window.Open(std::move(document)) : m_Window.OpenInBackground(std::move(document));
        return static_cast<AudioEventDocument*>(&shown);
    }

    AudioEventDocument* AudioEventEditorWindow::OpenNew(const std::filesystem::path& directory)
    {
        m_LastError.clear();
        // Until its first Save the tab names no file on disk: a name of its own, never a file's.
        std::string           name    = "New Audio Event";
        std::filesystem::path pending = directory / "NewAudioEvent.audioevent (new)";
        for (int i = 2; Find(pending); ++i)
        {
            name    = "New Audio Event " + std::to_string(i);
            pending = directory / std::filesystem::u8path("NewAudioEvent.audioevent (new " + std::to_string(i) + ")");
        }
        auto document = Make();
        document->BeginNew(directory, pending, name);
        return static_cast<AudioEventDocument*>(&m_Window.Open(std::move(document)));
    }

    AudioEventDocument* AudioEventEditorWindow::Find(const std::filesystem::path& file) const
    {
        return static_cast<AudioEventDocument*>(m_Window.Find(file));
    }

    void AudioEventEditorWindow::Draw()
    {
        m_Window.Draw();
        // The main window's major tabs drew their toolbar before this: a document shown in neither host this frame
        // (its tab behind another, closed, or in a minimized OS window) is silent.
        const int frame = ImGui::GetFrameCount();
        for (AudioEventDocument* document : Documents())
            if (document->ShownFrame() != frame)
                document->StopPreview();
    }
} // namespace Kans
