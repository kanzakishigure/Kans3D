#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "ExportSettings.h"
namespace Kans
{
    KANS_EDITOR_API void ValidatePlayerIcon(const std::filesystem::path& file);
    void WritePlayerResources(const std::filesystem::path& executable,
                              const std::filesystem::path& root,
                              const ExportSettings&        settings,
                              const ProjectFile*           project = nullptr);
}
