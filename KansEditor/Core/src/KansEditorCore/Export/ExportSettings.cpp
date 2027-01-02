#include "kspch.h"
#include "ExportSettings.h"
#include <charconv>
#include <fstream>
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/ProjectYaml.h"
namespace Kans
{
    namespace fs = std::filesystem;

    std::array<uint16_t, 4> ExportSettings::VersionNumbers() const
    {
        std::array<uint16_t, 4> parts {};
        auto                    current = Version.data();
        auto                    end     = current + Version.size();
        for (size_t i = 0; i < parts.size(); ++i)
        {
            auto parsed = std::from_chars(current, end, parts[i]);
            if (parsed.ec != std::errc {})
                break;
            if (parsed.ptr == end && i >= 2)
                return parts;
            if (parsed.ptr == end || *parsed.ptr != '.')
                break;
            current = parsed.ptr + 1;
        }
        throw std::runtime_error("Use three or four version numbers from 0 to 65535");
    }

    void ExportSettings::Validate() const
    {
        if (!IsValidProjectName(Name) ||
            std::count_if(Name.begin(), Name.end(), [](unsigned char c) { return (c & 192) != 128; }) > 100 ||
            fs::u8path(Name).u8string() != Name)
            throw std::runtime_error("Choose a valid game name of up to 100 characters");
        VersionNumbers();
        Splash.Validate();
        for (const auto* path : {&Icon, &StartupScene, &Splash.Picture})
            if (path->has_root_path() || path->generic_u8string().find_first_of(":\\") != std::string::npos ||
                std::find(path->begin(), path->end(), "..") != path->end())
                throw std::runtime_error("Choose a file inside the project: " + path->u8string());
        if (!Development && !Encrypt)
            throw std::runtime_error("Release games require encryption");
        if (Scripts != ScriptBackend::CoreCLR && Scripts != ScriptBackend::NativeAot)
            throw std::runtime_error("Choose CoreCLR or NativeAot");
    }

    ExportSettings ExportSettings::Load(const fs::path& root, const ProjectFile& project)
    {
        ExportSettings value;
        value.Name            = project.Name;
        value.RunInBackground = project.RunInBackground;
        auto file             = root / "Export.yaml";
        if (!fs::exists(file))
            return value;
        try
        {
            std::ifstream stream(file, std::ios::binary);
            stream.exceptions(std::ios::badbit);
            const auto docs = YAML::LoadAll(stream);
            if (docs.size() != 1 || !docs.front().IsMap())
                throw std::runtime_error("Expected one settings map");
            const YAML::Node node = docs.front();
            YamlFields::Check(node,
                              {"FormatVersion",
                               "Name",
                               "Version",
                               "Icon",
                               "StartupScene",
                               "Configuration",
                               "Scripts",
                               "Encrypt",
                               "RunInBackground",
                               "Splash"});
            if (node["FormatVersion"].as<std::string>() != "1")
                throw std::runtime_error("Unsupported export settings version");
            auto field = [&](const char* key, const std::string& fallback) {
                if (!node[key])
                    return fallback;
                if (!node[key].IsScalar())
                    throw std::runtime_error(std::string("Invalid ") + key);
                return node[key].Scalar();
            };
            value.Name         = field("Name", value.Name);
            value.Version      = field("Version", value.Version);
            value.Icon         = fs::u8path(field("Icon", ""));
            value.StartupScene = fs::u8path(field("StartupScene", ""));
            auto config        = field("Configuration", "Release");
            if (config != "Release" && config != "Development")
                throw std::runtime_error("Choose Development or Release");
            value.Development = config == "Development";
            auto backend      = field("Scripts", "CoreCLR");
            if (backend != "CoreCLR" && backend != "NativeAot")
                throw std::runtime_error("Choose CoreCLR or NativeAot");
            value.Scripts = backend == "CoreCLR" ? ScriptBackend::CoreCLR : ScriptBackend::NativeAot;
            if (node["Encrypt"])
                value.Encrypt = node["Encrypt"].as<bool>();
            if (node["RunInBackground"])
                value.RunInBackground = node["RunInBackground"].as<bool>();
            value.Splash = SplashSettings::Load(node["Splash"]);
            value.Validate();
            return value;
        }
        catch (const std::exception& error)
        {
            throw std::runtime_error(file.u8string() + ": " + error.what());
        }
    }

    void ExportSettings::Save(const fs::path& root) const
    {
        Validate();
        YAML::Node node;
        node["FormatVersion"]   = 1;
        node["Name"]            = Name;
        node["Version"]         = Version;
        node["Icon"]            = Icon.generic_u8string();
        node["StartupScene"]    = StartupScene.generic_u8string();
        node["Configuration"]   = Development ? "Development" : "Release";
        node["Scripts"]         = Scripts == ScriptBackend::CoreCLR ? "CoreCLR" : "NativeAot";
        node["Encrypt"]         = Encrypt;
        node["RunInBackground"] = RunInBackground;
        node["Splash"]          = Splash.Save();
        YAML::Emitter out;
        out << node;
        if (auto error = ProjectYaml::Save(root / "Export.yaml", out))
            throw std::runtime_error(error->Message);
    }
} // namespace Kans
