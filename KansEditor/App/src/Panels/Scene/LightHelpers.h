#pragma once

namespace Kans
{
    constexpr bool ShowLightHelpers(bool showVolumes, bool selected, bool parentSelected)
    {
        return showVolumes && (selected || parentSelected);
    }
}
