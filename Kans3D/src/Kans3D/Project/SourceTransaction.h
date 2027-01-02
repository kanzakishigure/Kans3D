#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Kans
{
    enum class EditableSource
    {
        Material,
        Collection,
        Controller,
        Timeline,
        VfxSystem,
        VfxEmitter,
        VfxModule,
        AudioEvent,
        AudioBus,
        Attenuation,
        MusicSet,
        PhysicsMaterial,
        Ragdoll,
        Cloth,
        Expression,
        Action,
        Retarget,
        Volume,
        RenderTexture,
        UI,
        UIStyle,
        Strings,
        VectorField,
        ShaderProgram,
        VertexShader,
        FragmentShader,
        ComputeShader,
        SpriteAnimation,
        TileSet
    };
    inline constexpr const char* SourceExtensions[] = {
        ".material",   ".matparams", ".animcontroller",   ".timeline", ".vfxsystem",     ".vfxemitter", ".vfxmodule",
        ".audioevent", ".audiobus",  ".audioattenuation", ".musicset", ".physmat",       ".ragdoll",    ".cloth",
        ".expression", ".action",    ".retarget",         ".volume",   ".rendertexture", ".kui",        ".kuistyle",
        ".kstrings",   ".vfxfield",  ".shaderprog",       ".vert",     ".frag",          ".comp",       ".spriteanim",
        ".tileset"};

    struct SourceChange
    {
        std::filesystem::path      File;
        std::optional<std::string> Before;
        std::string                After;
    };

    // Caller holds the project lock. Recovery runs before the source scan.
    std::string RecoverSourceTransaction(const std::filesystem::path& directory);
    KANS_API void SaveSources(const std::filesystem::path& directory, const std::vector<SourceChange>& changes);
} // namespace Kans
