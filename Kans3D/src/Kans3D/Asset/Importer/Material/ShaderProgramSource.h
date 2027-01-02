#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"
namespace Kans
{
    KANS_API std::variant<ShaderOutputSpace, AssetError> ParseShaderOutputSpace(const std::string& text);
    struct ShaderDomainSource
    {
        ShaderDomain     Domain = ShaderDomain::Surface;
        PostProcessStage Stage  = PostProcessStage::BeforeToneMap;
    };
    KANS_API std::variant<ShaderDomainSource, AssetError> ParseShaderProgramDomain(const std::string& text);
    struct ShaderStageSource
    {
        ShaderProductStage Stage;
        AssetPath          Path;
        bool Surface = false;
        std::string Lighting, SurfaceRT;
        bool GenerateOutline = false;
    };
    struct ShaderPassSource
    {
        std::string                    Name, Tag;
        std::vector<ShaderStageSource> Stages;
        ShaderPassState                State;
    };
    [[nodiscard]] KANS_API std::variant<std::vector<ShaderPassSource>, AssetError>
                           ParseShaderProgramPasses(const std::string& text);
    // Versioned tool manifest:
    //
    //   KansShaderProgram 1
    //   vertex=Toon.vert                  # stage paths, relative to the manifest
    //   fragment=Toon.frag
    //   default ShadowColor = 0.6 0.5 0.7 1   # material parameter defaults
    //   hint ShadowColor = color              # editor widgets: toggle, color,
    //   hint Softness = range 0 1             #   range <min> <max>
    //
    // Blank lines and lines starting with '#' are ignored.
    [[nodiscard]] KANS_API std::variant<std::vector<ShaderStageSource>, AssetError>
                           ParseShaderProgramSource(const std::string& text);
    [[nodiscard]] KANS_API std::variant<ShaderParameterDefaults, AssetError>
                           ParseShaderProgramDefaults(const std::string& text);
    [[nodiscard]] KANS_API std::variant<ShaderParameterHints, AssetError>
                           ParseShaderProgramHints(const std::string& text);
    // group <Group Name> = <member> <member> ... (ordered, unique members).
    [[nodiscard]] KANS_API std::variant<std::vector<MaterialParameterGroup>, AssetError>
                           ParseShaderProgramGroups(const std::string& text);
    // texture <sampler name> = white | black | normal (white when omitted).
    [[nodiscard]] KANS_API std::variant<ShaderTextureFallbacks, AssetError>
                           ParseShaderProgramTextureFallbacks(const std::string& text);
} // namespace Kans
