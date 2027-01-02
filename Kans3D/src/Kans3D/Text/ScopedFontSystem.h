#pragma once
#include "FontSystem.h"

namespace Kans
{
    // Scene validation can compute text bounds. Standalone tools supply their own
    // font folder and must leave the editor's resolver and glyph cache alone.
    class ScopedFontSystem
    {
    public:
        explicit ScopedFontSystem(const std::filesystem::path& folder);
        ~ScopedFontSystem();
        ScopedFontSystem(const ScopedFontSystem&)            = delete;
        ScopedFontSystem& operator=(const ScopedFontSystem&) = delete;

    private:
        FontSystem  Instance;
        FontSystem* Previous;
    };
} // namespace Kans
