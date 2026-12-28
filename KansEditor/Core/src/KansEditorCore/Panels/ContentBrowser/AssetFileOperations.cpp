#include "KansEditorCore/Panels/ContentBrowser/AssetFileOperations.h"
#include <set>
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"

namespace Kans::Browser
{
    namespace
    {
        fs::path Normal(const fs::path& path)
        {
            std::error_code error;
            auto            result = fs::weakly_canonical(path, error);
            return error ? path.lexically_normal() : result;
        }

        fs::path Sidecar(const fs::path& file) { return fs::path(file.native() + fs::path(".kmeta").native()); }

        AssetError Failure(AssetErrorCode code, std::string message) { return AssetError {code, std::move(message)}; }
    } // namespace

    fs::path AssetFileOperations::AssetRoot() const
    {
        return m_Service ? Normal(m_Service->GetConfig().AssetDirectory) : fs::path();
    }

    std::optional<AssetError> AssetFileOperations::RequireIdle() const
    {
        if (!m_Service)
            return Failure(AssetErrorCode::InvalidArgument, "The project is not open");
        auto snapshot = m_Service->GetSnapshot();
        if (const auto* error = std::get_if<AssetError>(&snapshot))
            return *error;
        if (std::get<EditorAssetImportSnapshot>(snapshot).State == EditorAssetImportState::Building)
            return Failure(AssetErrorCode::InvalidArgument, "An import is running; try again when it finishes");
        return std::nullopt;
    }

    std::optional<AssetError> AssetFileOperations::CheckInside(const fs::path& path) const
    {
        const auto root = AssetRoot();
        if (m_Service)
            for (const auto& [prefix, directory] : m_Service->GetContentMounts())
                if (IsWithin(Normal(path), directory))
                {
                    if (m_Service->IsReadOnly(Normal(path)))
                        return Failure(AssetErrorCode::InvalidArgument, "Plugin content is read-only");
                    return std::nullopt;
                }
        if (Normal(path) == root || !IsWithin(Normal(path), root))
            return Failure(AssetErrorCode::InvalidArgument, path.u8string() + " is not inside the asset folder");
        return std::nullopt;
    }

    std::optional<SourceAssetMetadata> AssetFileOperations::FindSource(const fs::path& file) const
    {
        if (!m_Service)
            return std::nullopt;
        const AssetPath logical = m_Service->LogicalSourcePath(Normal(file));
        auto            sources = m_Service->GetSources();
        if (const auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& source : *list)
                if (source.Exists && source.Path == logical)
                    return source;
        return std::nullopt;
    }

    std::vector<SourceAssetMetadata> AssetFileOperations::SourcesWithin(const fs::path& directory) const
    {
        std::vector<SourceAssetMetadata> result;
        if (!m_Service)
            return result;
        const auto root   = AssetRoot();
        const auto folder = Normal(directory);
        auto       sources = m_Service->GetSources();
        if (const auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& source : *list)
                if (source.Exists && IsWithin(m_Service->ResolveSourcePath(source.Path), folder))
                    result.push_back(source);
        return result;
    }

    std::variant<std::monostate, AssetError> AssetFileOperations::Refresh()
    {
        return m_Service->RefreshSources();
    }

    std::variant<std::monostate, AssetError> AssetFileOperations::MoveOne(const fs::path& from, const fs::path& to)
    {
        std::error_code error;
        if (fs::exists(to, error))
            return Failure(AssetErrorCode::DuplicatePath, to.filename().u8string() + " already exists");
        if (!fs::is_directory(from, error))
            if (const auto source = FindSource(from))
            {
                // The project moves the file and its sidecar together, with a journal.
                auto moved = m_Service->MoveSourceAsset(source->sourceAssetID, m_Service->LogicalSourcePath(Normal(to)));
                if (Moved && std::holds_alternative<std::monostate>(moved))
                    Moved(from, to);
                return moved;
            }
        // Folders keep the sidecars next to their files; a rescan then finds every
        // source at its new path with the same identity.
        RenameWithRetry(from, to, error);
        if (!error && !fs::is_directory(to) && fs::exists(Sidecar(from)))
            RenameWithRetry(Sidecar(from), Sidecar(to), error);
        if (error)
            return Failure(AssetErrorCode::IoError, "Cannot move " + from.filename().u8string() + ": " + error.message());
        if (Moved)
            Moved(from, to);
        return std::monostate {};
    }

    std::variant<fs::path, AssetError> AssetFileOperations::CreateFolder(const fs::path& parent, const std::string& name)
    {
        if (auto error = RequireIdle())
            return *error;
        if (!ValidName(name))
            return Failure(AssetErrorCode::InvalidArgument, "Invalid folder name");
        if (Normal(parent) != AssetRoot())
            if (auto error = CheckInside(parent))
                return *error;
        const auto      folder = UniqueChildPath(parent, name, "");
        if (folder.empty())
            return Failure(AssetErrorCode::IoError, "Cannot find a free folder name in " + parent.u8string());
        std::error_code error;
        if (!fs::create_directory(folder, error))
            return Failure(AssetErrorCode::IoError, "Cannot create folder: " + error.message());
        return folder;
    }

    std::variant<fs::path, AssetError> AssetFileOperations::Rename(const fs::path& item, const std::string& name)
    {
        if (auto error = RequireIdle())
            return *error;
        if (m_Service)
            for (const auto& [prefix, mount] : m_Service->GetContentMounts())
                if (Normal(item) == mount)
                    return Failure(AssetErrorCode::InvalidArgument, "Cannot rename a plugin content mount");
        if (auto error = CheckInside(item))
            return *error;
        if (!ValidName(name))
            return Failure(AssetErrorCode::InvalidArgument, "Invalid name: " + name);
        const auto target = item.parent_path() / fs::u8path(name);
        if (target == item)
            return target;
        return Transfer(item, target, false);
    }

    std::variant<fs::path, AssetError>
    AssetFileOperations::Transfer(const fs::path& item, const fs::path& target, bool copy)
    {
        if (auto error = RequireIdle())
            return *error;
        if (auto error = CheckInside(item))
            return *error;
        if (auto error = CheckInside(target))
            return *error;
        if (!ValidName(target.filename().u8string()))
            return Failure(AssetErrorCode::InvalidArgument, "Choose a valid file name for " + target.u8string());
        for (const auto& path : {target, Sidecar(target)})
        {
            std::error_code error;
            const auto      status = fs::symlink_status(path, error);
            if (error && error != std::errc::no_such_file_or_directory)
                return Failure(AssetErrorCode::IoError, "Cannot check " + path.u8string() + ". " + error.message());
            if (fs::exists(status))
                return Failure(AssetErrorCode::DuplicatePath, path.u8string() + " already exists. Choose another name");
        }
        if (copy)
        {
            auto result = CopyFiles({item}, target.parent_path(), DropChoice::KeepBoth, nullptr, nullptr, target);
            if (auto* error = std::get_if<AssetError>(&result))
                return *error;
            return target;
        }
        auto moved = MoveOne(item, target);
        if (const auto* error = std::get_if<AssetError>(&moved))
            return *error;
        auto refreshed = Refresh();
        if (const auto* error = std::get_if<AssetError>(&refreshed))
            return *error;
        return target;
    }

    std::variant<std::monostate, AssetError> AssetFileOperations::RestoreCopy(const fs::path&               target,
                                                                              const std::vector<std::byte>& data,
                                                                              const std::vector<std::byte>& metadata)
    {
        if (auto error = RequireIdle())
            return *error;
        if (auto error = CheckInside(target))
            return *error;
        auto meta = WriteProductFile(Sidecar(target), metadata);
        if (auto* error = std::get_if<AssetError>(&meta))
            return *error;
        auto written = WriteProductFile(target, data);
        if (auto* error = std::get_if<AssetError>(&written))
        {
            std::error_code cleanup;
            fs::remove(Sidecar(target), cleanup);
            if (cleanup)
                error->Message += ". Cannot remove the new sidecar: " + cleanup.message();
            return *error;
        }
        return Refresh();
    }

    std::variant<std::vector<fs::path>, AssetError> AssetFileOperations::Move(const std::vector<fs::path>& items,
                                                                              const fs::path&              directory)
    {
        if (auto error = RequireIdle())
            return *error;
        if (Normal(directory) != AssetRoot())
            if (auto error = CheckInside(directory))
                return *error;
        std::vector<fs::path>     moved;
        std::optional<AssetError> failure;
        for (const auto& item : items)
        {
            if (m_Service)
                for (const auto& [prefix, mount] : m_Service->GetContentMounts())
                    if (Normal(item) == mount)
                        return Failure(AssetErrorCode::InvalidArgument, "Cannot move or delete a plugin content mount");
            if (auto error = CheckInside(item))
            {
                failure = *error;
                break;
            }
            if (IsWithin(Normal(directory), Normal(item)))
            {
                failure = Failure(AssetErrorCode::InvalidArgument,
                                  "Cannot move " + item.filename().u8string() + " into itself");
                break;
            }
            const auto target = directory / item.filename();
            if (Normal(target) == Normal(item))
                continue;
            auto result = MoveOne(item, target);
            if (const auto* error = std::get_if<AssetError>(&result))
            {
                failure = *error;
                break;
            }
            moved.push_back(target);
        }
        auto refreshed = Refresh();
        if (failure)
            return *failure;
        if (const auto* error = std::get_if<AssetError>(&refreshed))
            return *error;
        return moved;
    }

    std::variant<FileDrop, AssetError> AssetFileOperations::Drop(const std::vector<fs::path>& items,
                                                                 const fs::path&              directory,
                                                                 bool                         scene,
                                                                 bool                         playing,
                                                                 DropChoice                   choice)
    {
        if (auto error = RequireIdle())
            return *error;
        auto created = m_Service->CreateImporters();
        if (auto* error = std::get_if<AssetError>(&created))
            return *error;
        const auto&           importers = std::get<ImporterRegistry>(created);
        FileDrop              result;
        if (auto error = FindDropInputs(items, importers, result))
            return *error;
        std::vector<fs::path> accepted;
        std::set<fs::path>    names;
        std::error_code       ec;
        for (const auto& item : items)
        {
            const auto file   = Normal(item);
            const bool folder = fs::is_directory(file, ec);
            if (ec)
                return Failure(AssetErrorCode::IoError, item.u8string() + ": " + ec.message());
            const auto extension = Lowercase(file.extension().u8string());
            if (!folder && !importers.Supports(file) && extension != ".mtl" && extension != ".bin" &&
                !result.ModelInputs.count(file))
            {
                result.Unsupported.insert(file.has_extension() ? file.extension().u8string() :
                                                                 file.filename().u8string());
                continue;
            }
            if (IsWithin(file, AssetRoot()) || m_Service->IsReadOnly(file))
            {
                result.Selected.push_back(file);
                if (!folder && importers.Supports(file))
                    result.Imports.push_back(file);
                continue;
            }
            const auto target = directory / file.filename();
            const bool exists = fs::exists(target, ec);
            if (ec)
                return Failure(AssetErrorCode::IoError, target.u8string() + ": " + ec.message());
            if (exists || !names.insert(target).second)
            {
                if (choice == DropChoice::Ask)
                    result.Conflicts.push_back(target);
                if (choice == DropChoice::Skip)
                    continue;
            }
            accepted.push_back(file);
        }
        if (!result.Conflicts.empty())
            return result;
        auto copied = CopyFiles(accepted, directory, choice, &result, &importers);
        if (auto* error = std::get_if<AssetError>(&copied))
            return *error;
        const auto& paths = std::get<std::vector<fs::path>>(copied);
        result.Selected.insert(result.Selected.begin(), paths.begin(), paths.end());
        if (scene && !playing)
        {
            // Only a folder containing a model participates in placement. Loose files are independent.
            const std::set<fs::path> selected(result.Selected.begin(), result.Selected.end());
            std::set<fs::path>       modelFolders;
            for (const auto& file : result.Imports)
                if (KindOf(file, false) == AssetKind::Model && !selected.count(file))
                {
                    const auto relative = file.lexically_relative(directory);
                    if (!relative.empty())
                        modelFolders.insert(*relative.begin());
                }
            for (const auto& file : result.Imports)
            {
                const auto kind = KindOf(file, false);
                if (kind == AssetKind::Texture && result.ModelInputs.count(file))
                    continue;
                if (!selected.count(file))
                {
                    const auto relative = file.lexically_relative(directory);
                    if (relative.empty() || !modelFolders.count(*relative.begin()))
                        continue;
                }
                if (kind == AssetKind::Texture || kind == AssetKind::Audio || kind == AssetKind::Video ||
                    kind == AssetKind::Model)
                    result.Place.push_back(file);
            }
        }
        return result;
    }

    std::variant<std::vector<fs::path>, AssetError> AssetFileOperations::Copy(const std::vector<fs::path>& items,
                                                                              const fs::path&              directory)
    {
        return CopyFiles(items, directory, DropChoice::KeepBoth, nullptr, nullptr);
    }

    std::variant<std::vector<fs::path>, AssetError> AssetFileOperations::CopyFiles(const std::vector<fs::path>& items,
                                                                                   const fs::path&         directory,
                                                                                   DropChoice              choice,
                                                                                   FileDrop*               drop,
                                                                                   const ImporterRegistry* importers,
                                                                                   const fs::path&         exact)
    {
        if (auto error = RequireIdle())
            return *error;
        if (Normal(directory) != AssetRoot())
            if (auto error = CheckInside(directory))
                return *error;
        std::vector<fs::path>                                         copies;
        std::vector<std::pair<SourceImportConfiguration, fs::path>> settings; // Import settings to carry over.
        std::vector<std::pair<SourceAssetMetadata, fs::path>>         sheets;
        const auto keepSettings = [&](const fs::path& original, const fs::path& copy) {
            if (drop)
            {
                if (drop->ModelInputs.count(original))
                    drop->ModelInputs.insert(copy);
                if (importers->Supports(copy))
                    drop->Imports.push_back(copy);
                return;
            }
            if (const auto source = FindSource(original);
                source && (!source->Import.Importer.empty() || !source->Import.Settings.empty()))
            {
                if (!source->SpriteRecords.empty() && choice != DropChoice::Replace)
                    sheets.emplace_back(*source, copy);
                else
                    settings.emplace_back(source->Import, copy);
            }
        };
        std::error_code error;
        for (const auto& item : items)
        {
            if (!drop)
                if (auto failure = CheckInside(item))
                    return *failure;
            const bool folder = fs::is_directory(item, error);
            if (error)
                return Failure(AssetErrorCode::IoError, "Cannot read " + item.u8string() + ". " + error.message());
            const bool replace = choice == DropChoice::Replace;
            const auto mode    = replace ? fs::copy_options::overwrite_existing : fs::copy_options::none;
            const auto target =
                !exact.empty()                 ? exact :
                choice != DropChoice::KeepBoth ? directory / item.filename() :
                folder                         ? UniqueChildPath(directory, item.filename().u8string(), "") :
                         UniqueChildPath(directory, item.stem().u8string(), item.extension().u8string());
            if (replace && Normal(target) != Normal(directory) / target.filename())
                return Failure(AssetErrorCode::InvalidArgument, "Cannot replace a link: " + target.u8string());
            if (target.empty())
                return Failure(AssetErrorCode::IoError, "Cannot find a free name for " + item.filename().u8string());
            if (folder)
            {
                if (IsWithin(Normal(directory), Normal(item)))
                    return Failure(AssetErrorCode::InvalidArgument,
                                   "Cannot copy " + item.filename().u8string() + " into itself");
                // Only remove the destination if this operation created it.
                const bool created = fs::create_directory(target, error);
                if (!created && (!replace || error))
                    return Failure(AssetErrorCode::IoError, "Cannot create " + target.u8string() + ". " +
                                                       (error ? error.message() : "The folder already exists."));
                const auto failed = [&](const fs::path& child) {
                    auto message = "Cannot copy " + child.u8string() + ". " + error.message();
                    std::error_code cleanup;
                    if (created)
                        fs::remove_all(target, cleanup);
                    if (cleanup)
                        message += " Cannot remove " + target.u8string() + ". " + cleanup.message();
                    return Failure(AssetErrorCode::IoError, std::move(message));
                };
                fs::recursive_directory_iterator it(item, error), end;
                if (error)
                    return failed(item);
                while (it != end)
                {
                    const auto child = it->path();
                    if (IsAssetSidecar(child) && (drop || child.filename() != ".pictures.kmeta"))
                        it.disable_recursion_pending(); // Copies get new identities on refresh.
                    else
                    {
                        const auto destination = target / child.lexically_relative(item);
                        const auto type = it->symlink_status(error);
                        if (error)
                            return failed(child);
                        if (replace && Normal(destination) != Normal(target) / child.lexically_relative(item))
                        {
                            error = std::make_error_code(std::errc::too_many_symbolic_link_levels);
                            return failed(destination);
                        }
                        if (fs::is_symlink(type)
#ifdef _MSC_VER
                            || type.type() == fs::file_type::junction
#endif
                        )
                        {
                            it.disable_recursion_pending();
                            if (SkippedLink)
                                SkippedLink(child);
                        }
                        else if (fs::is_directory(type))
                        {
                            if (!fs::create_directory(destination, error) && (!replace || error))
                            {
                                if (!error)
                                    error = std::make_error_code(std::errc::file_exists);
                                return failed(child);
                            }
                        }
                        else
                        {
                            const auto extension = Lowercase(child.extension().u8string());
                            if (drop && !importers->Supports(child) && extension != ".mtl" && extension != ".bin" &&
                                !drop->ModelInputs.count(child))
                            {
                                drop->Unsupported.insert(extension.empty() ? child.filename().u8string() : extension);
                                it.increment(error);
                                if (error)
                                    return failed(child);
                                continue;
                            }
                            if (!fs::copy_file(child, destination, mode, error))
                                return failed(child);
                            keepSettings(child, destination);
                        }
                    }
                    it.increment(error);
                    if (error)
                        return failed(child);
                }
            }
            else
            {
                if (!fs::copy_file(item, target, mode, error))
                    return Failure(AssetErrorCode::IoError, "Cannot copy " + item.u8string() + ". " + error.message());
                keepSettings(item, target);
            }
            copies.push_back(target);
        }
        // Edits are keyed by local ID. Keep the sheet's local history but give the copy a new source.
        for (auto& [sheet, copy] : sheets)
        {
            auto sidecar = Sidecar(copy);
            if (fs::exists(sidecar, error) || error)
                return Failure(AssetErrorCode::IoError,
                               "Cannot create " + sidecar.u8string() + ". " +
                                   (error ? error.message() : "The sidecar already exists."));
            sheet.sourceAssetID = SourceAssetID::Generate();
            auto saved          = SourceAssetMetaSerializer::Save(sidecar, sheet);
            if (auto* failure = std::get_if<AssetError>(&saved))
                return *failure;
        }
        auto refreshed = Refresh();
        if (const auto* failure = std::get_if<AssetError>(&refreshed))
            return *failure;
        for (const auto& [configuration, copy] : settings)
        {
            const auto source = FindSource(copy);
            if (!source)
                return Failure(AssetErrorCode::NotFound, "Cannot copy import settings to " + copy.u8string());
            auto set = m_Service->SetSourceImportConfiguration(source->sourceAssetID, configuration);
            if (const auto* failure = std::get_if<AssetError>(&set))
                return *failure;
        }
        return copies;
    }

    std::variant<DeletionPreview, AssetError> AssetFileOperations::PlanDelete(const std::vector<fs::path>& items) const
    {
        if (!m_Service)
            return Failure(AssetErrorCode::InvalidArgument, "The project is not open");
        DeletionPreview           preview;
        std::set<SourceAssetID>   deleted;
        std::vector<SourceAssetID> sources;
        std::error_code           error;
        for (const auto& item : items)
        {
            if (fs::is_directory(item, error))
            {
                ++preview.Folders;
                for (fs::recursive_directory_iterator it(item, error), end; !error && it != end; it.increment(error))
                    if (!it->is_directory() && !IsHidden(it->path()))
                        ++preview.Files;
                for (const auto& source : SourcesWithin(item))
                    if (deleted.insert(source.sourceAssetID).second)
                        sources.push_back(source.sourceAssetID);
                continue;
            }
            ++preview.Files;
            if (const auto source = FindSource(item); source && deleted.insert(source->sourceAssetID).second)
                sources.push_back(source->sourceAssetID);
        }
        std::set<SourceAssetID> listed;
        for (const auto id : sources)
        {
            auto plan = m_Service->PlanSourceAssetDeletion(id);
            if (const auto* failure = std::get_if<AssetError>(&plan))
                return *failure;
            for (const auto& dependent : std::get<SourceAssetDeletionPlan>(plan).Dependents)
                if (!deleted.count(dependent.sourceAssetID) && listed.insert(dependent.sourceAssetID).second)
                    preview.Dependents.push_back(dependent);
        }
        return preview;
    }

    std::variant<std::monostate, AssetError> AssetFileOperations::Delete(const std::vector<fs::path>& items)
    {
        if (auto error = RequireIdle())
            return *error;
        for (const auto& item : items)
        {
            if (m_Service)
                for (const auto& [prefix, mount] : m_Service->GetContentMounts())
                    if (Normal(item) == mount)
                        return Failure(AssetErrorCode::InvalidArgument, "Cannot move or delete a plugin content mount");
            if (auto error = CheckInside(item))
                return *error;
            std::error_code error;
            const bool      folder = fs::is_directory(item, error);
            // Sources go through the project so their Products are unpublished.
            std::vector<SourceAssetMetadata> sources;
            if (folder)
                sources = SourcesWithin(item);
            else if (auto source = FindSource(item))
                sources.push_back(*source);
            for (const auto& source : sources)
            {
                auto removed = m_Service->DeleteSourceAsset(source.sourceAssetID);
                if (const auto* failure = std::get_if<AssetError>(&removed))
                    return *failure;
            }
            if (folder)
                fs::remove_all(item, error);
            else if (fs::exists(item, error))
            {
                fs::remove(item, error);
                if (!error && fs::exists(Sidecar(item)))
                    fs::remove(Sidecar(item), error);
            }
            if (error)
                return Failure(AssetErrorCode::IoError, "Cannot delete " + item.filename().u8string() + ": " + error.message());
        }
        return Refresh();
    }
} // namespace Kans::Browser
