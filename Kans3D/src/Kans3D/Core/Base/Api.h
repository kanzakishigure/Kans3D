#pragma once

#if defined(_WIN32)
#if defined(KANS_BUILD_ENGINE)
#define KANS_API __declspec(dllexport)
#elif defined(KANS_USE_ENGINE)
#define KANS_API __declspec(dllimport)
#else
#define KANS_API
#endif
#else
#define KANS_API __attribute__((visibility("default")))
#endif

#if defined(_WIN32)
#if defined(KANS_BUILD_EDITOR)
#define KANS_EDITOR_API __declspec(dllexport)
#elif defined(KANS_USE_EDITOR)
#define KANS_EDITOR_API __declspec(dllimport)
#else
#define KANS_EDITOR_API
#endif
#else
#define KANS_EDITOR_API __attribute__((visibility("default")))
#endif

// ELF emits the vtable and type information alongside a virtual key function.
// Exceptions crossing library boundaries also need visible type information.
// Keep implementation members of visible types local. MSVC still imports
// only the individual members marked above.
#if defined(_WIN32)
#define KANS_TYPE_API
#define KANS_HIDDEN
#else
#define KANS_TYPE_API KANS_API
#define KANS_HIDDEN __attribute__((visibility("hidden")))
#endif
