#pragma once
#include "ExportSettings.h"
namespace Kans
{
    void ValidatePlayerIcon(const std::filesystem::path& file);
    void WritePlayerResources(const std::filesystem::path& executable,
                              const std::filesystem::path& root,
                              const ExportSettings&        settings,
                              const ProjectFile*           project = nullptr);
}
