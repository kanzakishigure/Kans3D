#include "kspch.h"
#include "Kans3D/Asset/Importer/Material/ShaderImporter.h"
#include "Kans3D/Core/Hash.h"
#include "Kans3D/Core/Utilities/StringUtils.h"

namespace Kans
{
    SourceAssetID PluginShaderSourceID(const std::string& includeName)
    {
        return SourceAssetID::FromString(
            Utils::Uint64ToHex(Hash::Generate64MD5Hash("PluginShader/__plugins__/" + includeName)));
    }
} // namespace Kans
