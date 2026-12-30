#include <fstream>
#include "Kans3D/Asset/Runtime/EngineShaderEnvironment.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include <iomanip>
#include <iostream>
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Renderer/RayTracing/RayVariants.h"
#include "Kans3D/VFX/VfxAsset.h"

// Generate only identities, display names and digests. The compiled products
// already hold the module graphs (emitters) or executable programs (systems).
int main(int argc, char** argv)
try
{
    if (argc != 6)
        throw std::invalid_argument("Expected a module directory and output file");
    Kans::Vfx::SetBuiltinModuleRoot(std::filesystem::u8path(argv[1]));
    const auto modules = Kans::Player::ReadModuleIndex();
    if (modules.empty())
        throw std::runtime_error("No built-in VFX modules found");
    std::ofstream output;
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output.open(std::filesystem::u8path(argv[2]));
    for (const auto& [id, module] : modules)
        output << "{SourceAssetID::FromString(" << std::quoted(id.ToString()) << "), {" << std::quoted(module.Path)
               << ", " << std::quoted(module.Digest) << "}},\n";
    output.close();
    auto result = Kans::CreateDefaultImporterRegistry();
    if (auto error = std::get_if<Kans::AssetError>(&result))
        throw std::runtime_error(error->Message);
    std::map<std::string, Kans::RegisteredImporter> entries;
    for (const auto& entry : std::get<Kans::ImporterRegistry>(result).Entries())
        entries.insert(entry);
    output.open(std::filesystem::u8path(argv[3]));
    for (const auto& [name, entry] : entries)
    {
        output << "{" << std::quoted(name) << ", {{";
        for (const auto& extension : entry.Extensions)
            output << std::quoted(extension) << ",";
        output << "}, std::make_shared<ProductIdentity>(" << entry.Importer->GetVersion() << ", "
               << std::quoted(entry.Importer->GetEnvironmentFingerprint()) << ")}},\n";
    }
    output.close();
    output.open(std::filesystem::u8path(argv[4]));
    Kans::VisitRayPrograms([&](const Kans::RaySources& row) {
        output << "{" << Kans::RaySelection(row) << ", {";
        for (const auto& stage : row.Modules)
            output << "{ShaderProductStage(" << uint32_t(stage.Stage) << "), {}, " << std::quoted(stage.Key) << "},";
        output << "}},\n";
    });
    output.close();
    // Replace the source factories with immutable stage keys in the distributed executable.
    using namespace Kans;
    output.open(std::filesystem::u8path(argv[5]));
    output << "constexpr char EngineDigest[] = " << std::quoted(GetEngineShaderDigest()) << ";\n";
    auto emit = [&](const char* id, const Shaders::Family& family) {
        output << "const Family " << id << " {" << family.Count << ", [](unsigned i) -> Source {\n"
               << "static const Source rows[] = {\n";
        for (unsigned i = 0; i < family.Count; ++i)
        {
            if (&family == &Shaders::Beam && i < 2)
            {
                output << "{\"Spot beam march\", " << std::quoted(ShaderVariantKey({}, {ShaderOperation::Beam, i}))
                       << "},\n";
                continue;
            }
            const auto row = family(i);
            output << "{" << std::quoted(row.Label) << ", ";
            if (row.Compute.empty())
            {
                const auto key = ShaderSourceKey(ShaderOperation::Graphics, row.Vertex, row.Fragment);
                const auto fragment =
                    row.Bindless ? ShaderSourceKey(ShaderOperation::Bindless, row.Vertex, row.Fragment) : key;
                output << std::quoted(key) << ", " << std::quoted(fragment);
            }
            else
            {
                const auto key = row.Includes ?
                                     ShaderSourceKey(ShaderOperation::Compute, row.Compute, {}, *row.Includes) :
                                     ShaderSourceKey(ShaderOperation::Compute, row.Compute);
                output << "{}, {}, " << std::quoted(key);
            }
            output << "},\n";
        }
        output << "}; return rows[i]; }};\n";
    };
#define KANS_SHADER_FAMILY(id, unit) emit(#id, Shaders::id);
#include "Kans3D/Renderer/Shading/ShaderFamilies.inc"
#undef KANS_SHADER_FAMILY
    output.close();
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
