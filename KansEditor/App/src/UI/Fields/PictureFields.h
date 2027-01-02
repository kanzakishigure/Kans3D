#pragma once
#include <imgui.h>
#include <string>
#include "Kans3D/Renderer/Camera/Picture.h"
#include "PropertyGrid.h"

namespace Kans
{
    inline bool PictureFields(PictureSettings& settings)
    {
        auto        before    = settings;
        const char* modes[]   = {"Window", "Fixed", "Fixed height"};
        const char* filters[] = {"Whole steps", "Sharp", "Sharp with smooth edges", "Smooth"};
        const char* screens[] = {"Over game", "Over bars", "In picture"};
        int         mode = int(settings.Mode), filter = int(settings.Filter), screen = int(settings.UI);
        if (PropertyGrid::Combo("Size", modes, 3, mode))
            settings.Mode = PictureMode(mode);
        if (settings.Mode != PictureMode::Window)
        {
            auto dimension = [](const char* label, uint32_t& value) {
                int pixels = int(value);
                if (PropertyGrid::Row(label) && ImGui::InputInt((std::string("##") + label).c_str(), &pixels))
                    value = uint32_t(std::clamp(pixels, 1, 16384));
            };
            if (settings.Mode == PictureMode::Fixed)
                dimension("Width", settings.Width);
            dimension("Height", settings.Height);
            if (PropertyGrid::Combo("Enlarge", filters, 4, filter))
                settings.Filter = PictureFilter(filter);
            if (settings.Filter == PictureFilter::WholeSteps)
                PropertyGrid::Checkbox("Show more", settings.Expand);
            if (PropertyGrid::Row("Bars"))
                ImGui::ColorEdit4("##Bars", &settings.Bars.x);
            if (PropertyGrid::Combo("Screen UI", screens, 3, screen))
                settings.UI = PictureUI(screen);
            PropertyGrid::Checkbox("Snap camera", settings.SnapCamera);
        }
        PropertyGrid::Checkbox("Snap sprites", settings.SnapSprites);
        PropertyGrid::Checkbox("Snap text", settings.SnapText);
        PropertyGrid::Checkbox("Snap particles", settings.SnapParticles);
        return settings != before;
    }
} // namespace Kans
