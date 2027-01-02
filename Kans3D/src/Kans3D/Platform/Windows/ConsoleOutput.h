#pragma once
#include <windows.h>
#include <cstdio>
#include <initializer_list>

namespace Kans
{
    inline void AttachParentOutput()
    {
        const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
        const auto error  = GetStdHandle(STD_ERROR_HANDLE);
        if (!AttachConsole(ATTACH_PARENT_PROCESS))
            return;
        for (auto stream : {stdout, stderr})
        {
            const DWORD id = stream == stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE;
            const auto previous = stream == stdout ? output : error;
            if (GetFileType(previous) == FILE_TYPE_PIPE || GetFileType(previous) == FILE_TYPE_DISK)
            {
                SetStdHandle(id, previous);
                continue;
            }
            DWORD mode;
            if (GetConsoleMode(GetStdHandle(id), &mode))
            {
                FILE* opened = nullptr;
                if (freopen_s(&opened, "CONOUT$", "w", stream) == 0)
                    setvbuf(opened, nullptr, _IONBF, 0);
            }
        }
    }
} // namespace Kans
