#include <fstream>
#include <sstream>
#include <string_view>
#include "Kans3D/Project/ProjectFile.h"
#include "Distribution.h"
#include "Internal.h"
#include "Paths.h"

namespace Kans::Hub
{
    std::string Read(const fs::path& file)
    {
        std::ifstream input(Absolute(file), std::ios::binary);
        if (!input)
            throw Error(Code::Io, "Cannot read " + file.u8string());
        input.exceptions(std::ios::badbit);
        return {std::istreambuf_iterator<char>(input), {}};
    }

    void Write(const fs::path& file, const std::string& bytes, bool replace)
    {
        auto temp = file;
        if (replace)
            temp += "." + SourceAssetID::Generate().ToString();
        auto start   = reinterpret_cast<const std::byte*>(bytes.data());
        auto written = WriteProductFile(temp, {start, start + bytes.size()});
        if (auto failure = std::get_if<AssetError>(&written))
            throw Error(Code::Io, failure->Message);
        if (replace)
        {
            auto moved = ReplaceProductCatalog(temp, file);
            if (auto failure = std::get_if<AssetError>(&moved))
            {
                fs::remove(temp);
                throw Error(Code::Io, failure->Message);
            }
        }
    }

    Scope<ProductStoreLock> Lock(const fs::path& file, bool transient)
    {
        fs::create_directories(file.parent_path());
        bool busy = false;
        auto lock = ProductStoreLock::Acquire(file, &busy, transient);
        if (auto failure = std::get_if<AssetError>(&lock))
            throw Error(busy ? Code::Busy : Code::Io,
                        busy ? "Another Hub is using " + file.u8string() : failure->Message);
        return std::move(std::get<Scope<ProductStoreLock>>(lock));
    }

    Json State(const fs::path& home)
    {
        auto file = home / "hub.json";
        auto data = fs::exists(file) ? Json::parse(Read(file)) : Json {{"versions", Json::object()}};
        if (!data.at("versions").is_object())
            throw Error(Code::Invalid, "Invalid version records in " + file.u8string());
        return data;
    }

    void Save(const fs::path& home, const Json& data) { Write(home / "hub.json", data.dump(2)); }

    Version Inspect(const std::string& id, const Json& row, bool verify)
    {
        Version result;
        result.Id = id;
        try
        {
            result.ReleaseId   = row.value("release", id);
            result.Folder      = fs::u8path(row.at("folder").get<std::string>());
            result.Managed     = row.contains("token");
            result.Components  = row.at("components").get<Names>();
            const auto& folder = result.Folder;
            Distribution::ValidateEditor(folder);
            if (!row.value("source", false) && Distribution::VersionFile(folder) != result.Release())
                throw Error(Code::Invalid, "Version file does not match " + id);
            if (result.Managed)
            {
                if (Read(folder / ".kans-hub") != row.at("token").get<std::string>())
                    throw Error(Code::Invalid, "Installation marker does not match " + id);
                for (const auto& [name, file] : row.at("files").items())
                {
                    const auto path = Absolute(folder / fs::u8path(name));
                    if (!fs::is_regular_file(path) || fs::file_size(path) != file.at("size").get<uint64_t>() ||
                        (verify && HashFile(path) != file.at("sha256").get<std::string>()))
                        throw Error(Code::Invalid, "Missing or damaged file " + path.u8string());
                }
            }
        }
        catch (const std::exception& error)
        {
            result.Problem = error.what();
        }
        return result;
    }

    std::vector<Version> Library::Installed(bool verify) const
    {
        const auto           data = State(Home);
        std::vector<Version> versions;
        for (const auto& [id, row] : data.at("versions").items())
            versions.push_back(Inspect(id, row, verify));
        return versions;
    }

    Version Library::Locate(const fs::path& folder, std::string sourceId) const
    {
        return Register(folder, std::move(sourceId), false);
    }

    Version Library::Discover(const fs::path& folder, std::string fallback) const
    {
        Distribution::ValidateEditor(folder);
        if (fs::exists(folder / "version"))
            fallback.clear();
        else if (fs::exists(folder / "KansSource.paths"))
        {
            // Older path files have no release. Keep the folder label instead of guessing a version.
            std::istringstream         source(Read(folder / "KansSource.paths"));
            constexpr std::string_view prefix = "EngineVersion=";
            for (std::string line; std::getline(source, line);)
                if (line.compare(0, prefix.size(), prefix) == 0)
                {
                    if (line.back() == '\r')
                        line.pop_back();
                    fallback = line.substr(prefix.size());
                    if (fallback.empty())
                        throw Error(Code::Invalid, "Missing source engine version in " + folder.u8string());
                    break;
                }
        }
        return Register(folder, std::move(fallback), true);
    }

    Version Library::Register(const fs::path& folder, std::string sourceId, bool discover) const
    {
        auto       lock    = Lock(Home / "hub.lock");
        auto       data    = State(Home);
        const auto path    = Absolute(fs::canonical(Absolute(folder)));
        const auto journal = Home / "install.json";
        if (fs::exists(journal))
        {
            const auto change = Json::parse(Read(journal));
            for (const auto& generation : change.at("generations"))
                if (generation.contains("folder") && fs::u8path(generation.at("folder").get<std::string>()) == path)
                    throw Error(Code::Invalid, "Finish the interrupted installation before locating this folder");
        }
        const bool source = !sourceId.empty();
        auto       id     = source ? sourceId : Distribution::VersionFile(path);
        if (id.empty())
            throw Error(Code::Invalid, "Missing engine version");
        auto&       versions = data.at("versions");
        std::string obsolete;
        for (const auto& [other, record] : versions.items())
        {
            std::error_code ec;
            if (!fs::equivalent(fs::u8path(record.value("folder", "")), path, ec))
                continue;
            if (!discover)
                throw Error(Code::Invalid, "Already registered as " + other);
            // Older Hubs stored either the folder name or their own numeric release.
            const auto previous = record.value("release", other);
            const bool numeric  = CompareProjectVersion(previous, id) != ProjectVersion::Unordered;
            if (source && record.value("source", false) && !record.contains("token") && previous != id &&
                (other == path.filename().u8string() || (numeric && record.value("automatic", true))) &&
                fs::exists(path / "KansSource.paths"))
                obsolete = other;
            else
                return Inspect(other, record, false);
            break;
        }
        if (!obsolete.empty())
            versions.erase(obsolete);

        const auto release = id;
        if (versions.contains(id))
        {
            const auto& old = versions.at(id);
            if (old.contains("token") || fs::exists(fs::u8path(old.at("folder").get<std::string>())))
            {
                if (!discover)
                    throw Error(Code::Invalid, "Already registered version " + id);
                const auto label = release + (source ? " (source)" : " (installed)");
                id               = label;
                for (size_t copy = 2; versions.contains(id); ++copy)
                    id = label + " " + std::to_string(copy);
            }
            else
                Distribution::ValidateEditor(path);
        }
        auto& row = versions[id];
        row       = {{"folder", path.u8string()}, {"components", Names {"engine"}}, {"source", source}};
        if (source && !discover)
            row["automatic"] = false;
        if (id != release)
            row["release"] = release;
        auto version = Inspect(id, row, false);
        Save(Home, data);
        return version;
    }
} // namespace Kans::Hub
