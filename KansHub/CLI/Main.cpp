#include <iostream>
#include "CliProgress.h"
#include "Engines/Internal.h"

namespace Kans::Hub
{
    namespace
    {
        constexpr auto Help = R"(KansHubCLI [--json] [--home FOLDER] [--control FILE] COMMAND
  installed [verify]               List versions and optionally hash every file
  locate FOLDER [SOURCE_ID]        Register a distribution or source build
  remove ID                        Unregister a local build or delete a Hub installation
  base [HTTPS_URL]                 Show or change the release address
  available                        Check the signed versions list
  install ID PARENT [COMPONENT...] Install in a new subfolder
  repair ID [COMPONENT...]         Reinstall current or specified components
  projects                         List projects
  templates FOLDER                 List project templates
  new TEMPLATE PARENT NAME         Create and add a project
  add PROJECT                      Register a project file or folder
  forget PROJECT_FILE              Remove from the list only
  open PROJECT [ID]                Open with the matching or chosen engine
  pause FILE | cancel FILE | resume FILE
Use the same control file as the running command. Resume clears the signal.
Repeat the install or repair command to continue saved downloads.
Progress goes to stderr. Exit 0 success, 2 usage, 3 invalid data, 4 file error,
5 busy, 6 paused, 7 cancelled, 8 network, 9 space.)";

        Json Describe(const Version& version)
        {
            return {{"id", version.Id},
                    {"folder", version.Folder.u8string()},
                    {"managed", version.Managed},
                    {"components", version.Components},
                    {"preservedFolder", version.PreservedFolder.u8string()},
                    {"problem", version.Problem}};
        }

        Json Run(Names args, bool json)
        {
            fs::path home, control;
            Names    words;
            for (size_t i = 0; i < args.size(); ++i)
            {
                auto arg = args[i];
                if (arg == "--json")
                    continue;
                if (arg == "--home" || arg == "--control")
                {
                    if (++i == args.size() || args[i].empty())
                        throw Error(Code::Usage, "Missing value for " + arg);
                    (arg == "--home" ? home : control) = fs::u8path(args[i]);
                }
                else
                    words.push_back(arg);
            }
            if (words.empty() || words[0] == "--help" || words[0] == "help")
                return Help;
            auto command = words.front();
            words.erase(words.begin());
            auto    count = words.size();
            auto    path  = [&](size_t i) { return fs::u8path(words.at(i)); };
            Library library(home);
            library.Warning = [](const std::string& message) { std::cerr << message << "\n"; };
            CliProgress reporter;
            auto        progress = [&](const Progress& info) {
                if (!control.empty() && fs::exists(control))
                {
                    auto signal = Read(control);
                    if (signal == "pause")
                        return Action::Pause;
                    if (signal == "cancel")
                        return Action::Cancel;
                    throw Error(Code::Usage, "Expected pause or cancel in control file");
                }
                reporter.Write(std::cerr, json, info);
                return Action::Continue;
            };
            Json result = Json::array();
            if (command == "installed" && (!count || (count == 1 && words[0] == "verify")))
            {
                for (const auto& version : library.Installed(count == 1))
                    result.push_back(Describe(version));
                return result;
            }
            if (command == "locate" && (count == 1 || count == 2))
                return Describe(library.Locate(path(0), count == 2 ? words[1] : ""));
            if (command == "base" && count <= 1)
            {
                if (count)
                    library.SetBase(words[0]);
                return library.Base();
            }
            if (command == "available" && !count)
                return library.Available(progress);
            if (command == "install" && count >= 2)
                return Describe(library.Install(words[0], path(1), Names(words.begin() + 2, words.end()), progress));
            if (command == "repair" && count >= 1)
                return Describe(library.Repair(words[0], Names(words.begin() + 1, words.end()), progress));
            if (command == "projects" && !count)
            {
                for (const auto& item : library.Projects())
                    result.push_back({{"file", item.File.u8string()},
                                      {"name", item.Name},
                                      {"engine", item.Engine},
                                      {"picture", item.Picture.u8string()},
                                      {"lastOpened", item.LastOpened},
                                      {"missing", item.Missing},
                                      {"problem", item.Problem}});
                return result;
            }
            if (command == "templates" && count == 1)
                return library.Templates(path(0));
            if (command == "new" && count == 3)
                return library.Create(path(0), path(1), words[2]).u8string();
            if (command == "open" && (count == 1 || count == 2))
                return library.Open(path(0), count == 2 ? words[1] : "").u8string();
            if (count != 1)
                throw Error(Code::Usage, Help);
            if (command == "add")
                library.Add(path(0));
            else if (command == "forget")
                library.Forget(path(0));
            else if (command == "remove")
                return {{"ok", true}, {"preservedFolder", library.Remove(words[0], progress).u8string()}};
            else if (command == "pause" || command == "cancel" || command == "resume")
            {
                if (fs::exists(path(0)) && Read(path(0)) != "pause" && Read(path(0)) != "cancel")
                    throw Error(Code::Usage, "Choose a dedicated control file");
                if (command == "resume")
                    fs::remove(path(0));
                else
                    Write(path(0), command);
            }
            else
                throw Error(Code::Usage, Help);
            return {{"ok", true}};
        }
    } // namespace
} // namespace Kans::Hub

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    using namespace Kans::Hub;
    bool json = false;
    try
    {
        Names args;
        for (int i = 1; i < argc; ++i)
        {
            args.push_back(fs::path(argv[i]).u8string());
            json |= args.back() == "--json";
        }
        const auto result = Run(std::move(args), json);
        if (!json && result.is_string())
            std::cout << result.get<std::string>() << '\n';
        else
            std::cout << result.dump(json ? -1 : 2) << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        const auto failure = dynamic_cast<const Error*>(&error);
        const int  code    = int(failure ? failure->Reason : Code::Io);
        if (json)
            std::cout << Json {{"error", error.what()}, {"code", code}}.dump(
                             -1, ' ', false, Json::error_handler_t::replace)
                      << '\n';
        else
            std::cerr << error.what() << '\n';
        return code;
    }
}
