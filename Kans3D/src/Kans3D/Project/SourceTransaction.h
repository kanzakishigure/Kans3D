#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Kans
{
    enum class EditableSource
    {
        Material,
        Collection,
        Controller,
        Timeline
    };
    inline constexpr const char* SourceExtensions[] = {".material", ".matparams", ".animcontroller", ".timeline"};

    struct SourceChange
    {
        std::filesystem::path      File;
        std::optional<std::string> Before;
        std::string                After;
    };

    // Caller holds the project lock. Recovery runs before the source scan.
    void RecoverSourceTransaction(const std::filesystem::path& directory);
    void SaveSources(const std::filesystem::path& directory, const std::vector<SourceChange>& changes);
} // namespace Kans
