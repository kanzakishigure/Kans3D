#include "Kans3D/Core/Base/RuntimeState.h"
#include "Kans3D/Core/Debug/Profiler.h"

namespace
{
#ifdef TRACY_ENABLE
    Kans::ProfilerSession session;
#endif
#ifdef KANS_USE_ENGINE
    Kans::RuntimeWorkerLifetime workers;
#endif
}
