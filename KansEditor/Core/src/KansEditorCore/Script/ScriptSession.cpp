#include "kspch.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "ScriptSession.h"
#include <fstream>
#include <iomanip>
#include <sstream>
namespace Kans
{
    namespace
    {
        namespace fs                = std::filesystem;
        constexpr auto ScanInterval = std::chrono::milliseconds(250);
        std::string    Manifest(const ScriptSession::Inputs& inputs)
        {
            std::ostringstream out;
            for (auto& entry : inputs)
                out << std::quoted(entry.first.generic_u8string()) << '\n';
            return out.str();
        }
        void Remember(const ScriptSession::Project& project, const ScriptSession::Inputs& inputs)
        {
            std::error_code ec;
            fs::create_directories(project.Record.parent_path(), ec);
            std::ofstream(project.Record, std::ios::binary) << Manifest(inputs);
        }
    } // namespace
    ScriptSession::Inputs ScriptSession::Scan(const Project& p)
    {
        Inputs          inputs;
        std::error_code ec;
        auto            add = [&](const Path& path) {
            auto stamp = fs::last_write_time(path, ec);
            if (!ec)
                inputs[path] = stamp;
        };
        if (p.KnownAssets)
            for (const auto& file : *p.KnownAssets)
                add(file);
        for (const auto& root : {p.File.parent_path(), p.KnownAssets ? Path {} : p.Assets})
        {
            if (root.empty())
                continue;
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            {
                WorkCancellation::Check();
                auto path = it->path();
                auto name = path.filename().u8string();
                if (name == "bin" || name == "obj")
                {
                    it.disable_recursion_pending();
                    continue;
                }
                if (path == p.File || path.extension() == ".cs" || name.rfind("Directory.Build.", 0) == 0)
                    add(path);
            }
        }
        add(p.Core / "ScriptCore.dll");
        add(p.Core / "KansScriptCore.Generators.dll");
        return inputs;
    }
    void ScriptSession::RememberAssets(const Inputs& inputs)
    {
        if (m_Project.Assets.empty())
            return;
        auto& files = m_Project.KnownAssets.emplace();
        for (const auto& [path, stamp] : inputs)
        {
            auto relative = path.lexically_relative(m_Project.Assets);
            if (!relative.empty() && *relative.begin() != ".." && path.extension() == ".cs")
                files.push_back(path);
        }
    }
    bool ScriptSession::Outdated(const Project& p, const Inputs& inputs)
    {
        std::error_code ec;
        auto            output = fs::last_write_time(p.Assembly, ec);
        if (ec)
            return true;
        for (auto& entry : inputs)
            if (entry.second > output)
                return true;
        std::ifstream record(p.Record, std::ios::binary);
        if (!record)
            return false;
        std::ostringstream saved;
        saved << record.rdbuf();
        return saved.str() != Manifest(inputs);
    }
    void ScriptSession::Close()
    {
        if (!m_Pending.empty() && m_Hooks.Dropped)
            m_Hooks.Dropped(m_Pending.size());
        m_Pending.clear();
        m_DebugWait = m_AttachReady = false;
        if (Building())
        {
            m_Cancel->Cancel();
            m_Work.wait();
            m_Work = {};
        }
        if (m_Scan.valid())
        {
            m_Scan.wait();
            m_Scan = {};
        }
        m_FinalScan = false;
        m_Enabled = m_Dirty = m_Wait = m_Reload = false;
        m_Errors                                = 0;
        FirstError.clear();
        m_Hooks = {};
    }
    void ScriptSession::Open(Project p, Hooks hooks, bool automatic, bool capture)
    {
        Close();
        std::error_code ec;
        if (!fs::is_regular_file(p.File, ec))
            return;
        m_Project         = std::move(p);
        m_Hooks           = std::move(hooks);
        m_Enabled         = !capture;
        m_Auto            = automatic;
        m_AssetGeneration = m_Hooks.AssetGeneration();
        m_Inputs          = Scan(m_Project);
        RememberAssets(m_Inputs);
        m_NextScan = m_Hooks.Now() + ScanInterval;
        m_Dirty    = Outdated(m_Project, m_Inputs);
        if (!m_Dirty)
        {
            Load();
            // Establish a baseline for an existing, externally built assembly.
            if (!capture && !m_Errors && !fs::exists(m_Project.Record, ec))
                Remember(m_Project, m_Inputs);
        }
        else if (automatic && !capture)
            Rebuild();
    }
    void ScriptSession::Load()
    {
        m_Reload   = false;
        FirstError = m_Hooks.Load();
        if (!FirstError.empty())
        {
            m_Errors = 1;
            Result failure;
            failure.ErrorCount = 1;
            failure.Output     = FirstError;
            m_Hooks.Report(failure);
        }
        else
            OnAssemblyLoaded();
    }
    void ScriptSession::Rebuild()
    {
        if (!m_Enabled || Building())
            return;
        m_DebugWait = m_Hooks.Paused();
        if (m_DebugWait)
        {
            m_Dirty = true;
            return;
        }
        m_Dirty = m_Reload = false;
        m_Cancel           = std::make_unique<Cancellation>();
        m_Work             = m_Hooks.Build(*m_Cancel);
    }
    bool ScriptSession::RequestPlay()
    {
        if (!m_Enabled)
            return true;
        if (m_DebugWait || Building() || (m_Auto && m_Dirty) || m_Reload)
        {
            m_Wait = !m_Wait;
            return false;
        }
        return !m_Errors;
    }
    bool ScriptSession::CollectScan(Time now)
    {
        if (m_Scan.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        auto inputs = m_Scan.get();
        if (!m_Project.KnownAssets)
            RememberAssets(inputs);
        if (inputs != m_Inputs)
        {
            m_Inputs = std::move(inputs);
            m_Dirty  = true;
            m_Due    = now + std::chrono::milliseconds(300);
        }
        return true;
    }
    bool ScriptSession::Tick(bool playing, bool automatic)
    {
        if (!m_Enabled)
            return false;
        auto now  = m_Hooks.Now();
        bool done = Building() && m_Work.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        // A periodic scan started before completion cannot validate a build.
        if (done && !m_FinalScan && m_Scan.valid())
            CollectScan(now);
        if (!m_Scan.valid() && (done || now >= m_NextScan))
        {
            m_FinalScan     = done;
            m_NextScan      = now + ScanInterval;
            auto generation = m_Hooks.AssetGeneration();
            if (generation != m_AssetGeneration)
            {
                m_Project.KnownAssets.reset();
                m_AssetGeneration = generation;
            }
            m_Scan = m_Hooks.StartScan(m_Project);
        }
        if (m_Scan.valid() && CollectScan(now) && m_FinalScan)
        {
            m_FinalScan = false;
            Result result;
            try
            {
                result = m_Work.get();
            }
            catch (const std::exception& ex)
            {
                result.Output = ex.what();
            }
            FirstError.clear();
            m_Errors = 0;
            if (!result.Success)
            {
                m_Errors = std::max(1u, result.ErrorCount);
                for (auto& d : result.Diagnostics)
                    if (d.Severity == "error")
                    {
                        if (d.Code == "SDK")
                        {
                            FirstError = d.Message.substr(0, d.Message.find(": "));
                            break;
                        }
                        FirstError = d.File.filename().u8string() + "(" + std::to_string(d.Line) + ") " + d.Code + " " +
                                     d.Message;
                        break;
                    }
                if (FirstError.empty())
                    FirstError = result.Output.empty() ? "Script build failed" :
                                                         result.Output.substr(0, result.Output.find('\n'));
            }
            else
            {
                if (!m_Dirty)
                    Remember(m_Project, m_Inputs);
                m_Reload = !m_Dirty || !automatic;
            }
            m_Hooks.Report(result);
        }
        if (m_DebugWait || (!Building() && automatic && m_Dirty && (!m_Auto || now >= m_Due)))
            Rebuild();
        m_Auto = automatic;
        if (m_Reload)
            Load();
        if (m_AttachReady && !playing)
        {
            m_AttachReady = false;
            m_Pending.erase(std::remove_if(m_Pending.begin(), m_Pending.end(), [](auto& attach) { return attach(); }),
                            m_Pending.end());
        }
        if (m_Wait && !m_DebugWait && !Building() && !(automatic && m_Dirty) && !playing)
        {
            m_Wait = false;
            return !m_Errors;
        }
        return false;
    }
    std::string ScriptSession::Status() const
    {
        if (!m_Enabled)
            return {};
        if (m_DebugWait)
            return "Waiting for debugger to resume before building scripts";
        if (m_Wait)
            return "Compiling scripts (Play waiting)";
        if (Building() || (m_Dirty && m_Auto))
            return "Compiling scripts...";
        if (m_Errors && FirstError.rfind(".NET SDK ", 0) == 0)
            return FirstError;
        if (m_Errors)
            return std::to_string(m_Errors) + (m_Errors == 1 ? " script error" : " script errors");
        if (m_Reload)
            return "Scripts built - reload pending";
        return m_Dirty ? "Scripts out of date" : "Scripts up to date";
    }
    bool ScriptSession::Launch(const std::string&                                   editor,
                               const std::string&                                   custom,
                               const Path&                                          file,
                               int                                                  line,
                               int                                                  column,
                               const Path&                                          root,
                               const std::function<bool(std::vector<std::string>)>& launcher)
    {
        if (line == 0)
        {
            if (editor == "VS Code")
                return launcher({"code", "-r", root.u8string()});
            if (editor == "Visual Studio")
                return launcher({"devenv", file.u8string()});
            if (editor == "Rider")
                return launcher({"rider", file.u8string()});
        }
        return launcher(Command(editor, custom, file, line, column, root));
    }
    std::vector<std::string> ScriptSession::Command(const std::string& editor,
                                                    const std::string& custom,
                                                    const Path&        file,
                                                    int                line,
                                                    int                column,
                                                    const Path&        root)
    {
        auto path = file.u8string(), project = root.u8string(), row = std::to_string(line),
             col = std::to_string(column);
        if (editor == "VS Code")
            return {"code", "-r", "-g", path + ":" + row + ":" + col, project};
        if (editor == "Visual Studio")
            return {"devenv", "/Edit", path, "/Command", "Edit.Goto " + row};
        if (editor == "Rider")
            return {"rider", project, "--line", row, "--column", col, path};
        std::vector<std::string>                 args;
        std::string                              word;
        bool                                     quoted = false, started = false;
        const std::map<std::string, std::string> tokens = {
            {"{file}", path}, {"{line}", row}, {"{column}", col}, {"{project}", project}};
        for (size_t i = 0; i < custom.size(); ++i)
        {
            char ch = custom[i];
            if (!quoted && (ch == ' ' || ch == '\t'))
            {
                if (started)
                    args.push_back(word);
                started = false;
                word.clear();
                continue;
            }
            started = true;
            if (ch == '"')
                quoted = !quoted;
            else if (ch == '\\' && custom[i + 1] == '"')
            {
                word += '"';
                ++i;
            }
            else if (ch == '{')
            {
                auto token = tokens.find(custom.substr(i, custom.find('}', i) - i + 1));
                if (token != tokens.end())
                {
                    word += token->second;
                    i += token->first.size() - 1;
                }
                else
                    word += ch;
            }
            else
                word += ch;
        }
        if (quoted)
            return {};
        if (started)
            args.push_back(word);
        return args;
    }
} // namespace Kans
