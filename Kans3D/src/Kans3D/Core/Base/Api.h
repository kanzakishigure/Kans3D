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
// MSVC consumers import the individual members marked above.
#if defined(_WIN32)
#define KANS_TYPE_API
#else
#define KANS_TYPE_API KANS_API
#endif
