#pragma once
#include <imgui.h>
#include <optional>
#include "KansEditorCore/Assets/EditorAssetChoice.h"

namespace Kans
{
    class Scene;

    struct PrefabChangeValue
    {
        std::string           Text;
        std::optional<ImVec4> Color;
    };

    PrefabChangeValue DescribePrefabValue(const Scene&           scene,
                                          const AssetChoiceList& choices,
                                          const std::string&     path,
                                          const std::string&     value);
} // namespace Kans
