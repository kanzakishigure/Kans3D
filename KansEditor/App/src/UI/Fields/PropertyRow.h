#pragma once

namespace Kans::PropertyGrid
{
    // Options for the next label, including rows drawn indirectly by a picker.
    struct RowOptions
    {
        const char* SearchName = nullptr;
        const char* Tooltip    = nullptr;
        bool*       Expanded   = nullptr;
        float       Trailer    = 0;
        bool*       Visible    = nullptr;
    };
    inline RowOptions NextRow;
} // namespace Kans::PropertyGrid
