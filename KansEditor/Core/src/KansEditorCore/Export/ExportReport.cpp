#include "kspch.h"
#include "ExportReport.h"
#ifdef _WIN32
#include "Kans3D/Plugin/PluginManifest.h"
#include "Kans3D/Project/PlayerSettings.h"
#include "ExportDestination.h"
namespace Kans
{
    using Json = nlohmann::json;
    void ExportReport::Scripts(const PublishedScripts& scripts, ExportResult& result)
    {
        Data["backend"] = scripts.Backend == ScriptBackend::Disabled ? "None" :
                          scripts.Backend == ScriptBackend::CoreCLR  ? "CoreCLR" :
                                                                       "NativeAot";
        if (!scripts.Report.empty())
        {
            result.Warnings.push_back(scripts.Report);
            WarningStages.push_back("Scripts");
        }
    }

    void ExportReport::Phase(const std::string& name)
    {
        auto now = Clock::now();
        if (!m_Phase.empty())
            m_Times[m_Phase] = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_Last).count();
        m_Phase = name;
        m_Last  = now;
    }
    void ExportReport::Stored(const std::string& name, uint64_t size)
    {
        m_Content += size;
        m_Rows.emplace_back("Game.kpak/" + name, size);
    }
    void ExportReport::Installed(const std::map<std::string, uint64_t>& files)
    {
        uint64_t total = 0;
        for (const auto& [name, size] : files)
        {
            total += size;
            if (name == "Game.kpak")
            {
                Data["packageBytes"] = size;
                m_Rows.emplace_back("Game.kpak/Metadata", size - m_Content);
            }
            else
                m_Rows.emplace_back(name, size);
        }
        Data["installedBytes"] = total;
        std::sort(m_Rows.begin(), m_Rows.end(), [](const auto& a, const auto& b) {
            return a.second == b.second ? a.first < b.first : a.second > b.second;
        });
        Data["entries"] = Json::array();
        Data["largest"] = Json::array();
        for (const auto& [name, size] : m_Rows)
        {
            Json row = {{"name", name}, {"bytes", size}};
            if (Data["largest"].size() < 20)
                Data["largest"].push_back(row);
            Data["entries"].push_back(std::move(row));
        }
    }
    void ExportReport::Finish(ExportResult& result)
    {
        Phase({});
        Data["format"]        = 1;
        Data["engineVersion"] = PluginEngineVersion;
        Data["engineBuild"]   = EngineBuildId();
        Data["milliseconds"]  = std::chrono::duration_cast<std::chrono::milliseconds>(m_Last - m_Start).count();
        Data["phases"]        = m_Times;
        Data["status"]        = result.Cancelled ? "cancelled" : result.Error.empty() ? "succeeded" : "failed";
        Data["warnings"]      = result.Warnings;
        Data["issues"]        = Json::array();
        auto issue            = [&](const std::string& message, const std::string& severity, const std::string& stage) {
            Json   chain = Json::array();
            size_t start = 0;
            for (auto end = message.find(" > "); end != std::string::npos; end = message.find(" > ", start))
            {
                chain.push_back(message.substr(start, end - start));
                start = end + 3;
            }
            auto resource = message.substr(start, message.find(": ", start) - start);
            chain.push_back(resource);
            Data["issues"].push_back(
                {{"severity", severity},
                 {"stage", stage},
                 {"message", message},
                 {"code", result.Cancelled && severity == "error" ? "cancelled" : stage + "_" + severity},
                 {"resource", resource},
                 {"chain", chain}});
        };
        WarningStages.resize(result.Warnings.size(), result.Phase == "Done" ? "Publish" : result.Phase);
        for (size_t i = 0; i < result.Warnings.size(); ++i)
            issue(result.Warnings[i], "warning", WarningStages[i]);
        if (!result.Error.empty())
        {
            if (Errors.empty())
                Errors.push_back(result.Error);
            Data["error"] = {{"stage", result.Phase},
                             {"code", result.Cancelled ? "cancelled" : "export_failed"},
                             {"message", result.Error}};
        }
        Data["errors"] = Errors;
        for (const auto& message : Errors)
            issue(message, "error", result.Phase);
        if (Data.contains("buildId"))
        {
            try
            {
                auto folder = Player::UserDirectory("Kans3D") / "Export";
                if (!EngineInstallation().Source)
                    folder /= EngineVersion;
                auto file = folder / "LastExport.json";
                std::filesystem::create_directories(file.parent_path());
                Data["report"] = file.u8string();
                WriteExportFile(file, Data.dump(2, ' ', false, Json::error_handler_t::replace), true);
            }
            catch (const std::exception& error)
            {
                Data.erase("report");
                result.Warnings.push_back(std::string("Cannot save the export report: ") + error.what());
                Data["warnings"] = result.Warnings;
            }
        }
        Data.erase("entries");
        Data.erase("issues");
        result.Summary = std::move(Data);
    }
} // namespace Kans
#endif
