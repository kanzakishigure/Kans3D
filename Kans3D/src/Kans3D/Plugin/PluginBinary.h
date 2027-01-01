#pragma once
#include "PluginModule.h"

namespace Kans
{
    PluginModuleEntry
    LoadPluginBinary(const std::filesystem::path& path, const std::string& module, std::shared_ptr<void>& library);
} // namespace Kans
