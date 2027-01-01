#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <string>
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    // How a stored entity name reads. The parts of a mesh with several materials are named by the key of their object
    // ("mesh:6:Club-0:material:11:DanceFloor"), which reads "Club · DanceFloor"; the first section of a mesh loses its
    // number, all others keep it. Every other name stays as it is. References always use the stored name.
    KANS_EDITOR_API std::string EntityLabel(const std::string& stored);
    KANS_EDITOR_API std::string EntityLabel(Entity entity);
    KANS_EDITOR_API std::string PrefabFieldLabel(const std::string& path);
} // namespace Kans
