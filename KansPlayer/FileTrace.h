#pragma once
#include <psapi.h>
#include "Kans3D/Core/FileSystem/FileTrace.h"

namespace Kans::Player
{
    inline void RecordPlayerFiles()
    {
        auto                 files   = FileTrace::Finish();
        DWORD                failure = ERROR_SUCCESS;
        std::vector<HMODULE> modules(128);
        DWORD                size = 0;
        for (;;)
        {
            if (!EnumProcessModules(
                    GetCurrentProcess(), modules.data(), DWORD(modules.size() * sizeof(HMODULE)), &size))
            {
                CORE_ERROR("Cannot list player libraries (Windows error {})", GetLastError());
                return;
            }
            if (size <= modules.size() * sizeof(HMODULE))
                break;
            modules.resize(size / sizeof(HMODULE));
        }
        modules.resize(size / sizeof(HMODULE));
        for (auto module : modules)
        {
            std::wstring path(32768, L' ');
            auto         length = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
            if (!length || length == path.size())
            {
                failure = length ? ERROR_INSUFFICIENT_BUFFER : GetLastError();
                continue;
            }
            path.resize(length);
            CORE_INFO("Player library {}", nlohmann::json(std::filesystem::path(path).u8string()).dump());
        }

        for (const auto& file : files)
            CORE_INFO("Player file {}", nlohmann::json(file.u8string()).dump());
        if (failure)
            CORE_ERROR("Cannot read player library path (Windows error {})", failure);
        else
            CORE_INFO("Player file trace complete");
    }
} // namespace Kans::Player
