#pragma once

#include <algorithm>

#include <imgui.h>

#include "Kans3D/VFX/VfxAsset.h"

// The list of an input whose values have names: an int input counts them from zero, a flag has one for off and one for on.
namespace Kans::VfxChoice
{
    inline bool Combo(const char* id, Vfx::Value& value, const std::vector<std::string>& names)
    {
        bool      changed = false;
        const int index   = std::clamp(value.Integer, 0, int(names.size()) - 1);
        if (ImGui::BeginCombo(id, names[size_t(index)].c_str()))
        {
            for (int i = 0; i < int(names.size()); ++i)
                if (ImGui::Selectable(names[size_t(i)].c_str(), i == value.Integer))
                    value.Integer = i, changed = true;
            ImGui::EndCombo();
        }
        return changed;
    }
} // namespace Kans::VfxChoice
