#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "UIAsset.h"

namespace Kans
{
    // Shared by the designer and the running game in the editor. Only the editor thread publishes drafts.
    KANS_API void PublishUIStyleEdit(AssetID, Ref<const UIStyle>);
    KANS_API Ref<const UIStyle> EditedUIStyle(AssetID);
}
