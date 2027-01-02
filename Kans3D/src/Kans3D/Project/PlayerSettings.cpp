#include "kspch.h"
#include "PlayerSettings.h"
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileTrace.h"
#include "Kans3D/Core/Log/Log.h"

namespace Kans::Player
{
    namespace fs = std::filesystem;
    namespace
    {
        unsigned Positive(std::string_view value, unsigned limit)
        {
            unsigned   result = 0;
            const auto end    = value.data() + value.size();
            auto       parsed = std::from_chars(value.data(), end, result);
            if (parsed.ec != std::errc() || parsed.ptr != end || !result || result > limit)
                throw std::invalid_argument("Invalid number: " + std::string(value));
            return result;
        }
    } // namespace

    Options Parse(const std::vector<std::string>& args)
    {
        Options result;
        for (size_t i = 0; i < args.size(); ++i)
        {
            const auto& key   = args[i];
            auto        value = [&]() -> const std::string& {
                if (++i == args.size() || args[i].empty() || args[i].compare(0, 2, "--") == 0)
                    throw std::invalid_argument("Missing value for " + key);
                return args[i];
            };
            if (key == "--project" || (key.compare(0, 2, "--") != 0 && IsProjectFileName(fs::u8path(key))))
            {
                if (!result.Project.empty())
                    throw std::invalid_argument("Choose one project");
                result.Project = fs::u8path(key == "--project" ? value() : key);
            }
            else if (key == "--shader-library")
            {
                if (!result.ShaderLibraryFile.empty())
                    throw std::invalid_argument("Choose one shader library");
                result.ShaderLibraryFile = fs::u8path(value());
            }
            else if (key == "--profile")
                result.Profile = true;
            else if (key == "--scene")
                result.Scene = fs::u8path(value());
            else if (key == "--log" || key == "--export-log")
            {
                result.ExportLog = key == "--export-log";
                result.LogFile   = fs::u8path(value());
            }
            else if (key == "--trace-files")
                result.TraceFiles = true;
            else if (key == "--input")
                result.InputFile = fs::u8path(value());
            else if (key == "--exit-after-frames")
                result.Frames = Positive(value(), UINT32_MAX);
            else if (key == "--windowed" || key == "--fullscreen")
            {
                if (result.Mode)
                    throw std::invalid_argument("Choose one window mode");
                result.Mode = key == "--windowed" ? GameWindowMode::Windowed : GameWindowMode::Fullscreen;
            }
            else if (key == "--resolution")
            {
                const std::string_view size  = value();
                auto                   split = size.find_first_of("xX");
                if (split == size.npos)
                    throw std::invalid_argument("Expected a resolution like 1280x720");
                result.Resolution =
                    glm::uvec2(Positive(size.substr(0, split), 16384), Positive(size.substr(split + 1), 16384));
            }
            else
                throw std::invalid_argument("Unknown option " + key);
        }
        return result;
    }

    fs::path FindProject(const Options& options, const fs::path& executableDirectory)
    {
        auto path = options.Project.empty() ? executableDirectory : fs::absolute(options.Project);
        if (fs::is_regular_file(path) && IsProjectFileName(path))
            return path;
        auto found = FindProjectFile(path);
        if (auto error = std::get_if<AssetError>(&found))
            throw std::runtime_error("Cannot find project in " + path.u8string() + ". " + error->Message);
        return std::get<fs::path>(found);
    }

    fs::path UserDirectory(const std::string& name)
    {
        if (!IsValidProjectName(name))
            throw std::invalid_argument("Invalid project name");
#ifdef _WIN32
        if (auto root = _wgetenv(L"LOCALAPPDATA"); root && *root)
            return fs::path(root) / fs::u8path(name);
#else
        if (auto root = std::getenv("XDG_DATA_HOME"); root && fs::path(root).is_absolute())
            return fs::path(root) / name;
        if (auto home = std::getenv("HOME"); home && *home)
            return fs::path(home) / ".local/share" / name;
#endif
        throw std::runtime_error("Cannot find the user data folder");
    }

    Settings Resolve(const ProjectFile& project, const fs::path& file, const Options& options)
    {
        Settings result {project.WindowMode, project.GameResolution};
        if (fs::exists(file))
        {
            std::ifstream input(file);
            if (input)
                FileTrace::Opened(file);
            if (!input)
                throw std::runtime_error("Cannot read " + file.u8string());
            try
            {
                const YAML::Node node   = YAML::Load(input);
                const auto       mode   = node["WindowMode"].as<unsigned>();
                const auto       width  = node["Width"].as<unsigned>();
                const auto       height = node["Height"].as<unsigned>();
                if (mode > 2 || !width || !height || width > 16384 || height > 16384)
                    throw YAML::BadConversion(node.Mark());
                result = {
                    GameWindowMode(mode), {width, height}, node["Monitor"].as<unsigned>(), node["VSync"].as<bool>()};
                result.ExplicitResolution = true;
            }
            catch (const YAML::Exception& e)
            {
                input.close();
                auto bad = file;
                bad += ".bad";
                while (fs::exists(bad))
                    bad += ".bad";
                fs::rename(file, bad);
                CORE_WARN("Damaged settings moved to {}. Using project defaults. {}", bad.u8string(), e.what());
            }
        }
        return result.WithOverrides(options);
    }

    void Settings::Save(const fs::path& file) const
    {
        fs::create_directories(file.parent_path());
        auto temporary = file;
        temporary += ".tmp-" + SourceAssetID::Generate().ToString();
        struct Cleanup
        {
            fs::path File;
            ~Cleanup()
            {
                std::error_code ec;
                fs::remove(File, ec);
            }
        } cleanup {temporary};
        std::ofstream out(temporary);
        if (out)
            FileTrace::Opened(temporary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << "WindowMode: " << unsigned(Mode) << "\nWidth: " << Size.x << "\nHeight: " << Size.y
            << "\nMonitor: " << Monitor << "\nVSync: " << std::boolalpha << VSync << "\n";
        out.close();
        std::error_code error;
        RenameWithRetry(temporary, file, error);
        if (error)
            throw fs::filesystem_error("Save player settings", temporary, file, error);
    }
} // namespace Kans::Player
