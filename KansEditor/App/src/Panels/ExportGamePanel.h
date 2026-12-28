#pragma once
#ifdef _WIN32
#include "KansEditorCore/EditorProgress.h"
#include "KansEditorCore/Export/ExportProtection.h"
#include "KansEditorCore/Export/ExportService.h"
#include "UI/FolderBrowser.h"

namespace Kans
{
    class ExportGamePanel
    {
    public:
        enum class Action
        {
            None,
            Settings,
            Include,
            Locate,
            Export,
            Close
        };
        std::filesystem::path File, Player;
        ProjectFile           Project;
        ExportSettings        Settings;
        std::string           Folder, Status, Block, Tools;
        void                  Bind(const std::filesystem::path& file);
        void                  CheckTools();
        void                  RefreshProject();
        std::string           Problem();
        bool                  Save();
        std::string           Feedback(const std::string& problem) const;
        std::filesystem::path Waiting;
        bool                  Busy() const { return Task || !Waiting.empty(); }
        Action                Draw();

        std::shared_ptr<ExportTask> Task;
        ExportProgress              Progress;
        std::optional<ExportResult> Result;
        void Start(EditorAssetImportService& service, EditorProgress& list, std::function<ExportEditorState()> state);
        void Begin(ExportRequest                   request,
                   EditorAssetImportService&       service,
                   EditorProgress&                 list,
                   std::shared_ptr<nlohmann::json> client = {});
        void Poll(EditorProgress& list, const std::filesystem::path& project);
        void Cancel();

        std::string      Issue;
        ExportProtection Key;
        void             AskKey(ExportProtection::Action action);

    private:
        bool                              m_Agent = false;
        std::weak_ptr<nlohmann::json>     m_Client;
        FolderBrowser                     m_Browser;
        EditorProgressID                  m_ID         = 0;
        EditorProgress::Clock::time_point m_Start      = EditorProgress::Clock::now();
        bool                              m_Cancelling = false;

        enum class Pick
        {
            Folder,
            Icon,
            Scene
        } m_Pick = Pick::Folder;
        std::string                     m_LoadError, m_SaveError;
        ExportSettings                  m_Saved;
        std::filesystem::file_time_type m_ProjectTime;
        std::string                     m_CheckedFolder, m_FolderError;
        void                            CheckFolder();
        Action                          DrawResult();

        void                               RefreshKey();
        void                               DrawKeyPrompt();
        ExportProtection::Action           m_KeyAction    = ExportProtection::Action::Inspect;
        bool                               m_OpenQuestion = false;
        std::string                        m_KeyError, m_Backup, m_Password, m_Answer;
        FolderBrowser                      m_BackupBrowser;
        std::filesystem::path              m_Preview;
        std::array<unsigned, 32 * 32>      m_Pixels {};
        bool                               m_HasIcon = false;
        std::vector<std::shared_ptr<void>> m_Watches;
        std::vector<std::filesystem::path> m_Watched;
        std::string                        m_IconError, m_RefusedIcon;
        bool                               m_SceneReady = false, m_PlayerReady = false;
        void                               CheckFiles(bool force);
        void                               DrawIconPreview();
    };
} // namespace Kans
#endif