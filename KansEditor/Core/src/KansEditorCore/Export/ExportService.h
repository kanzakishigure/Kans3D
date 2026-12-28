#pragma once
#ifdef _WIN32
#include <atomic>
#include <nlohmann/json.hpp>
#include "Kans3D/Project/RuntimeFiles.h"
#include "ExportSettings.h"

namespace Kans
{
    class EditorAssetImportService;
    struct ExportEditorState
    {
        bool Playing, Testing, Building, Dirty;
    };
    struct ExportProgress
    {
        std::string Phase, Name;
        uint64_t    Number = 0, Total = 0;
    };
    struct ExportRequest
    {
        std::filesystem::path                      File, Output, Player, Resources, Fonts;
        std::optional<bool>                        Development;
        std::optional<ScriptBackend>               Scripts;
        ExportDispatch                             Dispatch;
        std::function<void(const ExportProgress&)> Progress;
        std::function<ExportEditorState()>         EditorState;
    };
    struct ExportResult
    {
        std::string              Phase, Error;
        nlohmann::json           Summary;
        bool                     Cancelled = false;
        std::vector<std::string> Warnings;
    };
    class ExportService
    {
    public:
        // One instance per job. Live jobs run on the import coordinator owner thread.
        ExportResult Run(const ExportRequest& request, EditorAssetImportService* editor = nullptr);
        void         Cancel();

    private:
        std::atomic<bool>         m_Cancelled {false};
        ScriptBuild::Cancellation m_Build;
    };
} // namespace Kans
#endif
