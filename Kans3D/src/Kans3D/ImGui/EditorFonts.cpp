#include "kspch.h"
#include "EditorFonts.h"
#include "EditorFontSet.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"

namespace Kans
{
    void LoadEditorFonts()
    {
        LoadEditorFontSet(KansFileSystem::GetFontsFolder(), [](const std::filesystem::path& path) {
            if (Log::GetCoreLogger())
                CORE_ERROR("Cannot load editor font '{}'. Using fallback fonts.", path.u8string());
            else
                std::cerr << "Cannot load editor font '" << path.u8string() << "'. Using fallback fonts.\n";
        });
    }
} // namespace Kans
