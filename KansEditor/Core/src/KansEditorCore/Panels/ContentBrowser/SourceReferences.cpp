#include <algorithm>
#include <fstream>
#include <sstream>
#include <nlohmann/json.hpp>
#include "Kans3D/Core/Log/Log.h"
#include "AssetFileOperations.h"
#include "BrowserModel.h"

namespace Kans::Browser
{
    namespace
    {
        using Paths = std::vector<fs::path>;

        std::string DecodeUri(const std::string& uri)
        {
            std::string result;
            for (size_t i = 0; i < uri.size(); ++i)
            {
                if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit((unsigned char)uri[i + 1]) &&
                    std::isxdigit((unsigned char)uri[i + 2]))
                {
                    result += char(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
                    i += 2;
                }
                else
                    result += uri[i];
            }
            return result;
        }

        // Read even unused libraries, buffers and images. Importers can discard them during discovery.
        Paths References(const fs::path&                 file,
                         const SourceAssetMetadata&      source,
                         const fs::path&                 root,
                         const ImporterRegistry&         importers,
                         const EditorAssetImportService& service)
        {
            const auto extension = Lowercase(file.extension().u8string());
            Paths      paths;
            if (extension != ".mtl" && extension != ".obj" && extension != ".gltf")
            {
                const auto  resolved = importers.Resolve(file, source.Import.Importer);
                const auto* entry    = std::get_if<RegisteredImporter>(&resolved);
                if (!entry || entry->Name != "ModelImporter")
                    return paths;
                if (source.sourceAssetID.IsValid())
                    if (const auto build = service.PublishedBuild(source.sourceAssetID))
                    {
                        if (build->Bindings)
                        {
                            for (const auto& entry : build->Bindings->Sources)
                                paths.push_back(file.parent_path() / fs::u8path(entry.first));
                            for (const auto& entry : build->Bindings->Products)
                                paths.push_back(file.parent_path() / fs::u8path(entry.first));
                        }
                        else
                            for (const auto& input : service.GetKnownSources())
                                if (input.Exists && input.sourceAssetID != source.sourceAssetID &&
                                    build->Files.count(input.sourceAssetID))
                                    paths.push_back(service.ResolveSourcePath(input.Path));
                        return paths;
                    }
                ImportContext context;
                context.SourceID   = source.sourceAssetID;
                context.SourceFile = file;
                context.Settings   = source.Import.Settings;
                context.AssetRoot  = root;
                context.Target     = EditorAssetTarget;
                auto found         = entry->Importer->DiscoverInputs(context);
                if (const auto* inputs = std::get_if<ImportInputs>(&found))
                {
                    paths = inputs->SourceFiles;
                    paths.insert(paths.end(), inputs->ProductSources.begin(), inputs->ProductSources.end());
                }
                else
                    CORE_WARN(
                        "Cannot check references in {}: {}", file.u8string(), std::get<AssetError>(found).Message);
                return paths;
            }
            std::ifstream stream(file);
            if (!stream)
                throw std::runtime_error("Cannot read " + file.u8string());
            if (extension == ".gltf")
            {
                const auto document = nlohmann::json::parse(stream, nullptr, false);
                if (document.is_discarded())
                    CORE_WARN("Cannot check references in invalid glTF {}", file.u8string());
                for (const auto* field : {"images", "buffers"})
                    if (document.contains(field))
                        for (const auto& item : document.at(field))
                            if (item.contains("uri") && item.at("uri").is_string())
                            {
                                const auto uri = item.at("uri").get<std::string>();
                                if (uri.rfind("data:", 0) != 0)
                                    paths.push_back(file.parent_path() / fs::u8path(DecodeUri(uri)));
                            }
                return paths;
            }
            std::string line;
            while (std::getline(stream, line))
            {
                std::istringstream words(line.substr(0, line.find('#')));
                std::string        key, name;
                words >> key;
                key = Lowercase(key);
                if (key != "mtllib" && key.rfind("map_", 0) != 0 && key != "bump" && key != "disp" && key != "norm" &&
                    key != "decal" && key != "refl")
                    continue;
                std::getline(words >> std::ws, name);
                name.erase(name.find_last_not_of(" \r\t") + 1);
                std::replace(name.begin(), name.end(), '\\', '/');
                // A map can have options before its path and a library line can name several files.
                auto add = [&](std::string value) {
                    if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
                        value = value.substr(1, value.size() - 2);
                    auto            path = file.parent_path() / fs::u8path(value);
                    std::error_code error;
                    // Keep candidates even when the dependency arrives after this library was cached.
                    paths.push_back(path);
                    return fs::is_regular_file(path, error);
                };
                if (!add(name))
                {
                    if (key == "mtllib")
                    {
                        std::istringstream libraries(name);
                        while (libraries >> name)
                            add(name);
                    }
                    else
                        for (auto pos = name.find_first_of(" \t"); pos != name.npos;
                             pos      = name.find_first_of(" \t", pos + 1))
                            if (add(name.substr(pos + 1)))
                                break;
                }
            }
            return paths;
        }
    } // namespace

    std::optional<AssetError>
    AssetFileOperations::FindDropInputs(const Paths& items, const ImporterRegistry& importers, FileDrop& drop) const
    {
        try
        {
            Paths              models;
            std::set<fs::path> libraries;
            bool               needsInputs = false;
            auto               collect = [&](const fs::path& file) {
                const auto kind = KindOf(file, false);
                if ((kind == AssetKind::Texture || kind == AssetKind::Other || !importers.Supports(file)) &&
                    fs::is_regular_file(file))
                    needsInputs = true;
                if (kind == AssetKind::Model && fs::is_regular_file(file))
                    models.push_back(fs::absolute(file).lexically_normal());
                else if (Lowercase(file.extension().u8string()) == ".mtl")
                    libraries.insert(fs::absolute(file).lexically_normal());
            };
            for (const auto& path : items)
            {
                if (!fs::is_directory(path))
                    collect(path);
                else if (!IsWithin(path, AssetRoot()) && !m_Service->IsReadOnly(path))
                    for (fs::recursive_directory_iterator it(path), end; it != end; ++it)
                    {
                        if (fs::is_symlink(it->symlink_status()) || IsAssetSidecar(it->path())
#ifdef _MSC_VER
                            || it->symlink_status().type() == fs::file_type::junction
#endif
                        )
                            it.disable_recursion_pending();
                        else
                            collect(it->path());
                    }
            }
            // Only other dropped files need classifying as model inputs. The importer
            // will read a standalone model after it has been copied.
            if (!needsInputs)
                return {};
            for (size_t index = 0; index < models.size(); ++index)
            {
                const auto          file = models[index];
                SourceAssetMetadata source;
                if (IsWithin(file, AssetRoot()))
                    if (auto known = FindSource(file))
                        source = *known;
                for (auto input : References(file, source, file.parent_path(), importers, *m_Service))
                {
                    input = input.lexically_normal();
                    if (drop.ModelInputs.insert(input).second && libraries.count(input))
                        models.push_back(input);
                }
            }
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::IoError, error.what()};
        }
        return {};
    }

    std::variant<Paths, AssetError> AssetFileOperations::Related(const Paths& items, bool rename) const
    {
        if (auto failure = RequireIdle())
            return *failure;
        try
        {
            if (std::none_of(items.begin(), items.end(), [&](const fs::path& file) {
                    const auto kind      = KindOf(file, false);
                    const auto extension = Lowercase(file.extension().u8string());
                    return fs::is_directory(file) || extension == ".mtl" ||
                           (kind == AssetKind::Texture && extension != ".rendertexture") ||
                           (kind == AssetKind::Other && extension != ".cs" && extension != ".csproj") ||
                           (!rename && kind == AssetKind::Model);
                }))
                return Paths {};
            auto importers = m_Service->CreateImporters();
            if (auto* failure = std::get_if<AssetError>(&importers))
                return *failure;
            const auto                root = AssetRoot();
            std::map<fs::path, Paths> links;
            auto                      selected = [&](const fs::path& path) {
                return std::any_of(items.begin(), items.end(), [&](const auto& item) { return IsWithin(path, item); });
            };
            Paths queue;
            std::set<fs::path> broken;
            for (const auto& source : m_Service->GetKnownSources())
            {
                if (!source.Exists)
                    continue;
                const auto file = m_Service->ResolveSourcePath(source.Path);
                if (!IsWithin(file, root))
                    continue;
                if (selected(file))
                    queue.push_back(file);
                const auto extension = Lowercase(file.extension().u8string());
                const bool text      = extension == ".obj" || extension == ".mtl" || extension == ".gltf";
                if (!text && KindOf(file, false) != AssetKind::Model)
                    continue;
                if (!fs::is_regular_file(file))
                    continue;
                Paths      inputs;
                const auto read = [&] {
                    return References(file, source, root, std::get<ImporterRegistry>(importers), *m_Service);
                };
                if (!text)
                    inputs = read();
                else
                {
                    const auto time   = fs::last_write_time(file);
                    const auto size   = fs::file_size(file);
                    auto       cached = m_References.find(file);
                    if (cached == m_References.end() || cached->second.Time != time || cached->second.Size != size)
                        cached = m_References.insert_or_assign(file, ReferenceList {time, size, read()}).first;
                    inputs = cached->second.Paths;
                }
                for (auto path : inputs)
                {
                    path = path.lexically_normal();
                    if (!IsWithin(path, root) || !fs::is_regular_file(path))
                        continue;
                    if (rename)
                    {
                        // A relative path out through ".." still works after renaming its parent.
                        if (selected(path) && !selected(file))
                            broken.insert(file);
                        continue;
                    }
                    links[path].push_back(file);
                    links[file].push_back(path);
                }
            }
            if (rename)
                return Paths(broken.begin(), broken.end());
            std::set<fs::path> visited(queue.begin(), queue.end());
            for (size_t i = 0; i < queue.size(); ++i)
                for (const auto& path : links[queue[i]])
                    if (visited.insert(path).second)
                        queue.push_back(path);
            Paths related;
            for (const auto& file : visited)
                if (!selected(file))
                    related.push_back(file);
            return related;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::IoError, error.what()};
        }
    }

    std::variant<Paths, AssetError>
    AssetFileOperations::MoveTogether(const Paths& items, const fs::path& directory, const Paths& confirmed)
    {
        auto current = Related(items);
        if (auto* failure = std::get_if<AssetError>(&current))
            return *failure;
        if (std::get<Paths>(current) != confirmed || items.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "The related files changed. Review the move again."};
        Paths files = items;
        files.insert(files.end(), confirmed.begin(), confirmed.end());
        auto base = files.front().parent_path();
        for (const auto& file : files)
        {
            if (auto failure = CheckInside(file))
                return *failure;
            while (!IsWithin(file.parent_path(), base))
            {
                if (base == base.root_path())
                    return AssetError {AssetErrorCode::InvalidArgument, "The files have no common folder."};
                base = base.parent_path();
            }
        }
        Paths           targets;
        std::error_code ec;
        for (const auto& file : files)
        {
            auto target = directory / file.lexically_relative(base);
            if (auto failure = CheckInside(target))
                return *failure;
            if (IsWithin(directory, file) || fs::exists(target, ec) || ec)
                return AssetError {AssetErrorCode::DuplicatePath,
                                   "Cannot move to " + target.u8string() +
                                       (ec ? ": " + ec.message() : ". Choose another folder.")};
            targets.push_back(target);
        }
        for (const auto& target : targets)
        {
            fs::create_directories(target.parent_path(), ec);
            if (ec)
                return AssetError {AssetErrorCode::IoError, target.u8string() + ": " + ec.message()};
        }
        for (size_t i = 0; i < files.size(); ++i)
        {
            auto moved = MoveOne(files[i], targets[i]);
            if (auto* failure = std::get_if<AssetError>(&moved))
            {
                while (i)
                {
                    --i;
                    auto rollback = MoveOne(targets[i], files[i]);
                    if (auto* error = std::get_if<AssetError>(&rollback))
                        failure->Message += "\n" + error->Message;
                }
                auto refreshed = Refresh();
                if (auto* error = std::get_if<AssetError>(&refreshed))
                    failure->Message += "\n" + error->Message;
                return *failure;
            }
        }
        auto refreshed = Refresh();
        if (auto* failure = std::get_if<AssetError>(&refreshed))
            return *failure;
        return targets;
    }
} // namespace Kans::Browser
