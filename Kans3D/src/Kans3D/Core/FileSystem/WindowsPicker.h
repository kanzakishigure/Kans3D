#pragma once
#ifdef _WIN32
#include <windows.h>
#include <shobjidl.h>
#include <functional>
#include "Picker.h"

namespace Kans
{
    using PresentPicker = std::function<HRESULT(IFileOpenDialog*, HWND, IShellItem**)>;
    std::optional<std::filesystem::path> PickOnSTA(const std::filesystem::path& initial,
                                                   const std::string&           title,
                                                   const std::string&           extension,
                                                   std::string&                 error,
                                                   const PresentPicker&         present);
} // namespace Kans
#endif
