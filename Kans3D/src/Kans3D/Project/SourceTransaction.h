#pragma once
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
        RenderTexture
    };
    inline constexpr const char* SourceExtensions[] = {".material",
                                                       ".matparams",
                                                       ".animcontroller",
                                                       ".timeline",
                                                       ".vfxsystem",
                                                       ".vfxemitter",
                                                       ".vfxmodule",
                                                       ".audioevent",
                                                       ".audiobus",
                                                       ".audioattenuation",
                                                       ".musicset",
                                                       ".physmat",
                                                       ".ragdoll",
                                                       ".cloth",
                                                       ".expression",
                                                       ".action",
                                                       ".retarget",
                                                       ".volume",
                                                       ".rendertexture"};

    struct SourceChange
    {
        std::filesystem::path      File;
        std::optional<std::string> Before;
        std::string                After;
    };

    // Caller holds the project lock. Recovery runs before the source scan.
    std::string RecoverSourceTransaction(const std::filesystem::path& directory);
    void SaveSources(const std::filesystem::path& directory, const std::vector<SourceChange>& changes);
} // namespace Kans
