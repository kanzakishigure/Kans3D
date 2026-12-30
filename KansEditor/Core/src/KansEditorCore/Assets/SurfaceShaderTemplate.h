#pragma once
#include "Kans3D/Asset/Storage/ProductFiles.h"

namespace Kans
{
    inline std::variant<std::filesystem::path, AssetError>
    CreateSurfaceShader(const std::filesystem::path& folder, const std::string& stem)
    {
        const auto source = folder / std::filesystem::u8path(stem + ".glsl");
        const auto program = folder / std::filesystem::u8path(stem + ".shaderprog");
        auto write = [](const std::filesystem::path& file, const std::string& text) {
            const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
            return WriteProductFile(file, {bytes, bytes + text.size()});
        };
        auto written = write(source, R"(layout(set = 1, binding = 1) uniform sampler2D NormalMap;

KansSurface Surface(KansSurfaceInput i)
{
    KansSurface s = KansDefaultSurface(i);
    vec3 mapped = KansUnpackNormal(NormalMap, i.UV0);
    if (i.TangentFrame[0] != vec3(0))
        s.Normal = normalize(i.TangentFrame * mapped);
    return s;
}
)");
        if (auto* error = std::get_if<AssetError>(&written))
            return *error;
        auto manifest = write(program, "KansShaderProgram 1\nsurface=" + source.filename().u8string() +
                                       "\noutput_space=linear_hdr\ntexture NormalMap = normal\n");
        if (auto* error = std::get_if<AssetError>(&manifest))
        {
            std::error_code ec;
            std::filesystem::remove(source, ec);
            if (ec)
                error->Message += " Could not remove " + source.u8string() + ": " + ec.message();
            return *error;
        }
        return program;
    }
}
