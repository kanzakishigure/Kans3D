#include "kspch.h"
#include "SourceTransaction.h"
#include <cstdio>
#include <fstream>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/PathResolution.h"
#include "Kans3D/Core/Log/Log.h"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        constexpr auto JournalName = ".kans-source-transaction";

        void Check(std::variant<std::monostate, AssetError> result)
        {
            if (auto* error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
        }

        std::vector<std::byte> Bytes(const std::string& text)
        {
            const auto* first = reinterpret_cast<const std::byte*>(text.data());
            return {first, first + text.size()};
        }

        std::optional<std::string> Current(const fs::path& directory, const fs::path& file)
        {
            const auto ext = (file.extension() == ".kmeta" ? file.stem() : file).extension();
            if ((ext != ".kans" && ext != ".prefab" &&
                 std::find(std::begin(SourceExtensions), std::end(SourceExtensions), ext) ==
                     std::end(SourceExtensions)) ||
                RelativePathWithin(ResolvePath(file), directory).empty() || fs::is_symlink(file))
                throw std::runtime_error("Choose a project asset or scene inside " + directory.u8string());
            if (!fs::exists(file))
                return {};
            auto read = ReadProductFile(file);
            if (auto* error = std::get_if<AssetError>(&read))
                throw std::runtime_error(error->Message);
            const auto& data = std::get<std::vector<std::byte>>(read);
            if (data.empty())
                return std::string();
            return std::string(reinterpret_cast<const char*>(data.data()), data.size());
        }

        fs::path StagedFile(const fs::path& file, const YAML::Node& entry)
        {
            const auto key = entry["temporary"].as<std::string>();
            const auto id  = SourceAssetID::FromString(key);
            if (!id.IsValid() || id.ToString() != key)
                throw std::runtime_error("Invalid temporary file in save journal");
            return file.parent_path() / ("." + key + ".tmp");
        }

        void Replace(const fs::path& file, const std::string& text)
        {
            auto temp = file.parent_path() / ("." + SourceAssetID::Generate().ToString() + ".tmp");
            Check(WriteProductFile(temp, Bytes(text)));
            auto result = ReplaceProductCatalog(temp, file);
            if (std::holds_alternative<AssetError>(result))
                fs::remove(temp);
            Check(result);
        }
    } // namespace

    std::string RecoverSourceTransaction(const fs::path& directory)
    {
        const auto  journal = directory / JournalName;
        std::string restored, kept, problems;
        try
        {
            if (!fs::exists(fs::symlink_status(journal)))
                return {};
            if (fs::is_symlink(journal) || !fs::is_regular_file(journal))
                throw std::runtime_error("Expected a regular save journal");
            std::ifstream input(journal, std::ios::binary);
            const auto    entries = YAML::Load(input);
            input.close();
            if (!entries.IsSequence() || entries.size() == 0)
                throw std::runtime_error("Invalid save journal");
            for (const auto& entry : entries)
            {
                fs::path relative;
                try
                {
                    relative = fs::u8path(entry["file"].as<std::string>());
                    if (relative.has_root_path() || relative.lexically_normal() != relative || relative.empty() ||
                        *relative.begin() == "..")
                        throw std::runtime_error("Expected a project-relative path in the save journal");
                    const auto file    = directory / relative;
                    const auto current = Current(directory, file);
                    if (entry["temporary"])
                        fs::remove(StagedFile(file, entry));
                    std::optional<std::string> before;
                    if (entry["before"])
                    {
                        const auto data = entry["before"].as<YAML::Binary>();
                        before = data.size() ? std::string(reinterpret_cast<const char*>(data.data()), data.size()) :
                                               std::string();
                    }
                    if (current == before)
                        continue;
                    if (!current ||
                        ComputeContentDigest(current->data(), current->size()) != entry["digest"].as<std::string>())
                    {
                        kept += " " + relative.generic_u8string();
                        continue;
                    }
                    if (before)
                        Replace(file, *before);
                    else
                        fs::remove(file);
                    restored += " " + relative.generic_u8string();
                    Check(SyncProductDirectory(file.parent_path()));
                }
                catch (const std::exception& error)
                {
                    problems += " " + relative.generic_u8string() + ": " + error.what();
                }
            }
            if (kept.empty() && problems.empty())
            {
                fs::remove(journal);
            }
        }
        catch (const std::exception& error)
        {
            problems += error.what();
        }
        std::string message = "Interrupted save. Restored: " + (restored.empty() ? "none" : restored) +
                              ". Kept external changes: " + (kept.empty() ? "none" : kept);
        if (!kept.empty() || !problems.empty())
        {
            auto archive = journal;
            archive += "." + SourceAssetID::Generate().ToString();
            std::error_code ec;
            RenameWithRetry(journal, archive, ec);
            message += ". Journal: " +
                       (ec ? journal.u8string() + " (cannot move: " + ec.message() + ")" : archive.u8string()) + ". " +
                       problems;
        }
        if (Log::GetCoreLogger())
            CORE_WARN("{}", message);
        else
            std::fprintf(stderr, "%s\n", message.c_str());
        return message;
    }

    void SaveSources(const fs::path& directory, const std::vector<SourceChange>& changes)
    {
        if (changes.empty())
            return;
        const auto journal = directory / JournalName;
        if (fs::exists(fs::symlink_status(journal)))
            throw std::runtime_error("recovery_required: reopen the project to recover " + journal.u8string());
        YAML::Node entries(YAML::NodeType::Sequence);
        for (const auto& change : changes)
        {
            if (Current(directory, change.File) != change.Before)
                throw std::runtime_error("File changed. Read " + change.File.u8string() + " again");
            YAML::Node entry;
            entry["file"]      = RelativePathWithin(change.File, directory).generic_u8string();
            entry["temporary"] = SourceAssetID::Generate().ToString();
            entry["digest"]    = ComputeContentDigest(change.After.data(), change.After.size());
            if (change.Before)
                entry["before"] =
                    YAML::Binary(reinterpret_cast<const unsigned char*>(change.Before->data()), change.Before->size());
            entries.push_back(entry);
        }
        // Publish the complete undo log before replacing any source. Removing it commits all files.
        Replace(journal, YAML::Dump(entries));
        try
        {
            Check(SyncProductDirectory(directory));
            for (size_t i = 0; i < changes.size(); ++i)
                Check(WriteProductFile(StagedFile(changes[i].File, entries[i]), Bytes(changes[i].After)));
            for (size_t i = 0; i < changes.size(); ++i)
            {
                const auto& change = changes[i];
                if (Current(directory, change.File) != change.Before)
                    throw std::runtime_error("File changed during save: " + change.File.u8string());
                Check(ReplaceProductCatalog(StagedFile(change.File, entries[i]), change.File));
                Check(SyncProductDirectory(change.File.parent_path()));
            }
            fs::remove(journal);
        }
        catch (...)
        {
            RecoverSourceTransaction(directory);
            throw;
        }
    }
} // namespace Kans
