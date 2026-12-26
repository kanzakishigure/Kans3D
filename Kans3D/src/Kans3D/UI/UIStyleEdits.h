#pragma once
#include "UIAsset.h"

namespace Kans
{
    // Shared by the designer and the running game in the editor. Only the editor thread publishes drafts.
    void PublishUIStyleEdit(AssetID, Ref<const UIStyle>);
    Ref<const UIStyle> EditedUIStyle(AssetID);
}
