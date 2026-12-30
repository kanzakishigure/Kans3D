#pragma once
#include "Hub.h"

namespace Kans::Hub::Distribution
{
    fs::path    Editor(const fs::path& root);
    void        ValidateEditor(const fs::path& root);
    std::string VersionFile(const fs::path& root);
    std::string ProjectVersion(const fs::path& file);
} // namespace Kans::Hub::Distribution
