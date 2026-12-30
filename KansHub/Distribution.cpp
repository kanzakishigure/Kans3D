#include "Distribution.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Project/ProjectSelection.h"
#ifndef _WIN32
#include <unistd.h>
#endif
#include <fstream>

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
        if (const auto first = id.find_first_not_of(" \t"); first != id.npos && id[first] == '{')
        {
            // Older releases used a single unquoted token in braces, including Windows GUIDs.
            // Keep the original spelling for exact project matches, even on a case-sensitive host.
            const auto last = id.find_last_not_of(" \t");
            if (last > first + 1 && id[last] == '}' && id.find_first_of("{}[]\":, \t", first + 1) == last)
                return id;

            input.clear();
            input.seekg(0);
            const auto data = Json::parse(input, nullptr, false);
            if (!data.contains("version") || !data.at("version").is_string())
                throw Error(Code::Invalid, "Invalid version file in " + root.u8string());
            id = data.at("version").get<std::string>();
        }
        if (id.find_first_not_of(" \t") == std::string::npos)
            throw Error(Code::Invalid, "Invalid version in " + root.u8string());
        return id;
    }

    std::string ProjectVersion(const fs::path& file)
    {
        const auto loaded = ReadProject(file, ProjectRead::Version);
        if (const auto* error = std::get_if<AssetError>(&loaded))
            throw Error(error->Code == AssetErrorCode::IoError ? Code::Io : Code::Invalid, error->Message);
        return std::get<ProjectFile>(loaded).SavedEngineVersion;
    }
} // namespace Kans::Hub::Distribution
