#include "Distribution.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#ifndef _WIN32
#include <unistd.h>
#endif
#include <fstream>
#include <yaml-cpp/yaml.h>

namespace Kans::Hub::Distribution
{
    fs::path Editor(const fs::path& root)
    {
#ifdef _WIN32
        return root / "KansEditor.exe";
#else
        return root / "KansEditor";
#endif
    }

    void ValidateEditor(const fs::path& root)
    {
        const auto program = Editor(root);
        if (!fs::is_regular_file(program))
            throw Error(Code::Invalid, "Editor is missing in " + root.u8string());
#ifndef _WIN32
        if (access(program.c_str(), X_OK) != 0)
            throw Error(Code::Invalid, "Cannot execute " + program.u8string());
#endif
        if (!KansFileSystem::IsEditorRoot(root))
            throw Error(Code::Invalid, "Expected Resources and KansEditor.ini in " + root.u8string());
    }

    std::string VersionFile(const fs::path& root)
    {
        std::ifstream input(root / "version");
        std::string   id;
        if (!std::getline(input, id))
            throw Error(Code::Invalid, "Missing or empty version file in " + root.u8string());
        if (!id.empty() && id.back() == '\r')
            id.pop_back();
        if (id.find_first_not_of(" \t") == std::string::npos)
            throw Error(Code::Invalid, "Invalid version in " + root.u8string());
        return id;
    }

    std::string ProjectVersion(const fs::path& file)
    {
        std::ifstream input(file);
        if (!input)
            throw Error(Code::Io, "Cannot read " + file.u8string());
        const YAML::Node data = YAML::Load(input);
        return data["EngineVersion"] ? data["EngineVersion"].as<std::string>() : "";
    }
} // namespace Kans::Hub::Distribution
