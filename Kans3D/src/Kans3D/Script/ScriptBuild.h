#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Kans
{
    class ScriptBuild
    {
    public:
        static std::filesystem::path FindSdk(const std::filesystem::path&              directory,
                                             const std::map<std::string, std::string>& environment,
                                             const std::vector<std::filesystem::path>& defaults,
                                             unsigned                                  major,
                                             std::string&                              error);
        enum class Step
        {
            Restoring,
            Compiling,
            LinkingCopying,
            Done
        };
        // Pure English dotnet/MSBuild output classifier. Unrecognized lines retain previous.
        static KANS_API Step StepForLine(std::string_view line, Step previous);
        using LineCallback = std::function<void(std::string_view)>;
        enum class Config
        {
            Debug,
            Release
        };
        struct Diagnostic
        {
            std::filesystem::path File;
            int                   Line = 0, Column = 0;
            std::string           Severity, Code, Message;
        };
        struct Result
        {
            bool                    Success    = false;
            int                     ExitCode   = -1;
            unsigned                ErrorCount = 0;
            std::string             Output;
            std::vector<Diagnostic> Diagnostics;
        };
        // Includes the executable; an empty ScriptCore directory preserves the csproj default.
        static KANS_API std::vector<std::string>
        Arguments(const std::filesystem::path& csproj, Config config, const std::filesystem::path& scriptCoreDir = {});
        // Executes Arguments directly, with combined stdout/stderr capture.
        // Optional callback runs on the calling/build thread, once per line (without
        // CR/LF), including a final unterminated line. It must not throw; views are transient.
        class Cancellation
        {
        public:
            bool IsCancelled()
            {
                std::lock_guard<std::mutex> guard(Lock);
                return Requested;
            }
            void Cancel()
            {
                std::lock_guard<std::mutex> guard(Lock);
                Requested = true;
                if (Kill)
                    Kill();
            }

        private:
            friend class ScriptBuild;
            std::mutex            Lock;
            bool                  Requested = false;
            std::function<void()> Kill;
        };
        struct Publication
        {
            std::filesystem::path Directory;
            std::filesystem::path NativeProject;
        };
        static KANS_API bool   LaunchEditor(std::vector<std::string> args);
        static KANS_API Result RunProcess(std::vector<std::string> args, const std::filesystem::path& working,
                                          LineCallback onLine, Cancellation* cancel);
        static KANS_API Result Build(const std::filesystem::path& csproj,
                                     Config                       config,
                                     const std::filesystem::path& scriptCoreDir = {},
                                     LineCallback                 onLine        = {},
                                     Cancellation*                cancel        = nullptr,
                                     const Publication*           publication   = nullptr);

    private:
        static void ParseDiagnostics(const std::filesystem::path& csproj, Result& result);
    };
} // namespace Kans
