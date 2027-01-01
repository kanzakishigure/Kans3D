#pragma once

#define KANS_PLUGIN_INTERFACE "1"
#define KANS_PLUGIN_STRING_IMPL(value) #value
#define KANS_PLUGIN_STRING(value) KANS_PLUGIN_STRING_IMPL(value)

#ifdef _WIN32
#define KANS_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#if !defined(_MSC_VER) || _MSC_VER < 1950 || _MSC_VER >= 1960
#error Kans plugins require Visual Studio 2026 (v145).
#endif
#define KANS_PLUGIN_TOOLSET "145"
#else
#define KANS_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#ifdef __clang__
#define KANS_PLUGIN_TOOLSET "clang" KANS_PLUGIN_STRING(__clang_major__)
#else
#define KANS_PLUGIN_TOOLSET "gcc" KANS_PLUGIN_STRING(__GNUC__)
#endif
#endif
