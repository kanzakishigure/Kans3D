#include <fstream>
#include <iomanip>
#include <iostream>
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/VFX/VfxAsset.h"

// Generate only identities, display names and digests. The compiled products
// already hold the module graphs (emitters) or executable programs (systems).
int main(int argc, char** argv)
try
{
    if (argc != 3)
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
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
