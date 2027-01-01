#ifdef _WIN32
#include "Kans3D/Project/RuntimeFiles.h"
#include "Kans3D/Script/Interop/ScriptInterop.h"

// Read as data by the exporter, without running player startup.
extern "C" __declspec(dllexport) const uint32_t KansPlayerTemplate[] = {Kans::PlayerTemplateVersion,
                                                                        Kans::Scripting::ApiVersion,
#ifdef KS_DIST
                                                                        1,
#else
                                                                        0,
#endif
                                                                        KANS_PLAYER_CORECLR,
                                                                        1,
#ifdef KANS_COOKED_PLAYER
                                                                        1
#else
                                                                        0
#endif
};
#endif
