#pragma once
#include "Kans3D/Core/Base/Api.h"
#ifdef _WIN32
#include <atomic>
#include <mutex>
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
        bool                                       Launch  = false;
        nlohmann::json                             Options = nlohmann::json::object();
    };
    struct ExportResult
    {
        std::string                         Phase, Error;
        nlohmann::json                      Summary;
        bool                                Cancelled = false;
        std::vector<std::string>            Warnings;
        std::map<std::string, ExportTarget> Targets;
    };
    struct ExportTask;
    class ExportService
    {
    public:
        // One instance per job. Live jobs run on the import coordinator owner thread.
        KANS_EDITOR_API ExportResult Run(const ExportRequest& request, EditorAssetImportService* editor = nullptr);
        // The coordinator polls and joins this job. Only progress crosses threads before Poll finishes.
        static KANS_EDITOR_API std::shared_ptr<ExportTask> Start(ExportRequest             request,
                                                                 EditorAssetImportService& editor);
        KANS_EDITOR_API void                               Cancel();
        const std::atomic<bool>*           Cancellation() const { return &m_Cancelled; }
        static KANS_EDITOR_API                             nlohmann::json
        CheckGame(const std::filesystem::path& folder, unsigned frames, const std::filesystem::path& input, bool trace);
        static nlohmann::json ReadCheckLog(const std::filesystem::path& program, const std::filesystem::path& log,
                                           unsigned frames, unsigned code, bool trace, bool timeout);
        static KANS_EDITOR_API std::filesystem::path PlayerProgram();
        static KANS_EDITOR_API unsigned
        RunGame(const std::filesystem::path& program, const std::filesystem::path& log = {}, unsigned frames = 0);
        static KANS_EDITOR_API nlohmann::json Status(const ExportRequest& request);
        static KANS_EDITOR_API nlohmann::json Reply(const ExportResult& result);

    private:
        ExportResult      Execute(const ExportRequest& request, EditorAssetImportService* editor, Project* worker);
        std::atomic<bool> m_Cancelled {false};
        ScriptBuild::Cancellation m_Build;
    };
    struct ExportTask
    {
        ExportService  Service;
        std::mutex     Mutex;
        ExportProgress Progress;
        ExportResult   Result;
        bool           Finished = false;
    };
} // namespace Kans
#endif
