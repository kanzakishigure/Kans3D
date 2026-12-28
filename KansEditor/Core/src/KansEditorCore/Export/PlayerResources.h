#pragma once
#include "ExportSettings.h"
namespace Kans
{
    void WritePlayerResources(const std::filesystem::path& executable,
                              const std::filesystem::path& root,
                              const ExportSettings&        settings);
}
