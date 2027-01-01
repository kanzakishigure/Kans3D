#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdint>

namespace Kans
{
    // A process-wide edit clock: every undo step the editor records (scene or asset document) takes
    // the next stamp, so steps of different documents can be ordered by when they were made.
    KANS_EDITOR_API uint64_t NextEditStamp();
} // namespace Kans
