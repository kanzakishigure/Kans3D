#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <optional>
#include <set>
#include <variant>
#include <vector>
#include "KansEditorCore/Assets/EditorAssetImportService.h"

namespace Kans::Browser
{
    namespace fs = std::filesystem;

    // What deleting a set of files and folders affects.
    struct DeletionPreview
    {
        size_t Files   = 0; // Files to delete, including those inside folders.
        size_t Folders = 0;
        // Sources outside the deletion whose Products reference a deleted source.
        std::vector<SourceAssetMetadata> Dependents;
    };

    // File operations in the project's asset folder that keep asset identity:
    // sources move with their sidecars through the project, so references to
    // them stay valid. Copies are new sources (new identity) with the original
    // import settings. Paths are absolute. The service must be idle.
    enum class DropChoice
    {
        Ask,
        Replace,
        KeepBoth,
        Skip
    };
    struct FileDrop
    {
        std::vector<fs::path> Selected, Imports, Place, Conflicts;
        std::set<std::string> Unsupported;
        std::set<fs::path> ModelInputs;
    };

    class AssetFileOperations
    {
    public:
        explicit AssetFileOperations(EditorAssetImportService* service = nullptr) : m_Service(service) {}
        void SetService(EditorAssetImportService* service)
        {
            m_Service = service;
            m_References.clear();
        }
        KANS_EDITOR_API std::variant<FileDrop, AssetError> Drop(const std::vector<fs::path>& items,
                                                                const fs::path&              directory,
                                                                bool                         scene,
                                                                bool                         playing,
                                                                DropChoice                   choice = DropChoice::Ask);
        KANS_EDITOR_API std::variant<std::vector<fs::path>, AssetError> Related(const std::vector<fs::path>& items,
                                                                                bool rename = false) const;
        KANS_EDITOR_API                                                 std::variant<std::vector<fs::path>, AssetError>
             MoveTogether(const std::vector<fs::path>& items,
                          const fs::path&              directory,
                          const std::vector<fs::path>& confirmed);
        bool IsAvailable() const { return m_Service != nullptr; }

        // Called for each file or folder that Rename or Move has given another path: open documents follow it.
        std::function<void(const fs::path& from, const fs::path& to)> Moved;
        std::function<void(const fs::path&)> SkippedLink;

        // Absolute, normalized asset folder.
        KANS_EDITOR_API fs::path AssetRoot() const;
        // Source registered for a file, if any.
        std::optional<SourceAssetMetadata> FindSource(const fs::path& file) const;
        std::vector<SourceAssetMetadata>   SourcesWithin(const fs::path& directory) const;

        KANS_EDITOR_API std::variant<fs::path, AssetError> CreateFolder(const fs::path&    parent,
                                                                        const std::string& name = "New Folder");
        // Renames in place; returns the new path.
        KANS_EDITOR_API std::variant<fs::path, AssetError> Rename(const fs::path& item, const std::string& name);
        std::variant<fs::path, AssetError> Transfer(const fs::path& item, const fs::path& target, bool copy);
        std::variant<std::monostate, AssetError>
        RestoreCopy(const fs::path& target, const std::vector<std::byte>& data, const std::vector<std::byte>& metadata);
        // Moves into `directory`, keeping names; returns the new paths.
        KANS_EDITOR_API std::variant<std::vector<fs::path>, AssetError> Move(const std::vector<fs::path>& items,
                                                                             const fs::path&              directory);
        // Copies into `directory`, renaming on conflict; returns the new paths.
        KANS_EDITOR_API std::variant<std::vector<fs::path>, AssetError> Copy(const std::vector<fs::path>& items,
                                                                             const fs::path&              directory);
        KANS_EDITOR_API std::variant<DeletionPreview, AssetError> PlanDelete(const std::vector<fs::path>& items) const;
        KANS_EDITOR_API std::variant<std::monostate, AssetError> Delete(const std::vector<fs::path>& items);

    private:
        std::optional<AssetError> FindDropInputs(const std::vector<fs::path>& items, const ImporterRegistry& importers,
                                                 FileDrop& drop) const;
        struct ReferenceList
        {
            fs::file_time_type Time;
            uintmax_t Size;
            std::vector<fs::path> Paths;
        };
        mutable std::map<fs::path, ReferenceList> m_References;
        // An exact target replaces the free name that Copy looks for.
        std::variant<std::vector<fs::path>, AssetError> CopyFiles(const std::vector<fs::path>& items,
                                                                  const fs::path&              directory,
                                                                  DropChoice                   choice,
                                                                  FileDrop*                    drop,
                                                                  const ImporterRegistry*      importers,
                                                                  const fs::path&              exact = {});
        std::optional<AssetError>                RequireIdle() const;
        std::optional<AssetError>                CheckInside(const fs::path& path) const;
        std::variant<std::monostate, AssetError> MoveOne(const fs::path& from, const fs::path& to);
        std::variant<std::monostate, AssetError> Refresh();

        EditorAssetImportService* m_Service = nullptr;
    };
} // namespace Kans::Browser
